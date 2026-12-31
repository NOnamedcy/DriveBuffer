#pragma once
#include "cache.h"
#ifdef __cplusplus
extern "C" {
#endif
enum { DB_SLOTS=2, DB_SLACK_MIB=64, DB_FAULT_IO=1, DB_FAULT_DATA=2, DB_FAULT_TIMEOUT=3 };
typedef struct DbReservation {
    unsigned targetDisk,cacheDisk,sizeMiB,hostDisk;
    DbU64 start,length;
} DbReservation;
typedef struct DbLedger {
    DbReservation slots[DB_SLOTS];
    unsigned totalMiB,count;
} DbLedger;
/* 调用方串行化这两个操作。容量按整块 SSD 计算，每个目标有独立缓存文件和索引。 */
int DbClaim(DbLedger *ledger,const DbReservation *item,DbU64 availableBytes);
int DbUnclaim(DbLedger *ledger,const DbReservation *item);
unsigned DbFault(const DbStats *stats);
/* 仅允许完全落在数据分区内的读取，其他分区及跨边界请求原样下传。 */
int DbCovered(DbU64 start,DbU64 size,DbU64 offset,unsigned length);
#ifdef __cplusplus
}
#endif
