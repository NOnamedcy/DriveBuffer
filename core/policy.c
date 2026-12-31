#include "policy.h"
#include <string.h>

void DbUsePolicy(DbState *s,DbPolicy *p) {
    if (p) memset(p,0,sizeof(*p));
    s->policy=p;
}

/* 只在索引锁内调用。按下一个预期地址识别交错的顺序读，累计值饱和后保持旁路。 */
int DbAdmit(DbPolicy *p,unsigned epoch,DbU64 offset,unsigned length,int resident) {
    unsigned i,bytes=0;
    DbU64 block=offset/DB_PAGE;
    DbGhost *g;
    DbTrail *t=NULL;
    for (i=0;i<DB_TRACKS;++i) {
        if (p->tracks[i].epoch==epoch && p->tracks[i].next==offset) {
            t=&p->tracks[i];
            bytes=t->bytes;
            break;
        }
    }
    if (!t) t=&p->tracks[p->cursor++ % DB_TRACKS];
    t->epoch=epoch;
    t->next=offset+length;
    t->bytes=bytes+length>=DB_CUTOFF ? DB_CUTOFF : bytes+length;
    if (resident) return DB_RESIDENT;
    if (t->bytes>=DB_CUTOFF) {
        ++p->sequential;
        return DB_SEQUENTIAL;
    }
    /* 历史条目放在缓存索引之外。哈希冲突最多推迟填充，绝不能代表数据命中。 */
    g=&p->recent[(block^(block>>10)^(block>>24)) & (DB_GHOSTS-1)];
    if (g->epoch==epoch && g->offset==offset && g->length==length) {
        ++p->promoted;
        return DB_PROMOTE;
    }
    g->epoch=epoch;
    g->offset=offset;
    g->length=length;
    ++p->observed;
    return DB_OBSERVE;
}
