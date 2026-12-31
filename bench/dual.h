#pragma once
#include "../driver/CoexistUser.h"

/* 双盘样本只在新建、独占、关闭删除的文件中读写，始终不用原始磁盘写句柄。 */
static void verifyPair() {
    constexpr unsigned sample=64u*MB;
    constexpr DbU64 leftCapacity=DbU64(DB_D_MIB)<<20,rightCapacity=DbU64(DB_F_MIB)<<20;
    constexpr DbU64 minimum=leftCapacity+rightCapacity+((DbU64(DB_RESERVE_MIB)+DB_SLOTS*DB_SLACK_MIB)<<20);
    const auto paging=ReadPagingPlan();
    const auto d=inspect('D'),f=inspect('F'),g=inspect('G');
    if(!safePair(d,g)||!safePair(f,g)||d.disk==f.disk||d.bus!=BusTypeSata||
        f.bus!=BusTypeSata||g.bus!=BusTypeNvme||DbUsable(&paging,g.freeBytes)<minimum)throw std::runtime_error("unsafe-pair");
    const auto system=inspect('C');
    const DbReservation dSlot{d.disk,g.disk,DB_D_MIB,system.disk,g.start,g.length};
    const DbReservation fSlot{f.disk,g.disk,DB_F_MIB,system.disk,g.start,g.length};
    DbLedger ledger{};
    DbPairGate gate{};
    constexpr DbU64 session=1;
    // 此会话只存在于当前进程中，复用驱动的额度与双盘启用条件。
    if(!system.valid || !DbClaim(&ledger,&dSlot,DbUsable(&paging,g.freeBytes)) || !DbClaim(&ledger,&fSlot,DbUsable(&paging,g.freeBytes)) ||
       !DbJoin(&gate,&dSlot,session,'D') || !DbJoin(&gate,&fSlot,session,'F'))
        throw std::runtime_error("unsafe-pair");
    Handle guard(CreateMutexW(nullptr,FALSE,L"Local\\DriveBufferSample-5ed79829"));
    if(!guard.h||GetLastError()==ERROR_ALREADY_EXISTS)throw std::runtime_error("busy");
    for(char letter:{'D','F','G'}){
        wchar_t format[32]{};
        DWORD flags=0;
        if(!GetVolumeInformationW(root(letter).c_str(),nullptr,0,nullptr,nullptr,&flags,format,32)||
           wcscmp(format,L"NTFS")||(flags&FILE_READ_ONLY_VOLUME)||
           (letter=='G' && !(flags&FILE_SUPPORTS_SPARSE_FILES)))throw std::runtime_error("volume");
    }
    std::array<std::wstring,4> paths{freshName('D'),freshName('G'),freshName('F'),freshName('G')};
    auto confirm=[](Sample &file,const std::wstring &path,const Volume &expected){
        wchar_t name[1024]{};
        const auto n=GetFinalPathNameByHandleW(file.file.h,name,1024,FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
        if(!n || n>=1024 || _wcsicmp(name,(L"\\\\?\\"+path).c_str()))throw std::runtime_error("path-changed");
        auto current=inspect(expected.letter);
        if(!current.valid||current.disk!=expected.disk||current.name!=expected.name||
           current.start!=expected.start||current.length!=expected.length||
           current.kind!=expected.kind||current.bus!=expected.bus)throw std::runtime_error("disk-changed");
    };
    std::ostringstream logs[2];
    std::exception_ptr failures[2]{};
    DbU64 allocated=0;
    {
        Engine left(paths[0],paths[1],leftCapacity,sample);
        Engine right(paths[2],paths[3],rightCapacity,sample);
        confirm(left.src,paths[0],d); confirm(left.ssd,paths[1],g);
        confirm(right.src,paths[2],f); confirm(right.ssd,paths[3],g);
        left.prove(d,session);
        right.prove(f,session);
        if(!DbArm(&gate,session,d.disk)||DbServing(&gate,session,d.disk)||
           !DbArm(&gate,session,f.disk)||!DbServing(&gate,session,d.disk)||!DbServing(&gate,session,f.disk))
            throw std::runtime_error("activation");
        // 32 GiB 尾区同时映射到 16 GiB 缓存尾区，验证相同块号的独立性。
        right.base=left.base;
        std::barrier<> rendezvous(2);
        auto work=[&](int index,Engine &engine,char drive){
            try{engine.run(sample,drive,&rendezvous,logs[index]);}
            catch(...){
                failures[index]=std::current_exception();
                rendezvous.arrive_and_drop();
            }
        };
        std::jthread task([&]{work(0,left,'D');});
        work(1,right,'F');
        task.join();
        if(!failures[0]&&!failures[1]){
            const auto a=left.ssd.allocated(),b=right.ssd.allocated();
            if(!a||!b||a>sample||b>sample||left.maxOffset!=leftCapacity||right.maxOffset!=rightCapacity)
                throw std::runtime_error("allocation");
            if(!DbLeave(&gate,session,d.disk)||DbServing(&gate,session,d.disk)||
               DbServing(&gate,session,f.disk)||!DbLeave(&gate,session,f.disk)||
               !DbUnclaim(&ledger,&dSlot)||!DbUnclaim(&ledger,&fSlot)||ledger.totalMiB||gate.session)
                throw std::runtime_error("deactivation");
            allocated=a+b;
        }
    }
    for(const auto &path:paths){
        for(int i=0;i<30 && fs::exists(path);++i)Sleep(50);
        if(fs::exists(path))throw std::runtime_error("cleanup");
    }
    for(auto &fault:failures)if(fault)std::rethrow_exception(fault);
    std::cout<<logs[0].str()<<logs[1].str()
        <<"{\"stage\":\"pairVerified\",\"capacityGiB\":48,\"allocatedBytes\":"<<allocated
        <<",\"sourceD\":"<<d.disk<<",\"sourceF\":"<<f.disk<<",\"cacheG\":"<<g.disk
        <<",\"probeFiles\":2,\"probeHits\":4,\"probeReads\":10,\"pageGrowthMiB\":"<<(DbGrowth(&paging)>>20)<<",\"sameOffsets\":true,\"isolated\":true,\"cleanup\":true,\"filesRemoved\":4}"<<std::endl;
}
