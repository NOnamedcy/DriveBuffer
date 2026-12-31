#include "budget.h"
#include "pairgate.h"
#include "flight.h"
#include <cassert>
#include <iostream>
#include <array>
#include <string>
#include "../driver/Pair.h"

struct Fake {
    int id;
    std::string &order;
    enum Outcome {ok,before,after,late,changed,unreachable,stopFail,armFail,activeFail} failure=ok;
    struct Info {DbU64 session=0;} info{};
    bool attempted=false;
    void bind(){
        if(failure==before)throw std::runtime_error("bind");
        info.session=42;
        if(failure==after)throw std::runtime_error("verify");
    }
    void verify(){
        if(failure==late || failure==unreachable || failure==stopFail)throw std::runtime_error("verify");
        if(failure==changed) {info.session=77;throw std::runtime_error("changed");}
    }
    void activate(){if(failure==armFail)throw std::runtime_error("arm");}
    void verifyActive(){if(failure==activeFail)throw std::runtime_error("active");}
    void refresh(){
        if(failure==unreachable)throw std::runtime_error("unreachable");
    }
    void stop(DbU64 session){
        assert(info.session==session && session==42);
        order+=char('0'+id);
        if(failure==stopFail)throw std::runtime_error("stop");
        info.session=0;
    }
};
static void groups(){
    for(auto failure:{Fake::ok,Fake::before,Fake::after,Fake::late,Fake::changed,Fake::unreachable,Fake::stopFail,Fake::armFail,Fake::activeFail}){
        std::string order,error;
        Fake d{1,order},f{2,order,failure};
        std::array<Fake*,2> group{&d,&f};
        try{BindGroup(group,42);}
        catch(const std::exception &e){error=e.what();}
        if(failure==Fake::ok)assert(error.empty() && order.empty() && d.info.session==42 && f.info.session==42);
        else {
            assert(!error.empty() && !d.info.session);
            if(failure==Fake::before)assert(error=="bind" && order=="1" && !f.info.session);
            if(failure==Fake::after||failure==Fake::late)assert(error=="verify" && order=="21" && !f.info.session);
            if(failure==Fake::changed)assert(error=="changed" && order=="1" && f.info.session==77);
            if(failure==Fake::armFail||failure==Fake::activeFail)
                assert(order=="21" && !f.info.session);
            if(failure==Fake::unreachable||failure==Fake::stopFail)
                assert(error=="rollback-unconfirmed" && f.info.session==42);
        }
    }
    std::cout<<"模拟控制端绑定、逆序撤销、会话替换与无法确认回滚的提示通过。\n";
}

static void pairGate(){
    DbPairGate gate{};
    DbReservation d{1,3,DB_D_MIB,0,1ull<<20,480ull<<30};
    DbReservation f=d; f.targetDisk=2; f.sizeMiB=DB_F_MIB;
    assert(!DbJoin(&gate,&d,0,'D') && !DbJoin(&gate,&d,7,'F') && !DbJoin(&gate,&f,7,'G'));
    assert(DbJoin(&gate,&d,7,'D') && !DbJoin(&gate,&d,7,'D'));
    assert(!DbArm(&gate,7,1) && !DbServing(&gate,7,1));
    for(int i=0;i<7;i++){
        auto bad=f;
        switch(i) {
            case 0:bad.cacheDisk=1;break;
            case 1:bad.targetDisk=1;break;
            case 2:bad.start++;break;
            case 3:bad.length--;break;
            case 4:bad.sizeMiB--;break;
            case 5:bad.hostDisk=2;break;
            case 6:bad.hostDisk=4;break;
        }
        assert(!DbJoin(&gate,&bad,7,'F'));
    }
    assert(!DbJoin(&gate,&f,8,'F') && DbJoin(&gate,&f,7,'F'));
    assert(DbArm(&gate,7,1) && !DbArm(&gate,7,1) && !DbServing(&gate,7,1));
    assert(!DbArm(&gate,8,2) && DbLeave(&gate,7,2) && !gate.armed);
    assert(DbJoin(&gate,&f,7,'F') && DbArm(&gate,7,2) && !DbServing(&gate,7,2));
    assert(DbArm(&gate,7,1) && DbServing(&gate,7,1) && DbServing(&gate,7,2));
    assert(!DbServing(&gate,8,2) && !DbLeave(&gate,8,2) && DbLeave(&gate,7,1));
    assert(!DbServing(&gate,7,1) && !DbServing(&gate,7,2) && !DbJoin(&gate,&d,7,'D'));
    assert(DbLeave(&gate,7,2) && !gate.session && !gate.running);
    assert(DbJoin(&gate,&f,8,'F') && DbLeave(&gate,8,2));
    std::cout<<"双盘配额、会话隔离、两阶段启用、准备期撤销和单盘退出时双侧旁路通过。\n";
}
int main() {
    pairGate();
    for(int success=0;success<2;success++) {
        for(int race=0;race<3;race++) {
            DbFlight op{};
            assert(DbSubmit(&op) && !DbSubmit(&op) && !DbReleasable(&op));
            if(race==0) {
                DbComplete(&op,success);
                assert(!DbReleasable(&op));
                assert(DbCollect(&op,1)==success && DbReleasable(&op) && DbSubmit(&op));
            } else {
                if(race==1)DbComplete(&op,success);
                assert(DbCollect(&op,0)==DB_FLIGHT_TIMEOUT && !DbSubmit(&op));
                if(race==2){
                    assert(!DbReleasable(&op));
                    DbComplete(&op,success);
                }
                assert(DbReleasable(&op) && !DbSubmit(&op));
            }
        }
    }
    std::cout<<"缓存操作正常完成、故障、临界超时、迟到隔离与资源释放验证通过。\n";
    groups();
    constexpr auto MiB=1ull<<20;
    const DbU64 region=256*MiB, size=900*1024*MiB;
    assert(DbCovered(region,size,region,4096));
    assert(!DbCovered(region,size,region-4096,8192));
    assert(!DbCovered(region,size,0,4096));
    assert(DbCovered(region,size,region+size-4096,4096));
    assert(!DbCovered(region,size,region+size-4096,8192));
    assert(!DbCovered(region,size,region+size,4096));
    assert(!DbCovered(region,size,region,0));
    assert(!DbCovered(~0ull-100,500,~0ull-100,1));
    assert(!DbCovered(region,size,~0ull-100,1024));
    const DbU64 actual=size+3*512;
    const DbU64 tail=actual-(actual%4096);
    assert(DbCovered(region,actual,region+tail-4096,4096));
    assert(!DbCovered(region,actual,region+tail,4096));
    DbLedger ledger{};
    DbReservation left{1,3,32768,0,MiB,500000*MiB};
    DbReservation right{2,3,16384,0,MiB,500000*MiB};
    constexpr DbU64 limit=(49152+20480+128)*MiB;
    assert(!DbClaim(&ledger,&left,(32768+20480+64)*MiB-1));
    assert(DbClaim(&ledger,&left,limit));
    assert(!DbClaim(&ledger,&left,limit));
    assert(!DbClaim(&ledger,&right,limit-1));
    assert(ledger.totalMiB==32768 && ledger.count==1);
    auto wrong=right;
    wrong.cacheDisk=right.targetDisk;
    assert(!DbClaim(&ledger,&wrong,limit));
    wrong=right;wrong.sizeMiB=32768+32;
    assert(!DbClaim(&ledger,&wrong,200000*MiB));
    wrong=right;wrong.start++;
    assert(!DbClaim(&ledger,&wrong,limit));
    wrong=right;wrong.length--;
    assert(!DbClaim(&ledger,&wrong,limit));
    wrong=right;wrong.hostDisk=right.cacheDisk;
    assert(!DbClaim(&ledger,&wrong,limit));
    wrong=right;wrong.sizeMiB=0xffffffffU;
    assert(!DbClaim(&ledger,&wrong,~0ull));
    wrong=right;wrong.length=~0ull;
    assert(!DbClaim(&ledger,&wrong,~0ull));
    wrong=right;wrong.cacheDisk=5;
    assert(!DbClaim(&ledger,&wrong,limit));
    assert(DbClaim(&ledger,&right,limit));
    auto third=right;third.targetDisk=4;
    assert(!DbClaim(&ledger,&third,200000*MiB));
    assert(ledger.count==2 && ledger.totalMiB==49152);
    assert(!DbUnclaim(&ledger,&third));
    assert(DbUnclaim(&ledger,&left));
    assert(!DbUnclaim(&ledger,&left));
    assert(ledger.totalMiB==16384 && ledger.count==1);
    assert(DbClaim(&ledger,&left,limit));
    assert(DbUnclaim(&ledger,&right) && DbUnclaim(&ledger,&left));
    assert(ledger.totalMiB==0 && ledger.count==0);
    left.sizeMiB=65536;
    assert(DbClaim(&ledger,&left,limit*2));
    assert(!DbClaim(&ledger,&right,limit*2));
    assert(DbUnclaim(&ledger,&left));
    DbStats stats{};
    assert(DbFault(&stats)==0);
    stats.errors=2;assert(DbFault(&stats)==0);
    stats.errors++;assert(DbFault(&stats)==DB_FAULT_IO);
    stats.corrupt=1;assert(DbFault(&stats)==DB_FAULT_DATA);
    std::cout<<"双盘总额、保留空间、设备映射、释放回滚、错误旁路验证通过。\n";
}
