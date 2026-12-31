#define NOMINMAX
#include <windows.h>
#include <winioctl.h>
#include <virtdisk.h>
#include <iostream>
#include <objbase.h>
#include <memory>
#include <random>
#pragma comment(lib,"ole32.lib")
#include <string>
#include <stdexcept>
#include <vector>
#include "cache.h"
#include "protocol.h"
#include "Pair.h"
#pragma comment(lib,"virtdisk.lib")
#pragma comment(lib,"advapi32.lib")
#ifdef DB_NATIVE
static_assert(sizeof(DbConfig)==80 && sizeof(DbReport)==160 && sizeof(DbObservation)==24 && sizeof(DbStop)==16);
#else
static_assert(sizeof(DbConfig)==64 && sizeof(DbReport)==104 && sizeof(DbStop)==16);
#endif

struct Handle {
    HANDLE h;
    explicit Handle(std::wstring path,DWORD access=0) {
        while(!path.empty() && path.back()==L'\\')path.pop_back();
        h=CreateFileW(path.c_str(),access,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr);
        if(h==INVALID_HANDLE_VALUE)throw std::runtime_error("open");
    }
    ~Handle(){CloseHandle(h);}
    Handle(const Handle&)=delete;
};
static DISK_EXTENT extent(const std::wstring &path) {
    Handle v(path);
    VOLUME_DISK_EXTENTS e{};
    DWORD n=0;
    if(!DeviceIoControl(v.h,IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS,nullptr,0,&e,sizeof(e),&n,nullptr)||
        n<sizeof(e)||e.NumberOfDiskExtents!=1)throw std::runtime_error("extent");
    return e.Extents[0];
}
static DWORD diskNumber(const std::wstring &path) {
    return extent(path).DiskNumber;
}
static std::wstring physical(DWORD disk){return L"\\\\.\\PhysicalDrive"+std::to_wstring(disk);}
static std::wstring volume(wchar_t letter){return std::wstring(L"\\\\.\\")+letter+L":";}
static STORAGE_BUS_TYPE bus(HANDLE h) {
    STORAGE_PROPERTY_QUERY q{};
    alignas(8) unsigned char data[1024]{};
    DWORD n=0;
    if(!DeviceIoControl(h,IOCTL_STORAGE_QUERY_PROPERTY,&q,sizeof(q),data,sizeof(data),&n,nullptr)||
        n<sizeof(STORAGE_DEVICE_DESCRIPTOR))throw std::runtime_error("bus");
    return reinterpret_cast<STORAGE_DEVICE_DESCRIPTOR*>(data)->BusType;
}
#ifndef DB_NATIVE
static DWORD backingDisk(HANDLE disk) {
    std::vector<unsigned char> data(65536);
    auto info=reinterpret_cast<PSTORAGE_DEPENDENCY_INFO>(data.data());
    info->Version=STORAGE_DEPENDENCY_INFO_VERSION_2;
    ULONG used=0;
    auto flags=GET_STORAGE_DEPENDENCY_FLAG(GET_STORAGE_DEPENDENCY_FLAG_HOST_VOLUMES|GET_STORAGE_DEPENDENCY_FLAG_DISK_HANDLE);
    DWORD st=GetStorageDependencyInformation(disk,flags,ULONG(data.size()),info,&used);
    if(st || info->NumberEntries!=1 || !info->Version2Entries[0].HostVolumeName)
        throw std::runtime_error("vhd-host");
    return diskNumber(info->Version2Entries[0].HostVolumeName);
}
static wchar_t letter(const wchar_t *s){
    if(!s||s[0]<L'D'||s[0]>L'Z'||s[1])throw std::runtime_error("letter");
    return s[0];
}
#endif
static DbReport status(HANDLE h) {
    DWORD done=0;
    DbReport r{};
    if(!DeviceIoControl(h,DB_INFO,nullptr,0,&r,sizeof(r),&done,nullptr)||
        r.magic!=DB_MAGIC||done!=sizeof(r))throw std::runtime_error("driver");
    return r;
}

#ifndef DB_NATIVE
/* 只在通过设备、卷标、驱动三重检查后执行。通过普通盘符创建全新样本。 */
static void exercise(HANDLE device,const std::wstring &root) {
    constexpr DWORD block=65536;
    GUID id{}; wchar_t name[48]{};
    if(FAILED(CoCreateGuid(&id))||!StringFromGUID2(id,name,48))throw std::runtime_error("uuid");
    auto release=[](void *p){VirtualFree(p,0,MEM_RELEASE);};
    std::unique_ptr<unsigned char,decltype(release)> memory(
        static_cast<unsigned char*>(VirtualAlloc(nullptr,block*2,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE)),release);
    if(!memory)throw std::runtime_error("allocation");
    auto expected=memory.get(), actual=expected+block;
    std::mt19937 rng(2718);
    for(unsigned i=0;i<block;i++)expected[i]=(unsigned char)rng();
    auto path=root+L"DriveBuffer-Vhd-"+name+L".tmp";
    struct Temporary {
        HANDLE h;
        ~Temporary(){if(h!=INVALID_HANDLE_VALUE)CloseHandle(h);}
    } sample{CreateFileW(path.c_str(),GENERIC_READ|GENERIC_WRITE|DELETE,0,nullptr,CREATE_NEW,
        FILE_FLAG_DELETE_ON_CLOSE|FILE_FLAG_NO_BUFFERING|FILE_FLAG_WRITE_THROUGH,nullptr)};
    if(sample.h==INVALID_HANDLE_VALUE)throw std::runtime_error("test-create");
    auto transfer=[&](bool write,DWORD count){
        LARGE_INTEGER zero{};
        DWORD done=0;
        if(!SetFilePointerEx(sample.h,zero,nullptr,FILE_BEGIN))throw std::runtime_error("seek");
        if(write){
            if(!WriteFile(sample.h,expected,count,&done,nullptr)||done!=count||!FlushFileBuffers(sample.h))
                throw std::runtime_error("test-write");
        }else {
            memset(actual,0,block);
            if(!ReadFile(sample.h,actual,block,&done,nullptr)||done!=block||memcmp(expected,actual,block))
                throw std::runtime_error("test-mismatch");
        }
    };
    transfer(true,block);
    transfer(false,block);
    auto before=status(device);
    for(int n=0;n<16;n++)transfer(false,block);
    auto after=status(device);
    if(!after.enabled||after.stats.hits<=before.stats.hits||after.stats.corrupt!=before.stats.corrupt||
       after.stats.errors!=before.stats.errors)throw std::runtime_error("no-verified-hits");
    for(int i=0;i<4096;i++)expected[i]^=0x56;
    transfer(true,4096);
    transfer(false,block);
    std::cout<<"测试卷重复读与局部覆写后的数据比对通过，设备命中计数增加 "<<(after.stats.hits-before.stats.hits)<<"。\n";
}
static unsigned capacity(const wchar_t *arg) {
    for(unsigned n=32;n<=DB_MAX_MIB;n+=32)if(std::to_wstring(n)==arg)return n;
    throw std::runtime_error("capacity");
}
#endif
static DWORD systemDisk(){
    wchar_t sys[MAX_PATH]{};
    if(!GetSystemWindowsDirectoryW(sys,MAX_PATH)||sys[1]!=L':')throw std::runtime_error("system");
    return diskNumber(volume(sys[0]));
}
#ifndef DB_NATIVE
static void checkPaging(){
    wchar_t value[4096]{};
    DWORD bytes=sizeof(value)-2*sizeof(wchar_t);
    auto result=RegGetValueW(HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management",L"ExistingPageFiles",
        RRF_RT_REG_MULTI_SZ,nullptr,value,&bytes);
    if(result!=ERROR_SUCCESS)throw std::runtime_error("paging-unknown");
    for(const wchar_t* p=value; *p; p+=wcslen(p)+1) {
        auto name=std::wstring(p);
        if(name.starts_with(L"\\??\\"))name.erase(0,4);
        if(name.size()<3 || name[1]!=L':' || name[2]!=L'\\')throw std::runtime_error("paging-path");
        if(diskNumber(volume(name[0]))==diskNumber(volume(L'G')))throw std::runtime_error("cache-pagefile");

    }
}
#endif
#ifdef DB_NATIVE
#include "CoexistUser.h"
#include "ExtentProbe.h"
#include "CandidateControl.h"
#else
struct Target {
    wchar_t mount;
    std::wstring root;
    DWORD disk;
    std::unique_ptr<Handle> device;
    DbReport info{};
    DbConfig config{};
    bool attempted=false;
    explicit Target(wchar_t v):mount(v),root(std::wstring(1,v)+L":\\"),disk(diskNumber(volume(v))){
        wchar_t label[100]{},fmt[40]{};
        if(v==L'G'||!GetVolumeInformationW(root.c_str(),label,100,nullptr,nullptr,nullptr,fmt,40)||
           wcscmp(label,L"DB-LAB") || wcscmp(fmt,L"NTFS") || disk==systemDisk())throw std::runtime_error("label");
        Handle check(physical(disk));
        if(bus(check.h)!=BusTypeFileBackedVirtual)throw std::runtime_error("not-vhd");
        device=std::make_unique<Handle>(physical(disk),GENERIC_READ|GENERIC_WRITE);
        if(bus(device->h)!=BusTypeFileBackedVirtual)throw std::runtime_error("device-changed");
        refresh();
    }
    void refresh(){info=status(device->h);}
    void prepare(const DISK_EXTENT &cache,unsigned size,DbU64 session) {
        if(info.enabled || info.special || info.session || info.capacityMiB || !info.online)
            throw std::runtime_error("not-idle");
        auto source=extent(volume(mount));
        if(source.DiskNumber!=disk)throw std::runtime_error("source-changed");
        config={DB_MAGIC,'G',session,{disk,cache.DiskNumber,size,backingDisk(device->h),
            DbU64(cache.StartingOffset.QuadPart),DbU64(cache.ExtentLength.QuadPart)},
            DbU64(source.StartingOffset.QuadPart),DbU64(source.ExtentLength.QuadPart)};
    }
    void verify(){
        refresh();
        auto cache=extent(volume(L'G')),source=extent(volume(mount));
        if(!info.enabled || !info.online || info.special || info.fault || info.session!=config.session ||
           info.capacityMiB!=config.space.sizeMiB || info.targetDisk!=disk || info.cacheDisk!=config.space.cacheDisk ||
           source.DiskNumber!=disk || cache.DiskNumber!=config.space.cacheDisk ||
           DbU64(source.StartingOffset.QuadPart)!=config.sourceStart || DbU64(source.ExtentLength.QuadPart)!=config.sourceLength ||
           DbU64(cache.StartingOffset.QuadPart)!=config.space.start || DbU64(cache.ExtentLength.QuadPart)!=config.space.length ||
           backingDisk(device->h)!=config.space.hostDisk)
            throw std::runtime_error("verify");
    }
    void bind(){
        DWORD done=0;
        if(!DeviceIoControl(device->h,DB_BIND,&config,sizeof(config),nullptr,0,&done,nullptr))
            throw std::runtime_error("bind");
        verify();
    }
    void stop(DbU64 session){
        if(!session)return;
        DbStop request{DB_MAGIC,0,session};
        for(int i=0;i<10;i++){
            refresh();
            if(!info.session && !info.enabled && !info.capacityMiB)return;
            if(info.session!=session)throw std::runtime_error("session-changed");
            DWORD done=0;
            if(DeviceIoControl(device->h,DB_STOP,&request,sizeof(request),nullptr,0,&done,nullptr)){
                refresh();
                if(!info.enabled && !info.capacityMiB && !info.session)return;
                throw std::runtime_error("stop-verify");
            }
            Sleep(100);
        }
        throw std::runtime_error("stop-busy");
    }
    void print() const {
        std::cout<<"实验卷 "<<char(mount)<<"  已启用 "<<info.enabled<<"  容量 "<<info.capacityMiB<<" MiB  命中 "<<info.stats.hits
                 <<"  缺失 "<<info.stats.misses<<"  核心旁路 "<<info.stats.bypass<<"  校验异常 "<<info.stats.corrupt
                 <<"  缓存错误 "<<info.stats.errors<<"  停用原因 "<<info.fault<<"\n";
    }
};
static void start(std::vector<std::unique_ptr<Target>> &targets,const std::vector<unsigned> &sizes) {
    auto cache=extent(volume(L'G'));
    Handle ssd(physical(cache.DiskNumber));
    wchar_t fs[40]{};
    DWORD flags=0;
    if(cache.DiskNumber==systemDisk() || bus(ssd.h)!=BusTypeNvme ||
       !GetVolumeInformationW(L"G:\\",nullptr,0,nullptr,nullptr,&flags,fs,40) || wcscmp(fs,L"NTFS") ||
       !(flags&FILE_SUPPORTS_SPARSE_FILES) || (flags&FILE_READ_ONLY_VOLUME))throw std::runtime_error("cache-volume");
    checkPaging();
    ULARGE_INTEGER freeSpace{};
    GUID guid{};
    if(!GetDiskFreeSpaceExW(L"G:\\",&freeSpace,nullptr,nullptr)||FAILED(CoCreateGuid(&guid)))
        throw std::runtime_error("resources");
    DbU64 session=0;
    memcpy(&session,&guid,sizeof(session));
    if(!session)throw std::runtime_error("session");
    DbLedger plan{};
    for(size_t i=0;i<targets.size();i++){
        auto &t=*targets[i];
        t.prepare(cache,sizes.at(i),session);
        if(!DbClaim(&plan,&t.config.space,freeSpace.QuadPart))throw std::runtime_error("layout-capacity");
    }
    BindGroup(targets,session);
}
int wmain(int argc,wchar_t **argv) {
    SetConsoleOutputCP(CP_UTF8);
    try {
        if(argc<3)throw std::runtime_error("arguments");
        std::wstring op=argv[1];
        bool pair=op==L"start-pair" && argc==7;
        bool single=op==L"start" && argc==5;
        if(!(pair||single||((op==L"exercise"||op==L"status"||op==L"stop")&&argc==3)))
            throw std::runtime_error("arguments");
        std::vector<unsigned> sizes;
        if(single || pair) {
            if(letter(argv[pair?4:3])!=L'G')throw std::runtime_error("cache-letter");
            sizes.push_back(capacity(argv[pair?5:4]));
            if(pair)sizes.push_back(capacity(argv[6]));
        }
        std::vector<std::unique_ptr<Target>> targets;
        targets.push_back(std::make_unique<Target>(letter(argv[2])));
        if(pair)targets.push_back(std::make_unique<Target>(letter(argv[3])));
        auto &first=*targets.front();
        if(single || pair)start(targets,sizes);
        else if(op==L"exercise") {
            if(!first.info.enabled||first.info.special||first.info.targetDisk!=first.disk ||
               diskNumber(volume(first.mount))!=first.disk)throw std::runtime_error("inactive");
            exercise(first.device->h,first.root);
            first.refresh();
        }else if(op==L"stop")first.stop(first.info.session);
        for(const auto &t:targets)t->print();
        return 0;
    }catch(const std::exception &e){
        std::cerr<<"操作未完成 ("<<e.what()<<")。仅供已绑定实验驱动、卷标为 DB-LAB 的隔离 VHD。"
                 <<"如回滚未确认，请分别检查所有实验卷的会话和容量。\n";
        return 2;
    }
}
#endif
