/* Guest threads on host pthreads. Each guest thread owns a FreeBSD-style TCB
 * (variant II: static TLS below the TCB). The loader rewrites the eboot's
 * `mov rax, fs:[0]` into `mov rax, gs:[0]`, so GS base = guest TCB while glibc
 * keeps FS. Priorities/affinity are recorded, not enforced by a PS4 scheduler.
 * Windows: GS is the TEB and cannot be moved. The guest TCB lives in a TLS slot of the TEB
 * instead, and the loader rewrites the load to `mov rax, gs:[0x1480+8*slot]` (TlsSlots),
 * the same 9-byte instruction with another displacement. */
#define _GNU_SOURCE
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <errno.h>
#include <unistd.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#else
#include <dirent.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/mman.h>
#include <asm/prctl.h>
#endif
#define ERR(n) ((int32_t)(UINT32_C(0x80020000)|(n)))
#define ATTR_MAGIC UINT32_C(0x41545452)
#define STACK_MARGIN (256*1024)
#define MIN_STACK (64*1024)
#define DEFAULT_STACK (1024*1024)
#define DEFAULT_PRIO 700

typedef void *(ABI *GuestEntry)(void *);
typedef struct ThreadAttr {
    uint32_t magic;
    int detached, policy, prio, inherit;
    uint64_t stack, guard, affinity;
    struct ThreadAttr *next;
} ThreadAttr;
typedef struct GuestThread {
    /* Guest-visible TCB is allocated separately; this is the ScePthread handle. */
    uint64_t *tcb;
    unsigned char *tls_block;
    pthread_t host;
    GuestEntry entry;
    void *argument, *result;
    ThreadAttr attr;
    char name[32];
    int detached, finished, joined, host_owned;
    int held, dropped;          /* runtime_threads_hold: waits before its first game instruction; thrown away unrun */
    uint64_t born;              /* creation number (runtime_threads_born), set before the thread is published */
    uintptr_t stack_top;        /* the thread's game code runs below this address */
    /* SPARTAN_HANG_REPORT: the blocking call in progress (runtime_wait_note). */
    const char *volatile wait_what;
    volatile uintptr_t wait_object;
    volatile uint64_t wait_since;
    uint64_t hang_reported;
#ifdef _WIN32
    spartanport_jmp_buf exit_jump; /* no SEH unwinding through guest frames */
#else
    jmp_buf exit_jump;
#endif
    struct GuestThread *next;
} GuestThread;

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static ThreadAttr *attributes;
static GuestThread *threads;
static _Thread_local GuestThread *current;

static int slow_wait_ms(void) {
    static int threshold_ms=-1;
    if (threshold_ms<0) { const char *e=getenv("SPARTAN_SLOW_WAITS"); threshold_ms=e ? atoi(e) : 0; }
    return threshold_ms;
}
static int hang_seconds(void) {
    static int v=-1;
    if (v<0) { const char *e=getenv("SPARTAN_HANG_REPORT"); v=e ? atoi(e) : 0; }
    return v;
}
uint64_t runtime_wait_begin(void) {
    if (slow_wait_ms()<=0 && hang_seconds()<=0) return 0;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000000000ull+(uint64_t)t.tv_nsec;
}
void runtime_wait_note(const char *what,uintptr_t object) {
    if (hang_seconds()<=0 || !current) return;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    current->wait_object=object;
    current->wait_since=(uint64_t)t.tv_sec*1000000000ull+(uint64_t)t.tv_nsec;
    __atomic_store_n(&current->wait_what,what,__ATOMIC_RELEASE);
}
void runtime_wait_end(const char *what,uint64_t start,const char *detail,long long arg) {
    if (!start) return;
    if (current) __atomic_store_n(&current->wait_what,NULL,__ATOMIC_RELEASE);
    if (slow_wait_ms()<=0) return;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    const uint64_t ns=(uint64_t)t.tv_sec*1000000000ull+(uint64_t)t.tv_nsec-start;
    if (ns<(uint64_t)slow_wait_ms()*1000000ull) return;
    static unsigned logged;
    if (__atomic_fetch_add(&logged,1,__ATOMIC_RELAXED)>=4000) return;
    /* Callers read errno after this (a failed read returns -errno); a failed log write must not
     * change it. */
    const int saved_errno=errno;
    fprintf(stderr,"Slow wait: %s %.1f ms, thread '%s' %s %lld\n",what,ns/1e6,
            current ? current->name : "host",detail ? detail : "",arg);
    errno=saved_errno;
}
static _Thread_local int32_t guest_errno;
static const unsigned char *tls_template;
static uint64_t tls_filesz, tls_memsz, tls_align=16;
static size_t created, joined_count, exited;

void runtime_set_main_tls(const void *data,uint64_t filesz,uint64_t memsz,uint64_t align) {
    tls_template=data; tls_filesz=filesz; tls_memsz=memsz; tls_align=align ? align : 16;
}
static void set_host_name(const char *name);
static uint64_t tls_offset(void) { return (tls_memsz+tls_align-1)&~(tls_align-1); }
#ifdef _WIN32
/* TEB TlsSlots[64] start at gs:0x1480; slots 64+ live elsewhere and cannot be used. */
static DWORD tls_slot=TLS_OUT_OF_INDEXES;
uint32_t runtime_thread_tcb_offset(void) {
    if (tls_slot==TLS_OUT_OF_INDEXES) {
        tls_slot=TlsAlloc();
        if (tls_slot>=64) { fprintf(stderr,"STOP: no TEB TLS slot below 64 (got %lu)\n",tls_slot); exit(21); }
    }
    return 0x1480+8*(uint32_t)tls_slot;
}
static void set_gs(void *base) {
    runtime_thread_tcb_offset();
    if (!TlsSetValue(tls_slot,base)) { fprintf(stderr,"STOP: TlsSetValue failed (%lu)\n",GetLastError()); exit(21); }
}
#else
static void set_gs(void *base) {
    if (syscall(SYS_arch_prctl,ARCH_SET_GS,(unsigned long)base)) { perror("STOP: arch_prctl(ARCH_SET_GS)"); exit(21); }
}
#endif
/* Build TCB/static TLS for the calling host thread and point GS at it. */
static void attach(GuestThread *t) {
    uint64_t offset=tls_offset();
    size_t total=offset+256;
    unsigned char *block=runtime_low_alloc(total);
    if (!block) { fputs("Cannot allocate guest TLS\n",stderr); exit(1); }
    memset(block,0,total);
    if (tls_filesz) memcpy(block,tls_template,tls_filesz);
    uint64_t *tcb=(uint64_t *)(block+offset);
    static uint64_t dtv[3];
    tcb[0]=(uint64_t)(uintptr_t)tcb;         /* tcb_self */
    tcb[1]=(uint64_t)(uintptr_t)dtv;         /* tcb_dtv (static module only) */
    tcb[2]=(uint64_t)(uintptr_t)t;           /* tcb_thread */
    t->tls_block=block; t->tcb=tcb;
    set_gs(tcb);
    current=t;
}
static GuestThread *new_thread(void) {
    GuestThread *t=runtime_low_alloc(sizeof(*t));
    if (!t) return NULL;
    t->attr=(ThreadAttr){.magic=ATTR_MAGIC,.policy=1,.prio=DEFAULT_PRIO,.stack=DEFAULT_STACK,.affinity=0x7f};
    return t;
}
static uint64_t born_count;
/* Online rollback (runtime_r2.c): what a thread does from a fight frame that is undone later stays done (rb-run76: with
 * the wait below, the trophy thread's work outside the game's memory - our trophy record, its thread record - still
 * did not match the memory put back, and the main thread read a null list at 0x954368). So, as rollback games do with
 * anything that leaves the fight, a thread the game thread starts while frames may still be undone waits before its
 * first game instruction until its frame is final (runtime_threads_release). A rewind past its birth throws it away
 * unrun (runtime_threads_drop) and the replay starts it again. After hold_ms it runs anyway: a game thread that waits
 * for it can never hang (the wait below then covers a rewind). */
static pthread_cond_t gate=PTHREAD_COND_INITIALIZER;
static int hold_on, hold_ms;
static pthread_t hold_by;
static struct { uint64_t held, released, dropped, late; } gate_count;
static void publish(GuestThread *t) {
    pthread_mutex_lock(&lock);
    t->born=++born_count; t->next=threads; threads=t;
    t->held=hold_on && pthread_equal(pthread_self(),hold_by);
    gate_count.held+=t->held;
    pthread_mutex_unlock(&lock);
}
void runtime_threads_hold(int on, int max_ms) {
    pthread_mutex_lock(&lock);
    if (on && !hold_on) { hold_by=pthread_self(); hold_ms=max_ms>0 ? max_ms : 1; }
    hold_on=on;
    if (!on) {
        for (GuestThread *t=threads;t;t=t->next) if (t->held) { t->held=0; ++gate_count.released; }
        pthread_cond_broadcast(&gate);
    }
    pthread_mutex_unlock(&lock);
}
int runtime_threads_release(uint64_t upto) {
    int n=0;
    pthread_mutex_lock(&lock);
    for (GuestThread *t=threads;t;t=t->next) if (t->held && t->born<=upto) { t->held=0; ++n; }
    gate_count.released+=(uint64_t)n;
    if (n) pthread_cond_broadcast(&gate);
    pthread_mutex_unlock(&lock);
    return n;
}
int runtime_threads_drop(uint64_t since, char *names, size_t size) {
    int n=0; size_t used=0;
    if (names && size) names[0]=0;
    pthread_mutex_lock(&lock);
    for (GuestThread *t=threads;t && t->born>since;t=t->next) {
        if (!t->held) continue;
        t->held=0; t->dropped=1; ++n;
        /* The game's handle went back with its memory: nobody joins it. Only the game thread's own threads are held, and
         * this runs on that thread, so its create() has returned and t->host is set. */
        if (!t->detached && pthread_equal(pthread_self(),hold_by)) { t->detached=1; pthread_detach(t->host); }
        if (names && used+strlen(t->name)+3<size) used+=(size_t)snprintf(names+used,size-used,"%s'%s'",used ? ", " : "",t->name);
    }
    gate_count.dropped+=(uint64_t)n;
    if (n) pthread_cond_broadcast(&gate);
    pthread_mutex_unlock(&lock);
    return n;
}
void runtime_threads_gate_counts(uint64_t out[4]) {
    pthread_mutex_lock(&lock);
    out[0]=gate_count.held; out[1]=gate_count.released; out[2]=gate_count.dropped; out[3]=gate_count.late;
    pthread_mutex_unlock(&lock);
}
/* In the new thread, before anything else: 0 when a rewind threw it away. */
static int gate_wait(GuestThread *t) {
    pthread_mutex_lock(&lock);
    if (!t->held && !t->dropped) { pthread_mutex_unlock(&lock); return 1; }
    struct timespec until; clock_gettime(CLOCK_REALTIME,&until);
    const int ms=hold_ms>0 ? hold_ms : 1;
    until.tv_sec+=ms/1000; until.tv_nsec+=(long)(ms%1000)*1000000L;
    if (until.tv_nsec>=1000000000L) { ++until.tv_sec; until.tv_nsec-=1000000000L; }
    int late=0;
    while (t->held && !t->dropped)
        if (pthread_cond_timedwait(&gate,&lock,&until)==ETIMEDOUT) {
            if (t->held && !t->dropped) { t->held=0; late=1; ++gate_count.late; }
            break;
        }
    const int dropped=t->dropped;
    if (dropped) { t->finished=1; ++exited; }
    static int told;
    const int say=late && told++<20;
    pthread_mutex_unlock(&lock);
    if (say) {
        printf("Runtime: '%s' waited %d ms for its fight frame to be final and runs anyway\n",t->name,ms);
        fflush(stdout);
    }
    return !dropped;
}
/* Online rewinds (runtime_r2.c fast_rewind): a thread the game started after a save and that still runs when the
 * game's memory goes back to that save would carry on with blocks the rewind has just freed again. rb-run68: the
 * game's TrophyUnlockThread (Sony's NP Toolkit, one per trophy request) was running across a rewind, and its later
 * free was "A heap error is detected" and the game stopped. Such threads are short, so the rewind waits for them. */
uint64_t runtime_threads_born(void) {
    pthread_mutex_lock(&lock); const uint64_t n=born_count; pthread_mutex_unlock(&lock);
    return n;
}
/* Waits up to max_ms for every guest thread created after number `since` to finish; returns how many still run (their
 * names in `names`). The list is newest first, so the scan stops at the first older thread. */
int runtime_threads_wait_born(uint64_t since, int max_ms, char *names, size_t size) {
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC,&t0);
    for (;;) {
        int running=0; size_t used=0;
        if (names && size) names[0]=0;
        pthread_mutex_lock(&lock);
        for (GuestThread *t=threads;t && t->born>since;t=t->next) {
            if (t->finished || t->host_owned || t==current || t->held || t->dropped) continue;  /* held: no game code yet */
            ++running;
            if (names && used+strlen(t->name)+3<size) used+=(size_t)snprintf(names+used,size-used,"%s'%s'",used ? ", " : "",t->name);
        }
        pthread_mutex_unlock(&lock);
        if (!running) return 0;
        struct timespec now; clock_gettime(CLOCK_MONOTONIC,&now);
        if ((now.tv_sec-t0.tv_sec)*1000.0+(now.tv_nsec-t0.tv_nsec)/1e6>=max_ms) return running;
        const struct timespec pause={0,200000};
        nanosleep(&pause,NULL);
    }
}
/* Host threads that call into guest code without being created by the guest
 * (the main thread, test threads) get a record on first use. */
const char *runtime_thread_current_name(void) { return current ? current->name : "host"; }
/* The calling thread's guest thread-local variables (without the control block behind them). */
void *runtime_thread_tls(uint64_t *size) { *size=current ? tls_offset() : 0; return current ? current->tls_block : NULL; }
const void *runtime_thread_current_handle(void) { return current; }
const char *runtime_thread_name_of(const void *handle) {
    const char *name=NULL;
    pthread_mutex_lock(&lock);
    for (GuestThread *t=threads;t;t=t->next) if (t==handle) { name=t->name; break; }
    pthread_mutex_unlock(&lock);
    return name;
}

/* ---- thread reports (SPARTAN_HANG_REPORT, SPARTAN_THREAD_REPORT_TRIGGER) ---- */
static struct { uintptr_t start, end; uint64_t offset; } guest_code[16];
static int guest_code_count;
static uintptr_t guest_image;
void runtime_set_guest_code(const unsigned char *image,uint64_t offset,uint64_t size) {
    guest_image=(uintptr_t)image;
    if (guest_code_count<16) {
        guest_code[guest_code_count].start=(uintptr_t)image+offset;
        guest_code[guest_code_count].end=(uintptr_t)image+offset+size;
        ++guest_code_count;
    }
}
static int guest_code_at(uint64_t value) {
    for (int i=0;i<guest_code_count;++i) if (value>=guest_code[i].start && value<guest_code[i].end) return 1;
    return 0;
}
uint32_t runtime_guest_code_offset(uint64_t value) { return guest_code_at(value) ? (uint32_t)(value-guest_image) : 0; }
/* ---- rollback step R2 (src/runtime_r2.c): the game's sleeping threads ----
 * A sleeping drawing thread holds pointers into the memory a rewind puts back: the particle threads
 * wait with a list on their stack whose first node is in a heap. So such a thread goes back with the
 * memory: its stack from the waiting game function up, the registers that function gets back after the
 * wait, and its thread-local variables. It must sleep at the same place as when it was saved.
 * Sound threads keep running and are left out, as their memory is. Windows only. */
#ifdef _WIN32
int runtime_threads_verbose;
enum { PARK_THREADS=128, PARK_STACK=256*1024, PARK_REGS=6 };
typedef struct {
    GuestThread *thread;        /* NULL: not saved */
    uint64_t rip, rsp, regs[PARK_REGS];
    size_t size;
    unsigned char *stack, *tls;
} Parked;
static Parked parked_slots[UNDO_SAVES+1][PARK_THREADS];    /* one snapshot per saved frame */
static int park_counts[UNDO_SAVES+1];
static int park_left_out(const GuestThread *t) {
    return t->finished || t->host_owned || t==current || !t->stack_top || t->held || t->dropped ||
           !strncmp(t->name,"CRI",3) || !strncmp(t->name,"Cri",3) || !strncmp(t->name,"numm VSync",10) ||
           !strncmp(t->name,"nusc",4) || !strcmp(t->name,"AudioOut");
}
/* Where the suspended thread's game code continues after the wait, and where the registers it gets
 * back then are kept (NULL: still in the processor). 0: it runs game code, or cannot be followed. */
static int park_find(const GuestThread *t, HANDLE h, CONTEXT *c, CONTEXT *u, uint64_t *regs[PARK_REGS]) {
    memset(c,0,sizeof(*c)); c->ContextFlags=CONTEXT_FULL;
    if (!GetThreadContext(h,c) || guest_code_at(c->Rip)) return 0;
    *u=*c;
    KNONVOLATILE_CONTEXT_POINTERS kept; memset(&kept,0,sizeof(kept));
    for (int depth=0;depth<64;++depth) {
        DWORD64 base=0, frame=0; void *data=NULL;
        if (u->Rsp>=t->stack_top) return 0;
        PRUNTIME_FUNCTION f=RtlLookupFunctionEntry(u->Rip,&base,NULL);
        if (f) RtlVirtualUnwind(UNW_FLAG_NHANDLER,base,u->Rip,f,u,&data,&frame,&kept);
        else { memcpy(&u->Rip,(const void *)(uintptr_t)u->Rsp,8); u->Rsp+=8; }
        if (guest_code_at(u->Rip)) {
            uint64_t *where[PARK_REGS]; static const int number[PARK_REGS]={3,5,12,13,14,15}; /* rbx rbp r12-r15 */
            for (int r=0;r<PARK_REGS;++r) where[r]=(uint64_t *)kept.IntegerContext[number[r]];
            memcpy(regs,where,sizeof(where));
            return u->Rsp<t->stack_top;
        }
    }
    return 0;
}
static void park_regs(CONTEXT *c, DWORD64 *out[PARK_REGS]) {
    DWORD64 *r[PARK_REGS]={&c->Rbx,&c->Rbp,&c->R12,&c->R13,&c->R14,&c->R15};
    memcpy(out,r,sizeof(r));
}
/* Nothing below may allocate or print while a thread is suspended: it could hold that lock. */
int runtime_threads_save(int slot) {
    GuestThread *list[PARK_THREADS]; int n=0, saved=0;
    Parked *parked=parked_slots[slot];
    static int told;
    pthread_mutex_lock(&lock);
    for (GuestThread *t=threads;t && n<PARK_THREADS;t=t->next) if (!park_left_out(t)) list[n++]=t;
    pthread_mutex_unlock(&lock);
    park_counts[slot]=n;
    for (int i=0;i<n;++i) {
        Parked *p=&parked[i];
        if (!p->stack) p->stack=malloc(PARK_STACK);
        if (!p->tls) p->tls=malloc(tls_offset()+1);
        p->thread=NULL;
        HANDLE h=pthread_gethandle(list[i]->host);
        if (!p->stack || !p->tls || !h || SuspendThread(h)==(DWORD)-1) continue;
        CONTEXT c, u; uint64_t *kept[PARK_REGS]; DWORD64 *regs[PARK_REGS];
        if (park_find(list[i],h,&c,&u,kept) && list[i]->stack_top-u.Rsp<=PARK_STACK) {
            park_regs(&u,regs);
            for (int r=0;r<PARK_REGS;++r) p->regs[r]=*regs[r];
            p->rip=u.Rip; p->rsp=u.Rsp; p->size=list[i]->stack_top-u.Rsp;
            memcpy(p->stack,(const void *)(uintptr_t)u.Rsp,p->size);
            memcpy(p->tls,list[i]->tls_block,tls_offset());
            p->thread=list[i]; ++saved;
        }
        ResumeThread(h);
        if (!p->thread && told++<40) printf("R2: thread '%s' is not asleep, not saved\n",list[i]->name);
    }
    return saved;
}
/* Returns the threads that were changed; *lost gets those that sleep elsewhere now (left alone). */
int runtime_threads_restore(int slot, int *lost) {
    int changed=0; *lost=0;
    for (int i=0;i<park_counts[slot];++i) {
        const Parked *p=&parked_slots[slot][i]; GuestThread *t=p->thread;
        if (!t || t->finished) continue;
        HANDLE h=pthread_gethandle(t->host);
        if (!h || SuspendThread(h)==(DWORD)-1) continue;
        CONTEXT c, u; uint64_t *kept[PARK_REGS]; DWORD64 *now[PARK_REGS], *cpu[PARK_REGS];
        uint64_t at=0;
        int stack=0, tls=0, registers=0, in_cpu=0, failed=0;
        const int found=park_find(t,h,&c,&u,kept), same=found && u.Rip==p->rip && u.Rsp==p->rsp;
        if (found) at=u.Rip;
        if (same) {
            park_regs(&u,now); park_regs(&c,cpu);
            stack=memcmp((const void *)(uintptr_t)p->rsp,p->stack,p->size)!=0;
            tls=memcmp(t->tls_block,p->tls,tls_offset())!=0;
            for (int r=0;r<PARK_REGS;++r) {
                if (*now[r]==p->regs[r]) continue;
                ++registers;
                if (kept[r]) *kept[r]=p->regs[r]; else { *cpu[r]=p->regs[r]; in_cpu=1; }
            }
            if (stack) memcpy((void *)(uintptr_t)p->rsp,p->stack,p->size);
            if (tls) memcpy(t->tls_block,p->tls,tls_offset());
            if (in_cpu) failed=!SetThreadContext(h,&c);
        }
        ResumeThread(h);
        if (!same) {
            ++*lost;
            printf("R2: thread '%s' slept at 0x%x, now at 0x%x: left alone\n",t->name,runtime_guest_code_offset(p->rip),runtime_guest_code_offset(at));
        } else if (stack || tls || registers) {
            ++changed;
            if (runtime_threads_verbose || failed) printf("R2: thread '%s' put back (asleep at 0x%x:%s%s%s%s)\n",t->name,runtime_guest_code_offset(p->rip),
                   stack ? " stack" : "",tls ? " variables" : "",registers ? " registers" : "",failed ? ", FAILED" : "");
        }
    }
    return changed;
}
#else
int runtime_threads_verbose;
int runtime_threads_save(int slot) { (void)slot; return 0; }
int runtime_threads_restore(int slot, int *lost) { (void)slot; *lost=0; return 0; }
#endif

static uint64_t mono_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000000000ull+(uint64_t)t.tv_nsec;
}
static void describe_wait(const char *what,uintptr_t object,char *out,size_t size) {
    if (!strcmp(what,"event flag")) { if (runtime_eventflag_describe(object,out,size)) return; }
    else if (!strcmp(what,"mutex lock")) { if (runtime_mutex_describe(object,out,size)) return; }
    else if (!strcmp(what,"thread join")) {
        const char *name=runtime_thread_name_of((const void *)object);
        const GuestThread *target=(const GuestThread *)object;
        snprintf(out,size,"thread '%s'%s",name ? name : "?",name && target->finished ? " (finished)" : "");
        return;
    }
    snprintf(out,size,"0x%llx",(unsigned long long)object);
}
/* The guest code addresses on a thread's stack, innermost first: the current instruction, then
 * return addresses (a scan of the stack words, so some may be stale). Windows only. */
static void sample_stack(GuestThread *t,char *out,size_t size) {
    out[0]=0;
#ifdef _WIN32
    HANDLE h=pthread_gethandle(t->host);
    if (!h || SuspendThread(h)==(DWORD)-1) { snprintf(out,size,"(cannot suspend)"); return; }
    CONTEXT c; memset(&c,0,sizeof(c)); c.ContextFlags=CONTEXT_CONTROL;
    int ok=GetThreadContext(h,&c);
    static uint64_t words[4096];
    SIZE_T got=0;
    if (ok) ReadProcessMemory(GetCurrentProcess(),(const void *)(uintptr_t)c.Rsp,words,sizeof(words),&got);
    ResumeThread(h);
    if (!ok) { snprintf(out,size,"(no context)"); return; }
    int n=snprintf(out,size,"rip %s0x%llx", guest_code_at(c.Rip) ? "guest " : "host ",
                   (unsigned long long)(guest_code_at(c.Rip) ? c.Rip-guest_image : c.Rip));
    int found=0;
    for (size_t i=0;i<got/8 && found<14 && n>0 && (size_t)n<size;++i) {
        if (!guest_code_at(words[i])) continue;
        n+=snprintf(out+n,size-(size_t)n," <- 0x%llx",(unsigned long long)(words[i]-guest_image));
        ++found;
    }
    /* Text the stack points to (file names being loaded): printable, 6+ characters, with a '/' or '.'. */
    int strings=0;
    for (size_t i=0;i<got/8 && strings<6 && n>0 && (size_t)n<size;++i) {
        if (words[i]<0x10000 || (words[i]&0xffff000000000000ull)) continue;
        char text[96]; SIZE_T read=0;
        if (!ReadProcessMemory(GetCurrentProcess(),(const void *)(uintptr_t)words[i],text,sizeof(text)-1,&read) || read<8) continue;
        text[read]=0;
        size_t len=0; int mark=0;
        while (len<read && text[len]>=0x20 && text[len]<0x7f) { if (text[len]=='/' || text[len]=='.') mark=1; ++len; }
        if (len<6 || len>=read || text[len]!=0 || !mark) continue;
        int duplicate=0;
        for (size_t j=0;j<i;++j) if (words[j]==words[i]) { duplicate=1; break; }
        if (duplicate) continue;
        n+=snprintf(out+n,size-(size_t)n,"%s\"%s\"",strings ? ", " : "\n      text: ",text);
        ++strings;
    }
#else
    (void)t; snprintf(out,size,"(stack samples need Windows)");
#endif
}
static void thread_report(int stuck_only_seconds) {
    enum { MAX=512 };
    static GuestThread *list[MAX];
    int count=0;
    pthread_mutex_lock(&lock);
    /* Guest threads, and the game's main thread (host-owned, but it runs the game's main loop). */
    for (GuestThread *t=threads;t && count<MAX;t=t->next)
        if (!t->finished && (!t->host_owned || !strcmp(t->name,"main"))) list[count++]=t;
    pthread_mutex_unlock(&lock);
    const uint64_t now=mono_ns();
    printf("Thread report: %d live guest threads%s\n",count,stuck_only_seconds ? "; stacks of the stuck ones" : "");
    for (int i=0;i<count;++i) {
        GuestThread *t=list[i];
        const char *what=__atomic_load_n(&t->wait_what,__ATOMIC_ACQUIRE);
        char wait[256]="running or in an untracked call (sleep, poll)", obj[192];
        double seconds=0;
        if (what) {
            const uint64_t since=t->wait_since;
            seconds=now>since ? (now-since)/1e9 : 0;
            describe_wait(what,t->wait_object,obj,sizeof(obj));
            snprintf(wait,sizeof(wait),"%s %.1f s on %s",what,seconds,obj);
        }
        int stuck=what && seconds>=stuck_only_seconds;
        char stack[1024]="";
        if (!stuck_only_seconds || stuck) sample_stack(t,stack,sizeof(stack));
        printf("  %-28.28s %s%s%s\n",t->name,wait,stack[0] ? "\n      " : "",stack);
    }
    fflush(stdout);
}
/* Stall reports: when the game hands over no new frame for SPARTAN_STALL_REPORT seconds (default
 * 20, 0 off), the full thread report is printed once, so a hang leaves a record of where every
 * thread is without any switch set. A screen that keeps drawing (a loading animation) is not seen. */
static unsigned long long (*frames_shown)(void);
static int stall_seconds(void) {
    static int v=-1;
    if (v<0) { const char *e=getenv("SPARTAN_STALL_REPORT"); v=e ? atoi(e) : 20; }
    return v;
}
void runtime_hang_monitor_frames(unsigned long long (*count)(void)) { frames_shown=count; }
static void stall_check(void) {
    static unsigned long long last;
    static uint64_t since;
    static int reported;
    if (!frames_shown || stall_seconds()<=0) return;
    const unsigned long long frames=frames_shown();
    const uint64_t now=mono_ns();
    if (!since || frames!=last) {
        if (reported) {
            printf("Stall over: frames again after %.0f s\n",(now-since)/1e9);
            fflush(stdout);
        }
        last=frames; since=now; reported=0;
        return;
    }
    if (reported || now-since<(uint64_t)stall_seconds()*1000000000ull) return;
    reported=1;
    printf("Stall report: no new frame for %d s (frames so far: %llu)\n",stall_seconds(),frames);
    thread_report(0);
}
static void *hang_monitor(void *arg) {
    (void)arg;
    const char *trigger=getenv("SPARTAN_THREAD_REPORT_TRIGGER");
    for (;;) {
        struct timespec pause={1,0};
        nanosleep(&pause,NULL);
        if (trigger && *trigger && !remove(trigger)) thread_report(0);
        stall_check();
        const int seconds=hang_seconds();
        if (seconds<=0) continue;
        const uint64_t now=mono_ns();
        int fresh=0;
        pthread_mutex_lock(&lock);
        for (GuestThread *t=threads;t;t=t->next) {
            if (t->finished || !__atomic_load_n(&t->wait_what,__ATOMIC_ACQUIRE)) continue;
            uint64_t since=t->wait_since;
            if (now-since>=(uint64_t)seconds*1000000000ull && t->hang_reported!=since) { t->hang_reported=since; fresh=1; }
        }
        pthread_mutex_unlock(&lock);
        if (fresh) { printf("Hang report: a guest thread has been blocked for %d s or more\n",seconds); thread_report(seconds); }
    }
    return NULL;
}
void runtime_hang_monitor_start(void) {
    const char *trigger=getenv("SPARTAN_THREAD_REPORT_TRIGGER");
    const int stalls=frames_shown && stall_seconds()>0;
    if (hang_seconds()<=0 && !(trigger && *trigger) && !stalls) return;
    pthread_t thread;
    if (!pthread_create(&thread,NULL,hang_monitor,NULL)) pthread_detach(thread);
    printf("Runtime: thread reports on (SPARTAN_HANG_REPORT=%d s%s%s)\n",hang_seconds(),trigger && *trigger ? ", trigger file" : "",
           stalls ? ", stall report" : "");
}
GuestThread *runtime_thread_current(void) {
    if (current) return current;
    GuestThread *t=new_thread();
    if (!t) { fputs("Cannot allocate guest thread\n",stderr); exit(1); }
    t->host=pthread_self(); t->host_owned=1;
    snprintf(t->name,sizeof(t->name),"host");
    attach(t); publish(t);
    return t;
}
/* Host threads that call guest code (HLE decoders invoking guest callbacks) need
 * a TCB/TLS like guest threads; the record lives until process exit. */
void runtime_thread_attach_host(const char *name) {
    GuestThread *t=runtime_thread_current();
    snprintf(t->name,sizeof(t->name),"%s",name ? name : "host");
}
void runtime_thread_attach_main(void) {
    GuestThread *t=runtime_thread_current();
    snprintf(t->name,sizeof(t->name),"main");
    set_host_name(t->name);
}
/* Records are never removed (games create threads again during every load), so a found
 * thread moves to the front: the threads the game asks about (priorities, affinity) are not
 * behind every finished one (from Awakenchan 0.9.34 beta 9.9). SPARTAN_THREAD_FRONT=0: the list
 * keeps its order, as before. */
static GuestThread *find_thread(void *handle) {
    static int front=-1;
    if (front<0) { const char *e=getenv("SPARTAN_THREAD_FRONT"); front=!(e && e[0]=='0'); }
    GuestThread *found=NULL;
    pthread_mutex_lock(&lock);
    GuestThread **link=&threads;
    for (GuestThread *t=threads;t;link=&t->next,t=t->next) {
        if (t!=handle) continue;
        found=t;
        if (front && link!=&threads) { *link=t->next; t->next=threads; threads=t; }
        break;
    }
    pthread_mutex_unlock(&lock);
    return found;
}
static ThreadAttr *find_attr(ThreadAttr **slot) {
    if (!slot || !*slot) return NULL;
    ThreadAttr *found=NULL;
    pthread_mutex_lock(&lock);
    for (ThreadAttr *a=attributes;a;a=a->next) if (a==*slot && a->magic==ATTR_MAGIC) { found=a; break; }
    pthread_mutex_unlock(&lock);
    return found;
}

static ABI void *thread_self(void) { return runtime_thread_current(); }
static ABI int32_t *guest_error(void) { return &guest_errno; }
int32_t *runtime_errno(void) { return &guest_errno; }

static ABI int32_t attr_init(ThreadAttr **out) {
    if (!out) return ERR(22);
    ThreadAttr *a=runtime_low_alloc(sizeof(*a));
    if (!a) return ERR(12);
    *a=(ThreadAttr){.magic=ATTR_MAGIC,.policy=1,.prio=DEFAULT_PRIO,.inherit=4,.stack=DEFAULT_STACK,.guard=4096,.affinity=0x7f};
    pthread_mutex_lock(&lock); a->next=attributes; attributes=a; pthread_mutex_unlock(&lock);
    *out=a; return 0;
}
static ABI int32_t attr_destroy(ThreadAttr **slot) {
    ThreadAttr *a=find_attr(slot);
    if (!a) return ERR(22);
    pthread_mutex_lock(&lock);
    ThreadAttr **link=&attributes;
    while (*link!=a) link=&(*link)->next;
    *link=a->next; a->magic=0;
    pthread_mutex_unlock(&lock);
    runtime_low_free(a); *slot=NULL; return 0;
}
static ABI int32_t attr_get(void *thread,ThreadAttr **out) {
    ThreadAttr *a=find_attr(out);
    if (!a || !thread) return ERR(22);
    GuestThread *t=find_thread(thread);
    if (!t) return ERR(3);
    ThreadAttr *next=a->next;
    *a=t->attr; a->magic=ATTR_MAGIC; a->next=next;
    a->detached=t->detached;
    return 0;
}
static ABI int32_t attr_set_stack(ThreadAttr **slot,uint64_t size) {
    ThreadAttr *a=find_attr(slot);
    if (!a || size<16384) return ERR(22);
    a->stack=size; return 0;
}
static ABI int32_t attr_get_stack(ThreadAttr **slot,uint64_t *size) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !size) return ERR(22);
    *size=a->stack; return 0;
}
static ABI int32_t attr_set_detach(ThreadAttr **slot,int state) {
    ThreadAttr *a=find_attr(slot);
    if (!a || (state!=0 && state!=1)) return ERR(22);
    a->detached=state; return 0;
}
static ABI int32_t attr_get_detach(ThreadAttr **slot,int *state) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !state) return ERR(22);
    *state=a->detached; return 0;
}
static ABI int32_t attr_set_policy(ThreadAttr **slot,int policy) {
    ThreadAttr *a=find_attr(slot);
    if (!a || policy<1 || policy>3) return ERR(22);
    a->policy=policy; return 0;
}
static ABI int32_t attr_set_inherit(ThreadAttr **slot,int inherit) {
    ThreadAttr *a=find_attr(slot);
    if (!a || (inherit!=0 && inherit!=4)) return ERR(22);
    a->inherit=inherit; return 0;
}
static ABI int32_t attr_set_param(ThreadAttr **slot,const int *param) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !param) return ERR(22);
    a->prio=*param; return 0;
}
static ABI int32_t attr_get_param(ThreadAttr **slot,int *param) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !param) return ERR(22);
    *param=a->prio; return 0;
}
static ABI int32_t attr_set_affinity(ThreadAttr **slot,uint64_t mask) {
    ThreadAttr *a=find_attr(slot);
    if (!a) return ERR(22);
    a->affinity=mask; return 0;
}
static ABI int32_t attr_affinity(ThreadAttr **slot,uint64_t *mask) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !mask) return ERR(22);
    *mask=a->affinity; return 0;
}
static ABI int32_t attr_set_guard(ThreadAttr **slot,uint64_t size) {
    ThreadAttr *a=find_attr(slot);
    if (!a) return ERR(22);
    a->guard=size; return 0;
}

/* Linux thread names hold 15 characters; longer ones would be rejected. */
static void set_host_name(const char *name) {
    char host[16]={0};
    memcpy(host,name,strnlen(name,sizeof(host)-1));
    pthread_setname_np(pthread_self(),host);
#ifdef _WIN32
    /* winpthreads only names the thread for an attached debugger; the CPU report reads this. */
    wchar_t wide[32];
    if (MultiByteToWideChar(CP_UTF8,0,name,-1,wide,32)) SetThreadDescription(GetCurrentThread(),wide);
#endif
}
/* The game's job workers take their queue with a bare spinlock (0x5a57f0: lock cmpxchg, no pause
 * or yield). On a 4-thread host the holder gets preempted and the others spin whole quanta,
 * starving the GPU command processor (#209: GPU 17% -> 72% with the workers below normal).
 * The game's own scePthreadSetprio (it raises them to 256) stays recorded only.
 * Threads the game creates with a high PS4 priority (below 400: brbDriver, the sound driver at 306,
 * and Fios I/O) run above normal, or the audio output starves on 4 threads (48 ms gaps). */
enum { HIGH_GUEST_PRIO = 400 };
static void set_host_priority(const char *name,int guest_prio) {
    int lower=!strncmp(name,"WorkerThread",12);
    if (!lower && guest_prio>=HIGH_GUEST_PRIO) return;
#ifdef _WIN32
    if (!SetThreadPriority(GetCurrentThread(),lower ? THREAD_PRIORITY_BELOW_NORMAL : THREAD_PRIORITY_ABOVE_NORMAL))
        printf("Runtime: cannot change the priority of '%s' (%lu)\n",name,GetLastError());
#else
    /* Raising needs CAP_SYS_NICE; without it the thread keeps the normal priority. */
    if (setpriority(PRIO_PROCESS,(id_t)syscall(SYS_gettid),lower ? 5 : -5) && lower)
        printf("Runtime: cannot change the priority of '%s' (%d)\n",name,errno);
#endif
}
#ifdef _WIN32
#define exit_setjmp(t) spartanport_setjmp((t)->exit_jump)
#define exit_longjmp(t) spartanport_longjmp((t)->exit_jump,1)
#else
#define exit_setjmp(t) setjmp((t)->exit_jump)
#define exit_longjmp(t) longjmp((t)->exit_jump,1)
#endif
/* The PS4 runs its threads with flush-to-zero and denormals-are-zero set in MXCSR, and the x87
 * control word Linux also uses; a Linux or Windows thread starts with both flags clear (MXCSR
 * 0x1f80). Game code gets different results with them clear (very small values stay as denormals
 * instead of becoming 0, and a physics step can drift or blow up from there) and runs slower on
 * denormals. The values are the ones dumped from real hardware, as in shadPS4 (shadPS4#3568,
 * StevenMiller123, found by red-prig): set on the game's main thread before its first code, and
 * on each thread it creates. */
void runtime_orbis_fpu(void) {
#if defined(__x86_64__)
    const uint32_t mxcsr=0x9fc0;
    const uint16_t fpucw=0x037f;
    __asm__ volatile("ldmxcsr %0" : : "m"(mxcsr));
    __asm__ volatile("fldcw %0" : : "m"(fpucw));
#endif
}
static void *host_start(void *p) {
    GuestThread *t=p;
    if (!gate_wait(t)) return NULL;     /* thrown away by an online rewind before it ran (runtime_threads_hold) */
    t->stack_top=(uintptr_t)&p;
    runtime_orbis_fpu();
    attach(t);
    set_host_name(t->name);
    set_host_priority(t->name,t->attr.prio);
    if (!exit_setjmp(t)) t->result=t->entry(t->argument);
    runtime_thread_keys_cleanup();
    pthread_mutex_lock(&lock); t->finished=1; ++exited; pthread_mutex_unlock(&lock);
    return t->result;
}
/* SPARTAN_TEST_CREATE_DELAY=<thread name>:<ms> (tests only): the creating thread waits that long
 * after creating a thread of that name, before it goes back to the game. With "Toolkit::NP:500" the
 * network helper fails and signals before the main thread waits for it, which is start-up hang 1
 * (on every start when SPARTAN_EOH_NP_FIX=0). */
static void test_create_delay(const char *name) {
    static int parsed;
    static char wanted[32];
    static long ms;
    if (!parsed) {
        const char *e=getenv("SPARTAN_TEST_CREATE_DELAY");
        const char *colon=e ? strrchr(e,':') : NULL;
        if (colon && colon-e<(long)sizeof(wanted)) { memcpy(wanted,e,(size_t)(colon-e)); ms=atol(colon+1); }
        parsed=1;
    }
    if (ms<=0 || strcmp(name,wanted)) return;
    printf("Runtime: TEST: waiting %ld ms after creating '%s' (SPARTAN_TEST_CREATE_DELAY)\n",ms,name);
    fflush(stdout);
    struct timespec pause={ms/1000,(ms%1000)*1000000};
    nanosleep(&pause,NULL);
}
static int32_t create(GuestThread **out,ThreadAttr **attr_slot,GuestEntry entry,void *argument,const char *name) {
    if (!out || !entry) return ERR(22);
    ThreadAttr *a=NULL;
    if (attr_slot && !(a=find_attr(attr_slot))) return ERR(22);
    GuestThread *t=new_thread();
    if (!t) return ERR(12);
    if (a) { t->attr=*a; t->attr.next=NULL; }
    t->entry=entry; t->argument=argument; t->detached=t->attr.detached;
    snprintf(t->name,sizeof(t->name),"%s",name ? name : "guest");
    pthread_attr_t host;
    pthread_attr_init(&host);
    uint64_t stack=t->attr.stack<MIN_STACK ? MIN_STACK : t->attr.stack;
    /* Stacks below 1 TiB as on PS4; guest code may pack stack addresses. */
    size_t stack_bytes=(size_t)stack+STACK_MARGIN;
#ifdef _WIN32
    /* Windows places the stack itself (low: no high-entropy ASLR) and commits all of it:
     * guest code has no stack probes and would step over the guard page. */
    pthread_attr_setstacksize(&host,stack_bytes);
#else
    void *stack_memory=runtime_low_map(stack_bytes,PROT_READ|PROT_WRITE);
    if (stack_memory) pthread_attr_setstack(&host,stack_memory,stack_bytes);
    else pthread_attr_setstacksize(&host,stack_bytes);
#endif
    publish(t);
    /* Publish the handle before the thread can run and inspect itself. */
    *out=t;
    int e=pthread_create(&t->host,&host,host_start,t);
    pthread_attr_destroy(&host);
    if (e) { fprintf(stderr,"STOP: host pthread_create failed: %d\n",e); exit(21); }
    if (t->detached) pthread_detach(t->host);
    pthread_mutex_lock(&lock); ++created; pthread_mutex_unlock(&lock);
    const GuestThread *by=current;
    printf("Runtime: guest thread '%s' created (stack=%llu, prio=%d) by '%s'%s\n",t->name,(unsigned long long)stack,
           t->attr.prio,by ? by->name : "?",t->held ? ", waits until its fight frame is final" : "");
    test_create_delay(t->name);
    return 0;
}
static ABI int32_t thread_create(GuestThread **out,ThreadAttr **attr,GuestEntry entry,void *argument,const char *name) {
    return create(out,attr,entry,argument,name);
}
static ABI int32_t thread_join(GuestThread *t,void **result) {
    if (!find_thread(t) || t->host_owned) return ERR(3);
    if (t==current) return ERR(11);
    if (t->detached || t->joined) return ERR(22);
    t->joined=1;
    pthread_mutex_lock(&lock);
    const int opened=t->held;           /* waiting for a held thread: it runs now (the rewind wait covers it) */
    if (opened) { t->held=0; ++gate_count.late; pthread_cond_broadcast(&gate); }
    pthread_mutex_unlock(&lock);
    if (opened) printf("Runtime: '%s' is joined before its fight frame is final: it runs now\n",t->name);
    void *value=NULL;
    const uint64_t wait_start=runtime_wait_begin();
    runtime_wait_note("thread join",(uintptr_t)t);
    int e=pthread_join(t->host,&value);
    runtime_wait_end("thread join",wait_start,t->name,0);
    if (e) { fprintf(stderr,"STOP: host pthread_join failed: %d\n",e); exit(21); }
    if (result) *result=t->result;
    pthread_mutex_lock(&lock); ++joined_count; pthread_mutex_unlock(&lock);
    return 0;
}
static ABI int32_t thread_detach(GuestThread *t) {
    if (!find_thread(t)) return ERR(3);
    if (t->detached) return ERR(22);
    t->detached=1;
    if (!t->host_owned) pthread_detach(t->host);
    return 0;
}
static ABI __attribute__((noreturn)) void thread_exit(void *value) {
    GuestThread *t=runtime_thread_current();
    if (t->host_owned) { fputs("STOP: pthread_exit on host-owned/main thread\n",stderr); exit(21); }
    t->result=value;
    /* No host unwinder: guest frames have no registered FDEs. */
    exit_longjmp(t);
}
static ABI int32_t thread_yield(void) { runtime_thread_count_yield(0); sched_yield(); return 0; }
static ABI int32_t thread_get_prio(GuestThread *t,int *prio) {
    if (!find_thread(t)) return ERR(3);
    if (!prio) return ERR(22);
    *prio=t->attr.prio; return 0;
}
static ABI int32_t thread_set_prio(GuestThread *t,int prio) {
    if (!find_thread(t)) return ERR(3);
    t->attr.prio=prio; return 0;
}
static ABI int32_t thread_set_affinity(GuestThread *t,uint64_t mask) {
    if (!find_thread(t)) return ERR(3);
    t->attr.affinity=mask; return 0;
}
static ABI int32_t thread_get_affinity(GuestThread *t,uint64_t *mask) {
    if (!find_thread(t)) return ERR(3);
    if (!mask) return ERR(22);
    *mask=t->attr.affinity; return 0;
}
static ABI int32_t thread_rename(GuestThread *t,const char *name) {
    if (!find_thread(t)) return ERR(3);
    if (!name) return ERR(22);
    snprintf(t->name,sizeof(t->name),"%s",name);
    if (t==current) { set_host_name(t->name); set_host_priority(t->name,t->attr.prio); }
    return 0;
}
static ABI int32_t thread_equal(GuestThread *a,GuestThread *b) { return a==b; }

/* POSIX (libScePosix) variants return positive errno values. */
static int32_t posix(int32_t r) { return r ? (int32_t)((uint32_t)r&0xffff) : 0; }
static ABI int32_t posix_attr_init(ThreadAttr **a) { return posix(attr_init(a)); }
static ABI int32_t posix_attr_destroy(ThreadAttr **a) { return posix(attr_destroy(a)); }
static ABI int32_t posix_attr_set_detach(ThreadAttr **a,int s) { return posix(attr_set_detach(a,s)); }
static ABI int32_t posix_attr_set_stack(ThreadAttr **a,uint64_t s) { return posix(attr_set_stack(a,s)); }
static ABI int32_t posix_attr_set_param(ThreadAttr **a,const int *p) { return posix(attr_set_param(a,p)); }
static ABI int32_t posix_create(GuestThread **t,ThreadAttr **a,GuestEntry e,void *arg) { return posix(create(t,a,e,arg,"posix")); }
static ABI int32_t posix_create_name(GuestThread **t,ThreadAttr **a,GuestEntry e,void *arg,const char *name) { return posix(create(t,a,e,arg,name)); }
static ABI int32_t posix_join(GuestThread *t,void **r) { return posix(thread_join(t,r)); }

uintptr_t runtime_thread_resolve(const char *name) {
    static const struct { const char *nid; void *fn; } table[]={
        {"aI+OeCz8xrQ#libkernel",thread_self}, {"EotR8a3ASf4#libkernel",thread_self},
        {"9BcDykPmo1I#libkernel",guest_error},
        {"nsYoNRywwNg#libkernel",attr_init}, {"62KCwEMmzcM#libkernel",attr_destroy},
        {"x1X76arYMxU#libkernel",attr_get}, {"8+s5BzZjxSg#libkernel",attr_affinity},
        {"UTXzJbWhhTE#libkernel",attr_set_stack}, {"-Wreprtu0Qs#libkernel",attr_set_detach},
        {"4+h9EzwKF4I#libkernel",attr_set_policy}, {"DzES9hQF4f4#libkernel",attr_set_param},
        {"3qxgM4ezETA#libkernel",attr_set_affinity}, {"eXbUSpEaTsA#libkernel",attr_set_inherit},
        {"JaRMy+QcpeU#libkernel",attr_get_detach}, {"-fA+7ZlGDQs#libkernel",attr_get_stack},
        {"FXPWHNk8Of0#libkernel",attr_get_param}, {"El+cQ20DynU#libkernel",attr_set_guard},
        {"6UgtwV+0zb4#libkernel",thread_create}, {"onNY9Byn-W8#libkernel",thread_join},
        {"4qGrR6eoP9Y#libkernel",thread_detach}, {"3kg7rT0NQIs#libkernel",thread_exit},
        {"T72hz6ffq08#libkernel",thread_yield}, {"1tKyG7RlMJo#libkernel",thread_get_prio},
        {"W0Hpm2X0uPE#libkernel",thread_set_prio}, {"bt3CTBKmGyI#libkernel",thread_set_affinity}, {"rcrVFJsQWRY#libkernel",thread_get_affinity},
        {"GBUY7ywdULE#libkernel",thread_rename}, {"3PtV6p3QNX4#libkernel",thread_equal},
        {"wtkt-teR1so#libkernel",posix_attr_init}, {"zHchY8ft5pk#libkernel",posix_attr_destroy},
        {"E+tyo3lp5Lw#libkernel",posix_attr_set_detach}, {"2Q0z6rnBrTE#libkernel",posix_attr_set_stack},
        {"euKRgm0Vn2M#libkernel",posix_attr_set_param}, {"OxhIB8LB-PQ#libkernel",posix_create},
        {"Jmi+9w9u0E4#libkernel",posix_create_name}, {"h9CcP3J0oVM#libkernel",posix_join},
        {"FJrT5LuUBAU#libkernel",thread_exit},
    };
    for (size_t i=0;i<sizeof(table)/sizeof(*table);++i)
        if (!strcmp(name,table[i].nid)) return (uintptr_t)table[i].fn;
    return 0;
}
/* ---- CPU time per host thread (#209: which threads keep 4-thread CPUs at 100%) ---- */
static uint64_t guest_yields, guest_zero_sleeps;
void runtime_thread_count_yield(int zero_sleep) {
    __atomic_fetch_add(zero_sleep ? &guest_zero_sleeps : &guest_yields,1,__ATOMIC_RELAXED);
}
static struct timespec session_start;
__attribute__((constructor)) static void mark_session_start(void) { clock_gettime(CLOCK_MONOTONIC,&session_start); }
static double seconds_since(const struct timespec *t) {
    struct timespec now; clock_gettime(CLOCK_MONOTONIC,&now);
    return (double)(now.tv_sec-t->tv_sec)+(double)(now.tv_nsec-t->tv_nsec)/1e9;
}
typedef struct { char name[32]; double ms; } ThreadCpu;
enum { CPU_REPORT_MAX = 1024, CPU_REPORT_SHOWN = 15 };
static int by_cpu_desc(const void *a,const void *b) {
    double x=((const ThreadCpu *)a)->ms, y=((const ThreadCpu *)b)->ms;
    return (x<y)-(x>y);
}
/* Live threads of this process with their CPU time; threads that already exited are not listed. */
static size_t live_thread_cpu(ThreadCpu *out,size_t max) {
    size_t n=0;
#ifdef _WIN32
    HANDLE snap=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);
    if (snap==INVALID_HANDLE_VALUE) return 0;
    THREADENTRY32 entry={.dwSize=sizeof(entry)};
    DWORD pid=GetCurrentProcessId();
    for (BOOL ok=Thread32First(snap,&entry);ok && n<max;ok=Thread32Next(snap,&entry)) {
        if (entry.th32OwnerProcessID!=pid) continue;
        HANDLE h=OpenThread(THREAD_QUERY_LIMITED_INFORMATION,FALSE,entry.th32ThreadID);
        if (!h) continue;
        FILETIME c,e,k,u;
        if (GetThreadTimes(h,&c,&e,&k,&u)) {
            ThreadCpu *t=&out[n++];
            uint64_t ticks=(((uint64_t)k.dwHighDateTime<<32)|k.dwLowDateTime)+(((uint64_t)u.dwHighDateTime<<32)|u.dwLowDateTime);
            t->ms=(double)ticks/1e4;
            PWSTR wide=NULL;
            t->name[0]=0;
            if (SUCCEEDED(GetThreadDescription(h,&wide)) && wide) {
                WideCharToMultiByte(CP_UTF8,0,wide,-1,t->name,sizeof(t->name),NULL,NULL);
                LocalFree(wide);
            }
            if (!t->name[0]) snprintf(t->name,sizeof(t->name),"tid %lu",entry.th32ThreadID);
        }
        CloseHandle(h);
    }
    CloseHandle(snap);
#else
    DIR *dir=opendir("/proc/self/task");
    if (!dir) return 0;
    long hz=sysconf(_SC_CLK_TCK);
    for (struct dirent *d;(d=readdir(dir)) && n<max;) {
        if (d->d_name[0]=='.') continue;
        char path[sizeof(d->d_name)+sizeof("/proc/self/task//stat")], line[1024];
        snprintf(path,sizeof(path),"/proc/self/task/%s/stat",d->d_name);
        FILE *f=fopen(path,"r");
        if (!f) continue;
        size_t len=fread(line,1,sizeof(line)-1,f); fclose(f);
        line[len]=0;
        char *open=strchr(line,'('), *close=strrchr(line,')');
        unsigned long utime, stime;
        /* After "(comm)": state, then fields 4..13, then utime and stime (proc(5)). */
        if (!open || !close || sscanf(close+2,"%*c %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %lu %lu",&utime,&stime)!=2) continue;
        ThreadCpu *t=&out[n++];
        t->ms=(double)(utime+stime)*1000.0/(double)(hz>0 ? hz : 100);
        snprintf(t->name,sizeof(t->name),"%.*s",(int)(close-open-1),open+1);
    }
    closedir(dir);
#endif
    return n;
}
static void cpu_report(void) {
    static ThreadCpu list[CPU_REPORT_MAX];
    size_t n=live_thread_cpu(list,CPU_REPORT_MAX);
    double wall=seconds_since(&session_start), total=0;
    for (size_t i=0;i<n;++i) total+=list[i].ms;
    qsort(list,n,sizeof(*list),by_cpu_desc);
    /* The affinity mask, so `start /affinity F` or taskset emulating a 4-thread CPU shows 4. */
    long hw=0;
#ifdef _WIN32
    DWORD_PTR process_mask=0, system_mask=0;
    if (GetProcessAffinityMask(GetCurrentProcess(),&process_mask,&system_mask)) hw=__builtin_popcountll(process_mask);
#else
    cpu_set_t set; CPU_ZERO(&set);
    if (!sched_getaffinity(0,sizeof(set),&set)) hw=CPU_COUNT(&set);
#endif
    printf("Runtime: CPU time by thread: session %.0f s, %zu live threads, %.0f s CPU (%.0f%% of %ld hardware threads)\n",
           wall,n,total/1000.0,wall>0 && hw>0 ? total/10.0/wall/(double)hw : 0.0,hw);
    for (size_t i=0;i<n && i<CPU_REPORT_SHOWN;++i)
        printf("Runtime:   %-24s %9.0f ms (%5.1f%% of one thread)\n",list[i].name,list[i].ms,wall>0 ? list[i].ms/10.0/wall : 0.0);
    printf("Runtime: yields guest=%llu, zero sleeps=%llu\n",
           (unsigned long long)__atomic_load_n(&guest_yields,__ATOMIC_RELAXED),
           (unsigned long long)__atomic_load_n(&guest_zero_sleeps,__ATOMIC_RELAXED));
}
void runtime_thread_report(void) {
    pthread_mutex_lock(&lock);
    printf("Runtime: guest threads created=%zu, exited=%zu, joined=%zu\n",created,exited,joined_count);
    pthread_mutex_unlock(&lock);
    cpu_report();
}

