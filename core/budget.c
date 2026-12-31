#include "budget.h"

static int SameVolume(const DbReservation *a,const DbReservation *b) {
    return a->cacheDisk==b->cacheDisk && a->start==b->start && a->length==b->length;
}
int DbClaim(DbLedger *ledger,const DbReservation *item,DbU64 availableBytes) {
    unsigned i,empty=DB_SLOTS;
    DbU64 need;
    if (!ledger || !item || ledger->count>=DB_SLOTS || item->targetDisk==item->cacheDisk ||
        item->hostDisk==item->cacheDisk || item->hostDisk==item->targetDisk ||
        item->targetDisk==~0u || item->cacheDisk==~0u || item->hostDisk==~0u ||
        item->sizeMiB<32 || item->sizeMiB>DB_MAX_MIB || item->sizeMiB%32 ||
        ledger->totalMiB>DB_MAX_MIB-item->sizeMiB || !item->length ||
        item->start>0x7fffffffffffffffull || item->length>0x7fffffffffffffffull-item->start) return 0;
    need=((DbU64)ledger->totalMiB+item->sizeMiB+DB_RESERVE_MIB+(ledger->count+1)*DB_SLACK_MIB)<<20;
    if (availableBytes<need || item->length<need) return 0;
    for (i=0;i<DB_SLOTS;++i) {
        const DbReservation *slot=&ledger->slots[i];
        if (!slot->sizeMiB) {empty=i;continue;}
        if (!SameVolume(item,slot) || slot->targetDisk==item->targetDisk ||
            slot->hostDisk==item->targetDisk || slot->targetDisk==item->hostDisk) return 0;
    }
    if (empty==DB_SLOTS) return 0;
    ledger->slots[empty]=*item;
    ledger->totalMiB+=item->sizeMiB;
    ++ledger->count;
    return 1;
}

int DbUnclaim(DbLedger *ledger,const DbReservation *item) {
    unsigned i;
    if (!ledger || !item || !ledger->count || !item->sizeMiB) return 0;
    for (i=0;i<DB_SLOTS;++i) {
        DbReservation *slot=&ledger->slots[i];
        if (slot->targetDisk!=item->targetDisk || slot->hostDisk!=item->hostDisk ||
            slot->sizeMiB!=item->sizeMiB || !SameVolume(slot,item)) continue;
        ledger->totalMiB-=slot->sizeMiB;
        slot->sizeMiB=0;
        --ledger->count;
        return 1;
    }
    return 0;
}
int DbCovered(DbU64 start,DbU64 size,DbU64 offset,unsigned length) {
    if (!length || !start || start>0x7fffffffffffffffull || size>0x7fffffffffffffffull-start ||
        offset<start || length>size) return 0;
    return offset-start<=size-length;
}
unsigned DbFault(const DbStats *stats) {
    if (stats->corrupt) return DB_FAULT_DATA;
    return stats->errors>=3? DB_FAULT_IO : 0;
}
