/* Event flags (runtime_eventflag.c) and the clock parsers added for Eyes of Heaven (runtime_rtc.c).
 * Standalone: built with only those two files, so it runs on Windows too. Functions are looked
 * up by symbol name here; the loader looks them up by NID (import_names.inc). */
#define _GNU_SOURCE
#include "runtime.h"
#undef NDEBUG
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
typedef int32_t (ABI *Create)(uint64_t *,const char *,uint32_t,uint64_t,const void *);
typedef int32_t (ABI *Delete)(uint64_t);
typedef int32_t (ABI *Bits)(uint64_t,uint64_t);
typedef int32_t (ABI *Poll)(uint64_t,uint64_t,uint32_t,uint64_t *);
typedef int32_t (ABI *Wait)(uint64_t,uint64_t,uint32_t,uint64_t *,uint32_t *);
typedef int32_t (ABI *Parse)(uint64_t *,const char *);
typedef int32_t (ABI *GetFiletime)(const uint64_t *,uint64_t *);
typedef int32_t (ABI *SetFiletime)(uint64_t *,uint64_t);
uintptr_t runtime_lookup(const RuntimeExport *table,size_t count,const char *name) {
    for (size_t i=0;i<count;++i) if (!strcmp(name,table[i].name)) return (uintptr_t)table[i].function;
    return 0;
}
uint64_t runtime_wait_begin(void) { return 0; }
void runtime_wait_note(const char *what,uintptr_t object) { (void)what; (void)object; }
void runtime_wait_end(const char *what,uint64_t start,const char *detail,long long arg) {
    (void)what; (void)start; (void)detail; (void)arg;
}
#define GET(t,n) ((t)runtime_eventflag_resolve(n))
#define RTC(t,n) ((t)runtime_rtc_resolve(n))
#define K_EPERM 0x80020001u
#define K_ESRCH 0x80020003u
#define K_EACCES 0x8002000du
#define K_EBUSY 0x80020010u
#define K_EINVAL 0x80020016u
#define K_ETIMEDOUT 0x8002003cu
static Create create; static Delete destroy; static Bits set, clear; static Poll poll_flag; static Wait wait_flag;

typedef struct { uint64_t id, bits, result; uint32_t mode; int32_t status; int done; } Waiter;
static void *waiter(void *arg) {
    Waiter *w=arg;
    w->status=wait_flag(w->id,w->bits,w->mode,&w->result,NULL);
    __atomic_store_n(&w->done,1,__ATOMIC_RELEASE);
    return NULL;
}
static void pause_ms(int ms) { struct timespec t={0,ms*1000000L}; nanosleep(&t,NULL); }

int main(void) {
    create=GET(Create,"sceKernelCreateEventFlag"); destroy=GET(Delete,"sceKernelDeleteEventFlag");
    set=GET(Bits,"sceKernelSetEventFlag"); clear=GET(Bits,"sceKernelClearEventFlag");
    poll_flag=GET(Poll,"sceKernelPollEventFlag"); wait_flag=GET(Wait,"sceKernelWaitEventFlag");
    assert(create && destroy && set && clear && poll_flag && wait_flag);

    uint64_t id=0, result=0;
    assert((uint32_t)create(NULL,"f",0x21,0,NULL)==K_EINVAL);
    assert((uint32_t)create(&id,NULL,0x21,0,NULL)==K_EINVAL);
    assert((uint32_t)create(&id,"a name that is far too long for it",0x21,0,NULL)==0x8002003fu);
    assert(create(&id,"flag",0x21,0x5,NULL)==0 && id);
    /* AND / OR tests, and the pattern left after each clear mode. */
    assert(poll_flag(id,0x5,0x01,&result)==0 && result==0x5);
    assert((uint32_t)poll_flag(id,0x3,0x01,&result)==K_EBUSY && result==0x5);
    assert(poll_flag(id,0x3,0x02,&result)==0 && result==0x5);
    assert(poll_flag(id,0x1,0x02|0x20,&result)==0 && result==0x5);
    assert(poll_flag(id,0x4,0x01,&result)==0 && result==0x4);
    assert(poll_flag(id,0x4,0x01|0x10,&result)==0 && result==0x4);
    assert((uint32_t)poll_flag(id,0x4,0x02,&result)==K_EBUSY && result==0);
    assert((uint32_t)poll_flag(id,0,0x01,&result)==K_EINVAL);
    assert((uint32_t)poll_flag(id,1,0x03,&result)==K_EINVAL);
    assert((uint32_t)poll_flag(id,1,0x01|0x10|0x20,&result)==K_EINVAL);
    assert(set(id,0xf0)==0 && clear(id,0x30)==0);           /* clear keeps the bits given */
    assert(poll_flag(id,0x30,0x01,&result)==0 && result==0x30);
    /* A timed wait runs out with the pattern it saw and no time left. */
    uint32_t timeout=2000;
    assert((uint32_t)wait_flag(id,0x100,0x01,&result,&timeout)==K_ETIMEDOUT && timeout==0 && result==0x30);
    timeout=0;
    assert((uint32_t)wait_flag(id,0x100,0x01,&result,&timeout)==K_ETIMEDOUT);
    /* A blocked waiter wakes once every bit it needs is set. */
    Waiter w={.id=id,.bits=0x300,.mode=0x01|0x20};
    pthread_t thread;
    assert(!pthread_create(&thread,NULL,waiter,&w));
    pause_ms(20);
    assert(set(id,0x100)==0);
    pause_ms(20);
    assert(!__atomic_load_n(&w.done,__ATOMIC_ACQUIRE));
    assert(set(id,0x200)==0);
    assert(!pthread_join(thread,NULL));
    assert(w.status==0 && w.result==0x330);
    assert(poll_flag(id,0x30,0x01,&result)==0 && result==0x30); /* the waited bits were cleared */
    assert(destroy(id)==0 && (uint32_t)destroy(id)==K_ESRCH && (uint32_t)set(id,1)==K_ESRCH);

    /* Two sets in a row while a clear-all waiter is blocked: the first releases it (and clears),
       the second stays up for its next wait. No wake-up is lost (Eyes of Heaven's sound mixer). */
    assert(create(&id,"handoff",0x11,0,NULL)==0);
    Waiter blocked={.id=id,.bits=1,.mode=0x01|0x10};
    assert(!pthread_create(&thread,NULL,waiter,&blocked));
    pause_ms(20);
    assert(set(id,1)==0 && set(id,1)==0);
    assert(!pthread_join(thread,NULL) && blocked.status==0 && blocked.result==1);
    assert(poll_flag(id,1,0x01|0x10,&result)==0 && result==1);
    assert((uint32_t)poll_flag(id,1,0x01,&result)==K_EBUSY && result==0);
    assert(destroy(id)==0);

    /* Single-waiter flags refuse a second waiter; deleting wakes the first with K_EACCES. */
    assert(create(&id,"single",0x11,0,NULL)==0);
    Waiter first={.id=id,.bits=1,.mode=0x01};
    assert(!pthread_create(&thread,NULL,waiter,&first));
    pause_ms(20);
    assert((uint32_t)poll_flag(id,1,0x01,&result)==K_EPERM);
    timeout=1000;
    assert((uint32_t)wait_flag(id,1,0x01,&result,&timeout)==K_EPERM);
    assert(destroy(id)==0);
    assert(!pthread_join(thread,NULL) && first.status==(int32_t)K_EACCES);
    puts("PASS: event flag contracts");

    Parse rfc3339=RTC(Parse,"sceRtcParseRFC3339"), date_time=RTC(Parse,"sceRtcParseDateTime");
    GetFiletime get_ft=RTC(GetFiletime,"sceRtcGetWin32FileTime");
    SetFiletime set_ft=RTC(SetFiletime,"sceRtcSetWin32FileTime");
    assert(rfc3339 && date_time && get_ft && set_ft);
    const uint64_t unix_epoch=UINT64_C(0xdcbffeff2bc000);
    uint64_t tick=0, filetime=0;
    assert(rfc3339(&tick,"1970-01-01T00:00:00Z")==0 && tick==unix_epoch);
    assert(rfc3339(&tick,"1970-01-01T01:00:00.25+01:00")==0 && tick==unix_epoch+250000);
    assert(rfc3339(&tick,"1970-01-01T00:00:00")!=0 && rfc3339(&tick,"1970-13-01T00:00:00Z")!=0);
    assert(date_time(&tick,"Thu, 01 Jan 1970 00:00:10 GMT")==0 && tick==unix_epoch+10000000);
    assert(date_time(&tick,"1 Jan 1970 02:00 +0200")==0 && tick==unix_epoch);
    assert(date_time(&tick,"1970-01-01T00:00:01Z")==0 && tick==unix_epoch+1000000);
    tick=unix_epoch;
    assert(get_ft(&tick,&filetime)==0 && filetime==UINT64_C(116444736000000000)); /* 1970 as a FILETIME */
    assert(set_ft(&tick,UINT64_C(116444736000000000)+10)==0 && tick==unix_epoch+1);
    tick=0;
    assert(get_ft(&tick,&filetime)!=0);
    puts("PASS: Rtc parse and FILETIME");
    return 0;
}
