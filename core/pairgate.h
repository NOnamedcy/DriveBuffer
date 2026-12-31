#pragma once
#include "budget.h"
#ifdef __cplusplus
extern "C" {
#endif
enum { DB_D_MIB=32768, DB_F_MIB=16384, DB_PAIR_MIB=DB_D_MIB+DB_F_MIB };
typedef struct DbPairGate {
    DbU64 session;
    unsigned members,armed,running;
    DbReservation disks[DB_SLOTS];
} DbPairGate;
/* 实体盘候选只允许一组固定配额。hostDisk 在此协议中代表 Windows 所在盘。 */
int DbJoin(DbPairGate *gate,const DbReservation *space,DbU64 session,unsigned source);
int DbArm(DbPairGate *gate,DbU64 session,unsigned disk);
int DbServing(const DbPairGate *gate,DbU64 session,unsigned disk);
int DbLeave(DbPairGate *gate,DbU64 session,unsigned disk);
#ifdef __cplusplus
}
#endif
