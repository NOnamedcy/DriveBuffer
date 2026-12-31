#pragma once
#include "budget.h"
#include <stddef.h>
/* 只接受能核对上限的分页方案。单位为 MiB，所有字节运算在 64 位中进行。 */
typedef struct DbPaging {
    unsigned initialMiB,maxMiB;
} DbPaging;
static inline DbU64 DbGrowth(const DbPaging *p) {
    return ((DbU64)p->maxMiB-p->initialMiB)<<20;
}
static inline int DbPagingFits(const DbPaging *p,DbU64 current) {
    return current>=((DbU64)p->initialMiB<<20) && current<=((DbU64)p->maxMiB<<20);
}
static inline DbU64 DbUsable(const DbPaging *p,DbU64 remaining) {
    DbU64 reserve=DbGrowth(p);
    return remaining>reserve?remaining-reserve:0;
}
static inline int DbEnoughForFill(const DbPaging *p,DbU64 remaining) {
    return DbUsable(p,remaining)>=(((DbU64)DB_RESERVE_MIB+DB_SLOTS*DB_SLACK_MIB)<<20);
}
static inline int DbDecimal(const wchar_t *v,unsigned end,unsigned *at,unsigned *result) {
    unsigned start=*at,x=0,digit;
    while (*at<end && v[*at]>=L'0' && v[*at]<=L'9') {
        digit=(unsigned)(v[*at]-L'0');
        if (x>(0xffffffffu-digit)/10u) return 0;
        x=x*10u+digit;
        ++*at;
    }
    *result=x;
    return *at!=start;
}
static inline wchar_t DbUpper(wchar_t c) {
    return (c>=L'a' && c<=L'z')?(wchar_t)(c-32):c;
}
/* 显式使用长度，拒绝缺失终止符、重复项、未知卷、通配符和路径别名。 */
static inline int DbParsePageList(const wchar_t *v,unsigned count,int settings,unsigned *seen,DbPaging *p) {
    static const wchar_t tail[]=L":\\PAGEFILE.SYS";
    unsigned i=0;
    *seen=0;
    if (!v || count<2 || count>4096 || v[count-1] || v[count-2]) return 0;
    while (i<count && v[i]) {
        unsigned end=i,j,mask;
        wchar_t drive;
        while (end<count && v[end]) ++end;
        if (end-i>=4 && v[i]=='\\' && v[i+1]=='?' && v[i+2]=='?' && v[i+3]=='\\') i+=4;
        if (end-i<sizeof(tail)/sizeof(*tail)) return 0;
        drive=DbUpper(v[i++]);
        if (drive!='C' && drive!='G') return 0;
        mask=drive=='C'?1u:2u;
        if (*seen&mask) return 0;
        *seen|=mask;
        for (j=0;tail[j];++j) if (DbUpper(v[i++])!=tail[j]) return 0;
        if (settings) {
            unsigned low,high;
            if (i>=end || v[i++]!=' ' || !DbDecimal(v,end,&i,&low) ||
                i>=end || v[i++]!=' ' || !DbDecimal(v,end,&i,&high) || high<low) return 0;
            if (drive=='G') {
                if (!low || high>1048576u) return 0;
                p->initialMiB=low;p->maxMiB=high;
            }
        }
        if (i!=end) return 0;
        i=end+1;
    }
    for (;i<count;++i) if (v[i]) return 0;
    return 1;
}
static inline int DbPagingPlan(const wchar_t *active,unsigned n,const wchar_t *config,unsigned m,DbPaging *out) {
    unsigned actual,planned;
    DbPaging p={0,0};
    if (!DbParsePageList(active,n,0,&actual,&p) || !DbParsePageList(config,m,1,&planned,&p) ||
        actual!=planned) return 0;
    *out=p;
    return 1;
}
