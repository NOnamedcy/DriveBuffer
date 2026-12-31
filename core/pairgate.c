#include "pairgate.h"
#include <string.h>

static unsigned Slot(const DbPairGate *g,DbU64 session,unsigned disk) {
    unsigned i;
    if (!session || session!=g->session) return 0;
    for (i=0;i<DB_SLOTS;i++)
        if ((g->members&(1u<<i)) && g->disks[i].targetDisk==disk) return 1u<<i;
    return 0;
}

int DbJoin(DbPairGate *g,const DbReservation *r,DbU64 session,unsigned source) {
    unsigned i;
    if (!session || g->running || (g->members && g->session!=session)) return 0;
    if (source=='D' && r->sizeMiB==DB_D_MIB) i=0;
    else if (source=='F' && r->sizeMiB==DB_F_MIB) i=1;
    else return 0;
    if ((g->members&(1u<<i)) || r->targetDisk==r->cacheDisk ||
        r->hostDisk==r->targetDisk || r->hostDisk==r->cacheDisk || !r->length ||
        r->targetDisk==~0u || r->hostDisk==~0u || r->cacheDisk==~0u) return 0;
    if (g->members) {
        const DbReservation *other=&g->disks[1-i];
        if (r->targetDisk==other->targetDisk || r->cacheDisk!=other->cacheDisk ||
            r->hostDisk!=other->hostDisk || other->start!=r->start || other->length!=r->length) return 0;
    }
    g->session=session;
    g->members|=1u<<i;
    g->disks[i]=*r;
    return 1;
}

/* 两侧都已分配并复核后才允许共同启动。准备过程中读请求保持下传。 */
int DbArm(DbPairGate *g,DbU64 session,unsigned disk) {
    unsigned bit=Slot(g,session,disk);
    if (!bit || g->members!=3 || g->running || (g->armed&bit)) return 0;
    g->armed|=bit;
    if (g->armed==3) g->running=1;
    return 1;
}

int DbServing(const DbPairGate *g,DbU64 session,unsigned disk) {
    return g->running && g->members==3 && g->armed==3 && Slot(g,session,disk)!=0;
}

int DbLeave(DbPairGate *g,DbU64 session,unsigned disk) {
    unsigned bit=Slot(g,session,disk);
    if (!bit) return 0;
    g->members&=~bit;
    g->armed&=~bit;
    /* 任何一侧离开，另一侧立即回原盘。保留运行标记，禁止旧会话补入新设备。 */
    if (!g->members) memset(g,0,sizeof(*g));
    else if (!g->running) g->armed=0;
    return 1;
}
