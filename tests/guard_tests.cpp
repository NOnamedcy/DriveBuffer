#include "coexist.h"
#include "lease.h"
#include "witness.h"
#include <cassert>
#include <array>
#include <iostream>
#include <string>
static bool parse(std::wstring active,std::wstring config,DbPaging &p){
    active.push_back(0);
    config.push_back(0);
    return DbPagingPlan(active.c_str(),unsigned(active.size()+1),config.c_str(),unsigned(config.size()+1),&p)!=0;
}
static void memoryPlan() {
    DbPaging p{};
    const std::wstring g=L"\\??\\G:\\pagefile.sys",setting=L"G:\\pagefile.sys 40960 61440";
    assert(parse(g,setting,p) && p.initialMiB==40960 && p.maxMiB==61440);
    assert(DbPagingFits(&p,40ull<<30) && DbPagingFits(&p,60ull<<30));
    assert(!DbPagingFits(&p,(40ull<<30)-1) && !DbPagingFits(&p,(60ull<<30)+1));
    constexpr DbU64 total=(88ull<<30)+(128ull<<20);
    constexpr DbU64 floor=total-(48ull<<30);
    assert(DbUsable(&p,0)==0 && DbUsable(&p,19ull<<30)==0);
    assert(DbUsable(&p,total)==(68ull<<30)+(128ull<<20));
    assert(DbEnoughForFill(&p,floor) && !DbEnoughForFill(&p,floor-1));
    for(const wchar_t *bad:{L"G:\\pagefile.sys 0 0",L"G:\\pagefile.sys 40000 0",
        L"G:\\pagefile.sys 61 40",L"G:\\pagefile.sys 12 42949672960",L"G:\\pagefile.sys 30 50 ",
        L"G:\\other.sys 40 60",L"D:\\pagefile.sys 40 60",L"G:\\pagefile.sys 20",L"G:\\pagefile.sys -1 2",
        L"?:\\pagefile.sys 1 3",L"g:\\pagefile.sys 40 60x",L""})assert(!parse(g,bad,p));
    assert(!parse(L"F:\\pagefile.sys",setting,p) && !parse(L"\\??\\D:\\pagefile.sys",setting,p));
    assert(!parse(g+L'\0'+g,setting,p) && !parse(g,setting+L'\0'+setting,p));
    assert(!parse(g+L'\0'+L'\0'+g,setting,p));
    assert(!DbPagingPlan(g.c_str(),unsigned(g.size()+1),setting.c_str(),unsigned(setting.size()+1),&p));
    assert(parse(g+L'\0'+L"C:\\pagefile.sys",L"c:\\pagefile.sys 0 0"+std::wstring(1,L'\0')+setting,p));
    assert(parse(L"g:\\PageFile.sys",L"g:\\pagefile.sys 1 1",p) && !DbGrowth(&p));
    assert(parse(L"",L"",p)&&!DbGrowth(&p));
    std::cout<<"分页路径、当前值、配置上下限、格式异常、重复项和 88.125 GiB 临界值验证通过。\n";
}
static void witness(unsigned drive) {
    constexpr DbU64 start=256ull<<20, size=(900ull<<30)+3*512, pos=start+(756ull<<30);
    std::array<DbU64,DB_PAGE/8> oldPage{},newPage{};
    for(unsigned j=0;j<oldPage.size();j++){
        oldPage[j]=DbProbeWord(112,drive,1,j);
        newPage[j]=DbProbeWord(112,drive,2,j);
    }
    DbWitness w{};
    assert(!DbWatch(&w,start,size,pos,0,drive) && !DbWatch(&w,start,size,pos,112,'G'));
    assert(!DbWatch(&w,start,size,start-DB_PAGE,112,drive) && !DbWatch(&w,start,size,start+size,112,drive));
    assert(!DbWatch(&w,start,size,pos+1,112,drive));
    assert(DbWatch(&w,start,size,pos,112,drive) && !DbWatch(&w,start,size,pos,112,drive));
    DbWatchWrite(&w,pos+DB_PAGE,DB_PAGE);
    assert(w.step==DB_W_NEW && !DbWatching(&w,pos,DB_PAGE));
    DbWatchWrite(&w,pos,DB_PAGE);
    assert(DbWatching(&w,pos,DB_PAGE) && !DbWatching(&w,pos,2*DB_PAGE));
    auto bad=w;
    assert(!DbWatchResult(&bad,DB_HIT,oldPage.data()) && bad.step==DB_W_FAILED);
    assert(DbWatchResult(&w,DB_BYPASS,nullptr));
    bad=w;
    bad.session++;
    assert(!DbWatchResult(&bad,DB_MISS,oldPage.data()));
    bad=w;
    bad.source=drive=='D'?'F':'D';
    assert(!DbWatchResult(&bad,DB_MISS,oldPage.data()));
    assert(DbWatchResult(&w,DB_MISS,oldPage.data()) && DbWatchResult(&w,DB_HIT,oldPage.data()));
    assert(w.step==DB_W_REWRITE && !DbWatching(&w,pos,DB_PAGE));
    DbWatchWrite(&w,pos,DB_PAGE);
    bad=w;
    assert(!DbWatchResult(&bad,DB_MISS,oldPage.data()));
    assert(DbWatchResult(&w,DB_MISS,newPage.data()));
    bad=w;newPage.back()^=1;
    assert(!DbWatchResult(&bad,DB_HIT,newPage.data()));
    newPage.back()^=1;
    assert(DbWatchResult(&w,DB_HIT,newPage.data()) && w.step==DB_W_OK);
}
int main(){
    memoryPlan();
    DbU64 start=987654321000ull,deadline=DbLeaseDeadline(start);
    assert(DbLeaseLive(deadline,start) && DbLeaseLive(deadline,deadline-1));
    assert(!DbLeaseLive(deadline,deadline) && !DbLeaseLive(deadline,start-1));
    assert(!DbRenew(&deadline,5,6,start+1) && !DbRenew(&deadline,0,0,start+1));
    assert(DbRenew(&deadline,5,5,start+100000000ull));
    assert(DbLeaseLive(deadline,start+450000000ull));
    assert(!DbRenew(&deadline,5,5,deadline) && !DbLeaseDeadline(~0ull-10));
    std::cout<<"会话续期、服务失联、错会话、边界超时和过期拒绝通过。\n";
    witness('D');witness('F');
    std::cout<<"双盘样本门槛验证通过，拒绝跨分区、错误会话、错误盘、提前命中、旧数据和尾部损坏。\n";
}
