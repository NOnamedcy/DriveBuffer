#pragma once
/* 仅供开发核验。默认检查不会打开可写的设备句柄，不发送驱动私有命令。 */
static DISK_EXTENT identify(wchar_t c) {
    auto e=extent(volume(c));
    auto root=std::wstring(1,c)+L":\\";
    wchar_t fs[40]{};
    DWORD flags=0;
    if(GetDriveTypeW(root.c_str())!=DRIVE_FIXED || !GetVolumeInformationW(root.c_str(),nullptr,0,
        nullptr,nullptr,&flags,fs,40) || wcscmp(fs,L"NTFS") || flags&FILE_READ_ONLY_VOLUME ||
        (c==L'G' && !(flags&FILE_SUPPORTS_SPARSE_FILES)) || e.StartingOffset.QuadPart<=0 ||
        e.ExtentLength.QuadPart<=0 || e.StartingOffset.QuadPart%4096 || e.ExtentLength.QuadPart%512 ||
        e.DiskNumber==systemDisk())throw std::runtime_error("volume");
    Handle h(physical(e.DiskNumber));
    if(bus(h.h)!=(c==L'G'?BusTypeNvme:BusTypeSata))throw std::runtime_error("bus");
    STORAGE_PROPERTY_QUERY q{};
    q.PropertyId=StorageDeviceSeekPenaltyProperty;
    DEVICE_SEEK_PENALTY_DESCRIPTOR seek{};
    DWORD done=0;
    if(!DeviceIoControl(h.h,IOCTL_STORAGE_QUERY_PROPERTY,&q,sizeof(q),&seek,sizeof(seek),&done,nullptr)||
       done<sizeof(seek)||bool(seek.IncursSeekPenalty)!=(c!=L'G'))throw std::runtime_error("medium");
    return e;
}
static bool matches(DISK_EXTENT e,unsigned disk,DbU64 start,DbU64 bytes) {
    return e.DiskNumber==disk && DbU64(e.StartingOffset.QuadPart)==start && DbU64(e.ExtentLength.QuadPart)==bytes;
}
static void checkService(){
    SC_HANDLE manager=OpenSCManagerW(nullptr,nullptr,SC_MANAGER_CONNECT);
    if(!manager)throw std::runtime_error("service");
    SC_HANDLE service=OpenServiceW(manager,L"DriveBufferCandidate",SERVICE_QUERY_STATUS);
    CloseServiceHandle(manager);
    if(!service)throw std::runtime_error("service");
    SERVICE_STATUS state{};
    BOOL ok=QueryServiceStatus(service,&state);
    CloseServiceHandle(service);
    if(!ok||state.dwServiceType!=SERVICE_KERNEL_DRIVER||state.dwCurrentState!=SERVICE_RUNNING)
        throw std::runtime_error("service");
}
struct Candidate {
    wchar_t letter;
    DbConfig config{};
    DbReport info{};
    std::unique_ptr<Handle> device;
    bool attempted=false;
    explicit Candidate(wchar_t c,const DISK_EXTENT &g,DbU64 session):letter(c) {
        const auto s=identify(c);
        config={DB_MAGIC,'G',session,{s.DiskNumber,g.DiskNumber,c==L'D'?unsigned(DB_D_MIB):unsigned(DB_F_MIB),
            systemDisk(),DbU64(g.StartingOffset.QuadPart),DbU64(g.ExtentLength.QuadPart)},
            DbU64(s.StartingOffset.QuadPart),DbU64(s.ExtentLength.QuadPart),unsigned(c),0,{0,0}};
    }
    void refresh(){info=status(device->h);}
    void connect(){
        device=std::make_unique<Handle>(physical(config.space.targetDisk),GENERIC_READ|GENERIC_WRITE);
        refresh();
        if(info.session && (info.source!=config.source || info.targetDisk!=config.space.targetDisk))
            throw std::runtime_error("session-changed");
    }
    void compare(){
        auto &r=config.space;
        if(!matches(identify(letter),r.targetDisk,config.sourceStart,config.sourceLength) ||
           !matches(identify(L'G'),r.cacheDisk,r.start,r.length)||systemDisk()!=r.hostDisk)
           throw std::runtime_error("changed");
    }
    void bind(){
        compare();
        DWORD n=0;
        if(!DeviceIoControl(device->h,DB_BIND,&config,sizeof(config),nullptr,0,&n,nullptr))
            throw std::runtime_error("bind");
    }
    void verifyState(bool active) {
        refresh();
        compare();
        auto &r=config.space;
        if(info.paging.initialMiB!=config.paging.initialMiB || info.paging.maxMiB!=config.paging.maxMiB ||
           info.enabled!=unsigned(active) || info.armed!=unsigned(active) || !info.online || info.special ||
           info.fault || info.source!=config.source || info.session!=config.session || info.capacityMiB!=r.sizeMiB ||
           info.targetDisk!=r.targetDisk || info.cacheDisk!=r.cacheDisk)throw std::runtime_error("verify");
    }
    void prove(){
        // 只在显式请求启动且驱动已完成准备后执行。所有文件操作仅针对当前新建的样本。
        GUID id{};wchar_t token[48]{};
        if(FAILED(CoCreateGuid(&id))||!StringFromGUID2(id,token,48))throw std::runtime_error("probe-id");
        const auto root=std::wstring(1,letter)+L":\\";
        auto dir=root;
        if(letter==L'D') {
            for(const auto *name:{L"CodexData\\",L"DriveBuffer\\"}){
                dir+=name;
                DWORD attrs=GetFileAttributesW(dir.c_str());
                if(attrs==INVALID_FILE_ATTRIBUTES || !(attrs&FILE_ATTRIBUTE_DIRECTORY) ||
                   (attrs&FILE_ATTRIBUTE_REPARSE_POINT))throw std::runtime_error("probe-directory");
            }
        }
        const auto path=dir+L"DriveBuffer-sample-"+token+L".tmp";
        auto freePage=[](void *p){VirtualFree(p,0,MEM_RELEASE);};
        std::unique_ptr<DbU64,decltype(freePage)> buf(static_cast<DbU64*>(
            VirtualAlloc(nullptr,DB_PAGE,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE)),freePage);
        if(!buf)throw std::runtime_error("probe-memory");
        {
            struct Temp {
                HANDLE h;
                ~Temp(){if(h!=INVALID_HANDLE_VALUE)CloseHandle(h);}
            } sample{CreateFileW(path.c_str(),GENERIC_READ|GENERIC_WRITE|DELETE,0,nullptr,CREATE_NEW,
                FILE_FLAG_DELETE_ON_CLOSE|FILE_FLAG_NO_BUFFERING|FILE_ATTRIBUTE_NOT_CONTENT_INDEXED,nullptr)};
            if(sample.h==INVALID_HANDLE_VALUE)throw std::runtime_error("probe-create");
            wchar_t actual[1024]{};
            auto chars=GetFinalPathNameByHandleW(sample.h,actual,1024,FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
            if(!chars || chars>=1024 || _wcsicmp(actual,(L"\\\\?\\"+path).c_str()))throw std::runtime_error("probe-path");
            compare();
            auto transfer=[&](bool write){
                DWORD bytes=0;
                LARGE_INTEGER zero{};
                if(!SetFilePointerEx(sample.h,zero,nullptr,FILE_BEGIN) ||
                   !(write?WriteFile(sample.h,buf.get(),DB_PAGE,&bytes,nullptr):
                            ReadFile(sample.h,buf.get(),DB_PAGE,&bytes,nullptr)) || bytes!=DB_PAGE ||
                   (write && !FlushFileBuffers(sample.h)))throw std::runtime_error("probe-io");
            };
            transfer(true);
            const auto address=ProbePage(sample.h,letter,config.sourceStart,config.sourceLength);
            DbObservation watch{DB_MAGIC,config.source,config.session,address};
            DWORD done=0;
            if(!DeviceIoControl(device->h,DB_WATCH,&watch,sizeof(watch),nullptr,0,&done,nullptr))
                throw std::runtime_error("probe-watch");
            for(unsigned v:{1u,2u}){
                const auto word=[&](unsigned j){return DbProbeWord(config.session,config.source,v,j);};
                for(unsigned j=0;j<DB_PAGE/8;j++)buf.get()[j]=word(j);
                transfer(true);
                for(unsigned n=0;n<(v==1?3u:2u);n++){
                    memset(buf.get(),0,DB_PAGE);
                    transfer(false);
                    for(unsigned j=0;j<DB_PAGE/8;j++)if(buf.get()[j]!=word(j))throw std::runtime_error("probe-data");
                }
            }
            if(ProbePage(sample.h,letter,config.sourceStart,config.sourceLength)!=address)
                throw std::runtime_error("probe-moved");
        }
        if(GetFileAttributesW(path.c_str())!=INVALID_FILE_ATTRIBUTES || GetLastError()!=ERROR_FILE_NOT_FOUND)
            throw std::runtime_error("probe-cleanup");
        verifyState(false);
        if(info.proof!=DB_W_OK || info.stats.misses!=2 || info.stats.hits!=2 || info.stats.corrupt || info.stats.errors)
            throw std::runtime_error("probe-trace");
    }
    void verify(){verifyState(false);prove();}
    void verifyActive(){verifyState(true);if(info.proof!=DB_W_OK)throw std::runtime_error("proof-lost");}
    void activate(){
        auto p=ReadPagingPlan();
        if(p.initialMiB!=config.paging.initialMiB||p.maxMiB!=config.paging.maxMiB)
            throw std::runtime_error("paging-changed");
        DbStop cmd{DB_MAGIC,0,config.session};
        DWORD n=0;
        if(!DeviceIoControl(device->h,DB_ARM,&cmd,sizeof(cmd),nullptr,0,&n,nullptr))
            throw std::runtime_error("arm");
    }
    void pulse(){
        verifyActive();
        DbStop command{DB_MAGIC,0,config.session};
        DWORD done=0;
        if(!DeviceIoControl(device->h,DB_PULSE,&command,sizeof(command),nullptr,0,&done,nullptr))
            throw std::runtime_error("expired");
        verifyActive();
    }
    void stop(DbU64 session) {
        if(!session)return;
        DbStop stop{DB_MAGIC,0,session};
        for(unsigned i=0;i<25;i++){
            refresh();
            if(!info.session&&!info.enabled&&!info.capacityMiB)return;
            if(info.session!=session)throw std::runtime_error("session-changed");
            DWORD n=0;
            if(DeviceIoControl(device->h,DB_STOP,&stop,sizeof(stop),nullptr,0,&n,nullptr)) {
                refresh();
                if(!info.session&&!info.enabled&&!info.capacityMiB)return;
                throw std::runtime_error("release");
            }
            Sleep(100);
        }
        throw std::runtime_error("timeout");
    }
    void show(){
        refresh();
        std::cout<<char(letter)<<"  样本核验 "<<(info.proof==DB_W_OK)<<"  提供读取 "<<info.enabled<<"  容量 "<<info.capacityMiB<<" MiB  命中 "<<info.stats.hits
                 <<"  首读直通 "<<info.observed<<"  允许填充 "<<info.promoted<<"  顺序直通 "<<info.sequential
                 <<"  内存压力旁路 "<<info.pressureBypass<<"  异常 "<<(info.stats.errors+info.stats.corrupt)<<"  停用原因 "<<info.fault<<"\n";
    }
};

int wmain(int argc,wchar_t **argv){
    SetConsoleOutputCP(CP_UTF8);
    try{
        std::wstring op=argc==1?L"inspect":argv[1];
        bool pulse=op==L"pulse-pair", launch=op==L"start-pair", stop=op==L"stop-pair";
        if((!pulse && !launch && !stop && op!=L"status" && op!=L"inspect") ||
           (argc==1 && op!=L"inspect") || argc>3 || ((launch||pulse)&&argc!=3) ||
           (argc==3 && !stop && !pulse && !launch))throw std::runtime_error("arguments");
        DbU64 session=0;
        if(argc==3){
            std::wstring text=argv[2];
            if(text.size()!=16)throw std::runtime_error("session");
            for(auto c:text){
                if(c>=L'0'&&c<=L'9')session=session*16+(c-L'0');
                else if(c>=L'A'&&c<=L'F')session=session*16+(10+c-L'A');
                else throw std::runtime_error("session");
            }
            if(!session)throw std::runtime_error("session");
        } else if(op==L"inspect") session=1;
        if(diskNumber(volume(L'C'))!=systemDisk())throw std::runtime_error("system");
        if(op==L"status" || op==L"stop-pair") {
            // 退出不能依赖 G 还有可用空间、分页配置或另一块目标盘仍然在线。
            checkService();
            bool failed=false;
            for(wchar_t letter:{L'F',L'D'}){
                try{
                    Candidate t(letter,DISK_EXTENT{},0);
                    t.connect();
                    if(stop && session && t.info.session && session!=t.info.session)
                        throw std::runtime_error("session-changed");
                    if(stop)t.stop(t.info.session);
                    t.show();
                }catch(const std::exception&){failed=true;}
            }
            if(failed)throw std::runtime_error("state-unconfirmed");
            return 0;
        }
        auto g=identify(L'G');
        ULARGE_INTEGER available{};
        if(!GetDiskFreeSpaceExW(L"G:\\",&available,nullptr,nullptr))throw std::runtime_error("resources");
        const auto paging=ReadPagingPlan();
        if(pulse){
            checkService();
            if(!DbEnoughForFill(&paging,available.QuadPart))throw std::runtime_error("space-pressure");
            Candidate d(L'D',g,session), f(L'F',g,session);
            for(auto t:{&d,&f}){t->config.paging=paging;t->connect();t->verifyActive();}
            d.pulse();f.pulse();
            std::cout<<d.info.stats.hits<<" "<<f.info.stats.hits<<"\n";
            return 0;
        }
        DbLedger ledger{};
        DbPairGate gate{};
        std::vector<std::unique_ptr<Candidate>> group;
        for(wchar_t c:{L'D',L'F'}){
            group.push_back(std::make_unique<Candidate>(c,g,session));
            auto &cfg=group.back()->config;
            cfg.paging=paging;
            if(!DbClaim(&ledger,&cfg.space,DbUsable(&paging,available.QuadPart))||!DbJoin(&gate,&cfg.space,session,c))
                throw std::runtime_error("layout-capacity");
            std::cout<<char(c)<<"  物理盘 "<<cfg.space.targetDisk<<"  起始 "<<cfg.sourceStart<<"  长度 "<<cfg.sourceLength
                     <<"  配额 "<<cfg.space.sizeMiB/1024<<" GiB\n";
        }
        std::cout<<"G  物理盘 "<<g.DiskNumber<<"  共 "<<ledger.totalMiB/1024<<" GiB  尚未分配\n"<<std::flush;
        std::cout<<"分页配置 "<<paging.initialMiB<<" 至 "<<paging.maxMiB<<" MiB  增长预留 "<<(DbGrowth(&paging)>>20)<<" MiB  空间核对通过\n"<<std::flush;
        checkService();
        if(op==L"inspect"){
            std::cout<<"发现同名服务。此处未验证设备绑定与系统信任，也未发送启动命令。\n";
            return 0;
        }
        for(auto &t:group) {
            t->connect();
            if(!t->info.online||t->info.special||t->info.session||t->info.enabled||t->info.capacityMiB)
                throw std::runtime_error("busy");
        }
        BindGroup(group,session);
        for(auto &t:group)t->show();
        return 0;
    }catch(const std::exception &e){
        std::cerr<<"候选控制器未完成操作 ("<<e.what()<<")。";
        if(std::string(e.what()).starts_with("paging-"))std::cerr<<"分页方案或实际文件大小未通过核验。";
        if(std::string(e.what())=="service")std::cerr<<"未确认候选驱动已加载。";
        std::cerr<<"\n";
        return 2;
    }
}
