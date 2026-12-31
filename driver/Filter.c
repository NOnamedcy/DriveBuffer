#include <ntifs.h>
#pragma warning(push)
#pragma warning(disable:4324)
#include <wdf.h>
#pragma warning(pop)
#include <ntdddisk.h>
#include <ntddvol.h>
#include <ntstrsafe.h>
#include "cache.h"
#include "policy.h"
#ifdef DB_NATIVE
#include "flight.h"
#endif
#include "protocol.h"

#define DB_TAG 'bDrD'
typedef struct Device {
    WDFDEVICE device;
    WDFSPINLOCK lock;
    WDFWAITLOCK config;
    BOOLEAN online,enabled,special,reading;
#ifdef DB_NATIVE
    BOOLEAN armed,checking,removing;
    DbWitness proof;
    DbU64 expires,deadline;
    WDFTIMER reaper;
    PKEVENT low,high;
    HANDLE lowHandle,highHandle;
    DbU64 pressureBypass,spaceDeadline;
    WDFWORKITEM worker;
    KEVENT ready;
    DbFlight flight;
    unsigned operation,bytes;
    DbU64 position;
#endif
    ULONG changing;
    DbU64 layoutRevision;
    ULONG untilSpaceCheck,fault;
    DbConfig binding;
    HANDLE file;
    PVOID scratch;
    DbState state;
    DbIo io;
} Device;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(Device,Context)
DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD AddDevice;
EVT_WDF_DEVICE_D0_ENTRY PowerUp;
EVT_WDF_DEVICE_D0_EXIT PowerDown;
EVT_WDF_DEVICE_USAGE_NOTIFICATION Usage;
EVT_WDF_OBJECT_CONTEXT_CLEANUP Cleanup;
EVT_WDF_IO_QUEUE_IO_READ Read;
EVT_WDF_IO_QUEUE_IO_WRITE Write;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL Control;
EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL InternalControl;
EVT_WDF_REQUEST_COMPLETION_ROUTINE Changed;

static void Lock(void *p) { WdfSpinLockAcquire(((Device *)p)->lock); }
static void DbUnlock(void *p) { WdfSpinLockRelease(((Device *)p)->lock); }

/* 两个目标共用账本，锁内只做定长内存运算。 */
static DbLedger ledger;
static KSPIN_LOCK budgetLock;
#ifdef DB_NATIVE
#include "NativeGuard.h"
#else
static BOOLEAN ServingLocked(Device *d) {return d->enabled;}
#endif
static BOOLEAN Available(HANDLE file,DbU64 *bytes) {
    FILE_FS_SIZE_INFORMATION info;
    IO_STATUS_BLOCK ios={0};
    DbU64 unit;
    NTSTATUS st=ZwQueryVolumeInformationFile(file,&ios,&info,sizeof(info),FileFsSizeInformation);
    if (st!=STATUS_SUCCESS || ios.Information<sizeof(info) || info.AvailableAllocationUnits.QuadPart<0 ||
        !info.BytesPerSector || !info.SectorsPerAllocationUnit) return FALSE;
    unit=(DbU64)info.BytesPerSector*info.SectorsPerAllocationUnit;
    if ((DbU64)info.AvailableAllocationUnits.QuadPart>~(DbU64)0/unit) return FALSE;
    *bytes=(DbU64)info.AvailableAllocationUnits.QuadPart*unit;
    return TRUE;
}
static BOOLEAN Claim(const DbReservation *space,DbU64 freeBytes) {
    KIRQL saved;
    int ok;
    KeAcquireSpinLock(&budgetLock,&saved);
    ok=DbClaim(&ledger,space,freeBytes);
    KeReleaseSpinLock(&budgetLock,saved);
    return ok!=0;
}
static void Unclaim(const DbReservation *space) {
    KIRQL saved;
    int ok;
    KeAcquireSpinLock(&budgetLock,&saved);
    ok=DbUnclaim(&ledger,space);
    KeReleaseSpinLock(&budgetLock,saved);
    NT_ASSERT(ok);
    UNREFERENCED_PARAMETER(ok);
}

/* 缓存文件的读写始终只使用本驱动的缓冲。 */
static int CacheFileIo(Device *d,unsigned op,DbU64 off,unsigned n,void *buffer) {
    LARGE_INTEGER at;
    NTSTATUS st;
    IO_STATUS_BLOCK ios={0};
    at.QuadPart=(LONGLONG)off;
    if (op==DB_SAVE) {
        ULONG charge=n;
#ifdef DB_NATIVE
        /* 稀疏文件小块写入可能分配整个 64 KiB 单元，跨单元也应计入复查预算。 */
        charge=(((ULONG)(off&65535u)+n+65535u)/65536u)*65536u;
        if (UnderPressure(d)) return 0;
        if (KeQueryInterruptTime()>=d->spaceDeadline) d->untilSpaceCheck=0;
#endif
        if (d->untilSpaceCheck<charge) {
            DbU64 freeBytes=0;
            if (!Available(d->file,&freeBytes)) return 0;
#ifdef DB_NATIVE
            if (!DbEnoughForFill(&d->binding.paging,freeBytes) || !PagingMatches(&d->binding)) return 0;
            d->spaceDeadline=KeQueryInterruptTime()+10000000ull;
#else
            if (freeBytes<(((DbU64)DB_RESERVE_MIB+DB_SLOTS*DB_SLACK_MIB)<<20)) return 0;
#endif
            d->untilSpaceCheck=DB_SLACK_MIB<<20;
        }
        d->untilSpaceCheck-=charge;
        st=ZwWriteFile(d->file,NULL,NULL,NULL,&ios,buffer,n,&at,NULL);
    } else
        st=ZwReadFile(d->file,NULL,NULL,NULL,&ios,buffer,n,&at,NULL);
    return st==STATUS_SUCCESS && ios.Information==n;
}

#ifdef DB_NATIVE
static void DisableLocked(Device *d);
EVT_WDF_WORKITEM CacheWork;
void CacheWork(WDFWORKITEM item) {
    Device *d=Context((WDFDEVICE)WdfWorkItemGetParentObject(item));
    int ok=CacheFileIo(d,d->operation,d->position,d->bytes,(PUCHAR)d->scratch+DB_MAX);
    Lock(d);
    DbComplete(&d->flight,ok);
    KeSetEvent(&d->ready,IO_NO_INCREMENT,FALSE);
    DbUnlock(d);
}

/* G 盘慢请求不得持有原始请求缓冲。超时后停用这一侧，晚到的数据只能被丢弃。 */
static int TimedCacheIo(Device *d,unsigned op,DbU64 off,unsigned n,void *buffer) {
    LARGE_INTEGER limit;
    NTSTATUS st;
    int result;
    PVOID bounce=(PUCHAR)d->scratch+DB_MAX;
    if (!n || n>DB_MAX || (op!=DB_SAVE && op!=DB_LOAD)) return 0;
    Lock(d);
    if (!d->enabled || (!d->checking && !ServingLocked(d)) || !DbSubmit(&d->flight)) {DbUnlock(d);return 0;}
    KeClearEvent(&d->ready);
    d->operation=op;d->position=off;d->bytes=n;
    DbUnlock(d);
    if (op==DB_SAVE) RtlCopyMemory(bounce,buffer,n);
    limit.QuadPart=-(LONGLONG)DB_G_IO_MS*10000;
    WdfWorkItemEnqueue(d->worker);
    st=KeWaitForSingleObject(&d->ready,Executive,KernelMode,FALSE,&limit);
    Lock(d);
    result=DbCollect(&d->flight,st==STATUS_SUCCESS);
    if (result==DB_FLIGHT_TIMEOUT) {
        d->fault=DB_FAULT_TIMEOUT;
        DisableLocked(d);
    }
    DbUnlock(d);
    if (result!=DB_FLIGHT_OK) return 0;
    if (op==DB_LOAD) RtlCopyMemory(buffer,bounce,n);
    return 1;
}
#endif

static int Transfer(void *p,unsigned op,DbU64 off,unsigned n,void *buffer) {
    Device *d=(Device*)p;
    if (op==DB_SOURCE) {
        WDF_MEMORY_DESCRIPTOR desc;
        ULONG_PTR done=0;
        LONGLONG position=(LONGLONG)off;
        NTSTATUS st;
        WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&desc,buffer,n);
        st=WdfIoTargetSendReadSynchronously(WdfDeviceGetIoTarget(d->device),NULL,&desc,&position,NULL,&done);
        return st==STATUS_SUCCESS && done==n;
    }
#ifdef DB_NATIVE
    return TimedCacheIo(d,op,off,n,buffer);
#else
    return CacheFileIo(d,op,off,n,buffer);
#endif
}

static NTSTATUS ValidateSourcePartition(Device *d,const DbConfig *cfg) {
    const GUID basic={0xebd0a0a2,0xb9e5,0x4433,{0x87,0xc0,0x68,0xb6,0xb7,0x26,0x99,0xc7}};
    const ULONG limit=65536;
    const ULONG header=FIELD_OFFSET(DRIVE_LAYOUT_INFORMATION_EX,PartitionEntry);
    PDRIVE_LAYOUT_INFORMATION_EX layout;
    WDF_MEMORY_DESCRIPTOR output;
    NTSTATUS st;
    ULONG_PTR bytes=0;
    ULONG i,matches=0;
    if (!DbCovered(cfg->sourceStart,cfg->sourceLength,cfg->sourceStart,DB_PAGE) ||
        (cfg->sourceStart&(DB_PAGE-1)) || (cfg->sourceLength&511u)) return STATUS_INVALID_PARAMETER;
    layout=ExAllocatePool2(POOL_FLAG_NON_PAGED,limit,DB_TAG);
    if (!layout) return STATUS_INSUFFICIENT_RESOURCES;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&output,layout,limit);
    st=WdfIoTargetSendIoctlSynchronously(WdfDeviceGetIoTarget(d->device),NULL,
        IOCTL_DISK_GET_DRIVE_LAYOUT_EX,NULL,&output,NULL,&bytes);
    if (st==STATUS_SUCCESS && bytes>=header && bytes<=limit &&
        layout->PartitionCount<=(bytes-header)/sizeof(PARTITION_INFORMATION_EX)) {
        for (i=0;i<layout->PartitionCount;++i) {
            PARTITION_INFORMATION_EX *p=&layout->PartitionEntry[i];
            if ((DbU64)p->StartingOffset.QuadPart!=cfg->sourceStart ||
                (DbU64)p->PartitionLength.QuadPart!=cfg->sourceLength) continue;
            if ((p->PartitionStyle==PARTITION_STYLE_MBR && !p->Mbr.BootIndicator && p->Mbr.PartitionType==PARTITION_IFS) ||
                (p->PartitionStyle==PARTITION_STYLE_GPT && RtlEqualMemory(&p->Gpt.PartitionType,&basic,sizeof(basic))))
                ++matches;
        }
    }
    ExFreePoolWithTag(layout,DB_TAG);
    return matches==1?STATUS_SUCCESS:STATUS_WRONG_VOLUME;
}

static NTSTATUS ProbeTarget(Device *d,unsigned expectedDisk) {
    STORAGE_DEVICE_NUMBER number={0};
    WDF_MEMORY_DESCRIPTOR input,output;
    STORAGE_PROPERTY_QUERY query={StorageDeviceProperty,PropertyStandardQuery,{0}};
    DECLSPEC_ALIGN(8) UCHAR buffer[1024]={0};
    ULONG_PTR bytes=0;
    NTSTATUS st;
    WDFIOTARGET target=WdfDeviceGetIoTarget(d->device);
    if (WdfIoTargetWdmGetTargetDeviceObject(target)->Flags & DO_SYSTEM_BOOT_PARTITION)
        return STATUS_ACCESS_DENIED;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&output,&number,sizeof(number));
    st=WdfIoTargetSendIoctlSynchronously(target,NULL,IOCTL_STORAGE_GET_DEVICE_NUMBER,NULL,&output,NULL,&bytes);
    if (!NT_SUCCESS(st) || bytes<sizeof(number) || number.DeviceType!=FILE_DEVICE_DISK ||
        number.DeviceNumber!=expectedDisk) return STATUS_WRONG_VOLUME;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&input,&query,sizeof(query));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&output,buffer,sizeof(buffer));
    st=WdfIoTargetSendIoctlSynchronously(target,NULL,IOCTL_STORAGE_QUERY_PROPERTY,
        &input,&output,NULL,&bytes);
    if (!NT_SUCCESS(st) || bytes<sizeof(STORAGE_DEVICE_DESCRIPTOR)) return STATUS_NOT_SUPPORTED;
#ifdef DB_NATIVE
    {
        DEVICE_SEEK_PENALTY_DESCRIPTOR seek={0};
        if (((PSTORAGE_DEVICE_DESCRIPTOR)buffer)->BusType!=BusTypeSata ||
            ((PSTORAGE_DEVICE_DESCRIPTOR)buffer)->RemovableMedia) return STATUS_NOT_SUPPORTED;
        query.PropertyId=StorageDeviceSeekPenaltyProperty;
        WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&output,&seek,sizeof(seek));
        st=WdfIoTargetSendIoctlSynchronously(target,NULL,IOCTL_STORAGE_QUERY_PROPERTY,
            &input,&output,NULL,&bytes);
        if (st!=STATUS_SUCCESS || bytes<sizeof(seek) || !seek.IncursSeekPenalty) return STATUS_NOT_SUPPORTED;
    }
#else
    if (((PSTORAGE_DEVICE_DESCRIPTOR)buffer)->BusType!=BusTypeFileBackedVirtual) return STATUS_NOT_SUPPORTED;
#endif
    return STATUS_SUCCESS;
}

/* 通过实际卷句柄核对物理盘号和分区范围，根目录必须仍指向同一已挂载的文件系统。 */
static BOOLEAN SameMount(HANDLE volume,HANDLE root) {
    PFILE_OBJECT a=NULL,b=NULL;
    BOOLEAN match=FALSE;
    if (!NT_SUCCESS(ObReferenceObjectByHandle(volume,0,*IoFileObjectType,KernelMode,(PVOID*)&a,NULL)))
        return FALSE;
    if (NT_SUCCESS(ObReferenceObjectByHandle(root,0,*IoFileObjectType,KernelMode,(PVOID*)&b,NULL))) {
        match=IoGetRelatedDeviceObject(a)==IoGetRelatedDeviceObject(b);
        ObDereferenceObject(b);
    }
    ObDereferenceObject(a);
    return match;
}
static NTSTATUS OpenCache(const DbConfig *cfg,PHANDLE file) {
    NTSTATUS st;
    HANDLE volume=NULL,root=NULL;
    WCHAR path[100];
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK ios={0};
    VOLUME_DISK_EXTENTS ext={0};
    DECLSPEC_ALIGN(8) UCHAR buffer[1024]={0};
    LARGE_INTEGER stamp;
    FILE_END_OF_FILE_INFORMATION eof;
    STORAGE_PROPERTY_QUERY query={StorageDeviceProperty,PropertyStandardQuery,{0}};
    SECURITY_DESCRIPTOR sd;
    ACL acl;
    DbU64 freeBytes=0;
    BOOLEAN reserved=FALSE;
    const DbReservation *space=&cfg->space;
    const ULONG share=FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE;
    *file=NULL;
    RtlInitUnicodeString(&name,L"\\GLOBAL??\\G:");
    InitializeObjectAttributes(&oa,&name,OBJ_CASE_INSENSITIVE|OBJ_KERNEL_HANDLE,NULL,NULL);
    st=ZwOpenFile(&volume,FILE_READ_DATA|FILE_READ_ATTRIBUTES|SYNCHRONIZE,&oa,&ios,share,FILE_SYNCHRONOUS_IO_NONALERT);
    if (st!=STATUS_SUCCESS) return st;
    st=ZwDeviceIoControlFile(volume,NULL,NULL,NULL,&ios,IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS,
                             NULL,0,&ext,sizeof(ext));
    if (st!=STATUS_SUCCESS || ios.Information<sizeof(ext) || ext.NumberOfDiskExtents!=1 ||
        ext.Extents[0].DiskNumber!=space->cacheDisk ||
        (DbU64)ext.Extents[0].StartingOffset.QuadPart!=space->start ||
        (DbU64)ext.Extents[0].ExtentLength.QuadPart!=space->length) {
        st=STATUS_NOT_SUPPORTED;goto done;
    }
    st=ZwDeviceIoControlFile(volume,NULL,NULL,NULL,&ios,IOCTL_STORAGE_QUERY_PROPERTY,
                             &query,sizeof(query),buffer,sizeof(buffer));
    if (st!=STATUS_SUCCESS || ios.Information<sizeof(STORAGE_DEVICE_DESCRIPTOR) ||
        ((PSTORAGE_DEVICE_DESCRIPTOR)buffer)->BusType!=BusTypeNvme ||
        ((PSTORAGE_DEVICE_DESCRIPTOR)buffer)->RemovableMedia) {
        st=STATUS_NOT_SUPPORTED;goto done;
    }
    RtlInitUnicodeString(&name,L"\\GLOBAL??\\G:\\");
    InitializeObjectAttributes(&oa,&name,OBJ_CASE_INSENSITIVE|OBJ_KERNEL_HANDLE,NULL,NULL);
    st=ZwOpenFile(&root,FILE_LIST_DIRECTORY|FILE_READ_ATTRIBUTES|SYNCHRONIZE,&oa,&ios,share,
                  FILE_DIRECTORY_FILE|FILE_SYNCHRONOUS_IO_NONALERT);
    if (st!=STATUS_SUCCESS) goto done;
    if (!SameMount(volume,root) || !Available(root,&freeBytes)) {st=STATUS_WRONG_VOLUME;goto done;}
#ifdef DB_NATIVE
    if (!CheckPageSize(root,&cfg->paging)) {st=STATUS_DEVICE_NOT_READY;goto done;}
    freeBytes=DbUsable(&cfg->paging,freeBytes);
#endif
    reserved=Claim(space,freeBytes);
    if (!reserved) {st=STATUS_DISK_FULL;goto done;}
    /* 仅相对已核实的目录创建新文件，禁止重解析和覆盖。失败时回滚本次的额度。 */
    st=RtlCreateSecurityDescriptor(&sd,SECURITY_DESCRIPTOR_REVISION);
    if (NT_SUCCESS(st)) st=RtlCreateAcl(&acl,sizeof(acl),ACL_REVISION);
    if (NT_SUCCESS(st)) st=RtlSetDaclSecurityDescriptor(&sd,TRUE,&acl,FALSE);
    if (!NT_SUCCESS(st)) goto done;
    KeQuerySystemTimePrecise(&stamp);
    st=RtlStringCchPrintfW(path,RTL_NUMBER_OF(path),
#ifdef DB_NATIVE
                           L"DriveBuffer-08-%08X-%016I64X.tmp",
#else
                           L"DriveBuffer-Lab-%08X-%016I64X.tmp",
#endif
                           space->targetDisk,stamp.QuadPart);
    if (!NT_SUCCESS(st)) goto done;
    RtlInitUnicodeString(&name,path);
    InitializeObjectAttributes(&oa,&name,OBJ_CASE_INSENSITIVE|OBJ_KERNEL_HANDLE|OBJ_DONT_REPARSE,root,&sd);
    eof.EndOfFile.QuadPart=((LONGLONG)space->sizeMiB)<<20;
    st=ZwCreateFile(file,FILE_READ_DATA|FILE_WRITE_DATA|FILE_READ_ATTRIBUTES|FILE_WRITE_ATTRIBUTES|DELETE|SYNCHRONIZE,&oa,&ios,NULL,
        FILE_ATTRIBUTE_NOT_CONTENT_INDEXED,0,FILE_CREATE,FILE_NON_DIRECTORY_FILE|FILE_DELETE_ON_CLOSE|
        FILE_NO_INTERMEDIATE_BUFFERING|FILE_SYNCHRONOUS_IO_NONALERT|FILE_RANDOM_ACCESS,NULL,0);
    if (st!=STATUS_SUCCESS) goto done;
    st=ZwFsControlFile(*file,NULL,NULL,NULL,&ios,FSCTL_SET_SPARSE,NULL,0,NULL,0);
    if (st==STATUS_SUCCESS) st=ZwSetInformationFile(*file,&ios,&eof,sizeof(eof),FileEndOfFileInformation);
done:
    if (root) ZwClose(root);
    ZwClose(volume);
    if (st!=STATUS_SUCCESS) {
        if (*file) {ZwClose(*file); *file=NULL;}
        if (reserved) Unclaim(space);
        if (NT_SUCCESS(st)) st=STATUS_UNSUCCESSFUL;
    }
    return st;
}

static NTSTATUS Bind(Device *d,const DbConfig *cfg) {
    DbState state;
    HANDLE file=NULL;
    DbPage *pages;
    PVOID scratch;
    unsigned count;
    NTSTATUS st;
    DbU64 revision;
    if (d->file) return STATUS_DEVICE_BUSY;
    Lock(d);
    revision=d->layoutRevision;
    if (d->changing || !d->online || d->special) {DbUnlock(d);return STATUS_DEVICE_BUSY;}
    DbUnlock(d);
    if (cfg->magic!=DB_MAGIC || !cfg->session || cfg->letter!='G') return STATUS_INVALID_PARAMETER;
#ifdef DB_NATIVE
    if (!MatchMount(cfg) || !PagingMatches(cfg) || UnderPressure(d)) return STATUS_DEVICE_NOT_READY;
#endif
    st=ProbeTarget(d,cfg->space.targetDisk);
    if (!NT_SUCCESS(st)) return st;
    st=ValidateSourcePartition(d,cfg);
    if (!NT_SUCCESS(st)) return st;
    st=OpenCache(cfg,&file);
    if (st!=STATUS_SUCCESS) return NT_SUCCESS(st)?STATUS_UNSUCCESSFUL:st;
    count=cfg->space.sizeMiB*256u;
    pages=ExAllocatePool2(POOL_FLAG_NON_PAGED,sizeof(DbPage)*count,DB_TAG);
    scratch=ExAllocatePool2(POOL_FLAG_NON_PAGED,2*DB_MAX+sizeof(DbPolicy),DB_TAG);
    st=STATUS_INSUFFICIENT_RESOURCES;
    if (scratch && DbInit(&state,pages,count)) {
        DbUsePolicy(&state,(DbPolicy*)((PUCHAR)scratch+2*DB_MAX));
        Lock(d);
        if (!d->special && d->online && !d->changing && !d->reading && d->layoutRevision==revision
#ifdef DB_NATIVE
            && LinkLocked(cfg)
#endif
        ) {
#ifdef DB_NATIVE
            RtlZeroMemory(&d->flight,sizeof(d->flight));
            d->pressureBypass=0;d->spaceDeadline=0;
            RtlZeroMemory(&d->proof,sizeof(d->proof));
            d->checking=FALSE;d->expires=0;
            d->deadline=DbLeaseDeadline(KeQueryInterruptTime());
#endif
            d->binding=*cfg; d->fault=0;
            d->state=state; d->file=file; d->scratch=scratch; d->untilSpaceCheck=0; d->enabled=TRUE;
            DbUnlock(d);
#ifdef DB_NATIVE
            WdfTimerStart(d->reaper,WDF_REL_TIMEOUT_IN_SEC(DB_REAP_SECONDS));
#endif
            return STATUS_SUCCESS;
        }
        DbUnlock(d);
        st=STATUS_DEVICE_BUSY;
    }
    if (pages) ExFreePoolWithTag(pages,DB_TAG);
    if (scratch) ExFreePoolWithTag(scratch,DB_TAG);
    ZwClose(file);
    Unclaim(&cfg->space);
    return st;
}

static void DisableLocked(Device *d) {
#ifdef DB_NATIVE
    if (d->enabled) UnlinkLocked(d);
#endif
    d->enabled=FALSE;
    if (d->state.map) DbReset(&d->state);
}
static void Release(HANDLE file,void *scratch,DbPage *map) {
    if (file) ZwClose(file);
    if (scratch) ExFreePoolWithTag(scratch,DB_TAG);
    if (map) ExFreePoolWithTag(map,DB_TAG);
}
static NTSTATUS Stop(Device *d,const DbStop *stop) {
    HANDLE file;
    PVOID scratch;
    DbPage *map;
    DbReservation space;
    if (stop->magic!=DB_MAGIC || stop->reserved || !stop->session) return STATUS_INVALID_PARAMETER;
    Lock(d);
    if (!d->file || stop->session!=d->binding.session) {DbUnlock(d);return STATUS_INVALID_DEVICE_STATE;}
    DisableLocked(d);
    if (d->reading || d->changing
#ifdef DB_NATIVE
        || !DbReleasable(&d->flight)
#endif
    ) { DbUnlock(d); return STATUS_DEVICE_BUSY; }
    file=d->file; scratch=d->scratch; map=d->state.map;
    space=d->binding.space;
    RtlZeroMemory(&d->binding,sizeof(d->binding));
#ifdef DB_NATIVE
    RtlZeroMemory(&d->proof,sizeof(d->proof));
#endif
    d->file=NULL; d->scratch=NULL;d->fault=0;
    RtlZeroMemory(&d->state,sizeof(d->state));
    DbUnlock(d);
    Release(file,scratch,map);
    Unclaim(&space);
    return STATUS_SUCCESS;
}

#ifdef DB_NATIVE
/* 服务失联时，读路径先检查期限，定时器只负责回收。正在使用的缓冲区绝不提前释放。 */
EVT_WDF_TIMER Reap;
void Reap(WDFTIMER timer) {
    Device *d=Context((WDFDEVICE)WdfTimerGetParentObject(timer));
    DbStop stop={DB_MAGIC,0,0};
    BOOLEAN again;
    WdfWaitLockAcquire(d->config,NULL);
    Lock(d);
    if (d->file && (!d->enabled || !DbLeaseLive(d->deadline,KeQueryInterruptTime())))
        stop.session=d->binding.session;
    DbUnlock(d);
    if (stop.session) (void)Stop(d,&stop);
    again=!d->removing && d->file!=NULL;
    if (again) WdfTimerStart(timer,WDF_REL_TIMEOUT_IN_SEC(DB_REAP_SECONDS));
    WdfWaitLockRelease(d->config);
}
#endif
static void Forward(Device *d,WDFREQUEST req) {
    WDF_REQUEST_SEND_OPTIONS opts;
    WDF_REQUEST_SEND_OPTIONS_INIT(&opts,WDF_REQUEST_SEND_OPTION_SEND_AND_FORGET);
    if(!WdfRequestSend(req,WdfDeviceGetIoTarget(d->device),&opts))
        WdfRequestComplete(req,WdfRequestGetStatus(req));
}
static void EndChange(Device *d,WDFREQUEST req) {
    Lock(d);
    if (d->state.map) DbWriteEnd(&d->state,req);
    --d->changing;
    DbUnlock(d);
}
void Changed(WDFREQUEST req,WDFIOTARGET target,PWDF_REQUEST_COMPLETION_PARAMS params,WDFCONTEXT context) {
    UNREFERENCED_PARAMETER(target);
    EndChange((Device*)context,req);
    WdfRequestCompleteWithInformation(req,params->IoStatus.Status,params->IoStatus.Information);
}
static void Change(Device *d,WDFREQUEST req,DbU64 offset,DbU64 length,BOOLEAN layout) {
    Lock(d);
    if (layout) {++d->layoutRevision; DisableLocked(d);}
#ifdef DB_NATIVE
    if (d->enabled && !d->armed && length) DbWatchWrite(&d->proof,offset,length);
#endif
    ++d->changing;
    if (d->state.map) DbWriteBegin(&d->state,offset,length,req);
    DbUnlock(d);
    WdfRequestFormatRequestUsingCurrentType(req);
    WdfRequestSetCompletionRoutine(req,Changed,d);
    if (!WdfRequestSend(req,WdfDeviceGetIoTarget(d->device),NULL)) {
        EndChange(d,req);
        WdfRequestComplete(req,WdfRequestGetStatus(req));
    }
}
void Write(WDFQUEUE q,WDFREQUEST req,size_t n) {
    PIRP irp=WdfRequestWdmGetIrp(req);
    LONGLONG offset=IoGetCurrentIrpStackLocation(irp)->Parameters.Write.ByteOffset.QuadPart;
    Change(Context(WdfIoQueueGetDevice(q)),req,(DbU64)offset,offset<0?0:n,FALSE);
}
void Read(WDFQUEUE q,WDFREQUEST req,size_t n) {
    Device *d=Context(WdfIoQueueGetDevice(q));
    PIRP irp=WdfRequestWdmGetIrp(req);
    PIO_STACK_LOCATION sp=IoGetCurrentIrpStackLocation(irp);
    LONGLONG pos=sp->Parameters.Read.ByteOffset.QuadPart;
    PVOID dest=NULL;
    int result;
    if (n==0 || n>DB_MAX || pos<0 || (DbU64)pos>(DbU64)MAXLONGLONG-n ||
        ((pos|n)&(DB_PAGE-1)) || sp->Flags ||
        sp->MinorFunction || sp->Parameters.Read.Key || (irp->Flags&IRP_PAGING_IO) ||
        !irp->MdlAddress || irp->MdlAddress->Next || KeGetCurrentIrql()!=PASSIVE_LEVEL) {
        Forward(d,req); return;
    }
    Lock(d);
    if (d->reading || !d->enabled ||
        !DbCovered(d->binding.sourceStart,d->binding.sourceLength,(DbU64)pos,(unsigned)n)) {
        DbUnlock(d);Forward(d,req);return;
    }
#ifdef DB_NATIVE
    d->checking=(!d->armed && d->expires>=KeQueryInterruptTime() &&
        DbWatching(&d->proof,(DbU64)pos,n))?TRUE:FALSE;
    if (!d->checking && !ServingLocked(d)) {DbUnlock(d);Forward(d,req);return;}
    if (UnderPressure(d)) {
        d->checking=FALSE;
        ++d->pressureBypass;
        DbUnlock(d);Forward(d,req);return;
    }
#endif
    d->reading=TRUE;
    DbUnlock(d);
    result=DB_BYPASS;
    if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(req,n,&dest,NULL))) {
        result=DbRead(&d->state,&d->io,(DbU64)pos,(unsigned)n,d->scratch);
    }
    Lock(d);
#ifdef DB_NATIVE
    if (d->checking) {
        /* 样本阶段只验算私有副本，应用仍拿到原盘读结果。 */
        if (d->enabled && !d->armed) DbWatchResult(&d->proof,result,(DbU64*)d->scratch);
        d->checking=FALSE;
        result=DB_BYPASS;
    }
#endif
    if (!ServingLocked(d)) result=DB_BYPASS;
    else if ((d->fault=DbFault(&d->state.stats))!=0) {
        /* 首次校验异常或累计三次缓存错误后停用本盘，交由原始请求回源。 */
        DisableLocked(d);
        result=DB_BYPASS;
    }
    /* 不向待旁路的请求写入临时数据，复制期间保持读取标志，避免并发释放缓冲。 */
    if (result) {
        DbUnlock(d);
        RtlCopyMemory(dest,d->scratch,n);
        Lock(d);
    }
    d->reading=FALSE;
    DbUnlock(d);
    if (result) WdfRequestCompleteWithInformation(req,STATUS_SUCCESS,n);
    else Forward(d,req);
}
void InternalControl(WDFQUEUE q,WDFREQUEST req,size_t outSize,size_t inSize,ULONG code) {
    UNREFERENCED_PARAMETER(outSize); UNREFERENCED_PARAMETER(inSize); UNREFERENCED_PARAMETER(code);
    Change(Context(WdfIoQueueGetDevice(q)),req,0,0,FALSE);
}
static BOOLEAN AdminCaller(WDFREQUEST req) {
    PEPROCESS process=IoGetRequestorProcess(WdfRequestWdmGetIrp(req));
    PACCESS_TOKEN token;
    BOOLEAN admin;
    if (!process) return FALSE;
    token=PsReferencePrimaryToken(process);
    admin=SeTokenIsAdmin(token);
    PsDereferencePrimaryToken(token);
    return admin;
}
void Control(WDFQUEUE q,WDFREQUEST req,size_t outSize,size_t inSize,ULONG code) {
    Device *d=Context(WdfIoQueueGetDevice(q));
    NTSTATUS st=STATUS_INVALID_PARAMETER;
    size_t bytes=0;
    if (code!=DB_BIND && code!=DB_INFO && code!=DB_STOP
#ifdef DB_NATIVE
        && code!=DB_ARM && code!=DB_WATCH && code!=DB_PULSE
#endif
    ) {
        /* 布局变更时旧边界作废，需重新检查后绑定。 */
        if (code==IOCTL_DISK_SET_DRIVE_LAYOUT || code==IOCTL_DISK_SET_DRIVE_LAYOUT_EX ||
            code==IOCTL_DISK_SET_PARTITION_INFO || code==IOCTL_DISK_SET_PARTITION_INFO_EX ||
            code==IOCTL_DISK_GROW_PARTITION || code==IOCTL_DISK_CREATE_DISK ||
            code==IOCTL_DISK_DELETE_DRIVE_LAYOUT || code==IOCTL_DISK_UPDATE_PROPERTIES) {
            Change(d,req,0,0,TRUE);
            return;
        }
        /* 仅白名单查询不改状态。包括裁剪、透传在内的其他命令使全部页失效。 */
        if (code==IOCTL_STORAGE_QUERY_PROPERTY || code==IOCTL_DISK_GET_LENGTH_INFO ||
            code==IOCTL_DISK_PERFORMANCE || code==IOCTL_STORAGE_GET_DEVICE_NUMBER ||
            code==IOCTL_DISK_GET_DRIVE_GEOMETRY || code==IOCTL_DISK_GET_DRIVE_GEOMETRY_EX)
            Forward(d,req);
        else Change(d,req,0,0,FALSE);
        return;
    }
    if (WdfRequestGetRequestorMode(req)!=UserMode || KeGetCurrentIrql()!=PASSIVE_LEVEL || !AdminCaller(req) ||
        !NT_SUCCESS(IoValidateDeviceIoControlAccess(WdfRequestWdmGetIrp(req),FILE_READ_ACCESS|FILE_WRITE_ACCESS))) {
        WdfRequestComplete(req,STATUS_ACCESS_DENIED); return;
    }
    WdfWaitLockAcquire(d->config,NULL);
    if (code==DB_BIND && inSize==sizeof(DbConfig)) {
        DbConfig *cfg=NULL;
        st=WdfRequestRetrieveInputBuffer(req,sizeof(*cfg),(PVOID*)&cfg,NULL);
        if (NT_SUCCESS(st)) st=Bind(d,cfg);
#ifdef DB_NATIVE
    } else if (code==DB_PULSE && inSize==sizeof(DbStop)) {
        DbStop *command=NULL;
        st=WdfRequestRetrieveInputBuffer(req,sizeof(*command),(PVOID*)&command,NULL);
        if (NT_SUCCESS(st)) st=Pulse(d,command);
    } else if (code==DB_WATCH && inSize==sizeof(DbObservation)) {
        DbObservation *watch=NULL;
        st=WdfRequestRetrieveInputBuffer(req,sizeof(*watch),(PVOID*)&watch,NULL);
        if (NT_SUCCESS(st)) st=Watch(d,watch);
    } else if (code==DB_ARM && inSize==sizeof(DbStop)) {
        DbStop *command=NULL;
        st=WdfRequestRetrieveInputBuffer(req,sizeof(*command),(PVOID*)&command,NULL);
        if (NT_SUCCESS(st)) st=Activate(d,command);
#endif
    } else if (code==DB_STOP && inSize==sizeof(DbStop)) {
        DbStop *stop=NULL;
        st=WdfRequestRetrieveInputBuffer(req,sizeof(*stop),(PVOID*)&stop,NULL);
        if (NT_SUCCESS(st)) st=Stop(d,stop);
    } else if (code==DB_INFO && !inSize && outSize>=sizeof(DbReport)) {
        DbReport *r=NULL;
        st=WdfRequestRetrieveOutputBuffer(req,sizeof(*r),(PVOID*)&r,NULL);
        if (NT_SUCCESS(st)) {
            Lock(d);
            RtlZeroMemory(r,sizeof(*r));
            r->magic=DB_MAGIC; r->enabled=ServingLocked(d); r->special=d->special;
#ifdef DB_NATIVE
            r->source=d->binding.source; r->armed=d->armed;
            r->paging=d->binding.paging; r->pressureBypass=d->pressureBypass;
            r->proof=d->proof.step;
            if (d->state.policy) {
                r->observed=d->state.policy->observed;
                r->promoted=d->state.policy->promoted;
                r->sequential=d->state.policy->sequential;
            }
#endif
            r->capacityMiB=d->state.count/256; r->stats=d->state.stats;
            r->session=d->binding.session; r->fault=d->fault; r->online=d->online;
            r->targetDisk=d->binding.space.targetDisk; r->cacheDisk=d->binding.space.cacheDisk;
            DbUnlock(d);
            bytes=sizeof(*r);
        }
    }
    WdfWaitLockRelease(d->config);
    WdfRequestCompleteWithInformation(req,st,bytes);
}

NTSTATUS PowerUp(WDFDEVICE dev,WDF_POWER_DEVICE_STATE prior) {
    Device *d=Context(dev);
    UNREFERENCED_PARAMETER(prior);
    Lock(d); d->online=TRUE; DbUnlock(d);
    return STATUS_SUCCESS;
}
NTSTATUS PowerDown(WDFDEVICE dev,WDF_POWER_DEVICE_STATE next) {
    Device *d=Context(dev);
    UNREFERENCED_PARAMETER(next);
    Lock(d); d->online=FALSE; ++d->layoutRevision; DisableLocked(d); DbUnlock(d);
    return STATUS_SUCCESS;
}
void Usage(WDFDEVICE dev,WDF_SPECIAL_FILE_TYPE type,BOOLEAN present) {
    Device *d=Context(dev);
    UNREFERENCED_PARAMETER(type);
    if (present) {Lock(d); d->special=TRUE; DisableLocked(d); DbUnlock(d);}
}
#ifdef DB_NATIVE
/* 在子对象仍有效时停止回收计时，并等工作项离开缓存缓冲区。等待期间不能持有设备锁。 */
EVT_WDF_DEVICE_SELF_MANAGED_IO_CLEANUP DrainCache;
void DrainCache(WDFDEVICE dev) {
    Device *d=Context(dev);
    WdfWaitLockAcquire(d->config,NULL);
    d->removing=TRUE;
    Lock(d);
    d->online=FALSE;
    DisableLocked(d);
    DbUnlock(d);
    WdfWaitLockRelease(d->config);
    WdfTimerStop(d->reaper,TRUE);
    WdfWorkItemFlush(d->worker);
}
#endif
void Cleanup(WDFOBJECT obj) {
    Device *d=Context((WDFDEVICE)obj);
#ifdef DB_NATIVE
    if (d->enabled) UnlinkLocked(d);
    if (d->low) ZwClose(d->lowHandle);
    if (d->high) ZwClose(d->highHandle);
#endif
    Release(d->file,d->scratch,d->state.map);
    if (d->file) Unclaim(&d->binding.space);
}
NTSTATUS AddDevice(WDFDRIVER driver,PWDFDEVICE_INIT init) {
    WDF_OBJECT_ATTRIBUTES attr,child;
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_IO_QUEUE_CONFIG q;
    WDFDEVICE dev;
    Device *d;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(driver);
    WdfFdoInitSetFilter(init);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDeviceD0Entry=PowerUp;
    pnp.EvtDeviceD0Exit=PowerDown;
    pnp.EvtDeviceUsageNotification=Usage;
#ifdef DB_NATIVE
    pnp.EvtDeviceSelfManagedIoCleanup=DrainCache;
#endif
    WdfDeviceInitSetPnpPowerEventCallbacks(init,&pnp);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr,Device);
    attr.EvtCleanupCallback=Cleanup;
    attr.ExecutionLevel=WdfExecutionLevelPassive;
    st=WdfDeviceCreate(&init,&attr,&dev);
    if (!NT_SUCCESS(st)) return st;
#ifdef DB_NATIVE
    /* 不阻止系统使用原盘，收到特殊文件通知后仅停用本驱动的缓存。 */
    WdfDeviceSetSpecialFileSupport(dev,WdfSpecialFilePaging,TRUE);
    WdfDeviceSetSpecialFileSupport(dev,WdfSpecialFileHibernation,TRUE);
    WdfDeviceSetSpecialFileSupport(dev,WdfSpecialFileDump,TRUE);
#else
    /* 仅用于无系统职责的实验盘。拒绝成为分页、转储或休眠文件的承载设备。 */
    WdfDeviceSetSpecialFileSupport(dev,WdfSpecialFilePaging,FALSE);
    WdfDeviceSetSpecialFileSupport(dev,WdfSpecialFileHibernation,FALSE);
    WdfDeviceSetSpecialFileSupport(dev,WdfSpecialFileDump,FALSE);
#endif
    d=Context(dev); d->device=dev;
    d->io.context=d; d->io.lock=Lock; d->io.unlock=DbUnlock; d->io.transfer=Transfer;
    WDF_OBJECT_ATTRIBUTES_INIT(&child); child.ParentObject=dev;
    st=WdfSpinLockCreate(&child,&d->lock);
    if (!NT_SUCCESS(st)) return st;
    st=WdfWaitLockCreate(&child,&d->config);
    if (!NT_SUCCESS(st)) return st;
#ifdef DB_NATIVE
    {
        WDF_WORKITEM_CONFIG cfg;
        WDF_TIMER_CONFIG watch;
        WDF_TIMER_CONFIG_INIT(&watch,Reap);
        watch.AutomaticSerialization=FALSE;
        child.ExecutionLevel=WdfExecutionLevelPassive;
        st=WdfTimerCreate(&watch,&child,&d->reaper);
        if (!NT_SUCCESS(st)) return st;
        WDF_OBJECT_ATTRIBUTES_INIT(&child); child.ParentObject=dev;
        ObserveMemory(d);
        KeInitializeEvent(&d->ready,NotificationEvent,FALSE);
        WDF_WORKITEM_CONFIG_INIT(&cfg,CacheWork);
        cfg.AutomaticSerialization=FALSE;
        st=WdfWorkItemCreate(&cfg,&child,&d->worker);
        if (!NT_SUCCESS(st)) return st;
    }
#endif
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&q,WdfIoQueueDispatchParallel);
    q.EvtIoRead=Read; q.EvtIoWrite=Write;
    q.EvtIoDeviceControl=Control; q.EvtIoInternalDeviceControl=InternalControl;
    q.PowerManaged=WdfTrue;
    return WdfIoQueueCreate(dev,&q,WDF_NO_OBJECT_ATTRIBUTES,NULL);
}
NTSTATUS DriverEntry(PDRIVER_OBJECT driver,PUNICODE_STRING path) {
    WDF_DRIVER_CONFIG cfg;
    KeInitializeSpinLock(&budgetLock);
    WDF_DRIVER_CONFIG_INIT(&cfg,AddDevice);
    return WdfDriverCreate(driver,path,WDF_NO_OBJECT_ATTRIBUTES,&cfg,WDF_NO_HANDLE);
}
