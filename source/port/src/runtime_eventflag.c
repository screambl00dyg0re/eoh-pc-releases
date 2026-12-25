/* Kernel event flags: a 64-bit pattern that threads set, clear and wait on.
 * Added for Eyes of Heaven (God of War III never imports them). Contracts follow the
 * PS4 SDK as shadPS4 documents it (src/core/libraries/kernel/threads/event_flag.cpp):
 *   attr  0x10 single waiter (a second waiter gets EPERM), 0x20 multiple waiters;
 *         0x01 FIFO / 0x02 priority wake order (both are served FIFO here);
 *   mode  0x01 AND (every bit), 0x02 OR (any bit); 0x10 clear all, 0x20 clear the
 *         waited bits once the wait is satisfied;
 *   the timeout is in microseconds and is updated with the time left.
 * A set releases the waiters it satisfies at that moment, in queue order, and applies
 * each one's clear right there. Two sets in a row therefore release a waiter and then
 * leave the bits up for its next wait: no wake-up is lost before the waiter runs again
 * (Eyes of Heaven's sound engine signals its mixer once per audio block this way).
 * The guest handle is a 64-bit value; it is an ID here, never a host pointer. */
#define _GNU_SOURCE
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <errno.h>
#include <time.h>
#define ERR(n) ((int32_t)(UINT32_C(0x80020000)|(n)))
#define EPERM_ 1
#define ESRCH_ 3
#define ENOMEM_ 12
#define EACCES_ 13
#define EBUSY_ 16
#define EINVAL_ 22
#define ETIMEDOUT_ 60
#define ENAMETOOLONG_ 63
#define ATTR_SINGLE 0x10
#define ATTR_MULTI 0x20
#define MODE_AND 0x01
#define MODE_OR 0x02
#define MODE_CLEAR_ALL 0x10
#define MODE_CLEAR_PAT 0x20

typedef struct Waiter {
    uint64_t bits, result;
    uint32_t mode;
    int ready, deleted;     /* released by a set / by the flag's deletion */
    pthread_cond_t wake;
    struct Waiter *next;
} Waiter;
typedef struct Flag {
    uint64_t id, pattern;
    uint32_t attr;
    unsigned inside;        /* threads inside wait() (the last one out frees a deleted flag) */
    int deleted;
    Waiter *first;          /* queued waiters, FIFO */
    char name[32];
    struct Flag *next;
} Flag;
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static Flag *registry;
static uint64_t next_id=1;
static size_t created, removed, sets, satisfied, released_by_set, timed_out;
/* SPARTAN_EVF_WAKE_CHECK=1: the first implementation, kept for comparison: a set wakes the waiters
 * and each one checks (and clears) when it runs, so quick sets can merge into one wake-up. */
static int legacy_wake(void) {
    static int v=-1;
    if (v<0) { const char *e=getenv("SPARTAN_EVF_WAKE_CHECK"); v=e && e[0]=='1'; if (v) puts("Runtime: event flags: wake-and-check mode (SPARTAN_EVF_WAKE_CHECK)"); }
    return v;
}

/* winpthreads condition variables accept only CLOCK_REALTIME deadlines (as runtime_sema.c). */
#ifdef _WIN32
#define WAIT_CLOCK CLOCK_REALTIME
#else
#define WAIT_CLOCK CLOCK_MONOTONIC
#endif
static uint64_t now_ns(void) {
    struct timespec t;
    if (clock_gettime(WAIT_CLOCK,&t)) { perror("clock_gettime"); exit(1); }
    return (uint64_t)t.tv_sec*1000000000+(uint64_t)t.tv_nsec;
}
static void host_check(int e) {
    if (e) { fprintf(stderr,"STOP: event flag host error %d\n",e); exit(21); }
}
static Flag *find(uint64_t id) {
    for (Flag *f=registry;f;f=f->next) if (f->id==id && !f->deleted) return f;
    return NULL;
}
static int valid_mode(uint32_t mode) {
    uint32_t test=mode&(MODE_AND|MODE_OR), clear=mode&(MODE_CLEAR_ALL|MODE_CLEAR_PAT);
    return (test==MODE_AND || test==MODE_OR) && clear!=(MODE_CLEAR_ALL|MODE_CLEAR_PAT) &&
           !(mode&~(uint32_t)(MODE_AND|MODE_OR|MODE_CLEAR_ALL|MODE_CLEAR_PAT));
}
static int met(uint64_t pattern,uint64_t bits,uint32_t mode) {
    return mode&MODE_AND ? (pattern&bits)==bits : (pattern&bits)!=0;
}
/* The pattern the waiter sees, then its clear. */
static uint64_t consume(Flag *f,uint64_t bits,uint32_t mode) {
    uint64_t seen=f->pattern;
    if (mode&MODE_CLEAR_ALL) f->pattern=0;
    else if (mode&MODE_CLEAR_PAT) f->pattern&=~bits;
    ++satisfied;
    return seen;
}
static void unlink_waiter(Flag *f,Waiter *w) {
    for (Waiter **p=&f->first;*p;p=&(*p)->next) if (*p==w) { *p=w->next; return; }
}

static ABI int32_t flag_create(uint64_t *out,const char *name,uint32_t attr,uint64_t initial,const void *options) {
    if (!out || !name) return ERR(EINVAL_);
    if (strnlen(name,32)>31) return ERR(ENAMETOOLONG_);
    uint32_t queue=attr&0x0f, waiters=attr&0xf0;
    if ((queue && queue!=1 && queue!=2) || (waiters && waiters!=ATTR_SINGLE && waiters!=ATTR_MULTI) || (attr&~0xffu))
        return ERR(EINVAL_);
    if (options) { fputs("STOP: event flag options are not implemented\n",stderr); exit(21); }
    Flag *f=calloc(1,sizeof(*f));
    if (!f) return ERR(ENOMEM_);
    f->attr=waiters ? attr : attr|ATTR_SINGLE; /* the SDK default is a single waiter */
    f->pattern=initial;
    memcpy(f->name,name,strnlen(name,31));
    pthread_mutex_lock(&lock);
    f->id=next_id++; f->next=registry; registry=f; *out=f->id; ++created;
    pthread_mutex_unlock(&lock);
    printf("Runtime: event flag id=%llu \"%s\", attr=0x%x, initial=0x%llx\n",(unsigned long long)f->id,f->name,
           attr,(unsigned long long)initial);
    return 0;
}
static ABI int32_t flag_delete(uint64_t id) {
    pthread_mutex_lock(&lock);
    Flag **p=&registry;
    while (*p && ((*p)->id!=id || (*p)->deleted)) p=&(*p)->next;
    if (!*p) { pthread_mutex_unlock(&lock); return ERR(ESRCH_); }
    Flag *f=*p; *p=f->next; f->deleted=1; ++removed;
    /* Waiters wake with EACCES; the last one out frees the flag. */
    for (Waiter *w=f->first;w;w=w->next) { w->deleted=1; host_check(pthread_cond_signal(&w->wake)); }
    f->first=NULL;
    if (!f->inside) free(f);
    pthread_mutex_unlock(&lock);
    return 0;
}
static ABI int32_t flag_set(uint64_t id,uint64_t bits) {
    pthread_mutex_lock(&lock);
    Flag *f=find(id);
    if (!f) { pthread_mutex_unlock(&lock); return ERR(ESRCH_); }
    f->pattern|=bits; ++sets;
    if (legacy_wake()) {
        for (Waiter *w=f->first;w;w=w->next) host_check(pthread_cond_signal(&w->wake));
        pthread_mutex_unlock(&lock);
        return 0;
    }
    /* Release every queued waiter the pattern now satisfies, in order, clearing as each goes. */
    for (Waiter **p=&f->first;*p;) {
        Waiter *w=*p;
        if (!met(f->pattern,w->bits,w->mode)) { p=&w->next; continue; }
        w->result=consume(f,w->bits,w->mode);
        w->ready=1; ++released_by_set;
        *p=w->next;
        host_check(pthread_cond_signal(&w->wake));
    }
    pthread_mutex_unlock(&lock);
    return 0;
}
static ABI int32_t flag_clear(uint64_t id,uint64_t bits) {
    pthread_mutex_lock(&lock);
    Flag *f=find(id);
    if (!f) { pthread_mutex_unlock(&lock); return ERR(ESRCH_); }
    f->pattern&=bits; /* the bits given are the ones kept */
    pthread_mutex_unlock(&lock);
    return 0;
}
/* timeout NULL: no limit; *timeout 0: a poll (ETIMEDOUT, which flag_poll reports as EBUSY). */
static int32_t wait_flag(uint64_t id,uint64_t bits,uint32_t mode,uint64_t *result,uint32_t *timeout) {
    if (!bits || !valid_mode(mode)) return ERR(EINVAL_);
    pthread_mutex_lock(&lock);
    Flag *f=find(id);
    if (!f) { pthread_mutex_unlock(&lock); return ERR(ESRCH_); }
    if ((f->attr&ATTR_SINGLE) && f->first) { pthread_mutex_unlock(&lock); return ERR(EPERM_); }
    if (met(f->pattern,bits,mode)) {
        uint64_t seen=consume(f,bits,mode);
        if (result) *result=seen;
        pthread_mutex_unlock(&lock);
        return 0;
    }
    if (timeout && !*timeout) {
        if (result) *result=f->pattern;
        ++timed_out;
        pthread_mutex_unlock(&lock);
        return ERR(ETIMEDOUT_);
    }
    Waiter w={.bits=bits,.mode=mode};
    pthread_condattr_t ca;
    host_check(pthread_condattr_init(&ca));
    host_check(pthread_condattr_setclock(&ca,WAIT_CLOCK));
    host_check(pthread_cond_init(&w.wake,&ca));
    host_check(pthread_condattr_destroy(&ca));
    Waiter **tail=&f->first;
    while (*tail) tail=&(*tail)->next;
    *tail=&w;
    ++f->inside;
    uint64_t deadline=timeout ? now_ns()+(uint64_t)*timeout*1000 : 0;
    struct timespec end={.tv_sec=(time_t)(deadline/1000000000),.tv_nsec=(long)(deadline%1000000000)};
    int32_t r=0;
    while (!w.ready && !w.deleted) {
        int e=timeout ? pthread_cond_timedwait(&w.wake,&lock,&end) : pthread_cond_wait(&w.wake,&lock);
        if (legacy_wake() && !w.ready && !w.deleted && met(f->pattern,bits,mode)) {
            unlink_waiter(f,&w);
            w.result=consume(f,bits,mode); w.ready=1;
            break;
        }
        if (e==ETIMEDOUT) {
            if (w.ready || w.deleted) break;
            unlink_waiter(f,&w);
            if (result) *result=f->pattern;
            r=ERR(ETIMEDOUT_); ++timed_out;
            break;
        }
        host_check(e);
    }
    if (w.deleted) r=ERR(EACCES_);
    else if (w.ready && result) *result=w.result;
    if (timeout) {
        uint64_t now=now_ns();
        *timeout=r==ERR(ETIMEDOUT_) || now>=deadline ? 0 : (uint32_t)((deadline-now)/1000);
    }
    host_check(pthread_cond_destroy(&w.wake));
    if (!--f->inside && f->deleted) free(f);
    pthread_mutex_unlock(&lock);
    return r;
}
static ABI int32_t flag_poll(uint64_t id,uint64_t bits,uint32_t mode,uint64_t *result) {
    uint32_t none=0;
    int32_t r=wait_flag(id,bits,mode,result,&none);
    return r==ERR(ETIMEDOUT_) ? ERR(EBUSY_) : r;
}
int runtime_eventflag_describe(uint64_t id,char *out,size_t size) {
    pthread_mutex_lock(&lock);
    Flag *f=find(id);
    int n=0;
    if (f) {
        n=snprintf(out,size,"event flag %llu \"%s\" pattern 0x%llx, waiting:",(unsigned long long)id,f->name,
                   (unsigned long long)f->pattern);
        for (Waiter *w=f->first;w && n>0 && (size_t)n<size;w=w->next)
            n+=snprintf(out+n,size-(size_t)n," bits 0x%llx mode 0x%x",(unsigned long long)w->bits,w->mode);
    }
    pthread_mutex_unlock(&lock);
    return f!=NULL;
}
int runtime_eventflag_sleepers(void) {
    int n=0;
    pthread_mutex_lock(&lock);
    for (Flag *f=registry;f;f=f->next) if (!f->name[0]) for (Waiter *w=f->first;w;w=w->next) ++n;
    pthread_mutex_unlock(&lock);
    return n;
}
/* Rollback step R2: flags are not part of the rewound memory. Tells which ones differ from the save. */
void runtime_eventflag_compare(int save) {
    enum { MAX=128 };
    static struct { uint64_t id, pattern; int waiters; } kept[MAX];
    static int count;
    pthread_mutex_lock(&lock);
    if (save) count=0;
    for (Flag *f=registry;f;f=f->next) {
        int waiters=0;
        for (Waiter *w=f->first;w;w=w->next) ++waiters;
        if (save) { if (count<MAX) { kept[count].id=f->id; kept[count].pattern=f->pattern; kept[count++].waiters=waiters; } continue; }
        for (int i=0;i<count;++i)
            if (kept[i].id==f->id && (kept[i].pattern!=f->pattern || kept[i].waiters!=waiters))
                printf("R2: event flag %llu \"%s\" had pattern 0x%llx and %d waiting, now 0x%llx and %d\n",(unsigned long long)f->id,f->name,
                       (unsigned long long)kept[i].pattern,kept[i].waiters,(unsigned long long)f->pattern,waiters);
    }
    pthread_mutex_unlock(&lock);
}
int (*runtime_flag_wait_hook)(uint64_t id);
void (*runtime_flag_woken_hook)(void);
static int32_t noted_wait(uint64_t id,uint64_t bits,uint32_t mode,uint64_t *result,uint32_t *timeout) {
    const uint64_t wait_start=runtime_wait_begin();
    runtime_wait_note("event flag",(uintptr_t)id);
    const int32_t r=wait_flag(id,bits,mode,result,timeout);
    runtime_wait_end("event flag wait",wait_start,"id",(uint32_t)id);
    return r;
}
int32_t runtime_eventflag_wait(uint64_t id,uint64_t bits,uint32_t mode) { return noted_wait(id,bits,mode,NULL,NULL); }
static ABI int32_t flag_wait(uint64_t id,uint64_t bits,uint32_t mode,uint64_t *result,uint32_t *timeout) {
    if (runtime_flag_wait_hook && runtime_flag_wait_hook(id)) return 0;
    const int32_t r=noted_wait(id,bits,mode,result,timeout);
    if (runtime_flag_woken_hook) runtime_flag_woken_hook();
    return r;
}

static const RuntimeExport exports[]={
    {"sceKernelCreateEventFlag",flag_create}, {"sceKernelDeleteEventFlag",flag_delete},
    {"sceKernelSetEventFlag",flag_set}, {"sceKernelClearEventFlag",flag_clear},
    {"sceKernelPollEventFlag",flag_poll}, {"sceKernelWaitEventFlag",flag_wait},
};
uintptr_t runtime_eventflag_resolve(const char *name) {
    return runtime_lookup(exports,sizeof(exports)/sizeof(*exports),name);
}
void runtime_eventflag_report(void) {
    pthread_mutex_lock(&lock);
    printf("Runtime: event flags created=%zu, deleted=%zu, sets=%zu, waits satisfied=%zu (released by a set %zu), timeouts=%zu\n",
           created,removed,sets,satisfied,released_by_set,timed_out);
    pthread_mutex_unlock(&lock);
}
