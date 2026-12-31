#pragma once
#include "budget.h"
/* 两个构建目标使用不同的控制码，实验工具和实体盘候选不可混用。 */
#ifdef DB_NATIVE
#include "pairgate.h"
#include "coexist.h"
#include "witness.h"
#include "lease.h"
#define DB_PULSE CTL_CODE(FILE_DEVICE_DISK,0xA86,METHOD_BUFFERED,FILE_READ_ACCESS|FILE_WRITE_ACCESS)
typedef struct DbObservation {
    unsigned magic,source;
    DbU64 session,position;
} DbObservation;
#define DB_WATCH CTL_CODE(FILE_DEVICE_DISK,0xA85,METHOD_BUFFERED,FILE_READ_ACCESS|FILE_WRITE_ACCESS)
#define DB_BIND CTL_CODE(FILE_DEVICE_DISK,0xA81,METHOD_BUFFERED,FILE_READ_ACCESS|FILE_WRITE_ACCESS)
#define DB_STOP CTL_CODE(FILE_DEVICE_DISK,0xA82,METHOD_BUFFERED,FILE_READ_ACCESS|FILE_WRITE_ACCESS)
#define DB_INFO CTL_CODE(FILE_DEVICE_DISK,0xA83,METHOD_BUFFERED,FILE_READ_ACCESS|FILE_WRITE_ACCESS)
#define DB_ARM  CTL_CODE(FILE_DEVICE_DISK,0xA84,METHOD_BUFFERED,FILE_READ_ACCESS|FILE_WRITE_ACCESS)
#define DB_MAGIC 0x3842444eU
#else
#define DB_BIND CTL_CODE(FILE_DEVICE_DISK,0xA51,METHOD_BUFFERED,FILE_READ_ACCESS|FILE_WRITE_ACCESS)
#define DB_STOP CTL_CODE(FILE_DEVICE_DISK,0xA52,METHOD_BUFFERED,FILE_READ_ACCESS|FILE_WRITE_ACCESS)
#define DB_INFO CTL_CODE(FILE_DEVICE_DISK,0xA53,METHOD_BUFFERED,FILE_READ_ACCESS|FILE_WRITE_ACCESS)
#define DB_MAGIC 0x3242444cU
#endif
typedef struct DbConfig {
    unsigned magic,letter;
    DbU64 session;
    DbReservation space;
    DbU64 sourceStart,sourceLength;
#ifdef DB_NATIVE
    unsigned source,reserved;
    DbPaging paging;
#endif
} DbConfig;
typedef struct DbStop {
    unsigned magic,reserved;
    DbU64 session;
} DbStop;
typedef struct DbReport {
    unsigned magic,enabled,capacityMiB,special;
    unsigned fault,cacheDisk,targetDisk,online;
    DbU64 session;
    DbStats stats;
#ifdef DB_NATIVE
    DbU64 observed,promoted,sequential;
    unsigned source,armed;
    DbPaging paging;
    DbU64 pressureBypass;
    unsigned proof,reserved;
#endif
} DbReport;
