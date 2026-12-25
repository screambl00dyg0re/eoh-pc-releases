// SPDX-License-Identifier: GPL-2.0-or-later
/* Rollback step R0's recorder (src/runtime_r0.c) without the game: a fake "fight" whose random state
 * depends on the pad, recorded once, replayed identically, then replayed with one disturbed frame. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#ifdef _WIN32
#include <windows.h>
#endif

void (*runtime_pad_r0_hook)(uint32_t *buttons, uint8_t sticks[4], uint8_t *l2, uint8_t *r2);

enum { MT_STATE=0x22886f0, MT_INDEX=0x2028f30, UNIT_ROOT=0x2094a60, LIFE_KEY=0x20a59b0 };
static unsigned char *image;

/* Two fake fighters laid out as the game's (see r0_fighters): manager, units, value table, gauges,
 * character position. */
typedef struct { void *left, *parent, *right; uint8_t pad, nil; uint8_t pad2[2]; uint32_t key; uint32_t value; } Node;
_Static_assert(__builtin_offsetof(Node,nil)==0x19 && __builtin_offsetof(Node,key)==0x1c &&
               __builtin_offsetof(Node,value)==0x20,"std::map node layout");
static unsigned char root[0x40], battle[0xa10], manager[0x60], units[2][0x8b0], chars[2][0x6400];
static void *gauge_list[2][32];
static unsigned char healths[2][0x100];       /* current +0x18, one bar +0x84 */
static unsigned char gauges[2][3][0x20];   /* three gauges each; current +0x18, maximum +0x1c */
static Node heads[2], table[2][3];
static void *unit_list[2];
static void put(void *at, size_t offset, const void *value, size_t n) { memcpy((unsigned char *)at+offset,value,n); }
static void fake_fighters(void) {
    void *p=root; put(image,UNIT_ROOT,&p,8);
    p=battle; put(root,0x28,&p,8);
    p=manager; put(battle,0xa08,&p,8);
    unit_list[0]=units[0]; unit_list[1]=units[1];
    void *first=unit_list, *last=unit_list+2;
    put(manager,0x50,&first,8); put(manager,0x58,&last,8);
    const uint32_t life_key=20; put(image,LIFE_KEY,&life_key,4);
    for (int u=0;u<2;++u) {
        const uint32_t team=(uint32_t)u, id=(uint32_t)u, active=0;
        put(units[u],0x100,&team,4); put(units[u],0x104,&id,4); put(units[u],0xb0,&active,4);
        p=chars[u]; put(units[u],0x50,&p,8);
        const float pos[3]={1.0f+u,2,3}; put(chars[u],0x80,pos,12);
        for (int g=0;g<3;++g) gauge_list[u][g]=gauges[u][g];
        p=gauge_list[u]; put(units[u],0x6e8,&p,8);
        p=healths[u]; put(units[u],0x358,&p,8);
        Node *h=&heads[u], *n=table[u];   /* keys 10 < 20 (root) < 30 */
        *h=(Node){&n[0],&n[1],&n[2],0,1,{0},0,0};
        n[1]=(Node){&n[0],h,&n[2],0,0,{0},20,1000};
        n[0]=(Node){h,&n[1],h,0,0,{0},10,5};
        n[2]=(Node){h,&n[1],h,0,0,{0},30,7};
        p=h; put(units[u],0x160,&p,8);
    }
}

static int frames, paused;
static void frame_memory(void);
/* One game frame: read the pad (through R0), then "draw random numbers" depending on it. */
static void frame(uint32_t live_buttons, int disturb, int hit) {
    uint32_t b=live_buttons; uint8_t sticks[4]={128,128,128,128}, l2=0, r2=0;
    runtime_pad_r0_hook(&b,sticks,&l2,&r2);
    frame_memory();
    uint32_t *index=(uint32_t *)(image+MT_INDEX);
    uint64_t *state=(uint64_t *)(image+MT_STATE);
    *index=(*index+1+(b&3)+(uint32_t)disturb)%624;
    state[*index]^=b*0x9e3779b97f4a7c15ull;
    /* Player 0's health falls to 0 with the replayed input; both fighters move. */
    float life; memcpy(&life,healths[0]+0x18,4); life=life>(float)(b&3) ? life-(float)(b&3) : 0; memcpy(healths[0]+0x18,&life,4);
    for (int u=0;u<2;++u) { float x; memcpy(&x,chars[u]+0x80,4); x+=(float)(b&7)-3.0f; memcpy(chars[u]+0x80,&x,4); }
    float other; memcpy(&other,gauges[0][1]+0x18,4); other-=(float)hit; memcpy(gauges[0][1]+0x18,&other,4); /* a hit the replay does not explain */
}

static void fight(int n, int disturb_at, int hit_at) {
    frames=0;
    for (int u=0;u<2;++u) for (int g=0;g<3;++g) { const float full[2]={300,300}; memcpy(gauges[u][g]+0x18,full,8); }
    for (int u=0;u<2;++u) { const float full=300; memcpy(healths[u]+0x18,&full,4); memcpy(healths[u]+0x84,&full,4); }
    for (int u=0;u<2;++u) { const float start[3]={1.0f+(float)u,2,3}; memcpy(chars[u]+0x80,start,12); }
    runtime_r0_scene_begin("ccSceneBattleRoundBegin");
    for (int i=0;i<300;++i) {
        if (i==150) runtime_r0_scene_begin("ccSceneBattleRoundBegin"); /* round 2 */
        if (i==180) { paused=1; runtime_r0_scene_begin("ccSceneBattlePause"); }
        if (i==280) { paused=0; runtime_r0_scene_end("ccSceneBattlePause"); }
        /* Live input differs every fight: replays must ignore it. */
        frame((uint32_t)(i*7+n*13)&0xff,i==disturb_at,i==hit_at);
    }
    runtime_r0_scene_begin("ccSceneBattleEnd");
}

/* Step R1's fake guest memory: 16 direct pages (guest address 0x1000000000) and 16 GPU-visible ones.
 * Direct page 0 changes every frame except in a pause, 1 in every frame, 2 once; GPU page 0 in every frame. */
enum { MEMORY=32*4096 };
#define GUEST ((uintptr_t)0x1000000000u)   /* a guest address, really mapped there on Windows */
static unsigned char *memory;
size_t runtime_memory_ranges(RuntimeRange *out, size_t max, uint64_t *span) {
    *span=MEMORY;
    if (max<2) return 0;
    out[0]=(RuntimeRange){GUEST,16*4096,0,memory,3,0,0};
    out[1]=(RuntimeRange){GUEST+16*4096,16*4096,16*4096,memory+16*4096,0x33,0,0};
    return 2;
}
int runtime_file_reading, runtime_file_hold, runtime_keep_locks;
uint32_t runtime_guest_code_offset(uint64_t value) { (void)value; return 7; }
const char *runtime_thread_current_name(void) { return "test"; }
int runtime_threads_verbose;
uint64_t runtime_memory_changes;
int runtime_threads_save(int slot) { (void)slot; return 0; }
int runtime_threads_restore(int slot, int *lost) { (void)slot; *lost=0; return 0; }
uint64_t runtime_threads_born(void) { return 0; }
int runtime_threads_wait_born(uint64_t since, int max_ms, char *names, size_t size) { (void)since; (void)max_ms; if (names && size) names[0]=0; return 0; }
void runtime_threads_hold(int on, int max_ms) { (void)on; (void)max_ms; }
int runtime_threads_release(uint64_t upto) { (void)upto; return 0; }
int runtime_threads_drop(uint64_t since, char *names, size_t size) { (void)since; if (names && size) names[0]=0; return 0; }
void runtime_threads_gate_counts(uint64_t out[4]) { out[0]=out[1]=out[2]=out[3]=0; }
int runtime_eventflag_sleepers(void) { return 0; }
int (*runtime_flag_wait_hook)(uint64_t id);
void (*runtime_flag_woken_hook)(void);
int32_t runtime_eventflag_wait(uint64_t id, uint64_t bits, uint32_t mode) { (void)id; (void)bits; (void)mode; return 0; }
void runtime_eventflag_compare(int save) { (void)save; }
void *runtime_thread_tls(uint64_t *size) { *size=0; return NULL; }
#ifdef _WIN32
static LONG CALLBACK fault(EXCEPTION_POINTERS *info) {   /* as probe.c's vectored_fault */
    const EXCEPTION_RECORD *r=info->ExceptionRecord;
    return r->ExceptionCode==EXCEPTION_ACCESS_VIOLATION && r->ExceptionInformation[0]==1 &&
           runtime_r1_fault(r->ExceptionInformation[1],info->ContextRecord->Rip,info->ContextRecord->Rsp)
               ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}
#endif
static int slow;   /* fight 4: lets the watching thread run */
static void change(int page) { ++*(uint32_t *)(void *)(memory+page*4096+64); }
/* Frames changed while playing and while paused in the pages file; -1,-1 when the page is not listed. */
static void page_counts(const char *path, unsigned long long want, int out[2]) {
    FILE *f=fopen(path,"r"); assert(f);
    char kind[16]; unsigned long long at; int live, still;
    out[0]=out[1]=-1;
    while (fscanf(f,"%15s %llx %d %d",kind,&at,&live,&still)==4) if (at==want) { out[0]=live; out[1]=still; }
    fclose(f);
}

static void frame_memory(void) {
#ifdef _WIN32
    if (slow && frames%10==0) Sleep(1);
#endif
    if (!paused) change(0);
    change(1);
    if (frames++==100) change(2);
    change(16);
}

static int file_lines(const char *path) {
    FILE *f=fopen(path,"r"); assert(f);
    int n=0, c;
    while ((c=fgetc(f))!=EOF) n+=c=='\n';
    fclose(f);
    return n;
}

int main(void) {
    image=calloc(1,MT_STATE+624*8);
#ifdef _WIN32
    memory=VirtualAlloc((void *)GUEST,MEMORY,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
#else
    memory=calloc(1,MEMORY);
#endif
    assert(memory);
    assert(image);
    const char *dir="out/r0-test";
#ifdef _WIN32
    _putenv_s("SPARTAN_R0",dir);
#else
    setenv("SPARTAN_R0",dir,1);
#endif
#ifdef _WIN32
    _putenv_s("SPARTAN_R1","1");
#else
    setenv("SPARTAN_R1","1",1);
#endif
#ifdef _WIN32
    _putenv_s("SPARTAN_R1_WRITERS","1");
    AddVectoredExceptionHandler(1,fault);
#endif
    fake_fighters();
    assert(runtime_r0_init(image)==1 && runtime_pad_r0_hook);
    runtime_r1_init(image,MT_STATE+624*8);
    runtime_r0_scene_begin("ccSceneBattleMain"); /* other scenes change nothing */
    fight(1,-1,-1);  /* recorded */
    fight(2,-1,-1);  /* identical replay */
    fight(3,200,-1); /* replay with one disturbed frame */
    slow=1;
    fight(4,-1,100); /* replay where only a fighter's value changes */
    assert(file_lines("out/r0-test/inputs.txt")==300);
    assert(file_lines("out/r0-test/fight-1.txt")==300);
    assert(file_lines("out/r0-test/fight-3.txt")==300);
    /* R1: 300 frames, paused from 180 to 280 (counted as a pause once it lasted 32). A page is first
     * looked at within 16 frames and its first change found within 16 more. */
    int c[2];
    const char *pages="out/r0-test/r1-pages-1.txt";
    page_counts(pages,GUEST,c); assert(c[0]>150 && c[0]<=200 && c[1]==0);  /* fight only */
    page_counts(pages,GUEST+4096,c); assert(c[0]>180 && c[1]>60 && c[1]<=68);   /* a side thread */
    page_counts(pages,GUEST+8192,c); assert(c[0]==1 && c[1]==0);                /* once */
    page_counts(pages,GUEST+12288,c); assert(c[0]==-1);                          /* never */
    page_counts(pages,GUEST+16*4096,c); assert(c[0]>180 && c[1]>60);
    assert(file_lines("out/r0-test/r1-frames-1.txt")==301);
#ifdef _WIN32
    FILE *w=fopen("out/r0-test/r1-writers-4.bin","rb"); assert(w);   /* 48-byte records, the thread's name last */
    unsigned char record[48]; int caught=0;
    while (fread(record,48,1,w)==1) { assert(!strcmp((char *)record+32,"test")); ++caught; }
    fclose(w); assert(caught>0);
    for (int p=0;p<32;++p) change(p);      /* every page is writable again after the fight */
    puts("PASS: R1 writer catching (read-only fake pages name their writers)");
#endif
    puts("PASS: R1 memory counter (fake pages: every frame, fight only, once and never)");
    /* The verdicts are printed; check them in the output file of this run. */
    puts("PASS: R0 recorder (see the R0: lines above: fight 2 identical, fight 3 differs at frame 201, fight 4 at 101 (fighters only))");
    return 0;
}
