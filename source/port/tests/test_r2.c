// SPDX-License-Identifier: GPL-2.0-or-later
/* Rollback step R2's save and rewind test (src/runtime_r2.c) without the game: a fake fight whose state
 * lives in a fake heap page. Its memory is put back, its inputs replayed, and it must end up the same.
 * A second fight also depends on memory that is not restored: the test has to notice. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"

void (*runtime_pad_r0_hook)(uint32_t *buttons, uint8_t sticks[4], uint8_t *l2, uint8_t *r2);
int runtime_file_reading, runtime_file_hold, runtime_keep_locks;
uint32_t runtime_guest_code_offset(uint64_t value) { (void)value; return 7; }
const char *runtime_thread_current_name(void) { return "test"; }

int runtime_threads_verbose;
uint64_t runtime_memory_changes;
/* A drawing thread that is busy in some frames: it writes to its page while the game stands still, and is not asleep.
 * "low": already when the threads are counted (the crash of 2026-12-25); "slow": later, for longer than a save waits;
 * "late": never counted, still busy at each save, and asleep a moment after it. */
static int low, slow, late; static long long finished=-1;
static unsigned char *drawing;      /* its page: a word of the fight's drawing state, then its own scratch */
static int busy(void) { const long long f=runtime_r0_frame(); return (low && f>=58 && f<66) || (late && f>=58 && f<100 && f!=finished) || (slow && f>=64 && f<70); }
int runtime_threads_save(int slot) { (void)slot; if (drawing && busy()) { ++drawing[64]; if (late) { ++*(uint32_t *)(void *)(drawing+128); finished=runtime_r0_frame(); } } return 0; }
int runtime_threads_restore(int slot, int *lost) { (void)slot; *lost=0; return 0; }
uint64_t runtime_threads_born(void) { return 0; }
int runtime_threads_wait_born(uint64_t since, int max_ms, char *names, size_t size) { (void)since; (void)max_ms; if (names && size) names[0]=0; return 0; }
void runtime_threads_hold(int on, int max_ms) { (void)on; (void)max_ms; }
int runtime_threads_release(uint64_t upto) { (void)upto; return 0; }
int runtime_threads_drop(uint64_t since, char *names, size_t size) { (void)since; if (names && size) names[0]=0; return 0; }
void runtime_threads_gate_counts(uint64_t out[4]) { out[0]=out[1]=out[2]=out[3]=0; }
int runtime_eventflag_sleepers(void) { return low || slow || late ? 15-busy() : 0; }
int (*runtime_flag_wait_hook)(uint64_t id);
void (*runtime_flag_woken_hook)(void);
int32_t runtime_eventflag_wait(uint64_t id, uint64_t bits, uint32_t mode) { (void)id; (void)bits; (void)mode; return 0; }
void runtime_eventflag_compare(int save) { (void)save; }
void *runtime_thread_tls(uint64_t *size) { static char tls[64]; *size=sizeof(tls); return tls; }

/* Four pages for each heap runtime_r2.c knows (App first). */
enum { HEAPS=10 };
static const uint64_t heaps[HEAPS]={0x1004000000,0x100ae00000,0x100f200000,0x1011200000,0x1013200000,0x1015200000,0x100ce00000,
                                    0x1017200000,0x1018200000,0x1000000000};
enum { HEAP=4*4096, MT_STATE=0x22886f0, MT_INDEX=0x2028f30 };
static unsigned char *memory, *image;
static int doubled;     /* above 1920x1080 the two video memory heaps are twice as big and what follows them moves up */
size_t runtime_memory_ranges(RuntimeRange *out, size_t max, uint64_t *span) {
    *span=HEAPS*HEAP;
    size_t n=0;
    for (;n<HEAPS && n<max;++n) out[n]=(RuntimeRange){heaps[n],HEAP,n*HEAP,memory+n*HEAP,3,0,0};
    /* Video memory (never saved), then a segment the C library's heap grew by. */
    out[n++]=(RuntimeRange){0x1058200000,0x20000000ull<<doubled,0,NULL,0x33,0,0};
    out[n++]=(RuntimeRange){0x1058200000+(0x20000000ull<<doubled),0x40000000ull<<doubled,0,NULL,0x33,0,0};
    out[n++]=(RuntimeRange){doubled ? 0x1121810000 : 0x10c1810000,HEAP,HEAPS*HEAP,memory+HEAPS*HEAP,3,1,0};
    return n;
}

static uint32_t outside;        /* state no area covers */
static int sounds, plays;        /* frames run; sounds really started */
static void sound(uint32_t frame) {
    RuntimeSoundResult r;
    if (runtime_sound_again(0x8d2020,frame%5,&r)) { assert(r.value==frame*3); return; }
    ++plays; r=(RuntimeSoundResult){frame*3,0};
    runtime_sound_called(0x8d2020,frame%5,&r);
}
static void frame(uint32_t live, int depends_on_outside) {
    runtime_r2_frame();
    const long long now=runtime_r0_frame();
    uint32_t b=live; uint8_t sticks[4]={128,128,128,128}, l2=0, r2=0;
    runtime_pad_r0_hook(&b,sticks,&l2,&r2);
    uint32_t *value=(uint32_t *)(void *)(memory+4096);
    *value=*value*31+b+(depends_on_outside ? outside : 0);
    ++outside; ++sounds;
    if (drawing) *(uint32_t *)(void *)drawing=*(uint32_t *)(void *)drawing*13+b;
    if (now>=0) { sound((uint32_t)now); sound((uint32_t)now); }      /* the same one twice */
    uint32_t *index=(uint32_t *)(void *)(image+MT_INDEX);
    uint64_t *state=(uint64_t *)(void *)(image+MT_STATE);
    uint32_t *segment=(uint32_t *)(void *)(memory+HEAPS*HEAP+4096);
    *segment=*segment*17+*value;
    *index=(*index+1+(*segment>>8&3))%624;
    state[*index]^=*value;
}
static void fight(int depends_on_outside, uint32_t frames) {
    runtime_r0_scene_begin("ccSceneBattleRoundBegin");
    /* Count fight frames, not calls: rewound frames run again. */
    for (int guard=0;runtime_r0_frame()<(long long)frames && guard<100000;++guard)
        frame((uint32_t)(runtime_r0_frame()*7+depends_on_outside)&0xff,depends_on_outside);
    runtime_r0_scene_begin("ccSceneBattleEnd");
    runtime_r2_frame();      /* the game runs on between fights */
}
static void env(const char *name, const char *value) {
#ifdef _WIN32
    _putenv_s(name,value);
#else
    setenv(name,value,1);
#endif
}

int main(int argc, char **argv) {
    doubled=argc>2 && !strcmp(argv[2],"doubled");
    const int fast=argc>1;          /* the undo log instead of full copies */
    image=calloc(1,0x4aa3000); memory=calloc(HEAPS+1,HEAP);
    assert(image && memory);
    low=argc>1 && !strcmp(argv[1],"low"); slow=argc>1 && !strcmp(argv[1],"slow");
    late=argc>1 && !strcmp(argv[1],"late");
    if (low || slow || late) drawing=memory+8*HEAP+4096;
    env("SPARTAN_R0","out/r2-test"); env("SPARTAN_R0_REPLAY","0"); env("SPARTAN_R2",fast ? "2" : "1");
    const int guess=argc>1 && !strcmp(argv[1],"guess");      /* wrong buttons first, then the real ones */
    if (guess) env("SPARTAN_R2_GUESS","1");
    const int each=argc>1 && !strcmp(argv[1],"every");       /* every frame goes back */
    if (each) env("SPARTAN_R2_EVERY","1");
    assert(runtime_r0_init(image)==1 && runtime_pad_r0_hook && runtime_keep_locks);
    fight(0,900);
    uint32_t real=0, segment=0;
    for (uint32_t i=0;i<900;++i) { real=real*31+(i*7&0xff); segment=segment*17+real; }
    uint32_t drawn=0; for (uint32_t i=0;i<900;++i) drawn=drawn*13+(i*7&0xff);
    if (drawing) assert(*(uint32_t *)(void *)drawing==drawn);   /* the busy thread's page went back with the fight */
    if (drawing) assert(runtime_r2_asleep()==15);               /* and saves wait for that thread too */
    assert(*(uint32_t *)(void *)(memory+4096)==real);        /* only the real buttons counted */
    assert(*(uint32_t *)(void *)(memory+HEAPS*HEAP+4096)==segment);    /* and each frame once, in the heap's later segment too */
    assert(runtime_r0_rewind_result()<0);   /* rewound and replayed: identical */
    assert(sounds>900);                     /* frames really ran again */
    if (fast) assert(plays==2*900);         /* their sounds did not */
    fight(1,900);
    assert(runtime_r0_rewind_result()>=0);  /* the unrestored value changed the replay */
    if (guess) { puts("PASS: R2 wrong guesses (the fight ends as if the real buttons had been there at once)"); return 0; }
    if (each) { puts("PASS: R2 rewind on every frame (the fight and its sounds are as if it never went back)"); return 0; }
    if (doubled) { puts("PASS: R2 above 1920x1080 (memory after the doubled video memory goes back too)"); return 0; }
    if (drawing) { printf("PASS: R2 with a drawing thread that is busy %s (its page goes back with the fight)\n",low ? "while the threads are counted" : late ? "at each save and asleep just after it" : "longer than a save waits"); return 0; }
    if (fast) { puts("PASS: R2 fast mode (the same fake fight, saved by changed pages only)"); return 0; }
    FILE *f=fopen("out/r2-test/r2-diff-9.txt","r"); assert(f);
    char line[200]; int app=0;
    while (fgets(line,sizeof(line),f)) app+=!strncmp(line,"App 1004001000 ",15);
    fclose(f); assert(app==1);
    puts("PASS: R2 save and rewind (fake fight replays identically; unrestored state is noticed)");
    return 0;
}
