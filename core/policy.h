#pragma once
#include "cache.h"
#ifdef __cplusplus
extern "C" {
#endif
enum { DB_TRACKS=8, DB_GHOSTS=4096, DB_CUTOFF=1024*1024 };
enum { DB_OBSERVE=0, DB_PROMOTE=1, DB_SEQUENTIAL=2, DB_RESIDENT=3 };
typedef struct DbTrail {
    DbU64 next;
    unsigned bytes,epoch;
} DbTrail;
typedef struct DbGhost {
    DbU64 offset;
    unsigned length,epoch;
} DbGhost;
typedef struct DbPolicy {
    DbTrail tracks[DB_TRACKS];
    DbGhost recent[DB_GHOSTS];
    unsigned cursor;
    DbU64 observed,promoted,sequential;
} DbPolicy;
/* 每个目标独占一张清零的策略表。策略只控制新数据准入，不参与内容判定。 */
void DbUsePolicy(DbState *s,DbPolicy *p);
int DbAdmit(DbPolicy *p,unsigned epoch,DbU64 offset,unsigned length,int resident);
#ifdef __cplusplus
}
#endif
