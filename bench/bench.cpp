#define NOMINMAX
#include <windows.h>
#include <winioctl.h>
#include <objbase.h>
#include <array>
#include <vector>
#include <mutex>
#include <atomic>
#include <thread>
#include <barrier>
#include <sstream>
#include "budget.h"

#include <random>
#include <algorithm>
#include <chrono>
#include <iostream>
#include <string>
#include <iomanip>
#include <stdexcept>
#include <filesystem>
#include "cache.h"
#include "policy.h"
#include "pairgate.h"
#include "../driver/ExtentProbe.h"
#pragma comment(lib, "ole32.lib")
using namespace std::chrono;
namespace fs=std::filesystem;
constexpr unsigned MB=1048576, chunk=65536, runs=160;

struct Handle {
    HANDLE h;
    explicit Handle(HANDLE v):h(v) {}
    Handle(const Handle&)=delete;
    ~Handle(){if(h!=INVALID_HANDLE_VALUE&&h!=nullptr)CloseHandle(h);}
};
struct Region {
    unsigned char *p;
    explicit Region(size_t n):p((unsigned char*)VirtualAlloc(nullptr,n,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE)){
        if(!p)throw std::runtime_error("memory");
    }
    Region(const Region&)=delete;
    ~Region(){VirtualFree(p,0,MEM_RELEASE);}
};
std::wstring root(char letter){return std::wstring(1,(wchar_t)letter)+L":\\";}
struct Volume {
    char letter{};
    DWORD disk{};
    unsigned bus{};
    std::string kind="unknown",name;
    DbU64 freeBytes{},start{},length{};
    bool valid=false;
};
Volume inspect(char letter) {
    Volume v{}; v.letter=letter;
    if(letter<'A'||letter>'Z'|| GetDriveTypeW(root(letter).c_str())!=DRIVE_FIXED)return v;
    wchar_t path[]=L"\\\\.\\D:";path[4]=letter;
    Handle h(CreateFileW(path,0,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr));
    VOLUME_DISK_EXTENTS ext{};
    DWORD bytes=0;
    if(!DeviceIoControl(h.h,IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS,nullptr,0,&ext,sizeof(ext),&bytes,nullptr)||ext.NumberOfDiskExtents!=1)return v;
    if(bytes<sizeof(ext)||ext.Extents[0].StartingOffset.QuadPart<=0||ext.Extents[0].ExtentLength.QuadPart<=0)return v;
    v.disk=ext.Extents[0].DiskNumber;
    v.start=DbU64(ext.Extents[0].StartingOffset.QuadPart);
    v.length=DbU64(ext.Extents[0].ExtentLength.QuadPart);
    auto id=L"\\\\.\\PhysicalDrive"+std::to_wstring(v.disk);
    Handle pd(CreateFileW(id.c_str(),0,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr));
    STORAGE_PROPERTY_QUERY q{};
    alignas(8) unsigned char buf[2048]{};
    if(DeviceIoControl(pd.h,IOCTL_STORAGE_QUERY_PROPERTY,&q,sizeof(q),buf,sizeof(buf),&bytes,nullptr)&&bytes>=sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
        auto d=(STORAGE_DEVICE_DESCRIPTOR*)buf;
        v.bus=d->BusType;
        if(d->ProductIdOffset) for(unsigned i=d->ProductIdOffset;i<bytes&&buf[i];i++)
            if(buf[i]>=32&&buf[i]<127&&buf[i]!='"'&&buf[i]!='\\')v.name+=char(buf[i]);
        while(!v.name.empty()&&v.name.back()==' ')v.name.pop_back();
    }
    q.PropertyId=StorageDeviceSeekPenaltyProperty;
    DEVICE_SEEK_PENALTY_DESCRIPTOR seek{};
    if(DeviceIoControl(pd.h,IOCTL_STORAGE_QUERY_PROPERTY,&q,sizeof(q),&seek,sizeof(seek),&bytes,nullptr)&&bytes>=sizeof(seek))
        v.kind=seek.IncursSeekPenalty?"hdd":"ssd";
    else if(v.bus==BusTypeNvme)v.kind="ssd";
    ULARGE_INTEGER freeSpace{};
    if(!GetDiskFreeSpaceExW(root(letter).c_str(),&freeSpace,nullptr,nullptr))return v;
    v.freeBytes=freeSpace.QuadPart;
    v.valid=true;
    return v;
}
void list() {
    auto mask=GetLogicalDrives();
    for(char c='A';c<='Z';c++) if(mask&(1u<<(c-'A'))) {
        auto v=inspect(c);
        if(v.valid)std::cout<<"{\"letter\":\""<<c<<"\",\"disk\":"<<v.disk<<",\"kind\":\""<<v.kind<<"\",\"bus\":"<<v.bus<<",\"model\":\""<<v.name<<"\",\"free\":"<<v.freeBytes<<"}\n";
    }
}
bool safePair(const Volume &a,const Volume &b) {
    wchar_t sys[MAX_PATH]{};
    if(!GetSystemWindowsDirectoryW(sys,MAX_PATH)||a.letter==sys[0]||b.letter==sys[0]||b.letter=='C')return false;
    return a.valid&&b.valid&&a.disk!=b.disk&&a.kind=="hdd"&&b.kind=="ssd"&&
        b.bus!=BusTypeUsb&&a.bus!=BusTypeUsb&&a.freeBytes>2ull*1024*MB&&b.freeBytes>2ull*1024*MB;
}
std::wstring freshName(char c) {
    GUID id{}; wchar_t text[48]{};
    if(FAILED(CoCreateGuid(&id))||!StringFromGUID2(id,text,48))throw std::runtime_error("name");
    auto dir=root(c);
    if(c=='D') {
        dir+=L"CodexData\\";
        fs::create_directory(dir);
        if(!fs::is_directory(dir)||GetFileAttributesW(dir.c_str())&FILE_ATTRIBUTE_REPARSE_POINT)
            throw std::runtime_error("data-dir");
        dir+=L"DriveBuffer\\";
        fs::create_directory(dir);
        if(GetFileAttributesW(dir.c_str())&FILE_ATTRIBUTE_REPARSE_POINT)throw std::runtime_error("data-dir");
    }
    return dir+L"DriveBuffer-sample-"+text+L".tmp";
}
/* 只接受桌面前端主动传入的取消信号，操作结束后由句柄自动清理文件。 */
bool interactive=false;
void checkStop() {
    if(!interactive)return;
    DWORD queued=0;
    if(!PeekNamedPipe(GetStdHandle(STD_INPUT_HANDLE),nullptr,0,nullptr,&queued,nullptr)||queued>0)
        throw std::runtime_error("cancel");
}
struct Sample {
    Handle file;
    explicit Sample(const std::wstring &name):file(CreateFileW(name.c_str(),GENERIC_READ|GENERIC_WRITE|DELETE,0,nullptr,CREATE_NEW,
        FILE_FLAG_DELETE_ON_CLOSE|FILE_FLAG_OVERLAPPED|FILE_FLAG_NO_BUFFERING|FILE_ATTRIBUTE_NOT_CONTENT_INDEXED,nullptr)){
        if(file.h==INVALID_HANDLE_VALUE)throw std::runtime_error("sample-create");
    }
    void sparse(DbU64 capacity) {
        OVERLAPPED ov{};
        Handle event(CreateEventW(nullptr,TRUE,FALSE,nullptr));
        ov.hEvent=event.h;
        DWORD done=0;
        if (!event.h || (!DeviceIoControl(file.h,FSCTL_SET_SPARSE,nullptr,0,nullptr,0,&done,&ov)&&GetLastError()!=ERROR_IO_PENDING) ||
            !GetOverlappedResult(file.h,&ov,&done,TRUE))throw std::runtime_error("sparse");
        BY_HANDLE_FILE_INFORMATION info{};
        if(!GetFileInformationByHandle(file.h,&info)||(info.dwFileAttributes&FILE_ATTRIBUTE_SPARSE_FILE)==0)
            throw std::runtime_error("sparse");
        FILE_END_OF_FILE_INFO eof{};
        eof.EndOfFile.QuadPart=LONGLONG(capacity);
        if(!SetFileInformationByHandle(file.h,FileEndOfFileInfo,&eof,sizeof(eof)))throw std::runtime_error("sparse");
    }
    DbU64 allocated() {
        FILE_COMPRESSION_INFO info{};
        if(!GetFileInformationByHandleEx(file.h,FileCompressionInfo,&info,sizeof(info)))throw std::runtime_error("allocation");
        return DbU64(info.CompressedFileSize.QuadPart);
    }
    bool transfer(bool write,DbU64 offset,unsigned len,void *mem) {
        OVERLAPPED ov{};
        ov.Offset=DWORD(offset);ov.OffsetHigh=DWORD(offset>>32);
        Handle ev(CreateEventW(nullptr,TRUE,FALSE,nullptr));
        if(!ev.h)return false;
        ov.hEvent=ev.h;
        DWORD done=0;
        BOOL ok=write?WriteFile(file.h,mem,len,nullptr,&ov):ReadFile(file.h,mem,len,nullptr,&ov);
        if (!ok&&GetLastError()!=ERROR_IO_PENDING)return false;
        return GetOverlappedResult(file.h,&ov,&done,TRUE)&&done==len;
    }
};
struct Engine {
    DbState s{};
    DbPolicy policy{};
    std::vector<DbPage> table;
    std::mutex m;
    Sample src,ssd;
    DbU64 base;
    DbU64 watchPosition=0;
    DbU64 maxOffset=0;
    std::atomic<unsigned> origin{0};
    DbIo io{this,
        [](void *p){static_cast<Engine*>(p)->m.lock();},
        [](void *p){static_cast<Engine*>(p)->m.unlock();},
        [](void *p,unsigned op,DbU64 off,unsigned len,void *b)->int {
            auto &e=*static_cast<Engine*>(p);
            if(op==DB_SOURCE) {
                if(e.watchPosition) {
                    if(off!=e.watchPosition || len!=DB_PAGE)return 0;
                    off=0;
                } else {
                    if(off<e.base)return 0;
                    off-=e.base;
                }
                ++e.origin;
            } else e.maxOffset=std::max(e.maxOffset,off+len);
            return (op==DB_SOURCE?e.src:e.ssd).transfer(op==DB_SAVE,off,len,b);
        }};
    Engine(const std::wstring &source,const std::wstring &cache,DbU64 capacity,unsigned sample):
        table(capacity/DB_PAGE),src(source),ssd(cache),base(capacity-sample) {
        /* 让测试落在逻辑容量尾部，覆盖 4 GiB 以上的地址，同时限制真实写入量。 */
        if (base) {
            ssd.sparse(capacity);
            if(ssd.allocated()>0)throw std::runtime_error("sparse");
        }
        if(!DbInit(&s,table.data(),unsigned(table.size())))throw std::runtime_error("capacity");
    }
    void prove(const Volume &target,DbU64 session) {
        // 回放内核准入检查，源仅限本次独占新建的空文件。
        Region data(DB_PAGE),buf(DB_PAGE);
        DbWitness proof{};
        DbUsePolicy(&s,&policy);
        if(!src.transfer(true,0,DB_PAGE,data.p)||!FlushFileBuffers(src.file.h))throw std::runtime_error("probe-initialize");
        watchPosition=ProbePage(src.file.h,target.letter,target.start,target.length);
        if(!DbWatch(&proof,target.start,target.length,watchPosition,session,target.letter))
            throw std::runtime_error("probe-identity");
        for(unsigned version=1;version<=2;version++) {
            checkStop();
            for(unsigned j=0;j<DB_PAGE/8;j++)reinterpret_cast<DbU64*>(data.p)[j]=DbProbeWord(session,target.letter,version,j);
            DbWatchWrite(&proof,watchPosition,DB_PAGE);
            DbWriteBegin(&s,watchPosition,DB_PAGE,this);
            if(!src.transfer(true,0,DB_PAGE,data.p)||!FlushFileBuffers(src.file.h))throw std::runtime_error("probe-rewrite");
            DbWriteEnd(&s,this);
            for(unsigned j=0;j<(version==1?3u:2u);j++){
                auto code=DbRead(&s,&io,watchPosition,DB_PAGE,buf.p);
                if(!DbWatchResult(&proof,code,reinterpret_cast<DbU64*>(buf.p)) ||
                   !src.transfer(false,0,DB_PAGE,buf.p)||memcmp(buf.p,data.p,DB_PAGE))
                    throw std::runtime_error("probe-route");
            }
        }
        if(proof.step!=DB_W_OK || s.stats.hits!=2 || s.stats.misses!=2 || s.stats.errors || s.stats.corrupt ||
           ProbePage(src.file.h,target.letter,target.start,target.length)!=watchPosition)
            throw std::runtime_error("probe-remap");
        DbReset(&s); s.stats={}; watchPosition=0;
    }
    void run(unsigned size,char target=0,std::barrier<> *pair=nullptr,std::ostream &log=std::cout) {
        if(pair)DbUsePolicy(&s,&policy);
        auto sync=[&]{if(pair)pair->arrive_and_wait();};
        Region expected(size),buf(chunk),out(MB);
        std::mt19937_64 rng(target?12345u+unsigned(target):12345u);
        for(unsigned i=0;i<size/8;i++)((DbU64*)expected.p)[i]=rng();
        memset(out.p,0xe7,MB);
        for(unsigned i=0;i<size;i+=MB) {
            checkStop();
            if(!src.transfer(true,i,MB,expected.p+i)||(!base&&!ssd.transfer(true,i,MB,out.p)))throw std::runtime_error("initialize");
        }
        for(unsigned i=0;i<8;i++) if(!src.transfer(true,size+i*MB,MB,out.p))throw std::runtime_error("initialize");
        if(!FlushFileBuffers(src.file.h)||!FlushFileBuffers(ssd.file.h))throw std::runtime_error("flush");
        std::vector<unsigned> offsets;
        for(unsigned i=0;i<size;i+=chunk)offsets.push_back(i);
        if(target)rng.seed(8380);
        std::shuffle(offsets.begin(),offsets.end(),rng);
        if(target)std::iter_swap(offsets.begin(),std::find(offsets.begin(),offsets.end(),size-chunk));
        auto round=[&](const char* stage,bool cached,bool load) {
            origin=0;
            unsigned writes=0;
            unsigned hits=0,skipped=0;
            std::array<double,runs> times{};
            double totalUs=0;
            Handle completion(CreateEventW(nullptr,TRUE,FALSE,nullptr));
            if(!completion.h)throw std::runtime_error("event");
            sync();
            auto roundStart=steady_clock::now();
            for(unsigned i=0;i<runs;i++) {
                checkStop();
                OVERLAPPED pending{};
                if(load) {
                    pending.hEvent=completion.h;
                    pending.Offset=size+(i%64)*131072;
                    DbWriteBegin(&s,base+pending.Offset,131072,&pending);
                    if(!WriteFile(src.file.h,out.p,131072,nullptr,&pending)&&GetLastError()!=ERROR_IO_PENDING){
                        DbWriteEnd(&s,&pending);
                        throw std::runtime_error("writer");
                    }
                }
                const unsigned pos=offsets[i];
                auto start=steady_clock::now();
                int code=cached?DbRead(&s,&io,base+pos,chunk,buf.p):DB_BYPASS;
                if(code==DB_HIT)hits++;
                bool sourceOk=true;
                if(code==DB_BYPASS) {
                    if(cached)skipped++;
                    ++origin;
                    sourceOk=src.transfer(false,pos,chunk,buf.p);
                }
                times[i]=duration<double,std::micro>(steady_clock::now()-start).count();
                totalUs+=times[i];
                if(load) {
                    DWORD done=0;
                    bool ok=GetOverlappedResult(src.file.h,&pending,&done,TRUE)&&done==131072;
                    DbWriteEnd(&s,&pending);
                    if(!ok)throw std::runtime_error("writer");
                    ++writes;
                }
                if(!sourceOk)throw std::runtime_error("source");
                if(memcmp(buf.p,expected.p+pos,chunk)!=0)throw std::runtime_error("mismatch");

            }
            auto wall=duration<double,std::milli>(steady_clock::now()-roundStart).count();
            if(s.stats.errors||s.stats.corrupt)throw std::runtime_error("cache-io");
            std::sort(times.begin(),times.end());
            if(target && cached) {
                const bool observed=std::string(stage)=="observe";
                const bool warm=!observed && std::string(stage)!="cold";
                if(hits!=(warm?runs:0u) || origin!=(warm?0u:runs) || skipped!=(observed?runs:0u))
                    throw std::runtime_error("unexpected-routing");
            }
            log<<std::fixed<<std::setprecision(3)<<"{";
            if(target)log<<"\"drive\":\""<<target<<"\",";
            log<<"\"stage\":\""<<stage<<"\",\"reads\":"<<runs<<",\"hits\":"<<hits
                <<",\"sourceReads\":"<<origin.load()<<",\"bypass\":"<<skipped<<",\"writes\":"<<writes<<",\"wallMs\":"<<wall
                <<",\"meanMs\":"<<totalUs/(1000*runs)<<",\"p95Ms\":"<<times[151]/1000<<",\"medianMs\":"<<times[79]/1000<<"}"<<std::endl;
        };
        round("direct",false,false);
        if(pair) {
            round("observe",true,false);
            if(s.stats.savedBytes || policy.observed!=runs)throw std::runtime_error("observe");
        }
        round("cold",true,false);
        round("repeat",false,false);
        round("warm",true,false);
        round("directMix",false,true);
        round("warmMix",true,true);
        if(pair) {
            // 在写入样本区连续读两遍。第一遍不占用 SSD，第二遍只接纳截断点之前的块。
            constexpr unsigned scanBlocks=4*MB/chunk;
            const auto savedBefore=s.stats.savedBytes;
            const auto sequentialBefore=policy.sequential;
            if(savedBefore!=runs*chunk || policy.promoted!=runs)throw std::runtime_error("promotion");
            for(unsigned pass=0;pass<2;pass++) {
                sync();
                for(unsigned i=0;i<scanBlocks;i++){
                    checkStop();
                    const unsigned at=size+i*chunk;
                    auto result=DbRead(&s,&io,base+at,chunk,buf.p);
                    bool fill=pass!=0 && (i+1)*chunk<DB_CUTOFF;
                    if(result!=(fill?DB_MISS:DB_BYPASS) ||
                       (!fill && !src.transfer(false,at,chunk,buf.p)) || memcmp(out.p,buf.p,chunk))
                        throw std::runtime_error("sequential-read");
                }
            }
            const auto skippedScan=policy.sequential-sequentialBefore;
            const auto writtenScan=s.stats.savedBytes-savedBefore;
            if(skippedScan!=98 || writtenScan!=15*chunk)throw std::runtime_error("cutoff");
            // 两盘采用完全相同的块地址和不同内容。交替覆盖与损坏时，另一侧仍须从 SSD 命中。
            const unsigned pos=offsets[0];
            const DbU64 real=(base+pos)%(DbU64(table.size())*DB_PAGE);
            auto expectRead=[&](int expectedCode) {
                if(DbRead(&s,&io,base+pos,chunk,buf.p)!=expectedCode ||
                   memcmp(buf.p,expected.p+pos,chunk))throw std::runtime_error("cross-volume");
            };
            sync();
            for(char active:{'D','F'}){
                if(target==active) {
                    for(unsigned j=0;j<DB_PAGE;j++)expected.p[pos+j]^=0x65;
                    DbWriteBegin(&s,base+pos,DB_PAGE,this);
                    const bool wrote=src.transfer(true,pos,DB_PAGE,expected.p+pos);
                    DbWriteEnd(&s,this);
                    if(!wrote || !FlushFileBuffers(src.file.h))throw std::runtime_error("pair-overwrite");
                    expectRead(DB_MISS);
                }
                sync();
                expectRead(DB_HIT);
                sync();
            }
            // 只破坏 D 的临时缓存页。验证回源、停用判定，以及 F 仍可命中。
            if(target=='D'){
                if(!ssd.transfer(true,real,DB_PAGE,out.p) || !FlushFileBuffers(ssd.file.h))
                    throw std::runtime_error("pair-inject");
                expectRead(DB_MISS);
                if(s.stats.corrupt!=1 || DbFault(&s.stats)!=DB_FAULT_DATA)throw std::runtime_error("pair-fault");
            }
            sync();
            if(target=='F'){
                expectRead(DB_HIT);
                if(DbFault(&s.stats)!=0)throw std::runtime_error("pair-isolation");
            }
            if(s.stats.errors || !FlushFileBuffers(src.file.h) || !FlushFileBuffers(ssd.file.h))
                throw std::runtime_error("pair-flush");
            log<<"{\"drive\":\""<<target<<"\",\"stage\":\"checked\",\"bytesCompared\":"<<(runs*7+2*scanBlocks+4)*chunk
               <<",\"scanReads\":"<<2*scanBlocks<<",\"scanSkipped\":"<<skippedScan<<",\"scanSavedBytes\":"<<writtenScan
               <<",\"admissionBytes\":"<<savedBefore
               <<",\"corruptDetected\":"<<s.stats.corrupt<<",\"unexpectedErrors\":"<<s.stats.errors
               <<",\"capacityMiB\":"<<(table.size()*DB_PAGE/MB)<<",\"highestByteExclusive\":"<<maxOffset
               <<",\"allocatedBytes\":"<<ssd.allocated()<<"}"<<std::endl;
            return;
        }
        auto pos=offsets[0];
        for(unsigned i=0;i<DB_PAGE;i++)expected.p[pos+i]^=0x65;
        DbWriteBegin(&s,base+pos,DB_PAGE,this);
        auto ok=src.transfer(true,pos,DB_PAGE,expected.p+pos);
        DbWriteEnd(&s,this);
        if(!ok||DbRead(&s,&io,base+pos,chunk,buf.p)!=DB_MISS||memcmp(buf.p,expected.p+pos,chunk))throw std::runtime_error("invalidation");
        if(!ssd.transfer(true,base+pos,DB_PAGE,out.p)||DbRead(&s,&io,base+pos,chunk,buf.p)!=DB_MISS||s.stats.corrupt!=1||memcmp(buf.p,expected.p+pos,chunk))
            throw std::runtime_error("integrity");
    }
};
#include "dual.h"
int main(int argc,char **argv) {
    try {
        if(argc==2&&std::string(argv[1])=="--desktop-pair"){interactive=true;verifyPair();return 0;}
        if(argc==2&&std::string(argv[1])=="--list"){list();return 0;}
        if(argc==2&&std::string(argv[1])=="--verify-pair"){verifyPair();return 0;}
#ifdef DB_PAIR_ONLY
        throw std::runtime_error("usage");
#else
        interactive=argc==5&&std::string(argv[1])=="--desktop";
        if(argc!=5||(!interactive&&std::string(argv[1])!="--run")||strlen(argv[2])!=1||strlen(argv[3])!=1)throw std::runtime_error("usage");
        std::string amount=argv[4];
        unsigned mib=0;
        for (unsigned n:{32u,64u,128u,1024u,2048u,4096u,8192u,16384u,32768u,49152u,65536u})
            if(amount==std::to_string(n))mib=n;
        if(!mib||mib>DB_MAX_MIB)throw std::runtime_error("size");
        DbU64 capacity=DbU64(mib)*MB;
        unsigned sample=std::min(mib,128u)*MB;
        auto a=inspect(argv[2][0]),b=inspect(argv[3][0]);
        if(!safePair(a,b))throw std::runtime_error("unsafe-pair");
        if(mib>128&&b.freeBytes<capacity+DbU64(DB_RESERVE_MIB)*MB)throw std::runtime_error("reserve");
        auto x=freshName(a.letter),y=freshName(b.letter);
        Handle lock(CreateMutexW(nullptr,FALSE,L"Local\\DriveBufferSample-5ed79829"));
        if(!lock.h||GetLastError()==ERROR_ALREADY_EXISTS)throw std::runtime_error("busy");
        DbU64 actual=0,highest=0;
        {
            Engine e(x,y,capacity,sample);
            e.run(sample);
            actual=e.ssd.allocated(); highest=e.maxOffset;
            if(!actual||actual>sample||highest<=capacity-sample||highest>capacity)throw std::runtime_error("allocation");
        }
        for(int i=0;i<30&&(fs::exists(x)||fs::exists(y));i++)Sleep(50);
        if(fs::exists(x)||fs::exists(y))throw std::runtime_error("cleanup");
        std::cout<<"{\"stage\":\"verified\",\"cleanup\":true,\"bytesChecked\":"<<(runs*6+2)*chunk<<",\"capacityMiB\":"<<mib<<",\"allocatedBytes\":"<<actual<<",\"highestByteExclusive\":"<<highest<<"}"<<std::endl;
        return 0;
#endif
    }catch(const std::exception &e){std::cerr<<e.what()<<std::endl;return 2;}
}
