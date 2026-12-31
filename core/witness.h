#pragma once
#include "budget.h"
/* 准备期只观察临时样本的一个对齐页。所有真实请求仍下传，不给应用返回缓存字节。 */
enum { DB_W_EMPTY,DB_W_NEW,DB_W_FIRST,DB_W_FILL,DB_W_HIT,DB_W_REWRITE,DB_W_REFILL,DB_W_RECHECK,DB_W_OK,DB_W_FAILED };
typedef struct DbWitness {
    DbU64 at,session;
    unsigned source,step;
} DbWitness;
static inline int DbWatch(DbWitness *w,DbU64 start,DbU64 size,DbU64 at,DbU64 session,unsigned source) {
    if (!session || (source!='D' && source!='F') || w->step || at%DB_PAGE ||
        !DbCovered(start,size,at,DB_PAGE)) return 0;
    w->at=at;w->session=session;w->source=source;w->step=DB_W_NEW;
    return 1;
}
static inline DbU64 DbProbeWord(DbU64 session,unsigned source,unsigned version,unsigned i) {
    return session^((DbU64)source<<48)^((DbU64)version<<56)^((i+1)*0x9e3779b97f4a7c15ull);
}
static inline void DbWatchWrite(DbWitness *w,DbU64 at,DbU64 length) {
    if (at!=w->at || length!=DB_PAGE || !w->step || w->step>=DB_W_OK) return;
    if (w->step==DB_W_NEW) w->step=DB_W_FIRST;
    else if (w->step==DB_W_REWRITE) w->step=DB_W_REFILL;
    else w->step=DB_W_FAILED;
}
static inline int DbWatching(const DbWitness *w,DbU64 at,DbU64 length) {
    return w->at==at && length==DB_PAGE && ((w->step>=DB_W_FIRST && w->step<=DB_W_HIT) ||
            w->step==DB_W_REFILL || w->step==DB_W_RECHECK);
}
static inline int DbWatchResult(DbWitness *w,int route,const DbU64 *buf) {
    unsigned i,version=w->step>=DB_W_REFILL?2u:1u;
    int expected=(w->step==DB_W_FIRST)?DB_BYPASS:
        ((w->step==DB_W_FILL || w->step==DB_W_REFILL)?DB_MISS:DB_HIT);
    if (!DbWatching(w,w->at,DB_PAGE) || route!=expected) goto fail;
    if (route!=DB_BYPASS) {
        if (!buf) goto fail;
        for (i=0;i<DB_PAGE/sizeof(DbU64);i++)
            if (buf[i]!=DbProbeWord(w->session,w->source,version,i)) goto fail;
    }
    ++w->step;
    return 1;
fail:
    w->step=DB_W_FAILED;
    return 0;
}
