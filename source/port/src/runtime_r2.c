// SPDX-License-Identifier: GPL-2.0-or-later
/* Rollback track, step R2: can a fight be saved, rewound and played again? (D:\EoH recomp\rollback-r1-plan.md)
 *
 * SPARTAN_R2=1 with SPARTAN_R0=<folder> SPARTAN_R0_REPLAY=0 turns it on. The game's main loop
 * (FUN_00925880) is begin frame, run tasks, draw; runtime_r2_frame is called at its top, where the game
 * thread has nothing of the fight on its stack. During a recorded fight, every GAP frames:
 *   1. SAVE:   copy the fight's memory (area list below) at frame N.
 *   2. RUN:    play on for K frames (R0 records the inputs and the fingerprints).
 *   3. REWIND: copy the fight's memory again (frame N+K), put frame N back, and have R0 replay the
 *              recorded inputs; it compares the fingerprint of every replayed frame.
 *   4. RERUN:  back at N+K, compare all of the fight's memory with what the first run left there.
 * K goes 0, 1, 2, 4, 8 and then stays at 8 (SPARTAN_R2_FRAMES=<n>: at most n). A pause, a scene starting
 * or ending, or the fight's end cancels a test that has not rewound yet.
 * This is a correctness test: it copies nearly all of the game's memory (about 1.4 GB). The real thing will
 * copy only changed pages. "R2:" lines tell the story; <folder>/r2-diff-<n>.txt lists what a rerun left different.
 *
 * The graphics library's heap is restored with the fight: fight objects point into it, and rewinding one
 * without the other leaves pointers to freed objects (the first crash). Its threads are given SETTLE_MS to
 * finish the last frame first, and go back too (runtime_threads_save): they sleep with pointers into these
 * heaps on their stacks (the second crash). In this test mode pages that still change while the game thread stands here
 * are taken for other threads' and left alone ("noise"; the fast mode puts them back), as are the sound heap, the sound libraries' globals and
 * memory, GPU-visible memory, and thread and lock objects.
 *
 * SPARTAN_R2=2 is the fast mode, the way the real rollback will save: every fight frame is saved by its
 * changed pages only (src/runtime_undo.c, about 8 MB instead of 1.4 GB). Every FAST_GAP frames it goes back 1
 * to 8 frames and replays them hidden: nothing is drawn or shown, the game does not wait for the screen,
 * and only the replay's last frame is saved. SPARTAN_R2_CHECK=<n>: the first n tests also take a full copy
 * and compare the rewound memory with it (that stalls the game for about a second each time).
 * SPARTAN_R2_GUESS=1: as online. The first run gets guessed buttons (the last ones held), the replay the real ones, and a
 * second replay must match that one. Needs a fight with a player (SPARTAN_R0_BOT=1 plays).
 * SPARTAN_R2_EVERY=1: the worst connection. Every shown frame goes back and replays, EVERY_RUN frames in a row for each
 * length. Only the first replayed frame is saved: the next rewind goes there.
 * "R2 fast:" lines give what a save, a rewind and a hidden frame cost, and which frames were slow. */
#include "runtime.h"
#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

enum { PAGE=4096, GAP=150, FAST_GAP=60, SETTLE=60, SETTLE_MS=20, NOISE_ROUNDS=6, NOISE_MS=5, WORKERS=8, MAX_PIECES=256, MAX_DIFFS=4000, CHUNK=1<<20 };
/* Guest address ranges of the fight's heaps (the game maps them in the same order on every start). */
typedef struct { const char *name; uint64_t start, size; int image, restore; } Area;
enum { VIDEO=0x1058200000, VIDEO_END=0x10b8200000, SEGMENTS=0x10c0000000 };
static const Area areas[]={
    {"App",0x1004000000,0x6e00000,0,1},
    {"Demo",0x100ae00000,0x2000000,0,1},
    {"Player00",0x100f200000,0x2000000,0,1},
    {"Player01",0x1011200000,0x2000000,0,1},
    {"Player10",0x1013200000,0x2000000,0,1},
    {"Player11",0x1015200000,0x2000000,0,1},
    {"Texture",0x100ce00000,0xc00000,0,1},
    {"Resident",0x1017200000,0x1000000,0,1},
    {"graphics",0x1018200000,0x40000000,0,1},
    /* The C library's heap (the sound library's blocks live elsewhere, runtime_sound_alloc) and the segments it grew by. */
    {"malloc",0x1000000000,0x4000000,0,1},
    {"malloc segments",SEGMENTS,0x10000000,0,1},      /* moves with the picture size: segments_start */
    /* The game's and its engine's globals; the random generator's index; the graphics library's globals
     * (after the sound libraries' page 0x22af000); two pages of libraries the game thread writes. */
    {"globals",0x2082000,0x228b000-0x2082000,1,1},
    {"random index",0x2028f30,4,1,1},
    {"graphics globals",0x22b0000,0xa000,1,1},
    {"library globals",0x49cd000,0x1000,1,1},
    {"malloc globals",0x4aa2000,0x1000,1,1},
    {"thread variables",0,0,2,1},       /* the game thread's */
    {"host state",0,0,3,1},             /* the port's own blocks (runtime_r2_keep), compared every save */
};
enum { AREAS=sizeof(areas)/sizeof(*areas) };
typedef struct { unsigned char *live, *first, *second; uint64_t size, guest; int area; uint64_t made; } Piece;


static int r2_on, r2_most=8, r2_online;
enum { KEPT_MOST=16 };
static struct { const char *name; unsigned char *p; uint64_t size; } kept[KEPT_MOST]; static int kept_count;
void runtime_r2_keep(const char *name, void *p, size_t size) {
    if (!p || !size || kept_count==KEPT_MOST) { printf("R4: %s not kept (no room)\n",name); return; }
    kept[kept_count].name=name; kept[kept_count].p=p; kept[kept_count].size=size; ++kept_count;
    printf("R4: %s goes back with the fight (%p, %zu bytes)\n",name,p,size);
}
int (*runtime_r2_rings)(int slot, int restore);
static int r2_fast, r2_check, undo_ready, in_fight;
static unsigned char *r2_image;
static char r2_dir[512];
static Piece pieces[MAX_PIECES]; static int piece_count;
static unsigned char *copies; static uint64_t copy_size;    /* both copies, one after the other */
static unsigned char *noise; static uint64_t noise_pages;   /* per page of the first copy: 1 = another thread's */
static enum { IDLE, RUN, RERUN } state;
static uint32_t start_frame, target_frame, next_frame, scene_frame; static int tests, good, span_now;
static int scenes_seen, scenes_at_save;

static double ms_since(const struct timespec *t0) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t);
    return (double)(t.tv_sec-t0->tv_sec)*1e3+(double)(t.tv_nsec-t0->tv_nsec)/1e6;
}

/* ---- big copies on several threads ---- */
/* NOISE_*: a page that differs is another thread's; take its new contents and mark it. */
typedef enum { COPY_FIRST, COPY_SECOND, RESTORE, COUNT_FIRST, COUNT_SECOND, NOISE_FIRST, NOISE_SECOND } Job;
static Job job; static uint64_t next_unit; static uint64_t changed_pages[AREAS];
static void do_chunk(const Piece *p, uint64_t from, uint64_t to) {
    if (job==COPY_FIRST) { memcpy(p->first+from,p->live+from,to-from); return; }
    if (job==COPY_SECOND) { memcpy(p->second+from,p->live+from,to-from); return; }
    unsigned char *with=job==COUNT_SECOND || job==NOISE_SECOND ? p->second : p->first;
    unsigned char *mark=noise+(p->first-copies)/PAGE;
    uint64_t n=0;
    for (uint64_t at=from;at<to;at+=PAGE) {
        const uint64_t size=to-at<PAGE ? to-at : PAGE;
        if (!memcmp(p->live+at,with+at,size)) continue;
        if (job==NOISE_FIRST || job==NOISE_SECOND) {
            memcpy(with+at,p->live+at,size);
            if (mark[at/PAGE]) continue;
            mark[at/PAGE]=1;
        } else if (mark[at/PAGE]) continue;
        ++n;
        if (job==RESTORE && areas[p->area].restore) memcpy(p->live+at,p->first+at,size);
    }
    __atomic_add_fetch(&changed_pages[p->area],n,__ATOMIC_RELAXED);
}
static void *copier(void *unused) {
    for (;;) {
        uint64_t unit=__atomic_fetch_add(&next_unit,1,__ATOMIC_RELAXED);
        int i=0;
        for (;i<piece_count;++i) {
            const uint64_t units=(pieces[i].size+CHUNK-1)/CHUNK;
            if (unit<units) break;
            unit-=units;
        }
        if (i==piece_count) return unused;
        const uint64_t from=unit*CHUNK, to=from+CHUNK<pieces[i].size ? from+CHUNK : pieces[i].size;
        do_chunk(&pieces[i],from,to);
    }
}
/* Returns the pages that differed (0 for the copies). */
static uint64_t run_job(Job which) {
    job=which; next_unit=0; memset(changed_pages,0,sizeof(changed_pages));
    pthread_t threads[WORKERS]; int started=0;
    while (started<WORKERS && !pthread_create(&threads[started],NULL,copier,NULL)) ++started;
    copier(NULL);
    for (int i=0;i<started;++i) pthread_join(threads[i],NULL);
    uint64_t n=0;
    for (int a=0;a<AREAS;++a) n+=changed_pages[a];
    return n;
}
static void print_areas(void) {
    for (int a=0;a<AREAS;++a) if (changed_pages[a]) printf(" %s %" PRIu64,areas[a].name,changed_pages[a]);
    printf("\n");
}

/* ---- what to copy ---- */
static int add_piece(unsigned char *live, uint64_t guest, uint64_t size, int area) {
    if (piece_count==MAX_PIECES) return 0;
    pieces[piece_count++]=(Piece){live,NULL,NULL,size,guest,area,0};
    return 1;
}
/* The game maps the C library's later segments behind its video memory (two heaps, one after the other). Above 1920x1080
 * the port doubles those (probe.c, "Video memory"), and the segments lie 1.5 GiB higher. Looked for at the usual address
 * only, they were not put back while the rest of that heap was: malloc met half-old, half-new lists and crashed, soon
 * or late (the beta 6 online crash, 2026-12-22: 3 crashes, all with doubled video memory). */
static uint64_t segments_start(const RuntimeRange *r, size_t n) {
    uint64_t end=VIDEO;
    for (size_t i=0;i<n;++i)            /* in rising order */
        if (r[i].start==end && (r[i].prot&0x30)) end+=r[i].size;
    return end==VIDEO ? SEGMENTS : end+(SEGMENTS-VIDEO_END);
}
/* Finds the areas' bytes. Guest memory is reached through the backing view, which no page protection
 * covers. Returns 0 when something is missing or the copies do not fit in memory. */
static int find_pieces(int copies_too) {
    static RuntimeRange ranges[8192];
    uint64_t span, total=0;
    const size_t n=runtime_memory_ranges(ranges,sizeof(ranges)/sizeof(*ranges),&span);
    piece_count=0;
    for (int a=0;a<AREAS;++a) {
        uint64_t found=0;
        const int later=areas[a].start==SEGMENTS;
        const uint64_t start=later ? segments_start(ranges,n) : areas[a].start;
        if (areas[a].image==2) {
            unsigned char *tls=runtime_thread_tls(&found);
            if (tls && found && !add_piece(tls,(uint64_t)(uintptr_t)tls,found,a)) return 0;
            continue;                                          /* counted in the page of slack per piece */
        } else if (areas[a].image==3) {
            for (int k=0;k<kept_count;++k) {
                if (!add_piece(kept[k].p,(uint64_t)(uintptr_t)kept[k].p,kept[k].size,a)) return 0;
                total+=(kept[k].size+PAGE-1)&~(uint64_t)(PAGE-1);
            }
            continue;
        } else if (areas[a].image) {
            if (!add_piece(r2_image+areas[a].start,areas[a].start,areas[a].size,a)) return 0;
            found=areas[a].size;
        } else for (size_t i=0;i<n;++i) {
            const uint64_t from=ranges[i].start>start ? ranges[i].start : start;
            const uint64_t end=start+areas[a].size, range_end=ranges[i].start+ranges[i].size;
            const uint64_t to=range_end<end ? range_end : end;
            if (from>=to || (ranges[i].prot&0x30)) continue;     /* never GPU-visible memory */
            if (!add_piece((unsigned char *)(uintptr_t)ranges[i].host+(from-ranges[i].start),from,to-from,a)) return 0;
            pieces[piece_count-1].made=ranges[i].made;
            found+=to-from;
        }
        if (later) {                       /* one line for each place and size: without them a rewind breaks the heap */
            static uint64_t told_start, told=1;
            if (start!=told_start || found!=told) printf("R2: the C library's later segments: %" PRIu64 " KB from 0x%" PRIx64 "%s\n",found>>10,start,found ? "" : " (NONE FOUND)");
            told_start=start; told=found;
        } else if (found<areas[a].size && !tests) printf("R2: area %s: %" PRIu64 " of %" PRIu64 " bytes mapped\n",areas[a].name,found,areas[a].size);
        if (!found && !later) return 0;
        total+=(found+PAGE-1)&~(uint64_t)(PAGE-1);
    }
    if (!copies_too) return 1;
    total+=(uint64_t)(piece_count+16)*PAGE;
    if (2*total>copy_size) {
#ifdef _WIN32
        if (copies) VirtualFree(copies,0,MEM_RELEASE);
        copies=VirtualAlloc(NULL,2*total,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
#else
        free(copies); copies=malloc(2*total);
#endif
        copy_size=copies ? 2*total : 0;
        if (!copies) { puts("R2: not enough memory for the copies, off"); r2_on=0; return 0; }
        memset(copies,1,copy_size);      /* touch every page now, not inside a timed copy */
    }
    if (total/PAGE!=noise_pages) {       /* what is mapped changed: learn the noise again */
        free(noise); noise_pages=total/PAGE; noise=calloc(noise_pages+1,1);
        if (!noise) { puts("R2: out of memory, off"); r2_on=0; return 0; }
    }
    uint64_t at=0;
    for (int i=0;i<piece_count;++i) {
        pieces[i].first=copies+at; pieces[i].second=copies+total+at;
        at+=(pieces[i].size+PAGE-1)&~(uint64_t)(PAGE-1);
    }
    return 1;
}

/* Every 8-byte word that the rerun left different from the first run. */
static void write_diffs(int number) {
    char path[600];
    snprintf(path,sizeof(path),"%s/r2-diff-%d.txt",r2_dir,number);
    FILE *f=fopen(path,"w");
    if (!f) return;
    fprintf(f,"frames %u to %u: area, address (image offset for globals), first run, rerun, value saved at the start\n",start_frame,target_frame);
    for (int i=0;i<piece_count;++i) {
        int listed=0;
        const Piece *p=&pieces[i];
        for (uint64_t at=0;at+8<=p->size && listed<MAX_DIFFS;at+=8) {
            if (!(at&(PAGE-1)) && at+PAGE<=p->size && (noise[(p->first-copies+at)/PAGE] || !memcmp(p->live+at,p->second+at,PAGE))) { at+=PAGE-8; continue; }
            uint64_t now, then, before;
            memcpy(&now,p->live+at,8); memcpy(&then,p->second+at,8); memcpy(&before,p->first+at,8);
            if (now==then) continue;
            fprintf(f,"%s %" PRIx64 " %" PRIx64 " %" PRIx64 " %" PRIx64 "\n",areas[p->area].name,p->guest+at,then,now,before);
            ++listed;
        }
        if (listed==MAX_DIFFS) fprintf(f,"%s ...\n",areas[p->area].name);
    }
    fclose(f);
}

static void sleep_ms(int ms) { struct timespec t={0,ms*1000000L}; nanosleep(&t,NULL); }
/* Finds the pages other threads write while the game thread stands here. */
static void learn_noise(Job which) {
    uint64_t found=0; static uint64_t sum[AREAS]; memset(sum,0,sizeof(sum));
    for (int i=0;i<NOISE_ROUNDS;++i) {
        sleep_ms(NOISE_MS);
        found+=run_job(which);
        for (int a=0;a<AREAS;++a) sum[a]+=changed_pages[a];
    }
    memcpy(changed_pages,sum,sizeof(sum));
    if (found) { printf("R2: test %d: %" PRIu64 " more pages belong to other threads:",tests,found); print_areas(); }
}
static void save(uint32_t frame, int length) {
    sleep_ms(SETTLE_MS);       /* drawing threads finish the last frame */
    if (!find_pieces(1)) { next_frame=frame+GAP; return; }
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC,&t0);
    const int idle=!runtime_r2_rings || runtime_r2_rings(0,0);
    run_job(COPY_FIRST);
    const double took=ms_since(&t0);
    ++tests; span_now=length; start_frame=frame; target_frame=frame+(uint32_t)length; scenes_at_save=scenes_seen;
    printf("R2: test %d: saved frame %u in %.1f ms, will rewind %d frames\n",tests,frame,took,length);
    if (!idle) printf("R2: test %d: the GPU was still busy\n",tests);
    learn_noise(NOISE_FIRST);
    runtime_eventflag_compare(1);
    printf("R2: test %d: %d sleeping threads saved\n",tests,runtime_threads_save(0));
    fflush(stdout);
    state=RUN;
}
/* ---- hidden frames ---- */
void (*runtime_r2_hide)(int on);
static int hidden, r2_guess, r2_every, correcting;        /* correcting: the replay with the real buttons */
/* When the parts of the frame now running began: its top, drawing, the wait for the screen. */
static struct timespec at_top, at_draw, at_wait;
static uint64_t wait_owed;                  /* the flag of a screen wait put off to the next top */
static struct { int n; double logic, finish, build; } replay;
static double ms_between(const struct timespec *a, const struct timespec *b) {
    return (double)(b->tv_sec-a->tv_sec)*1e3+(double)(b->tv_nsec-a->tv_nsec)/1e6;
}
static void profile(int on);
static void hide(int on) {
    if (hidden==on) return;
    hidden=on; profile(on && (tests-1)/6%2);
    if (runtime_r2_hide) runtime_r2_hide(on);
}
void runtime_r2_draw(void) { clock_gettime(CLOCK_MONOTONIC,&at_draw); }
/* The game ends a frame (FUN_00ca4ce0) by waiting for the event flag that its vblank thread sets every
 * `vblanks` (2 at 30 FPS) screen refreshes. At 30 FPS it works for a few milliseconds of every 33 and
 * spends the rest there. So the wait is put off to the top of the main loop, after the save or rewind:
 * they use time the game would sleep through, and only what does not fit delays a picture. Hidden frames
 * do not wait at all.
 * Right after its wait the game takes the refreshes counted since the last frame (FUN_009e2c80, system
 * object +0x8fc, +0x900), and some animations run on that count. Every fight frame counts as exactly
 * `vblanks`, so a replay sees what the first run saw, however long either took.
 * At 60 FPS (SPARTAN_EOH_FRAME_INTERVAL=1) probe.c patches the reads of +0xd8 to 1 and leaves the field at 2, and sets
 * runtime_r2_vblanks to 1: before that every 60 FPS fight frame counted as 2 refreshes (33 ms), so what runs on the
 * count (character timers at 0x7b74b4, 0x7c1319, 0x7c1412) went twice as fast in rollback fights. */
int runtime_r2_vblanks;
static int frame_wait(uint64_t id) {
    enum { PACER=0x22af8a0, SYSTEM=0x22391d8, TICKS=0x12a1fcc };
    if (!r2_on || !in_fight) return 0;
    const uint64_t pacer=*(const uint64_t *)(r2_image+PACER), system=*(const uint64_t *)(r2_image+SYSTEM);
    if (!pacer || !system) return 0;
    const uint64_t flag=*(const uint64_t *)(uintptr_t)(pacer+0x100);
    if (!flag || *(const uint64_t *)(uintptr_t)flag!=id) return 0;
    clock_gettime(CLOCK_MONOTONIC,&at_wait);
    const uint32_t vblanks=runtime_r2_vblanks>0 ? (uint32_t)runtime_r2_vblanks : *(const uint32_t *)(uintptr_t)(pacer+0xd8);
    *(uint32_t *)(uintptr_t)(system+0x8fc)=vblanks*(*(const uint32_t *)(r2_image+TICKS)/60);
    *(uint16_t *)(uintptr_t)(system+0x900)=(uint16_t)vblanks;
    wait_owed=id;
    return 1;
}

/* ---- what a hidden frame spends its time on ----
 * SPARTAN_R2_PROFILE=1: in every second round of six tests a thread stops the game thread about 10000 times
 * a second while it replays (their times are too long) and notes which game functions it is in. <folder>/r2-samples.txt: one line per sample,
 * code offsets from the innermost function out. */
#ifdef _WIN32
enum { SAMPLES=20000, SAMPLE_DEPTH=24, SAMPLE_STACK=32768 };
static HANDLE sampled;
static volatile int sampling;
static uint32_t samples[SAMPLES][SAMPLE_DEPTH]; static int sample_count;
static void take_sample(void) {
    static uint64_t words[SAMPLE_STACK/8];
    CONTEXT c; c.ContextFlags=CONTEXT_CONTROL|CONTEXT_INTEGER;
    MEMORY_BASIC_INFORMATION m; size_t size=0;
    /* Nothing between these two calls may take a lock: the stopped thread may hold it. */
    if (SuspendThread(sampled)==(DWORD)-1) return;
    if (GetThreadContext(sampled,&c) && VirtualQuery((void *)(uintptr_t)c.Rsp,&m,sizeof(m)) && m.State==MEM_COMMIT) {
        size=(size_t)((uint64_t)(uintptr_t)m.BaseAddress+m.RegionSize-c.Rsp);
        if (size>SAMPLE_STACK) size=SAMPLE_STACK;
        size&=~(size_t)7;
        memcpy(words,(const void *)(uintptr_t)c.Rsp,size);
    }
    ResumeThread(sampled);
    if (!size || sample_count==SAMPLES) return;
    uint32_t *s=samples[sample_count++]; int depth=0;
    memset(s,0,sizeof(samples[0]));
    if (runtime_guest_code_offset(c.Rip)) s[depth++]=runtime_guest_code_offset(c.Rip);
    /* Game functions keep a frame pointer: pairs of the caller's one (further up) and a return address. */
    const size_t n=size/8;
    size_t at=c.Rbp>=c.Rsp && c.Rbp<c.Rsp+size-8 && !(c.Rbp&7) ? (size_t)(c.Rbp-c.Rsp)/8 : 0;
    int linked=0;
    while (at+1<n && depth<SAMPLE_DEPTH) {
        const uint64_t up=words[at], here=c.Rsp+at*8; const uint32_t code=runtime_guest_code_offset(words[at+1]);
        if (code && up>here && up<c.Rsp+size && !(up&7)) { s[depth++]=code; at=(size_t)(up-c.Rsp)/8; linked=1; }
        else if (linked) break;
        else ++at;
    }
}
static void *sampler(void *unused) {
    char path[600]; snprintf(path,sizeof(path),"%s/r2-samples.txt",r2_dir);
    FILE *f=fopen(path,"w");
    int written=0;
    LARGE_INTEGER rate, t, next; QueryPerformanceFrequency(&rate); QueryPerformanceCounter(&next);
    if (!f) return unused;
    for (;;) {
        if (sampling) {
            do { YieldProcessor(); QueryPerformanceCounter(&t); } while (t.QuadPart<next.QuadPart && sampling);
            next.QuadPart=t.QuadPart+rate.QuadPart/10000;
            if (sampling) take_sample();
            continue;
        }
        for (;written<sample_count;++written) {
            for (int i=0;i<SAMPLE_DEPTH && samples[written][i];++i) fprintf(f,"%x ",samples[written][i]);
            fputc('\n',f);
        }
        fflush(f);
        Sleep(2);
    }
}
static void profile(int on) {
    static int wanted=-1;
    if (wanted<0) {
        const char *e=getenv("SPARTAN_R2_PROFILE"); pthread_t t;
        wanted=e && !strcmp(e,"1") && DuplicateHandle(GetCurrentProcess(),GetCurrentThread(),GetCurrentProcess(),&sampled,0,FALSE,DUPLICATE_SAME_ACCESS)
               && !pthread_create(&t,NULL,sampler,NULL);
    }
    sampling=wanted && on;
}
#else
static void profile(int on) { (void)on; }
#endif

/* ---- sounds ----
 * The sound libraries and the game's own sound code (its heap) stay where they are when the fight goes back, so a
 * replayed frame must not ask for its sounds again. The fight's calls into the sound code are noted
 * with their results; a replay gets the same results without a call. Calls the first run did not make (it guessed
 * the other player's buttons wrong) go through. Sounds the replay does NOT ask for again play on: to be stopped
 * when wrong guesses exist (R3); until then a replay never differs and "gone" must be 0. */
enum { NOTES=4096 };
static struct { uint32_t frame, call; int again; uint64_t key; RuntimeSoundResult result; } notes[NOTES];   /* again: 1 asked again, -1 gone */
static unsigned note_count, notes_from, notes_replayed;     /* how many ever; the rewound frames' are [notes_from,notes_replayed) */
static uint32_t sound_frame;
static pthread_t game_thread;
static int sounds_silent, sounds_new, sounds_gone;
int runtime_r2_hidden(void) { return hidden; }
/* The last hidden frame prepares its picture as usual: the next one, which is shown, measures its motion blur from there
 * (FUN_00a5fcb0 keeps the last picture's camera). Without that it smeared as many frames as were replayed.
 * So does the first one, which may be saved: cloth moves and some effects age while the picture is prepared. */
int runtime_r2_undrawn(void) { return hidden && sound_frame!=start_frame && sound_frame+1<target_frame; }
int runtime_sound_again(uint32_t call, uint64_t key, RuntimeSoundResult *result) {
    if (!hidden || !pthread_equal(pthread_self(),game_thread)) return 0;
    for (unsigned i=notes_from;i<notes_replayed;++i) {
        const unsigned n=i%NOTES;
        if (notes[n].frame!=sound_frame || notes[n].call!=call || notes[n].key!=key || notes[n].again) continue;
        notes[n].again=1; *result=notes[n].result;
        ++sounds_silent;
        return 1;
    }
    if (++sounds_new<=8 && !r2_online) printf("R2 fast: test %d: frame %u: a sound call the first run did not make: %x (%" PRIx64 ")\n",tests,sound_frame,call,key);
    return 0;
}
void runtime_sound_called(uint32_t call, uint64_t key, const RuntimeSoundResult *result) {
    if (!in_fight || !pthread_equal(pthread_self(),game_thread)) return;
    const unsigned n=note_count++%NOTES;
    notes[n].frame=sound_frame; notes[n].call=call; notes[n].again=0; notes[n].key=key; notes[n].result=*result;
}
static void sounds_rewound(void) {
    sounds_silent=sounds_new=0; notes_replayed=note_count;
    notes_from=note_count;
    for (unsigned i=note_count;i>0 && note_count-i<NOTES;--i) {
        const unsigned n=(i-1)%NOTES;
        if (notes[n].frame<start_frame) continue;
        notes_from=i-1;
        if (notes[n].again>0) notes[n].again=0;
    }
}
static void sounds_replayed(void) {
    int gone=0;
    for (unsigned i=notes_from;i<notes_replayed;++i) {
        const unsigned n=i%NOTES;
        if (notes[n].frame<start_frame || notes[n].frame>=target_frame || notes[n].again) continue;
        notes[n].again=-1;
        if (++gone<=8 && !r2_online) printf("R2 fast: test %d: frame %u: a sound call the replay did not make: %x (%" PRIx64 ")\n",tests,notes[n].frame,notes[n].call,notes[n].key);
    }
    sounds_gone=gone;
    if (!r2_every && !r2_online) printf("R2 fast: test %d: sounds: %d calls not repeated, %d new, %d gone\n",tests,sounds_silent,sounds_new,gone);
}

static void finish(uint32_t frame, const char *how) {
    hide(0);
    correcting=0; runtime_r0_guess(0);
    state=IDLE; next_frame=frame+(r2_fast ? FAST_GAP : GAP);
    printf("R2: test %d: %s\n",tests,how); fflush(stdout);
}
static void rewind_now(uint32_t frame) {
    sleep_ms(SETTLE_MS);
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC,&t0);
    run_job(COPY_SECOND);
    const double copied=ms_since(&t0);
    learn_noise(NOISE_SECOND);
    printf("R2: test %d: rewinding from frame %u to %u\n",tests,frame,start_frame); fflush(stdout);
    clock_gettime(CLOCK_MONOTONIC,&t0);
    const uint64_t pages=run_job(RESTORE);
    printf("R2: test %d: copied in %.1f ms, put %" PRIu64 " pages back in %.1f ms:",tests,copied,pages,ms_since(&t0)); print_areas();
    if (runtime_r2_rings && !runtime_r2_rings(0,1)) printf("R2: test %d: the GPU was still busy, its rings were not put back\n",tests);
    runtime_eventflag_compare(0);
    int lost; const int threads=runtime_threads_restore(0,&lost);
    printf("R2: test %d: %d sleeping threads put back, %d asleep elsewhere\n",tests,threads,lost);
    fflush(stdout);
    runtime_r0_rewind(start_frame,frame,0);
    state=RERUN;
}
static void compare(uint32_t frame) {
    sleep_ms(SETTLE_MS);
    const uint64_t pages=run_job(COUNT_SECOND);
    const long long diff=runtime_r0_rewind_result();
    if (diff<0) ++good;
    printf("R2: test %d: %d frames played again: fight %s; %" PRIu64 " pages differ from the first run:",tests,span_now,
           diff<0 ? "IDENTICAL" : "DIFFERENT",pages);
    print_areas();
    if (tests<=12 || diff>=0) write_diffs(tests);
    char how[80]; snprintf(how,sizeof(how),"done, %d of %d identical so far",good,tests);
    finish(frame,how);
}

/* ---- the fast mode ---- */
enum { REPORT=300, SETTLED_US=40000, SLOW_MS=40, SLOW_LINES=100 };
enum { LEARN=20, LEARN_TRIES=200, START_TRIES=60 };
static int asleep_normally=-1, learning;       /* quiet frames left before the drawing threads' count is trusted */
static long changed;
static int learn_tries, learn_skipped;         /* frames looked at; those in which a drawing thread was busy */
static int saved_asleep, more_asleep;       /* the drawing threads slept at the latest save; saves in a row with more asleep than counted */
static int more_rested;                        /* pauses in a row after which more slept than counted */
static double latest_save, rewind_took;     /* ms */
static struct { int n, slow; double all, worst, idle, least; } pace;
static struct timespec started;             /* the shown frame now running got its turn */
static int after_rewind;                    /* length of the rewind this top ended */
enum { EVERY_RUN=300 };
static struct { int n, same, late, slow, silent, fresh, gone; double work, most, idle, least, worst; } every;  /* this stretch of SPARTAN_R2_EVERY */
static unsigned saves_back;                 /* saves made since the test's first frame */
static int checked;                         /* this test took a full copy */
static int slot_now;                        /* thread and ring snapshot of the latest save */
static uint64_t born_at[UNDO_SAVES+1];       /* guest threads created by each save (runtime_threads_born) */
static uint64_t mapped_then;
static struct { int n, late; double wait, memory, threads, worst; long pages, most; } cost;

/* The drawing threads finish the last frame: waits until as many sleep as at the fight's start. */
static double wait_asleep(void) {
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC,&t0);
    while (runtime_eventflag_sleepers()<asleep_normally) {
        if (ms_since(&t0)*1000>SETTLED_US) { ++cost.late; break; }
        sched_yield();
    }
    return ms_since(&t0);
}
static UndoRange *fast_ranges(int *watched, uint64_t *compared) {
    static UndoRange ranges[MAX_PIECES];
    *watched=0; *compared=0;
    for (int i=0;i<piece_count;++i) {
        const int w=!areas[pieces[i].area].image && (uint64_t)(uintptr_t)pieces[i].live==pieces[i].guest;
        ranges[i]=(UndoRange){pieces[i].live,pieces[i].size,w,pieces[i].made};
        *watched+=w;
        if (!w) *compared+=pieces[i].size;
    }
    return ranges;
}
/* Online: the first copy (fresh copy memory filled page by page, plus every page the game wrote since start-up) took
 * 38-420 ms at fight frame SETTLE+1, in the pre-fight intro; the other PC waited or guessed meanwhile and corrected
 * 4-8 frames back afterwards (rb-run37/38, the only hitches in the owner's match). probe.c calls this when the
 * battle-sync scene starts (after loading, before the network fight, where the other PC waits for this one anyway):
 * the copy is made there, and at frame SETTLE+1 runtime_undo_start keeps every range that is still the same and copies
 * only the pages written since (the write watch has them). Pages other threads write during this copy are written
 * after the watch was read, so they are copied again then. */
void runtime_r2_prime(void) {
    if (!r2_on || !r2_fast || !r2_online || undo_ready) return;
    if (!find_pieces(0)) return;
    int watched; uint64_t compared;
    UndoRange *ranges=fast_ranges(&watched,&compared);
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC,&t0);
    const int ok=runtime_undo_start(ranges,piece_count);
    printf("R4: memory copied before the fight (battle sync): %d ranges, %.0f ms%s\n",piece_count,ms_since(&t0),
           ok ? "" : " - failed, the copy is made at the fight's start");
    fflush(stdout);
}
static void count_asleep(void);
/* 1: started; 0: later; -1: a drawing thread is busy, try the next frame (the first copy is a save too: a correction can go
 * back to it). */
static int fast_start(uint32_t frame) {
    static int tries;
    wait_asleep();
    saved_asleep=runtime_eventflag_sleepers()>=asleep_normally;
    if (!saved_asleep && ++tries<START_TRIES) return -1;
    /* Never that many asleep: the count was too high, and every save would wait in vain. Too low is put right while learning. */
    if (!saved_asleep) { asleep_normally=runtime_eventflag_sleepers(); saved_asleep=1; }
    tries=0;
    if (!find_pieces(0)) return 0;
    int watched; uint64_t compared;
    UndoRange *ranges=fast_ranges(&watched,&compared);
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC,&t0);
    if (!runtime_undo_start(ranges,piece_count)) { puts("R2 fast: cannot start the undo log, off"); r2_on=0; return 0; }
    const double took=ms_since(&t0);
    learning=LEARN; changed=0; learn_tries=learn_skipped=more_asleep=more_rested=0;
    mapped_then=runtime_memory_changes;
    slot_now=0;
    born_at[0]=runtime_threads_born();
    runtime_threads_save(0);
    if (runtime_r2_rings) runtime_r2_rings(0,0);
    /* Does the render thread (object at 0x22b8eb0) sleep only when its picture is on screen? */
    const uint64_t render=*(const uint64_t *)(r2_image+0x22b8eb0);
    if (render>0x10000) printf("R2 fast: render thread waits for the flip: %d\n",*(const unsigned char *)(uintptr_t)(render+0x149));
    printf("R2 fast: ready at frame %u: %d of %d ranges watched, %" PRIu64 " KB compared every frame, first copy %.0f ms, "
           "%d drawing threads asleep\n",frame,watched,piece_count,compared>>10,took,asleep_normally);
    fflush(stdout);
    undo_ready=1;
    return 1;
}
/* The drawing threads' normal count, at a fight's start: the highest seen once it has held still for STEADY_MS. */
enum { STEADY_MS=15, COUNT_MS=150 };
static void count_asleep(void) {
    sleep_ms(SETTLE_MS);
    int most=runtime_eventflag_sleepers(), last=most;
    struct timespec start, still; clock_gettime(CLOCK_MONOTONIC,&start); still=start;
    while (ms_since(&still)<STEADY_MS && ms_since(&start)<COUNT_MS) {
        sleep_ms(1);
        const int now=runtime_eventflag_sleepers();
        if (now!=last) { last=now; clock_gettime(CLOCK_MONOTONIC,&still); }
        if (now>most) most=now;
    }
    asleep_normally=most;
}
/* The count is still too low when a drawing thread was busy for longer (a shader compile: 14 instead of 15, the crash of
 * 2026-12-25): saves then do not wait for that thread and may catch it in the middle of its work. More asleep at two saves
 * in a row, or after two pauses in a row, is the real count. Only while learning (no rewind can go back to those saves yet,
 * see runtime_r2_ready): a count that is one too high would make every save of the fight wait in vain. */
static void count_more(int asleep) {
    printf("R2 fast: %d drawing threads sleep, not %d: saves wait for all of them from now on\n",asleep,asleep_normally);
    fflush(stdout);
    asleep_normally=asleep; more_asleep=more_rested=0;
    learning=LEARN;                     /* learn_tries goes on: the search must end */
}
static void check_asleep(void) {
    const int asleep=runtime_eventflag_sleepers();
    saved_asleep=asleep>=asleep_normally;
    if (!learning || asleep<=asleep_normally) { more_asleep=0; return; }
    if (++more_asleep>=2) count_more(asleep);
}
/* A fight's first frames, with a short pause in each: is the count right? Returns 1 when the search is over.
 * Until 2026-12-25 every page that changed in these pauses was taken for a sound thread's and left out of the fight's
 * rewinds. That tore the game's own data apart: drawing pages of a thread still at work (null read at 0x125f1d5 at the
 * first rewind: rb-run69 and beta 7's first build), or a page of the C library's heap (a block freed twice). The sound
 * library's memory is outside every rewind anyway (runtime_sound_alloc). Now every page goes back, and they are only shown. */
static int learn_asleep(void) {
    sleep_ms(NOISE_MS);
    const int asleep=runtime_eventflag_sleepers();
    if (asleep>asleep_normally) {       /* one fell asleep during the pause: it was busy, and not counted */
        ++learn_skipped;
        if (++more_rested>=2) count_more(asleep);
    } else if (more_rested=0, !saved_asleep || more_asleep || asleep<asleep_normally) ++learn_skipped;
    else {
        const long n=runtime_undo_changed();
        if (n>0) changed+=n;
        --learning;
    }
    if (++learn_tries>=LEARN_TRIES) learning=0;     /* go on with the count there is */
    if (learning) return 0;
    if (learn_skipped) printf("R2 fast: a drawing thread was busy in %d of the first %d frames\n",learn_skipped,learn_tries);
    return 1;
}
int runtime_r2_asleep(void) { return asleep_normally; }
/* SPARTAN_R2_TEST_BUSY=<ms> (test): the render thread starts its work that much late in fight frames 58 to 75, so it is busy
 * while the drawing threads are counted. */
static int busy_ms;
static long long fight_frame(void);
static void woken(void) {
    const long long f=fight_frame();
    if (f<58 || f>75 || hidden) return;
    const char *name=runtime_thread_current_name();
    if (name && !strcmp(name,"RenderThread")) sleep_ms(busy_ms);
}
static void busy_test_init(void) {
    const char *busy=getenv("SPARTAN_R2_TEST_BUSY"); busy_ms=busy ? atoi(busy) : 0;
    if (busy_ms>0) { runtime_flag_woken_hook=woken; printf("R2 fast: TEST: the render thread is %d ms late in frames 58 to 75\n",busy_ms); }
}
static void fast_save(void) {
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC,&t0);
    const double waited=wait_asleep();
    check_asleep();
    const long pages=runtime_undo_save();
    const double memory=ms_since(&t0)-waited;
    slot_now=(slot_now+1)%(UNDO_SAVES+1);
    born_at[slot_now]=runtime_threads_born();
    runtime_threads_save(slot_now);
    if (runtime_r2_rings) runtime_r2_rings(slot_now,0);
    const double all=latest_save=ms_since(&t0);
    if (pages<0) { puts("R2 fast: a save failed, off"); r2_on=0; hide(0); return; }
    ++cost.n; cost.wait+=waited; cost.memory+=memory; cost.threads+=all-waited-memory; cost.pages+=pages;
    if (all>cost.worst) cost.worst=all;
    if (pages>cost.most) cost.most=pages;
    if (cost.n<REPORT) return;
    printf("R2 fast: %d saves: %.2f ms each (waiting for drawing threads %.2f, memory %.2f, threads %.2f), worst %.2f ms, "
           "%ld pages (most %ld), %d gave up waiting\n",cost.n,(cost.wait+cost.memory+cost.threads)/cost.n,cost.wait/cost.n,
           cost.memory/cost.n,cost.threads/cost.n,cost.worst,cost.pages/cost.n,cost.most,cost.late);
    if (pace.n) printf("R2 fast: %d frames shown: %.2f ms each, longest %.1f ms, %d over %d ms; idle %.1f ms each, least %.1f ms\n",
                       pace.n,pace.all/pace.n,pace.worst,pace.slow,SLOW_MS,pace.idle/pace.n,pace.least);
    fflush(stdout);
    memset(&cost,0,sizeof(cost)); memset(&pace,0,sizeof(pace));
}
/* The next shown frame got its turn after work that was done at `done`: what did the last one take? */
static void time_shown(const struct timespec *done) {
    const struct timespec before=started;
    clock_gettime(CLOCK_MONOTONIC,&started);
    const int length=after_rewind; after_rewind=0;
    const double idle=ms_between(done,&started), shown=ms_between(&before,&started);
    if (!before.tv_sec || !in_fight) return;
    if (length && r2_every) {
        every.late+=idle<=0.3; every.slow+=shown>SLOW_MS; every.idle+=idle;
        if (every.n<=1 || idle<every.least) every.least=idle;
        if (shown>every.worst) every.worst=shown;
    } else if (length) printf("R2 fast: test %d: after going back %d frames the game was %s: %.1f ms to spare, frame took %.1f ms\n",
                       tests,length,idle>0.3 ? "in time" : "LATE",idle,shown);
    if (!pace.n || idle<pace.least) pace.least=idle;
    ++pace.n; pace.all+=shown; pace.idle+=idle;
    if (shown>pace.worst) pace.worst=shown;
    if (shown<=SLOW_MS) return;
    ++pace.slow;
    static int lines;
    if (++lines<=SLOW_LINES) printf("R2 fast: slow frame: %.1f ms (save %.1f, game logic %.1f, finishing the last picture %.1f, idle %.1f)%s\n",shown,
                                    latest_save,ms_between(&at_top,&at_draw),ms_between(&at_draw,&at_wait),idle,length ? ", a rewind" : "");
}
/* A thread the game started since save `slot` must be done before its memory goes back (runtime_thread.c): online
 * rewinds (online_rewind) and the R2 test (fast_rewind). */
static void wait_new_threads(int slot) {
    /* SPARTAN_R2_THREAD_WAIT=<ms> (tests): the longest wait (default 100); 0 rewinds without waiting, as before the fix. */
    static int wait_new=-1;
    if (wait_new<0) { const char *e=getenv("SPARTAN_R2_THREAD_WAIT"); wait_new=e && *e ? atoi(e) : 100; if (wait_new<0) wait_new=0; }
    if (wait_new) {
        struct timespec b0; clock_gettime(CLOCK_MONOTONIC,&b0);
        char names[160];
        const int running=runtime_threads_wait_born(born_at[slot],wait_new,names,sizeof names);
        const double took=ms_since(&b0);
        static int told;
        if ((running || took>=1.0) && told++<40)
            printf("R2 fast: rewind waited %.1f ms for threads started since the save%s%s%s\n",took,
                   running ? "; STILL RUNNING: " : "",running ? names : "",running ? " (the rewind goes on)" : "");
    }
}
static void fast_rewind(uint32_t frame) {
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC,&t0);
    const double waited=wait_asleep();
    if (checked) run_job(COPY_SECOND);
    const int slot=(slot_now+(UNDO_SAVES+1)-(int)saves_back)%(UNDO_SAVES+1);
    wait_new_threads(slot);
    const int rings=!runtime_r2_rings || runtime_r2_rings(slot,1);
    const double gpu=ms_since(&t0)-waited;
    const long pages=runtime_undo_rewind(saves_back);
    const double memory=ms_since(&t0)-waited-gpu;
    int lost; const int threads=runtime_threads_restore(slot,&lost);
    const double all=ms_since(&t0);
    if (pages<0) { puts("R2 fast: a rewind failed, off"); r2_on=0; return; }
    slot_now=slot;
    if (!r2_every) printf("R2 fast: test %d: back %d frames (%u to %u) in %.2f ms (drawing threads %.2f, GPU %.2f%s, memory %.2f, threads %.2f), "
           "%ld pages, %d threads, %d asleep elsewhere\n",tests,span_now,frame,start_frame,all,waited,gpu,rings ? "" : " STILL BUSY",memory,
           all-waited-gpu-memory,pages,threads,lost);
    if (checked) {
        const uint64_t differ=run_job(COUNT_FIRST);
        printf("R2 fast: test %d: %" PRIu64 " pages differ from the full copy:",tests,differ); print_areas();
    }
    fflush(stdout);
    correcting=r2_guess && state==RUN;
    if (correcting) printf("R2 fast: test %d: guessed wrong in %d of %d frames\n",tests,runtime_r0_guess(0),span_now);
    runtime_r0_rewind(start_frame,frame,correcting);
    saves_back=0;
    state=RERUN;
    /* The drawing threads sleep: what they draw from here on belongs to the replay. */
    memset(&replay,0,sizeof(replay)); rewind_took=all;
    sounds_rewound();
    hide(1);
}
/* SPARTAN_R2_EVERY: a replay has come to `frame`. */
static void every_frame(uint32_t frame) {
    if (frame==start_frame+1) { fast_save(); if (!r2_on) return; }
    if (frame<target_frame) return;
    const int same=runtime_r0_rewind_result()<0;
    const double work=rewind_took+replay.logic+replay.finish+replay.build+(span_now==1 ? latest_save : 0);
    ++every.n; every.same+=same; every.work+=work;
    if (work>every.most) every.most=work;
    sounds_replayed();
    every.silent+=sounds_silent; every.fresh+=sounds_new; every.gone+=sounds_gone;
    after_rewind=span_now;
    if (span_now>1) wait_asleep();                  /* (a save waits too) or the last hidden picture is shown, black */
    if (every.n<EVERY_RUN && same) {                /* show one new frame, then go back again */
        hide(0);
        ++start_frame; target_frame=frame+1; state=RUN;
        return;
    }
    good+=same;
    printf("R2 fast: test %d: every frame back %d: %d frames in a row, %d IDENTICAL; %.1f ms each, most %.1f; to spare %.1f ms, least %.1f; "
           "%d late, %d over %d ms, longest %.1f ms; sounds: %d not repeated, %d new, %d gone\n",tests,span_now,every.n,every.same,
           every.work/every.n,every.most,every.idle/every.n,every.least,every.late,every.slow,SLOW_MS,every.worst,
           every.silent,every.fresh,every.gone);
    char how[80]; snprintf(how,sizeof(how),"done, %d of %d identical so far",good,tests);
    finish(frame,how);
}
static void fast_frame(uint32_t frame) {
    if (undo_ready && mapped_then!=runtime_memory_changes) {
        /* Memory was mapped or released since the last save: there is no going back past that. */
        if (state!=IDLE) finish(frame,"cancelled: the game mapped or released memory");
        undo_ready=0;
    }
    if (!undo_ready) {
        if (frame<scene_frame+SETTLE) return;
        /* Idle time is short: first count the sleeping threads, a frame later copy the memory. */
        if (frame==scene_frame+SETTLE || asleep_normally<0) { count_asleep(); return; }
        const int begun=fast_start(frame);
        if (begun<=0) { if (!begun) scene_frame=frame; return; }      /* tries again later */
    }
    else if (state==RUN && frame>=target_frame) {
        fast_rewind(frame);    /* this frame is not saved: back from the save before it */
        return;
    } else if (state==RERUN && r2_every) { every_frame(frame); return; }
    else if (state==RERUN && frame<target_frame) return;         /* hidden frames are not saved */
    else if (correcting) { sounds_replayed(); fast_rewind(frame); return; }
    else { fast_save(); ++saves_back; }                            /* waits for the drawing threads */
    if (!r2_on) return;
    if (learning) {        /* are all drawing threads counted? */
        if (learn_asleep()) { printf("R2 fast: %ld pages changed in the pauses, %d drawing threads\n",changed,asleep_normally); next_frame=frame+2; }
        return;
    }
    if (state==RERUN && frame>=target_frame) {
        const long long diff=runtime_r0_rewind_result();
        if (diff<0) ++good;
        printf("R2 fast: test %d: %d frames played again: fight %s\n",tests,span_now,diff<0 ? "IDENTICAL" : "DIFFERENT");
        if (replay.n) printf("R2 fast: test %d: %d hidden frames: %.2f ms each (game logic %.2f, finishing the last picture %.2f, next picture %.2f); "
                             "rewind %.1f + replay %.1f + save %.1f = %.1f ms\n",tests,replay.n,(replay.logic+replay.finish+replay.build)/replay.n,
                             replay.logic/replay.n,replay.finish/replay.n,replay.build/replay.n,rewind_took,replay.logic+replay.finish+replay.build,
                             latest_save,rewind_took+replay.logic+replay.finish+replay.build+latest_save);
        sounds_replayed();
        if (checked) {
            const uint64_t differ=run_job(COUNT_SECOND);
            printf("R2 fast: test %d: %" PRIu64 " pages differ from the first run:",tests,differ); print_areas();
            write_diffs(tests);
        }
        char how[80]; snprintf(how,sizeof(how),"done, %d of %d identical so far",good,tests);
        finish(frame,how);
        after_rewind=span_now;
    } else if (state==IDLE && frame>=scene_frame+SETTLE && frame>=next_frame) {
        static const int lengths[]={1,2,3,4,6,8};
        const int length=lengths[tests%6];
        span_now=length<r2_most ? length : r2_most;
        ++tests; start_frame=frame; target_frame=frame+(uint32_t)span_now; scenes_at_save=scenes_seen; saves_back=0;
        checked=tests<=r2_check && find_pieces(1);
        if (checked) run_job(COPY_FIRST);
        state=RUN; memset(&every,0,sizeof(every));
        if (r2_guess) runtime_r0_guess(start_frame);
    }
}

/* ---- online rollback (R4, D:\EoH recomp\rollback-r4-plan.md) ----
 * Every frame is saved at the top of the main loop, labelled with the fight frame that last ran (the online frame
 * records' "frame running"). probe.c guesses the other player's buttons when they are late and, when real ones
 * differ from a guess for a frame that already ran, asks for a replay from that frame (runtime_r2_play_again).
 * At the next top the memory goes back to the newest save before it; the network objects are kept as they are
 * (online_keep) and only "frame running" goes back; the frames up to where the game was are played hidden. */
static long long (*online_frame)(void);
static void (*online_keep)(int after, uint32_t frame);
static long long (*online_final)(void);
static long long online_want=-1;
void runtime_r2_online_final(long long (*final)(void)) { online_final=final; }
static uint32_t labels[UNDO_SAVES+1]; static unsigned label_count;     /* newest first: the frame each save follows */
static struct { int n, frames, most, short_of_saves, skipped, same_frame, hidden, hidden_saves; double ms, worst, undo_ms, hidden_ms; } back;
static long long fight_frame(void) { return r2_online ? online_frame() : runtime_r0_frame(); }
void runtime_r2_play_again(uint32_t frame) { if (r2_online && (online_want<0 || frame<online_want)) online_want=frame; }
int runtime_r2_ready(void) { return r2_on && r2_online && undo_ready && state==IDLE && !learning && label_count>0; }
/* Threads the game starts during an online fight wait until their frame is final (runtime_thread.c runtime_threads_hold):
 * on while saves are made, off (all run) outside. SPARTAN_R2_THREAD_HOLD=<ms>: the longest such wait (default 500;
 * 0 = off, as before: only the rewind's wait for running threads). */
static int gate_on;
static int hold_limit(void) {
    static int ms=-1;
    if (ms<0) { const char *e=getenv("SPARTAN_R2_THREAD_HOLD"); ms=e && *e ? atoi(e) : 500; if (ms<0) ms=0; }
    return ms;
}
static void gate_set(int on) {
    on=on && online_final && hold_limit()>0;
    if (on==gate_on) return;
    gate_on=on;
    runtime_threads_hold(on,hold_limit());
    uint64_t c[4]; runtime_threads_gate_counts(c);
    printf("R4: new threads %s until their fight frame is final (so far: %llu held, %llu thrown away by rewinds, "
           "%llu ran after %d ms)\n",on ? "wait" : "no longer wait",(unsigned long long)c[0],(unsigned long long)c[2],
           (unsigned long long)c[3],hold_limit());
    fflush(stdout);
}
/* The newest save whose frame is final: every thread born before it may run. */
static void gate_release(void) {
    if (!gate_on) return;
    long long final=online_final();
    if (online_want>=0 && online_want-1<final) final=online_want-1;      /* a correction is due from online_want */
    if (final<0) return;
    for (unsigned n=0;n<label_count;++n)
        if (labels[n]<=final) { runtime_threads_release(born_at[(slot_now+(UNDO_SAVES+1)-(int)n)%(UNDO_SAVES+1)]); return; }
}
static uint32_t save_at;                     /* the hidden frame of this replay that saves (online_rewind), 0: none */
static void online_label(uint32_t frame) {   /* a save after `frame` ran, newest first */
    memmove(labels+1,labels,(sizeof(labels)/sizeof(*labels)-1)*sizeof(*labels));
    labels[0]=frame;
    if (label_count<UNDO_SAVES+1) ++label_count;
}
static void online_rewind(uint32_t frame, unsigned n) {
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC,&t0);
    const long long final=online_final ? online_final() : -1;   /* before online_keep moves "frame running" back */
    wait_asleep();
    const int slot=(slot_now+(UNDO_SAVES+1)-(int)n)%(UNDO_SAVES+1);
    char dropped_names[160];
    const int dropped=runtime_threads_drop(born_at[slot],dropped_names,sizeof dropped_names);
    static int told_dropped;
    if (dropped && told_dropped++<40) {
        printf("R4: frame %u: the rewind threw away %d thread%s that had not run yet: %s\n",frame,dropped,dropped==1 ? "" : "s",
               dropped_names);
        fflush(stdout);
    }
    wait_new_threads(slot);
    if (runtime_r2_rings) runtime_r2_rings(slot,1);
    if (online_keep) online_keep(0,0);
    const long pages=runtime_undo_rewind(n);
    int lost; runtime_threads_restore(slot,&lost);
    if (pages<0) { puts("R4: a rewind failed: rollback off"); if (online_keep) online_keep(1,frame); r2_on=0; fflush(stdout); return; }
    slot_now=slot;
    start_frame=labels[n]; target_frame=frame; span_now=(int)(frame-start_frame);
    memmove(labels,labels+n,(label_count-n)*sizeof(*labels)); label_count-=n;
    /* The replay saves once more on its way, after the newest frame that ran with every player's real buttons (no
     * correction goes back to it or before). Without it, hidden frames made no save: with a slow other PC a correction
     * came almost every frame, and each went back to the same save from before the last replay, a frame deeper each
     * time (rb-run84: up to 62 frames, 110 ms frames on the fast PC). */
    save_at=final>(long long)start_frame && final<(long long)frame ? (uint32_t)final : 0;
    if (online_keep) online_keep(1,start_frame);
    rewind_took=ms_since(&t0);
    ++back.n; back.frames+=span_now; back.ms+=rewind_took; back.undo_ms+=rewind_took;
    if (span_now>back.most) back.most=span_now;
    state=RERUN; memset(&replay,0,sizeof(replay));
    sounds_rewound();
    hide(1);
}
static void online_top(uint32_t frame) {
    if (undo_ready && mapped_then!=runtime_memory_changes) {
        if (state==RERUN) { hide(0); state=IDLE; }
        undo_ready=0; label_count=0; scene_frame=frame;
        printf("R4: frame %u: the game mapped or released memory, no going back for a moment\n",frame); fflush(stdout);
    }
    if (!undo_ready) {
        if (frame<scene_frame+SETTLE) return;
        if (frame==scene_frame+SETTLE || asleep_normally<0) { count_asleep(); return; }
        const int begun=fast_start(frame);
        if (begun<=0) { if (!begun) scene_frame=frame; return; }
        labels[0]=frame; label_count=1;
        printf("R4: rollback ready at fight frame %u\n",frame); fflush(stdout);
        return;
    }
    if (state==RERUN) {
        if (frame<target_frame) {                               /* a hidden frame */
            if (frame==save_at && label_count && labels[0]<frame) {
                save_at=0;
                fast_save();
                if (!r2_on) return;
                online_label(frame);
                ++back.hidden_saves;
                gate_release();
            }
            return;
        }
        hide(0); state=IDLE; after_rewind=span_now;
        back.ms+=replay.logic+replay.finish+replay.build;
        back.hidden+=replay.n; back.hidden_ms+=replay.logic+replay.finish+replay.build;
        const double all=rewind_took+replay.logic+replay.finish+replay.build;
        if (all>back.worst) back.worst=all;
        sounds_replayed();
    }
    if (online_want>=0) {
        const uint32_t from=(uint32_t)online_want; online_want=-1;
        unsigned n=0;
        while (n<label_count && labels[n]+1>from) ++n;
        if (n<label_count && labels[n]<frame) { online_rewind(frame,n); return; }
        ++back.short_of_saves;
        printf("R4: frame %u: CANNOT go back to frame %u (oldest save follows frame %u): the copies may differ from here\n",
               frame,from,label_count ? labels[label_count-1] : 0);
        fflush(stdout);
    }
    /* A frame in which the fight did not move on (waiting for the other player's buttons, standing still to stay level)
     * makes no new save: each made one with the same label, and during slow replays a run of them pushed every older
     * save out (rb-run34: twelve saves all after frame 3507, so corrections back to 3499-3507 could not go back). The
     * first save with this label (made right after the frame ran) stays the way back: the replayed next frame still
     * takes the waiting steps' random numbers (net_taken_at in probe.c counts them), and nothing else in the fight
     * depends on the waiting frames (the other PC never had them). */
    if (!learning && label_count && labels[0]==frame) { ++back.same_frame; gate_release(); return; }
    fast_save();
    if (!r2_on) return;
    online_label(frame);
    gate_release();
    if (learning) {        /* are all drawing threads counted? */
        if (learn_asleep()) printf("R4: %ld pages changed in the pauses, %d drawing threads\n",changed,asleep_normally);
    }
    if (cost.n==0 && back.n) {          /* fast_save just printed its 300-save report */
        printf("R4: %d replays, %.1f frames back on average (most %d), %.2f ms each with the replay (worst %.1f); %d could not go back far enough; "
               "%d frames without a new save (the fight did not move on); %d saves in replays; going back %.2f ms each, %.2f ms per hidden frame\n",
               back.n,(double)back.frames/back.n,back.most,back.ms/back.n,back.worst,back.short_of_saves,back.same_frame,
               back.hidden_saves,back.undo_ms/back.n,back.hidden ? back.hidden_ms/back.hidden : 0.0);
        if (gate_on) {
            uint64_t c[4]; runtime_threads_gate_counts(c);
            printf("R4: new threads so far: %llu waited for their frame, %llu thrown away by rewinds, %llu ran after the time limit\n",
                   (unsigned long long)c[0],(unsigned long long)c[2],(unsigned long long)c[3]);
        }
        fflush(stdout);
        memset(&back,0,sizeof(back));
    }
}

static void top_work(void) {
    if (!r2_on) return;
    const long long now=fight_frame();      /* the fight frame about to run, -1 outside a recorded fight */
    if (now<0) {
        if (state!=IDLE) finish(0,"cancelled: paused or the fight ended");
        next_frame=scene_frame=0; undo_ready=in_fight=0; started.tv_sec=0; note_count=notes_from=notes_replayed=0;
        return;
    }
    const uint32_t frame=(uint32_t)now;
    if (scenes_seen!=scenes_at_save) {
        if (state==RUN) finish(frame,"cancelled: a scene started or ended");
        scene_frame=frame; scenes_at_save=scenes_seen;
        if (state==RERUN) { printf("R2: test %d: a scene started or ended in the rerun\n",tests); fflush(stdout); }
    }
    if (r2_fast) {
        struct timespec ended; clock_gettime(CLOCK_MONOTONIC,&ended);
        if (hidden) {
            ++replay.n; replay.logic+=ms_between(&at_top,&at_draw);
            replay.finish+=ms_between(&at_draw,&at_wait); replay.build+=ms_between(&at_wait,&ended);
        }
        latest_save=0; in_fight=1;
        if (r2_online) online_top(frame); else fast_frame(frame);
        return;
    }
    if (state==RUN && frame>=target_frame) rewind_now(frame);
    else if (state==RERUN && frame>=target_frame) compare(frame);
    else if (state==IDLE && frame>=scene_frame+SETTLE && frame>=next_frame) {
        static const int lengths[]={0,1,2,4,8};
        const int length=lengths[tests<4 ? tests : 4];
        save(frame,length<r2_most ? length : r2_most);
    }
    if (state==RUN && target_frame==frame) rewind_now(frame);      /* length 0: put back at once */
    if (state==RERUN && target_frame==start_frame) compare(frame);
}
/* Called at the top of every game frame, on the game thread. */
void runtime_r2_frame(void) {
    game_thread=pthread_self();
    top_work();
    if (r2_online) gate_set(r2_on && r2_fast && undo_ready && in_fight && label_count>0);
    sound_frame=(uint32_t)fight_frame();      /* a rewind changed it */
    /* SPARTAN_R2_SHOTS=<n>: a picture of every n-th fight frame (SPARTAN_FRAME_DUMP_TRIGGER), to compare runs. */
    static int shots=-1; static uint32_t shot;
    if (shots<0) { const char *e=getenv("SPARTAN_R2_SHOTS"); shots=e ? atoi(e) : 0; }
    if (shots>0 && in_fight && !hidden && sound_frame!=shot && sound_frame%(uint32_t)shots==0) {
        const char *trigger=getenv("SPARTAN_FRAME_DUMP_TRIGGER");
        FILE *f=trigger ? fopen(trigger,"w") : NULL;
        if (f) fclose(f);
        shot=sound_frame;
    }
    if (wait_owed && !hidden) {
        const uint64_t flag=wait_owed; wait_owed=0;
        struct timespec done; clock_gettime(CLOCK_MONOTONIC,&done);
        runtime_eventflag_wait(flag,1,0x21);            /* as FUN_00ca4ce0 does: any bit, clear */
        time_shown(&done);
    }
    clock_gettime(CLOCK_MONOTONIC,&at_top);
}
void runtime_r2_scene(void) { ++scenes_seen; }

/* The sound library's memory: host memory, which no save or rewind covers (probe.c, eoh_cri_memory_install). */
void *runtime_sound_alloc(size_t size) {
#ifdef _WIN32
    void *p=_aligned_malloc(size ? size : 1,64);
#else
    void *p=aligned_alloc(64,(size+64)&~(size_t)63);
#endif
    return p ? memset(p,0,size) : NULL;
}
void runtime_sound_free(void *p) {
#ifdef _WIN32
    _aligned_free(p);
#else
    free(p);
#endif
}

/* Online rollback: frame gives the fight frame that last ran (-1: no online fight), keep(0,0) copies the network
 * objects aside before memory goes back and keep(1,f) puts them back with "frame running" set to f. */
int runtime_r2_online_init(unsigned char *image, long long (*frame)(void), void (*keep)(int after, uint32_t frame)) {
    r2_fast=1; r2_online=1; runtime_threads_verbose=0;
    online_frame=frame; online_keep=keep;
    runtime_flag_wait_hook=frame_wait;
    busy_test_init();
    snprintf(r2_dir,sizeof(r2_dir),"%s",".");
    r2_image=image; r2_on=1; runtime_keep_locks=1;
    puts("R4: online rollback on: every fight frame is saved, late buttons are guessed and wrong guesses replayed");
    fflush(stdout);
    return 1;
}

int runtime_r2_init(unsigned char *image, const char *dir) {
    const char *e=getenv("SPARTAN_R2");
    if (!e || (strcmp(e,"1") && strcmp(e,"2"))) return 0;
    r2_fast=e[0]=='2'; runtime_threads_verbose=!r2_fast;
    e=getenv("SPARTAN_R2_FRAMES");
    if (e && atoi(e)>0) r2_most=atoi(e);
    e=getenv("SPARTAN_R2_CHECK");
    if (e) r2_check=atoi(e);
    e=getenv("SPARTAN_R2_GUESS");
    r2_guess=e && !strcmp(e,"1");
    e=getenv("SPARTAN_R2_EVERY");
    r2_every=r2_fast && !r2_guess && e && !strcmp(e,"1");
    if (r2_fast) runtime_flag_wait_hook=frame_wait;
    busy_test_init();
    snprintf(r2_dir,sizeof(r2_dir),"%s",dir);
    r2_image=image; r2_on=1; runtime_keep_locks=1;
    printf("R2: save and rewind test on (up to %d frames%s)\n",r2_most,r2_fast ? ", fast mode" : "");
    fflush(stdout);
    return 1;
}
