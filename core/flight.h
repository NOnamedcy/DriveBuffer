#pragma once
/* 同一目标只准一个缓存操作。调用者持设备锁转换状态，超时后隔离迟到的结果。 */
enum { DB_IDLE,DB_QUEUED,DB_RETURNED,DB_EXPIRED,DB_DRAINED };
enum { DB_G_IO_MS=25, DB_FLIGHT_ERROR=0, DB_FLIGHT_OK=1, DB_FLIGHT_TIMEOUT=-1 };
typedef struct DbFlight {
    unsigned state;
    int ok;
} DbFlight;
static inline int DbSubmit(DbFlight *f) {
    if (f->state!=DB_IDLE) return 0;
    f->ok=0;
    f->state=DB_QUEUED;
    return 1;
}
static inline void DbComplete(DbFlight *f,int ok) {
    if (f->state==DB_QUEUED) {
        f->ok=ok;
        f->state=DB_RETURNED;
    } else if (f->state==DB_EXPIRED) f->state=DB_DRAINED;
}
static inline int DbCollect(DbFlight *f,int notified) {
    if (notified && f->state==DB_RETURNED) {
        f->state=DB_IDLE;
        return f->ok?DB_FLIGHT_OK:DB_FLIGHT_ERROR;
    }
    /* 定时器先到，但取锁前工作项已经结束，也必须丢弃该结果。 */
    if (f->state==DB_RETURNED) f->state=DB_DRAINED;
    if (f->state==DB_QUEUED) f->state=DB_EXPIRED;
    return DB_FLIGHT_TIMEOUT;
}
static inline int DbReleasable(const DbFlight *f) {
    return f->state==DB_IDLE || f->state==DB_DRAINED;
}
