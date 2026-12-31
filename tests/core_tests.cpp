#include "cache.h"
#include "policy.h"
#include <algorithm>
#include <vector>
#include <array>
#include <mutex>
#include <thread>
#include <semaphore>
#include <random>
#include <iostream>
#include <cassert>
#include <cstring>

using Bytes=std::vector<unsigned char>;
constexpr unsigned P=4096;
struct Lab {
    DbState s{};
    std::array<DbPage,32> map{};
    std::mutex m;
    Bytes disk=Bytes(160*P),cache=Bytes(map.size()*P),buf=Bytes(36*P);
    bool sourceFail=false,readFail=false,saveFail=false;
    int disrupt=0;
    bool holdRead=false;
    unsigned holdOp=DB_LOAD;
    std::binary_semaphore loaded{0},guide{0};
    DbIo io{this,
        [](void *p){static_cast<Lab*>(p)->m.lock();},
        [](void *p){static_cast<Lab*>(p)->m.unlock();},
        [](void *p, unsigned op, DbU64 off, unsigned len, void *b)->int {
            auto &a=*static_cast<Lab*>(p);
            auto &v=op==DB_SOURCE?a.disk:a.cache;
            assert(off+len<=v.size());
            if((op==DB_SOURCE&&a.sourceFail)||(op==DB_LOAD&&a.readFail))return 0;
            if(op==DB_SAVE) {
                memcpy(v.data()+off,b,a.saveFail?len/2:len);
                if(a.saveFail)return 0;
            } else memcpy(b,v.data()+off,len);
            if(a.holdRead&&op==a.holdOp) {
                a.loaded.release();
                a.guide.acquire();
            }
            if(a.disrupt==int(op)) {
                a.disrupt=0;
                a.write(4,3);
            }
            return 1;
        }};
    Lab() {
        std::mt19937 rng(4123);
        for(auto &x:disk)x=(unsigned char)rng();
        std::memset(map.data(),0xda,sizeof(map));
        assert(DbInit(&s,map.data(),(unsigned)map.size())==1);
    }
    void write(unsigned off, unsigned len) {
        DbWriteBegin(&s,off,len,this);
        for(unsigned i=off;i<off+len;i++)disk[i]^=0xa7;
        DbWriteEnd(&s,this);
    }
    int read(unsigned off=0,unsigned n=P) {
        int r=DbRead(&s,&io,off,n,buf.data());
        if(r)assert(!memcmp(disk.data()+off,buf.data(),n));
        return r;
    }
};
int main() {
    {
        Lab d,f;
        DbPolicy a{},b{};
        DbUsePolicy(&d.s,&a);DbUsePolicy(&f.s,&b);
        assert(d.read()==DB_BYPASS && f.read()==DB_BYPASS);
        assert(d.s.stats.savedBytes==0 && f.s.stats.savedBytes==0);
        assert(d.read()==DB_MISS && d.read()==DB_HIT && f.read()==DB_MISS);
        // 初次出现的映射冲突不应挤掉常用页。重叠写会撤销数据但保留访问热度。
        assert(d.read(32*P)==DB_BYPASS && d.read()==DB_HIT);
        d.write(13,2);
        assert(d.read()==DB_MISS && f.read()==DB_HIT);
        DbReset(&d.s);
        assert(d.read()==DB_BYPASS && d.read()==DB_MISS && d.read()==DB_HIT);
        assert(a.observed==3 && a.promoted==3 && b.observed==1 && b.promoted==1);
        // 相同起点的不同长度、不同代与不同地址不能共享历史记录。
        assert(DbAdmit(&a,10,0,P,0)==DB_OBSERVE);
        assert(DbAdmit(&a,10,0,2*P,0)==DB_OBSERVE);
        assert(DbAdmit(&a,10,0,2*P,0)==DB_PROMOTE);
        assert(DbAdmit(&a,11,0,2*P,0)==DB_OBSERVE);
        DbUsePolicy(&d.s,&a);
        for(unsigned n=0;n<64;n++)for(unsigned disk=1;disk<=DB_TRACKS;disk++) {
            const auto off=(DbU64(disk)<<34)+DbU64(n)*65536;
            const bool resident=n==24;
            int vote=DbAdmit(&a,1,off,65536,resident);
            assert(vote==(resident?DB_RESIDENT:n>=15?DB_SEQUENTIAL:DB_OBSERVE));
        }
        assert(a.sequential==48*DB_TRACKS && !a.promoted);
        std::cout<<"首次旁路、二次准入、热点保护、八路交错顺序截断和代际隔离通过。\n";
    }
    /* 两个独立目标在同一逻辑位置写入不同内容，交错读取不能串盘。 */
    {
        Lab d,f;
        f.write(0,P);
        assert(d.read()==DB_MISS && f.read()==DB_MISS);
        assert(memcmp(d.buf.data(),f.buf.data(),P)!=0);
        std::jthread t1([&]{for(int i=0;i<1000;i++)assert(d.read()==DB_HIT);});
        std::jthread t2([&]{for(int i=0;i<1000;i++)assert(f.read()==DB_HIT);});
        t1.join();t2.join();
        d.write(33,11);
        assert(f.read()==DB_HIT && d.read()==DB_MISS);
        f.cache[999]^=1;
        assert(f.read()==DB_MISS && f.s.stats.corrupt==1);
        assert(d.read()==DB_HIT && d.s.stats.corrupt==0);
        std::cout<<"双盘同地址、并发命中、单盘失效与损坏隔离通过。\n";
    }
    /* 下载持续占用远端地址时，首次读取需要填充，接下来的读取要能命中。 */
    {
        Lab transfer;
        DbWriteBegin(&transfer.s,120*P,P,&transfer.io);
        if(transfer.read(4*P)!=DB_MISS || transfer.read(4*P)!=DB_HIT) {
            std::cerr<<"失败：不重叠的写入阻塞了新块的填充。\n";
            return 1;
        }
        DbWriteEnd(&transfer.s,&transfer.io);
    }
    /* 在读回源、写入缓存两个阶段中途插入相交写、无关写或重置。 */
    for(unsigned phase:{DB_SOURCE,DB_SAVE})for(int change=0;change<3;change++) {
        Lab disk;
        disk.holdRead=true;
        disk.holdOp=phase;
        int result=-1;
        std::jthread thread([&]{result=disk.read(8*P,2*P);});
        disk.loaded.acquire();
        {
            std::lock_guard guard(disk.m);
            if(change==0)disk.write(10*P-1,2);
            if(change==1)disk.write(10*P,33);
            if(change==2)DbReset(&disk.s);
        }
        disk.guide.release();
        thread.join();
        disk.holdRead=false;
        assert(result==(change==1?DB_MISS:DB_BYPASS));
        assert(disk.read(8*P,2*P)==(change==1?DB_HIT:DB_MISS));
    }
    {
        Lab disk;
        std::array<int,DB_WRITE_SLOTS+1> ids{};
        for(unsigned j=0;j<ids.size();j++)DbWriteBegin(&disk.s,j*P,1,&ids[j]);
        assert(disk.read(60*P)==DB_BYPASS);
        DbWriteEnd(&disk.s,&ids.back());
        assert(disk.read(60*P)==DB_MISS && disk.read(60*P)==DB_HIT);
        DbWriteEnd(&disk.s,&ids[12]);
        assert(disk.read(12*P)==DB_MISS && disk.read(13*P)==DB_BYPASS);
        for(unsigned j=0;j<DB_WRITE_SLOTS;j++)if(j!=12)DbWriteEnd(&disk.s,&ids[j]);
        assert(!disk.s.writers&&!disk.s.tracked);
        DbWriteBegin(&disk.s,0,0,&ids[0]);
        assert(disk.read(60*P)==DB_BYPASS);
        DbWriteEnd(&disk.s,&ids[0]);
        assert(disk.read(60*P)==DB_MISS);
        DbWriteBegin(&disk.s,0,1,&ids[0]);
        DbWriteEnd(&disk.s,&ids[1]);
        assert(disk.read(60*P)==DB_BYPASS && !disk.s.epoch);
    }
    {
        Lab disk;
        struct Pending {bool live; unsigned start,size;};
        std::array<Pending,24> list{};
        std::mt19937 randGen(30917);
        unsigned conflicts=0,fills=0,hits=0;
        for(unsigned j=0;j<25000;j++){
            auto &entry=list[randGen()%list.size()];
            if(entry.live){
                for(unsigned k=entry.start;k<entry.start+entry.size;k++)disk.disk[k]^=0x15;
                DbWriteEnd(&disk.s,&entry);
                entry.live=false;
            }else{
                entry={true,randGen()%(150*P),1u+randGen()%(8*P)};
                DbWriteBegin(&disk.s,entry.start,entry.size,&entry);
            }
            unsigned pos=randGen()%160*P;
            bool collision=std::any_of(list.begin(),list.end(),[&](const Pending &p){
                return p.live && p.start<pos+P && pos<p.start+p.size;
            });
            int result=disk.read(pos);
            assert((result==DB_BYPASS)==collision);
            if(collision)conflicts++;
            else if(result==DB_MISS)fills++;
            else hits++;
        }
        assert(conflicts && fills && hits);
        std::cout<<"并发区间回放 25000 次，相交旁路 "<<conflicts<<"，无关填充 "<<fills<<"，命中 "<<hits<<"。\n";
    }
    Lab a;
    assert(!DbInit(nullptr,a.map.data(),32));
    assert(!DbInit(&a.s,a.map.data(),0));
    assert(a.read()==DB_MISS && a.read()==DB_HIT);
    assert(a.read(32*P)==DB_MISS && a.read()==DB_MISS);
    assert(a.read(0,3*P)==DB_MISS && a.read(P)==DB_HIT);
    a.write(P-1,2);
    assert(a.read()==DB_MISS && a.read(P)==DB_MISS && a.read(2*P)==DB_HIT);
    a.cache[16]^=0x04;
    assert(a.read()==DB_MISS && a.s.stats.corrupt==1 && a.read()==DB_HIT);
    a.saveFail=true;
    assert(a.read(32*P)==DB_MISS);
    a.saveFail=false;
    assert(a.read()==DB_MISS);
    a.readFail=true;assert(a.read()==DB_MISS);a.readFail=false;
    assert(a.s.stats.errors>=2);
    /* 缓存损坏时并发写入也必须计入故障，不能因请求回源而遗漏。 */
    {
        Lab mixed;
        assert(mixed.read(3*P)==DB_MISS);
        mixed.cache[3*P]^=0x80;
        mixed.disrupt=DB_LOAD;
        assert(mixed.read(3*P)==DB_BYPASS && mixed.s.stats.corrupt==1);
        assert(mixed.read(3*P)==DB_MISS && mixed.read(3*P)==DB_HIT);
    }
    a.sourceFail=true;assert(a.read(60*P)==DB_BYPASS);a.sourceFail=false;
    DbReset(&a.s);assert(a.read()==DB_MISS);
    DbWriteBegin(&a.s,8*P,P,&a);
    if(a.read()!=DB_HIT){std::cerr<<"FAIL: unrelated writes must allow hot reads\n";return 1;}
    DbWriteEnd(&a.s,&a);
    DbWriteBegin(&a.s,0,12,&a);
    assert(a.read()==DB_BYPASS);
    DbWriteBegin(&a.s,0,1,&a.io);DbWriteEnd(&a.s,&a.io);
    assert(a.read()==DB_BYPASS);DbWriteEnd(&a.s,&a);
    for(int stage:{DB_SOURCE,DB_SAVE,DB_LOAD}) {
        DbReset(&a.s);
        if(stage==DB_LOAD)assert(a.read()==DB_MISS);
        a.disrupt=stage;
        assert(a.read()==DB_BYPASS);
        assert(a.read()==DB_MISS && a.read()==DB_HIT);
    }
    assert(a.read(3,P)==DB_BYPASS && a.read(0,1)==DB_BYPASS && a.read(0,0)==DB_BYPASS);
    assert(DbRead(&a.s,&a.io,~DbU64(0)-4095,P,a.buf.data())==DB_BYPASS);
    assert(a.read(31*P,2*P)==DB_BYPASS && a.read(0,33*P)==DB_BYPASS);
    DbWriteBegin(&a.s,1,~DbU64(0),&a);DbWriteEnd(&a.s,&a);assert(a.read()==DB_MISS);
    /* 真实并发回放。在 SSD 读出后、标签复核前制造局部写或设备重置。 */
    for(int action=0; action<3; action++) {
        DbReset(&a.s); assert(a.read()==DB_MISS);
        a.holdRead=true;
        int outcome=-1;
        std::jthread worker([&]{outcome=a.read();});
        a.loaded.acquire();
        std::array<unsigned char,P> other{};
        assert(DbRead(&a.s,&a.io,0,P,other.data())==DB_BYPASS);
        {
            std::lock_guard hold(a.m);
            if(action==0)a.write(7,1);
            if(action==1)a.write(3*P+1,2);
            if(action==2)DbReset(&a.s);
        }
        a.guide.release();
        worker.join();a.holdRead=false;
        assert(outcome==(action==1?DB_HIT:DB_BYPASS));
        assert(a.read()==(action==1?DB_HIT:DB_MISS));
    }
    std::mt19937 r(1219);
    for(int i=0;i<50000;i++) {
        if(i%113==0)DbReset(&a.s);
        unsigned off=(r()%145)*P, len=(r()%12+1)*P;
        if(r()%4==0)a.write(off+r()%P,len);
        else {
            int code=a.read(off,len);
            if(code==DB_BYPASS)assert((off/P)%32+len/P>32);
            else assert(a.read(off,len)==DB_HIT);
        }
    }
    /* 64 GiB 的首尾与高四字节分界，用不同内容证明绝无 32 位截断。 */
    constexpr DbU64 cap=64ull<<30;
    constexpr unsigned total=unsigned(cap/P);
    struct Wide {
        std::array<Bytes,3> parts{Bytes(P),Bytes(P),Bytes(P)};
        DbU64 end=0;
    } wide;
    DbIo io{&wide,[](void*){},[](void*){},
        [](void *ctx,unsigned op,DbU64 at,unsigned n,void *p)->int{
            auto &w=*static_cast<Wide*>(ctx);
            assert(n==P);
            if(op==DB_SOURCE){memset(p,1+int(at>>32),P); return 1;}
            assert(at==0 || at==(4ull<<30) || at==cap-P);
            w.end=std::max(w.end,at+n);
            auto &page=w.parts[at==0?0:at==(4ull<<30)?1:2];
            if(op==DB_SAVE)memcpy(page.data(),p,P);else memcpy(p,page.data(),P);
            return 1;
        }};
    DbState state{};
    std::vector<DbPage> mapping(total);
    assert(!DbInit(&state,mapping.data(),total+1));
    assert(DbInit(&state,mapping.data(),total));
    for(int pass:{DB_MISS,DB_HIT})for(DbU64 at:{0ull,4ull<<30,cap-P}) {
        assert(DbRead(&state,&io,at,P,a.buf.data())==pass);
        for(unsigned j=0;j<P;j++)assert(a.buf[j]==1+(at>>32));
    }
    assert(wide.end==cap);
    DbWriteBegin(&state,cap-1,2,&state);DbWriteEnd(&state,&state);
    assert(DbRead(&state,&io,cap-P,P,a.buf.data())==DB_MISS);
    assert(DbRead(&state,&io,0,P,a.buf.data())==DB_HIT);
    assert(DbRead(&state,&io,cap,P,a.buf.data())==DB_MISS && a.buf[0]==17);
    assert(DbRead(&state,&io,0,P,a.buf.data())==DB_MISS && a.buf[0]==1);
    std::cout<<"PASS: 64 GiB mapping, high offsets, wrap, capacity guard.\n";
    std::cout<<"PASS: invariants, faults, overlapping writes, threaded races, 50000 mixed operations. hits="<<a.s.stats.hits<<" misses="<<a.s.stats.misses<<"\n";
}
