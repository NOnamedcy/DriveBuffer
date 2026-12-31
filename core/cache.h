#pragma once
#ifdef __cplusplus
extern "C" {
#endif
typedef unsigned long long DbU64;
enum {DB_MAX_MIB=65536, DB_RESERVE_MIB=20480};
enum {DB_PAGE=4096, DB_MAX=131072, DB_SOURCE=1, DB_LOAD=2, DB_SAVE=3};
enum {DB_BYPASS=0, DB_MISS=1, DB_HIT=2};
typedef struct DbPage {
    DbU64 block;
    unsigned epoch, checksum;
} DbPage;
typedef struct DbStats {
    DbU64 hits, misses, errors, corrupt, bypass, hitBytes, sourceBytes, savedBytes;
} DbStats;
enum { DB_WRITE_SLOTS=32 };
/* 仅保存未结束请求的身份和页范围，绝不解引用标识或向外输出它。 */
typedef struct DbPending {
    const void *id;
    DbU64 first,last;
} DbPending;
typedef struct DbState {
    DbPage *map;
    struct DbPolicy *policy;
    unsigned count, epoch, writers, busy;
    DbU64 serial,readFirst,readLast;
    unsigned tracked,readStale;
    DbPending pending[DB_WRITE_SLOTS];
    DbStats stats;
} DbState;
typedef struct DbIo {
    void *context;
    void (*lock)(void *);
    void (*unlock)(void *);
    int (*transfer)(void *, unsigned, DbU64, unsigned, void *);
} DbIo;
/* 初始化要求映射表独占。调用者持锁执行写入通知、重置和统计快照。 */
int DbInit(DbState *s,DbPage *pages,unsigned count);
void DbReset(DbState *s);
/* id 在请求完成前必须唯一且稳定。超出跟踪容量时保守旁路。 */
void DbWriteBegin(DbState *s,DbU64 offset,DbU64 length,const void *id);
void DbWriteEnd(DbState *s,const void *id);
/* 输入为字节偏移与长度，输出只能指向私有且八字节对齐的缓冲区。
   返回旁路时一律丢弃缓冲区，由原始 I/O 路径处理。不得持锁进入。 */
int DbRead(DbState *s,const DbIo *io,DbU64 offset,unsigned length,void *buffer);
#ifdef __cplusplus
}
#endif
