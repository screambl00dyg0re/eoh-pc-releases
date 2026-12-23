// SPDX-License-Identifier: GPL-2.0-or-later
/* Rollback track, step R1: which memory does a fight change? (D:\EoH recomp\rollback-r1-plan.md)
 *
 * SPARTAN_R1=1 with SPARTAN_R0=<folder> (src/runtime_r0.c) turns it on. At every pad read of a fight
 * (one per fight frame, on the game thread) worker threads hash the game's memory in 4 KiB pages and
 * count the pages whose hash changed since the previous read:
 *  - every guest mapping, through the backing view (so GPU page protection is neither hit nor changed);
 *  - the image's writable pages, the game thread's stack (its used part) and the lock/thread handles.
 * About 3 GiB is too much for every frame, so a page that stayed the same for QUIET checks is only
 * checked every ROTATE frames until it changes again. A change there is found up to ROTATE frames late,
 * and several changes in that time count once; pages that change often are exact.
 * Frames in the pause menu (scene ccSceneBattlePause) are counted apart once the pause has lasted
 * ROTATE*2 frames: what still changes then belongs to side threads (sound, files, drawing).
 * Files per fight in the folder; tools/r1_report.py summarises them:
 *   r1-frames-<n>.txt  frame, paused, microseconds spent, changed pages per kind
 *   r1-pages-<n>.txt   kind, guest page address, frames changed while playing, while paused
 *   r1-ranges-<n>.txt  kind, start, size, protection of every range at the fight's end
 *   r1-writers-<n>.bin Writer records (SPARTAN_R1_WRITERS=1, Windows; see "who writes" below) */
#include "runtime.h"
#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

enum { HOST_PAGE=4096, QUIET=32, ROTATE=16, WORKERS=6, MAX_SPANS=8192, CHUNK=64 };
enum { IMAGE, STACK, HANDLES, DIRECT, FLEXIBLE, GPU, KINDS };
static const char *const kind_names[KINDS]={"image","stack","handles","direct","flexible","gpu"};

typedef struct { uint64_t hash; uint32_t where, live, paused; uint8_t seen, quiet; } Page;
typedef struct { uintptr_t start; uint64_t size; const unsigned char *host; Page *pages; int kind, prot; } Span;

static int r1_on=-1;
static unsigned char *r1_image; static uint64_t r1_image_size;
static Page *pool_pages, *fixed_pages; static uint64_t pool_count, fixed_count, fixed_used;
static Span fixed[256]; static size_t fixed_spans;   /* image and handles: found at each fight's start */
static Span spans[MAX_SPANS]; static size_t span_count;
static Page stack_pages[1024];                        /* the game thread's stack, up to 4 MiB */
static FILE *frames_file;
static uint32_t r1_frame, paused_for;
static uint64_t next_chunk, total_chunks; static uint64_t chunk_first[MAX_SPANS+1];
static uint32_t changed[KINDS]; static int count_paused;

static uint64_t rotl(uint64_t x, int r) { return x<<r | x>>(64-r); }
/* XXH64's rounds: four lanes over the page. */
static uint64_t page_hash(const unsigned char *p) {
    const uint64_t k1=0x9E3779B185EBCA87ull, k2=0xC2B2AE3D27D4EB4Full;
    uint64_t lane[4]={1,2,3,4};
    for (int i=0;i<HOST_PAGE;i+=32) {
        uint64_t x[4]; memcpy(x,p+i,32);
        for (int l=0;l<4;++l) lane[l]=rotl(lane[l]+x[l]*k2,31)*k1;
    }
    uint64_t h=rotl(lane[0],1)+rotl(lane[1],7)+rotl(lane[2],12)+rotl(lane[3],18);
    h^=h>>33; h*=k2; h^=h>>29;
    return h;
}

/* ---- who writes (SPARTAN_R1_WRITERS=1) ----
 * A thread makes a few pages that changed in the last frame read-only (ordinary memory only, never what
 * the GPU sees). The first write to one faults; the handler (probe.c) calls runtime_r1_fault, which notes
 * the writing thread and code, makes the page writable again and lets the write go on. Pages are picked
 * at random moments of the frame, so each thread's share follows how many pages it writes first.
 * Windows itself cannot write to a read-only page (a file read into it fails), so no page is picked
 * while a file read runs (runtime_file_reading), and reads wait for a pick to finish. */
#ifdef _WIN32
enum { SLOTS=64, EXPIRE_MS=200, MAX_WRITES=1<<20, HOT=8192 };
static uintptr_t slots[SLOTS]; static DWORD slot_time[SLOTS];
typedef struct { uint64_t at; uint32_t frame, paused, code[4]; char thread[16]; } Write;
static Write *writes; static uint32_t write_count;
static uint32_t hot_next[HOT], hot[HOT]; static uint32_t hot_next_count, hot_count; /* guest page numbers */
static int watching; static pthread_t arm_thread;

static void add_hot(uint32_t where) {
    const uint32_t n=__atomic_fetch_add(&hot_next_count,1,__ATOMIC_RELAXED);
    if (n<HOT) hot_next[n]=where;
}
static void unwatch(int slot) {
    const uintptr_t page=__atomic_load_n(&slots[slot],__ATOMIC_ACQUIRE);
    DWORD old;
    if (page) { VirtualProtect((void *)page,HOST_PAGE,PAGE_READWRITE,&old); __atomic_compare_exchange_n(&slots[slot],&(uintptr_t){page},0,0,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED); }
}
static void *arm(void *unused) {
    uint32_t random=12345;
    while (__atomic_load_n(&watching,__ATOMIC_ACQUIRE)) {
        Sleep(1);
        __atomic_store_n(&runtime_file_hold,1,__ATOMIC_SEQ_CST);
        if (!__atomic_load_n(&runtime_file_reading,__ATOMIC_SEQ_CST)) {
            const DWORD now=GetTickCount();
            const uint32_t count=__atomic_load_n(&hot_count,__ATOMIC_ACQUIRE);
            for (int i=0;i<SLOTS;++i) {
                if (__atomic_load_n(&slots[i],__ATOMIC_ACQUIRE)) { if (now-slot_time[i]>EXPIRE_MS) unwatch(i); continue; }
                if (!count) continue;
                random=random*1664525u+1013904223u;
                const uintptr_t page=(uintptr_t)hot[(random>>8)%count]<<12;
                MEMORY_BASIC_INFORMATION m; DWORD old;
                if (!VirtualQuery((void *)page,&m,sizeof(m)) || m.State!=MEM_COMMIT || m.Protect!=PAGE_READWRITE) continue;
                slot_time[i]=now;
                __atomic_store_n(&slots[i],page,__ATOMIC_RELEASE);
                VirtualProtect((void *)page,HOST_PAGE,PAGE_READONLY,&old);
            }
        }
        __atomic_store_n(&runtime_file_hold,0,__ATOMIC_SEQ_CST);
    }
    return unused;
}
/* A write fault: 1 when it was a watched page (now writable: run the instruction again). */
int runtime_r1_fault(uintptr_t address, uintptr_t rip, uintptr_t rsp) {
    if (!writes) return 0;
    const uintptr_t page=address&~(uintptr_t)(HOST_PAGE-1);
    for (int i=0;i<SLOTS;++i) {
        uintptr_t expected=page;
        if (__atomic_load_n(&slots[i],__ATOMIC_ACQUIRE)!=page) continue;
        DWORD old;
        if (!VirtualProtect((void *)page,HOST_PAGE,PAGE_READWRITE,&old)) return 0;
        if (__atomic_compare_exchange_n(&slots[i],&expected,0,0,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED)) {
            const uint32_t n=__atomic_fetch_add(&write_count,1,__ATOMIC_RELAXED);
            if (n<MAX_WRITES) {
                Write *w=&writes[n];
                w->at=address; w->frame=r1_frame; w->paused=(uint32_t)count_paused;
                w->code[0]=runtime_guest_code_offset(rip);
                uint64_t words[96]; SIZE_T got=0;
                ReadProcessMemory(GetCurrentProcess(),(const void *)rsp,words,sizeof(words),&got);
                for (size_t k=0, c=1;k<got/8 && c<4;++k) { const uint32_t o=runtime_guest_code_offset(words[k]); if (o) w->code[c++]=o; }
                snprintf(w->thread,sizeof(w->thread),"%s",runtime_thread_current_name());
            }
        }
        return 1;
    }
    /* Another thread's fault on the same page was resolved first: the page is writable now. */
    MEMORY_BASIC_INFORMATION m;
    return VirtualQuery((void *)page,&m,sizeof(m)) && m.State==MEM_COMMIT && m.Protect==PAGE_READWRITE;
}
static void watch_start(void) {
    const char *e=getenv("SPARTAN_R1_WRITERS");
    if (!e || strcmp(e,"1")) return;
    if (!writes) writes=calloc(MAX_WRITES,sizeof(*writes));
    if (!writes) return;
    write_count=hot_count=hot_next_count=0;
    watching=1;
    if (pthread_create(&arm_thread,NULL,arm,NULL)) watching=0;
}
static void watch_stop(const char *dir, int fight) {
    if (!watching) return;
    __atomic_store_n(&watching,0,__ATOMIC_RELEASE);
    pthread_join(arm_thread,NULL);
    for (int i=0;i<SLOTS;++i) unwatch(i);
    char path[600];
    snprintf(path,sizeof(path),"%s/r1-writers-%d.bin",dir,fight);
    FILE *f=fopen(path,"wb");
    const uint32_t n=write_count<MAX_WRITES ? write_count : MAX_WRITES;
    if (f) { fwrite(writes,sizeof(*writes),n,f); fclose(f); }
    printf("R1: fight %d: %u writers caught\n",fight,n);
}
#else
int runtime_r1_fault(uintptr_t address, uintptr_t rip, uintptr_t rsp) { (void)address; (void)rip; (void)rsp; return 0; }
static void add_hot(uint32_t where) { (void)where; }
static void watch_start(void) {}
static void watch_stop(const char *dir, int fight) { (void)dir; (void)fight; }
#endif

static void check_pages(const Span *s, uint64_t first, uint64_t last, uint32_t counts[KINDS]) {
    for (uint64_t i=first;i<last;++i) {
        Page *page=&s->pages[i];
        /* Neighbouring pages share a turn, so a turn reads memory in order. */
        if ((!page->seen || page->quiet>=QUIET) && ((i>>4)+r1_frame)%ROTATE) continue;
        const uint64_t h=page_hash(s->host+i*HOST_PAGE);
        const uint32_t where=(uint32_t)((s->start+i*HOST_PAGE)>>12);
        if (!page->seen || page->where!=where) {   /* first look, or the guest mapped it elsewhere */
            page->seen=1; page->quiet=QUIET; page->hash=h; page->where=where;
        } else if (page->hash!=h) {
            page->hash=h; page->quiet=0;
            if (count_paused) ++page->paused; else ++page->live;
            ++counts[s->kind];
            if (s->kind==DIRECT || s->kind==FLEXIBLE || s->kind==IMAGE) add_hot(where);
        } else if (page->quiet<QUIET) ++page->quiet;
    }
}
static void *worker(void *unused) {
    uint32_t counts[KINDS]={0};
    for (;;) {
        const uint64_t chunk=__atomic_fetch_add(&next_chunk,1,__ATOMIC_RELAXED);
        if (chunk>=total_chunks) break;
        size_t lo=0, hi=span_count;                /* the last span starting at or before this chunk */
        while (hi-lo>1) { const size_t mid=(lo+hi)/2; if (chunk_first[mid]<=chunk) lo=mid; else hi=mid; }
        const uint64_t pages=spans[lo].size/HOST_PAGE, first=(chunk-chunk_first[lo])*CHUNK;
        check_pages(&spans[lo],first,first+CHUNK<pages ? first+CHUNK : pages,counts);
    }
    for (int k=0;k<KINDS;++k) __atomic_add_fetch(&changed[k],counts[k],__ATOMIC_RELAXED);
    return unused;
}

static void add_fixed(uintptr_t start, uint64_t size, int kind) {
    const uint64_t n=size/HOST_PAGE;
    if (fixed_spans==sizeof(fixed)/sizeof(*fixed) || fixed_used+n>fixed_count) return;
    fixed[fixed_spans++]=(Span){start,n*HOST_PAGE,(const unsigned char *)start,fixed_pages+fixed_used,kind,3};
    fixed_used+=n;
}
/* Writable committed memory in [from,to): the image's data and the handle slabs. */
static void find_writable(uintptr_t from, uintptr_t to, int kind) {
#ifdef _WIN32
    for (uintptr_t at=from;at<to;) {
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery((void *)at,&m,sizeof(m))) return;
        uintptr_t end=(uintptr_t)m.BaseAddress+m.RegionSize;
        if (end>to) end=to;
        const DWORD writable=PAGE_READWRITE|PAGE_WRITECOPY|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY;
        if (m.State==MEM_COMMIT && (m.Protect&writable) && !(m.Protect&PAGE_GUARD)) add_fixed(at,end-at,kind);
        at=end;
    }
#else
    if (kind==IMAGE) add_fixed(from,to-from,kind);
#endif
}

static int r1_enabled(void) {
    if (r1_on<0) {
        const char *e=getenv("SPARTAN_R1");
        r1_on=e && !strcmp(e,"1") && r1_image;
        if (r1_on) puts("R1: counting changed memory pages every fight frame (SPARTAN_R1=1)");
    }
    return r1_on;
}
void runtime_r1_init(unsigned char *image, uint64_t size) { r1_image=image; r1_image_size=size; }

void runtime_r1_begin(const char *dir, int fight) {
    if (!r1_enabled()) return;
    uint64_t span=0;
    runtime_memory_ranges(NULL,0,&span);
    if (!pool_pages) {
        pool_count=span/HOST_PAGE;
        fixed_count=(r1_image_size+(256u<<20))/HOST_PAGE;  /* the image, and up to 256 MiB of handles */
        pool_pages=calloc(pool_count,sizeof(*pool_pages));
        fixed_pages=calloc(fixed_count,sizeof(*fixed_pages));
        if (!pool_pages || !fixed_pages) { puts("R1: out of memory, off"); r1_on=0; return; }
    }
    memset(pool_pages,0,pool_count*sizeof(*pool_pages));
    memset(fixed_pages,0,fixed_count*sizeof(*fixed_pages));
    memset(stack_pages,0,sizeof(stack_pages));
    fixed_spans=0; fixed_used=0; r1_frame=0; paused_for=0;
    const uintptr_t image=((uintptr_t)r1_image+HOST_PAGE-1)&~(uintptr_t)(HOST_PAGE-1);
    find_writable(image,((uintptr_t)r1_image+r1_image_size)&~(uintptr_t)(HOST_PAGE-1),IMAGE);
#ifdef _WIN32
    find_writable(UINT64_C(0x0f00000000),UINT64_C(0x1000000000),HANDLES); /* runtime_low_alloc's slabs */
#endif
    char path[600];
    snprintf(path,sizeof(path),"%s/r1-frames-%d.txt",dir,fight);
    frames_file=fopen(path,"w");
    if (frames_file) {
        fputs("frame paused us",frames_file);
        for (int k=0;k<KINDS;++k) fprintf(frames_file," %s",kind_names[k]);
        fputc('\n',frames_file);
    }
    watch_start();
}

void runtime_r1_frame(int paused) {
    if (!frames_file) return;
    struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC,&t0);
    paused_for=paused ? paused_for+1 : 0;
    count_paused=paused_for>ROTATE*2;
    memcpy(spans,fixed,fixed_spans*sizeof(*fixed));
    span_count=fixed_spans;
#ifdef _WIN32
    ULONG_PTR low, high; GetCurrentThreadStackLimits(&low,&high);
    const uintptr_t here=((uintptr_t)&t0+2*HOST_PAGE-1)&~(uintptr_t)(HOST_PAGE-1); /* past this function's own frame */
    const uint64_t bytes=high>here ? (high-here)&~(uint64_t)(HOST_PAGE-1) : 0;
    const uint64_t most=sizeof(stack_pages)/sizeof(*stack_pages)*(uint64_t)HOST_PAGE;
    if (bytes) {
        /* Pages are kept by distance from the stack's base: the depth here varies. */
        const uint64_t used=bytes<most ? bytes : most;
        const uint64_t skip=most-used;
        spans[span_count++]=(Span){high-used,used,(const unsigned char *)(high-used),stack_pages+skip/HOST_PAGE,STACK,3};
    }
#endif
    static RuntimeRange ranges[MAX_SPANS];
    uint64_t span;
    const size_t n=runtime_memory_ranges(ranges,MAX_SPANS-span_count,&span);
    for (size_t i=0;i<n;++i) {
        const int kind=(ranges[i].prot&0x30) ? GPU : ranges[i].flexible ? FLEXIBLE : DIRECT;
        spans[span_count++]=(Span){ranges[i].start,ranges[i].size,ranges[i].host,
                                   pool_pages+ranges[i].offset/HOST_PAGE,kind,ranges[i].prot};
    }
    total_chunks=0;
    for (size_t i=0;i<span_count;++i) { chunk_first[i]=total_chunks; total_chunks+=(spans[i].size/HOST_PAGE+CHUNK-1)/CHUNK; }
    next_chunk=0; memset(changed,0,sizeof(changed));
    pthread_t threads[WORKERS]; int started=0;
    while (started<WORKERS && !pthread_create(&threads[started],NULL,worker,NULL)) ++started;
    if (!started) worker(NULL);
    for (int i=0;i<started;++i) pthread_join(threads[i],NULL);
#ifdef _WIN32
    if (watching) {   /* this frame's changed pages are what the watching thread picks from next */
        const uint32_t n=hot_next_count<HOT ? hot_next_count : HOT;
        memcpy(hot,hot_next,n*sizeof(*hot));
        __atomic_store_n(&hot_count,n,__ATOMIC_RELEASE);
    }
    hot_next_count=0;
#endif
    clock_gettime(CLOCK_MONOTONIC,&t1);
    fprintf(frames_file,"%u %d %lld",r1_frame,count_paused ? 1 : paused ? 2 : 0, /* 2: just paused, not settled */
            (long long)(t1.tv_sec-t0.tv_sec)*1000000+(t1.tv_nsec-t0.tv_nsec)/1000);
    for (int k=0;k<KINDS;++k) fprintf(frames_file," %u",changed[k]);
    fputc('\n',frames_file);
    ++r1_frame;
}

static void write_pages(FILE *f, const Page *pages, uint64_t n, int kind) {
    for (uint64_t i=0;i<n;++i)
        if (pages[i].live || pages[i].paused)
            fprintf(f,"%s %" PRIx64 " %u %u\n",kind_names[kind],(uint64_t)pages[i].where<<12,pages[i].live,pages[i].paused);
}
void runtime_r1_end(const char *dir, int fight) {
    if (!frames_file) return;
    watch_stop(dir,fight);
    fclose(frames_file); frames_file=NULL;
    char path[600];
    snprintf(path,sizeof(path),"%s/r1-ranges-%d.txt",dir,fight);
    FILE *f=fopen(path,"w");
    for (size_t i=0;f && i<span_count;++i)
        fprintf(f,"%s %" PRIx64 " %" PRIu64 " %x\n",kind_names[spans[i].kind],(uint64_t)spans[i].start,spans[i].size,(unsigned)spans[i].prot);
    if (f) fclose(f);
    snprintf(path,sizeof(path),"%s/r1-pages-%d.txt",dir,fight);
    f=fopen(path,"w");
    if (!f) return;
    for (size_t i=0;i<fixed_spans;++i) write_pages(f,fixed[i].pages,fixed[i].size/HOST_PAGE,fixed[i].kind);
    write_pages(f,stack_pages,sizeof(stack_pages)/sizeof(*stack_pages),STACK);
    /* The guest may have unmapped a flexible page since: r1_report.py places pages by address. */
    for (uint64_t i=0;i<pool_count;++i)
        if (pool_pages[i].live || pool_pages[i].paused) {
            int kind=FLEXIBLE;
            const uint64_t at=(uint64_t)pool_pages[i].where<<12;
            for (size_t s=0;s<span_count;++s)
                if (spans[s].kind>=DIRECT && at>=spans[s].start && at<spans[s].start+spans[s].size) { kind=spans[s].kind; break; }
            write_pages(f,pool_pages+i,1,kind);
        }
    fclose(f);
    printf("R1: fight %d: %u frames measured (r1-*-%d.txt in %s)\n",fight,r1_frame,fight,dir);
    fflush(stdout);
}
