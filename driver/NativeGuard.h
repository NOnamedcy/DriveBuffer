#pragma once
/* 本机候选只接受固定的两个盘符。独立核对 Windows、源卷和 G 的物理范围。 */
static DbPairGate pair;

static NTSTATUS VolumeExtent(PCWSTR path,DISK_EXTENT *result) {
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK ios={0};
    HANDLE volume;
    VOLUME_DISK_EXTENTS data={0};
    NTSTATUS st;
    RtlInitUnicodeString(&name,path);
    InitializeObjectAttributes(&oa,&name,OBJ_CASE_INSENSITIVE|OBJ_KERNEL_HANDLE,NULL,NULL);
    st=ZwOpenFile(&volume,FILE_READ_ATTRIBUTES|SYNCHRONIZE,&oa,&ios,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,FILE_SYNCHRONOUS_IO_NONALERT);
    if (st!=STATUS_SUCCESS) return STATUS_WRONG_VOLUME;
    st=ZwDeviceIoControlFile(volume,NULL,NULL,NULL,&ios,IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS,
        NULL,0,&data,sizeof(data));
    ZwClose(volume);
    if (st!=STATUS_SUCCESS || ios.Information<sizeof(data) || data.NumberOfDiskExtents!=1 ||
        data.Extents[0].StartingOffset.QuadPart<=0 || data.Extents[0].ExtentLength.QuadPart<=0)
        return STATUS_WRONG_VOLUME;
    *result=data.Extents[0];
    return STATUS_SUCCESS;
}

static BOOLEAN MatchMount(const DbConfig *cfg) {
    DISK_EXTENT os={0},d={0},f={0},g={0},*target;
    const DbReservation *r=&cfg->space;
    if (cfg->reserved || !((cfg->source=='D' && r->sizeMiB==DB_D_MIB) ||
                           (cfg->source=='F' && r->sizeMiB==DB_F_MIB))) return FALSE;
    if (!NT_SUCCESS(VolumeExtent(L"\\GLOBAL??\\C:",&os)) ||
        !NT_SUCCESS(VolumeExtent(L"\\GLOBAL??\\D:",&d)) ||
        !NT_SUCCESS(VolumeExtent(L"\\GLOBAL??\\F:",&f)) ||
        !NT_SUCCESS(VolumeExtent(L"\\GLOBAL??\\G:",&g))) return FALSE;
    if (d.DiskNumber==f.DiskNumber || d.DiskNumber==g.DiskNumber || f.DiskNumber==g.DiskNumber ||
        os.DiskNumber!=r->hostDisk || os.DiskNumber==g.DiskNumber ||
        os.DiskNumber==d.DiskNumber || os.DiskNumber==f.DiskNumber) return FALSE;
    target=cfg->source=='D'?&d:&f;
    return target->DiskNumber==r->targetDisk && (DbU64)target->StartingOffset.QuadPart==cfg->sourceStart &&
           (DbU64)target->ExtentLength.QuadPart==cfg->sourceLength && g.DiskNumber==r->cacheDisk &&
           (DbU64)g.StartingOffset.QuadPart==r->start && (DbU64)g.ExtentLength.QuadPart==r->length;
}

/* 同时核对当前生效的文件和配置上限。拒绝等待重启生效或无法确定增长上限的配置。 */
static BOOLEAN ReadPageValue(HANDLE h,PCWSTR field,PKEY_VALUE_PARTIAL_INFORMATION info) {
    UNICODE_STRING name;
    ULONG size=0;
    ULONG head=(ULONG)FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION,Data);
    RtlInitUnicodeString(&name,field);
    if (ZwQueryValueKey(h,&name,KeyValuePartialInformation,info,8192,&size)!=STATUS_SUCCESS) return FALSE;
    return size>=head && size<=8192 && info->Type==REG_MULTI_SZ && info->DataLength<=size-head &&
           info->DataLength>=4 && !(info->DataLength%sizeof(WCHAR));
}
static BOOLEAN PagingMatches(const DbConfig *cfg) {
    UNICODE_STRING key=RTL_CONSTANT_STRING(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management");
    OBJECT_ATTRIBUTES oa;
    HANDLE h;
    PKEY_VALUE_PARTIAL_INFORMATION a,b;
    DbPaging p={0};
    BOOLEAN ok=FALSE;
    InitializeObjectAttributes(&oa,&key,OBJ_CASE_INSENSITIVE|OBJ_KERNEL_HANDLE,NULL,NULL);
    if (ZwOpenKey(&h,KEY_QUERY_VALUE,&oa)!=STATUS_SUCCESS) return FALSE;
    a=ExAllocatePool2(POOL_FLAG_PAGED,16384,DB_TAG);
    if (a) {
        b=(PKEY_VALUE_PARTIAL_INFORMATION)((PUCHAR)a+8192);
        if (ReadPageValue(h,L"ExistingPageFiles",a) && ReadPageValue(h,L"PagingFiles",b) &&
            DbPagingPlan((PCWSTR)a->Data,a->DataLength/2,(PCWSTR)b->Data,b->DataLength/2,&p) &&
            p.initialMiB==cfg->paging.initialMiB && p.maxMiB==cfg->paging.maxMiB) ok=TRUE;
        ExFreePoolWithTag(a,DB_TAG);
    }
    ZwClose(h);
    return ok;
}

/* 只从已核验的 G 根目录查询文件元数据，不打开分页文件，也不读取其内容。 */
static BOOLEAN CheckPageSize(HANDLE root,const DbPaging *p) {
    UNICODE_STRING name=RTL_CONSTANT_STRING(L"pagefile.sys"),found;
    DECLSPEC_ALIGN(8) UCHAR data[512]={0};
    PFILE_DIRECTORY_INFORMATION row=(PFILE_DIRECTORY_INFORMATION)data;
    ULONG head=(ULONG)FIELD_OFFSET(FILE_DIRECTORY_INFORMATION,FileName);
    IO_STATUS_BLOCK ios={0};
    if (!p->maxMiB) return TRUE;
    if (ZwQueryDirectoryFile(root,NULL,NULL,NULL,&ios,data,sizeof(data),FileDirectoryInformation,
                             TRUE,&name,TRUE)!=STATUS_SUCCESS || ios.Information<head ||
        ios.Information>sizeof(data) || row->FileNameLength!=name.Length ||
        row->FileNameLength>ios.Information-head || row->EndOfFile.QuadPart<0 ||
        (row->FileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY))) return FALSE;
    found.Buffer=row->FileName;
    found.Length=found.MaximumLength=name.Length;
    return RtlEqualUnicodeString(&name,&found,TRUE) && DbPagingFits(p,(DbU64)row->EndOfFile.QuadPart);
}
static void ObserveMemory(Device *d) {
    UNICODE_STRING low=RTL_CONSTANT_STRING(L"\\KernelObjects\\LowMemoryCondition");
    UNICODE_STRING commit=RTL_CONSTANT_STRING(L"\\KernelObjects\\HighCommitCondition");
    d->low=IoCreateNotificationEvent(&low,&d->lowHandle);
    d->high=IoCreateNotificationEvent(&commit,&d->highHandle);
}
static BOOLEAN UnderPressure(Device *d) {
    return !d->low || !d->high || KeReadStateEvent(d->low) || KeReadStateEvent(d->high);
}

/* 固定锁序为设备锁、双盘锁。锁内没有分配、文件操作与设备查询。 */
static BOOLEAN LinkLocked(const DbConfig *cfg) {
    KIRQL saved;
    int ok;
    KeAcquireSpinLock(&budgetLock,&saved);
    ok=DbJoin(&pair,&cfg->space,cfg->session,cfg->source);
    KeReleaseSpinLock(&budgetLock,saved);
    return ok!=0;
}
static void UnlinkLocked(Device *d) {
    KIRQL saved;
    KeAcquireSpinLock(&budgetLock,&saved);
    DbLeave(&pair,d->binding.session,d->binding.space.targetDisk);
    KeReleaseSpinLock(&budgetLock,saved);
    d->armed=FALSE;
}
static BOOLEAN ServingLocked(Device *d) {
    KIRQL saved;
    int ok;
    if (!d->enabled || !d->armed || !DbLeaseLive(d->deadline,KeQueryInterruptTime())) return FALSE;
    KeAcquireSpinLock(&budgetLock,&saved);
    ok=DbServing(&pair,d->binding.session,d->binding.space.targetDisk);
    KeReleaseSpinLock(&budgetLock,saved);
    return ok!=0;
}
/* 仅向未启用、已复核绑定的设备登记一个样本页。不能发起原始磁盘读写。 */
static NTSTATUS Watch(Device *d,const DbObservation *request) {
    int ok=0;
    if (request->magic!=DB_MAGIC || !request->session) return STATUS_INVALID_PARAMETER;
    Lock(d);
    if (d->enabled && !d->reading && !d->armed && d->online && !d->special &&
        DbLeaseLive(d->deadline,KeQueryInterruptTime()) &&
        request->source==d->binding.source && request->session==d->binding.session) {
        ok=DbWatch(&d->proof,d->binding.sourceStart,d->binding.sourceLength,
            request->position,request->session,request->source);
        if (ok) d->expires=KeQueryInterruptTime()+300000000ull;
    }
    DbUnlock(d);
    return ok?STATUS_SUCCESS:STATUS_DEVICE_NOT_READY;
}
static NTSTATUS Pulse(Device *d,const DbStop *command) {
    int ok=0;
    if (command->magic!=DB_MAGIC || command->reserved || !command->session) return STATUS_INVALID_PARAMETER;
    Lock(d);
    if (ServingLocked(d) && d->online && !d->special && !d->fault)
        ok=DbRenew(&d->deadline,d->binding.session,command->session,KeQueryInterruptTime());
    DbUnlock(d);
    return ok?STATUS_SUCCESS:STATUS_DEVICE_NOT_READY;
}
static NTSTATUS Activate(Device *d,const DbStop *command) {
    KIRQL saved;
    int ok=0;
    if (command->magic!=DB_MAGIC || command->reserved || !command->session ||
        command->session!=d->binding.session) return STATUS_INVALID_PARAMETER;
    if (!MatchMount(&d->binding) || !PagingMatches(&d->binding) || UnderPressure(d)) return STATUS_DEVICE_NOT_READY;
    Lock(d);
    if (d->enabled && d->online && !d->special && !d->armed && !d->changing && !d->reading &&
        d->proof.step==DB_W_OK && d->expires>=KeQueryInterruptTime() && d->state.stats.errors==0 &&
        d->state.stats.corrupt==0 && DbRenew(&d->deadline,d->binding.session,command->session,KeQueryInterruptTime())) {
        /* 清空准备阶段的样本标签。工作负载从冷缓存开始。 */
        DbReset(&d->state);
        RtlZeroMemory(&d->state.stats,sizeof(d->state.stats));
        d->state.policy->observed=0;
        d->state.policy->sequential=0;
        d->state.policy->promoted=0;
        KeAcquireSpinLock(&budgetLock,&saved);
        ok=DbArm(&pair,command->session,d->binding.space.targetDisk);
        KeReleaseSpinLock(&budgetLock,saved);
        if (ok) d->armed=TRUE;
    }
    DbUnlock(d);
    return ok?STATUS_SUCCESS:STATUS_DEVICE_NOT_READY;
}
