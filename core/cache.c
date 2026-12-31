#include "cache.h"
#include "policy.h"
#include <string.h>

#define DB_TOP (~(DbU64)0)
#define ENTER() io->lock(io->context)
#define LEAVE() io->unlock(io->context)

/* 页指纹仅用于检测意外损坏。索引和指纹只驻留内存，每次启动重建。 */
static unsigned Fingerprint(const unsigned char *bytes) {
    DbU64 h=14695981039346656037ull;
    unsigned i;
    for (i=0; i<DB_PAGE; i+=8) {
        DbU64 word;
        memcpy(&word,bytes+i,8);
        h=(h^word)*1099511628211ull;
        h^=h>>29;
    }
    return (unsigned)h^(unsigned)(h>>32);
}

int DbInit(DbState *s,DbPage *pages,unsigned count) {
    unsigned i;
    if (!s || !pages || !count || count>DB_MAX_MIB*256u) return 0;
    memset(s,0,sizeof(*s));
    s->count=count; s->map=pages; s->epoch=1;
    for (i=0;i<count;i++) pages[i].epoch=0;
    return 1;
}

void DbReset(DbState *s) {
    ++s->serial;
    if (s->busy) s->readStale=1;
    /* 达到代数上限后一直旁路，直到创建全新索引。 */
    if (s->epoch) ++s->epoch;
}

static int BlockedByWrite(const DbState *s,DbU64 first,DbU64 last) {
    unsigned j;
    /* 没能完整记录全部写入时不猜测范围，等未跟踪请求完成再恢复。 */
    if (s->writers!=s->tracked) return 1;
    for (j=0;j<s->tracked;j++) {
        const DbPending *p=&s->pending[j];
        if (p->first<=last && first<=p->last) return 1;
    }
    return 0;
}

void DbWriteBegin(DbState *s,DbU64 offset,DbU64 length,const void *id) {
    DbU64 i,first,last;
    unsigned j;
    if (s->writers==~0u) {s->epoch=0;DbReset(s);return;}
    ++s->writers;
    ++s->serial;
    if (!length || length>1048576 || offset>DB_TOP-length || !id) {
        DbReset(s);
        return;
    }
    first=offset/DB_PAGE;
    last=(offset+length-1)/DB_PAGE;
    /* 读取期间只要发生过相交写入，即使它先完成，也不再发布这次读到的旧块。 */
    if (s->busy && first<=s->readLast && last>=s->readFirst) s->readStale=1;
    for (j=0;j<s->tracked;++j) if (s->pending[j].id==id) {
        s->epoch=0;DbReset(s);return;
    }
    if (s->tracked<DB_WRITE_SLOTS) {
        DbPending *p=&s->pending[s->tracked++];
        p->first=first;p->last=last;p->id=id;
    }
    for (i=first; i<=last; i++) {
        DbPage *p=&s->map[i%s->count];
        if (p->epoch==s->epoch && p->block==i) p->epoch=0;
    }
}

void DbWriteEnd(DbState *s,const void *id) {
    unsigned j;
    ++s->serial;
    if (!s->writers) {s->epoch=0;DbReset(s);return;}
    for (j=0;j<s->tracked;++j) if (s->pending[j].id==id) break;
    if (j<s->tracked) {
        --s->tracked;
        if (j!=s->tracked) s->pending[j]=s->pending[s->tracked];
        s->pending[s->tracked].id=NULL;
    } else if (s->writers==s->tracked) {
        /* 完成通知无法配对，必须等全新会话。 */
        s->epoch=0;DbReset(s);
    }
    --s->writers;
}

static int Finish(DbState *s,const DbIo *io,int result,unsigned length) {
    s->busy=0;
    if (result==DB_HIT) {s->stats.hits++; s->stats.hitBytes+=length;}
    else if (result==DB_MISS) s->stats.misses++;
    else s->stats.bypass++;
    LEAVE();
    return result;
}

int DbRead(DbState *s,const DbIo *io,DbU64 offset,unsigned length,void *buffer) {
    unsigned first,n,i,signatures[DB_MAX/DB_PAGE];
    DbU64 block=offset/DB_PAGE, ticket, where;
    int ok,hit=1;
    if (!s || !io || !buffer || !io->lock || !io->unlock || !io->transfer) return DB_BYPASS;
    ENTER();
    n=length/DB_PAGE;
    if (!s->epoch || !s->count || s->busy || !length || length>DB_MAX ||
        (offset|length)%DB_PAGE || offset>DB_TOP-length || n>s->count ||
        block%s->count>s->count-n) {
        s->stats.bypass++;
        LEAVE(); return DB_BYPASS;
    }
    /* 每个设备最多一个私有读缓冲区，繁忙时让并发读直接下传。 */
    if (BlockedByWrite(s,block,block+n-1)) {
        s->stats.bypass++;
        LEAVE();return DB_BYPASS;
    }
    s->readFirst=block;s->readLast=block+n-1;s->readStale=0;
    s->busy=1;
    ticket=s->serial;
    first=(unsigned)(block%s->count);
    where=(DbU64)first*DB_PAGE;
    for (i=0;i<n;i++) {
        DbPage *p=&s->map[first+i];
        if (p->epoch!=s->epoch || p->block!=block+i) {hit=0;break;}
        signatures[i]=p->checksum;
    }
    if (s->policy) {
        int vote=DbAdmit(s->policy,s->epoch,offset,length,hit);
        if (vote==DB_OBSERVE || vote==DB_SEQUENTIAL)
            return Finish(s,io,DB_BYPASS,0);
    }
    LEAVE();
    if (hit) {
        ok=io->transfer(io->context,DB_LOAD,where,length,buffer);
        if (ok) for (i=0;i<n;i++) {
            if (Fingerprint((unsigned char*)buffer+i*DB_PAGE)!=signatures[i]) {hit=0;break;}
        }
        ENTER();
        /* 先记下缓存异常，再检查并发写入。唯一读者在此期间不会重建标签。 */
        if (!ok || !hit) {
            if (ok) s->stats.corrupt++; else s->stats.errors++;
            for (i=0;i<n;i++) s->map[first+i].epoch=0;
            if (s->readStale || s->serial!=ticket || s->writers) return Finish(s,io,DB_BYPASS,0);
        } else if (s->readStale) {
            return Finish(s,io,DB_BYPASS,0);
        } else if (s->serial!=ticket) {
            for (i=0;i<n;i++) {
                DbPage *p=&s->map[first+i];
                if (!s->epoch || p->epoch!=s->epoch || p->block!=block+i)
                    return Finish(s,io,DB_BYPASS,0);
            }
        }
        if (ok && hit) return Finish(s,io,DB_HIT,length);
        LEAVE();
    }
    ok=io->transfer(io->context,DB_SOURCE,offset,length,buffer);
    if (ok) for (i=0;i<n;i++)
        signatures[i]=Fingerprint((unsigned char*)buffer+i*DB_PAGE);
    ENTER();
    if (ok) s->stats.sourceBytes+=length;
    if (!ok || s->readStale) return Finish(s,io,DB_BYPASS,0);
    /* 必须在覆盖缓存文件之前撤销原标签，短写也不得让旧标签重新生效。 */
    for (i=0;i<n;i++) s->map[first+i].epoch=0;
    LEAVE();
    ok=io->transfer(io->context,DB_SAVE,where,length,buffer);
    ENTER();
    if (ok) s->stats.savedBytes+=length;
    else s->stats.errors++;
    if (s->readStale) return Finish(s,io,DB_BYPASS,0);
    if (ok) for (i=0;i<n;i++) {
        DbPage *p=&s->map[first+i];
        p->block=block+i; p->checksum=signatures[i]; p->epoch=s->epoch;
    }
    return Finish(s,io,DB_MISS,length);
}
