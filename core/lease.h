#pragma once
#include "cache.h"
enum { DB_LEASE_SECONDS=45, DB_REAP_SECONDS=5 };
/* 用单调中断时钟判断会话期限，系统时钟被手工调整不会使过期会话复活。 */
static inline DbU64 DbLeaseDeadline(DbU64 now) {
    const DbU64 span=(DbU64)DB_LEASE_SECONDS*10000000u;
    return now>~(DbU64)0-span?0:now+span;
}
static inline int DbLeaseLive(DbU64 deadline,DbU64 now) {
    return deadline>now && deadline-now<=(DbU64)DB_LEASE_SECONDS*10000000u;
}
static inline int DbRenew(DbU64 *deadline,DbU64 owner,DbU64 session,DbU64 now) {
    DbU64 next;
    if (!owner || owner!=session || !DbLeaseLive(*deadline,now)) return 0;
    next=DbLeaseDeadline(now);
    if (!next) return 0;
    *deadline=next;
    return 1;
}
