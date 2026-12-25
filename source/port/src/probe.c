/* Minimal x86-64 native loader experiment. Not a PS4 emulator or game port. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <dirent.h>
#include <math.h>
#include <sched.h>
#include <SDL3/SDL.h>
#include "prepare_game.h"
#include "runtime.h"
#include "cpu_check.h"
#include "isa_rewrite.h"
#include "orb_hook.h"
#include "cheat_hook.h"
#include "qte_hook.h"
#include "switch_hook.h"
#include "actor_hook.h"
#include "player_hook.h"
#include "ledge_hook.h"
#include "damage_hook.h"
#include "menu_hook.h"
#include "graphics_hook.h"
#include "eoh_discord.h"
#include "gpu/spartanportgpu.h"
#ifdef SPARTAN_ONLINE_BUILD
#include "gpu/spartanportnet.h"
#endif
#if !defined(__x86_64__) || !defined(__GNUC__)
#error This prototype requires x86-64 GCC or Clang (including MinGW).
#endif
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <malloc.h>
#include <unistd.h>
#include <signal.h>
#include <ucontext.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#endif

typedef struct { uint64_t address, size, flags; } Segment;
typedef struct { uint64_t target, kind, value, addend; } Reloc;
static char (*names)[128];
static uint64_t import_count;
static unsigned char *image;
static size_t page_size;
typedef struct { uint64_t base, size, init, tls_address, tls_memsz, tls_filesz, tls_module; } LinkedModule;
static LinkedModule modules[16];
static uint64_t module_count;
static int entered_game;
static int gpu_enabled;
static unsigned cpu_missing_sets; /* CPU_SET_* the host lacks; the guest code needs them rewritten */
static IsaTable *isa_table; /* rewritten sites (--isa-rewrite); the fault handlers and the report read it */
static void eoh_audit_report(void);
static void eoh_scene_logs_at_exit(void);
static void loader_report_hook(void) {
    eoh_scene_logs_at_exit();
    eoh_audit_report();
    if (isa_table) isa_rewrite_report(isa_table, stdout);
    if (gpu_enabled) printf("GPU: copy waits yielded %llu times\n", spartanportgpu_copy_yields());
}
int vulkan_smoke(void);

static void fail(const char *message) { fprintf(stderr, "ERROR: %s\n", message); exit(1); }
static uint64_t read64(FILE *f) {
    unsigned char b[8];
    if (fread(b, 1, 8, f) != 8) fail("truncated boot file");
    uint64_t n = 0;
    for (int i = 7; i >= 0; --i) n = (n << 8) | b[i];
    return n;
}
static size_t round_page(size_t size) { return (size + page_size - 1) & ~(page_size - 1); }
static void *allocate(size_t size) {
    void *low=runtime_low_map(size,PROT_READ|PROT_WRITE);
    if (low) return low;
#ifdef _WIN32
    void *p = VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!p) fail("VirtualAlloc failed");
#else
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) fail("mmap failed");
#endif
    return p;
}
static void protect(void *p, size_t size, unsigned flags);
static int install_jump(uint64_t at, unsigned length, unsigned char *stub);
/* Eyes of Heaven frame pacing (experiment, SPARTAN_EOH_FRAME_INTERVAL=1). The engine's frame
 * object (pointer at eboot 0x22af8a0, made by FUN_00cb8180) holds at +0xd8 the vblanks per game
 * frame; the game sets 2 (30 FPS). The vblank thread (FUN_00ca77b0) wakes the game every that many
 * vblanks with "if (count < n && ++count == n)", so changing n from 2 to 1 between two vblanks
 * can leave count at 1 for good (the game hangs). Instead the four reads of the field use 1 from
 * the start: the vblank thread and the rate helpers FUN_00cb8630, FUN_00cb8660 (59.94 / n frames
 * per second) and FUN_00cb8690 (microseconds per frame).
 *
 * The game logic still steps once per frame, so at 60 FPS it runs at double speed. Like the PS3
 * version's community 60 FPS patch (RPCS3, SutandoTsukai181), the battle time scale is halved: the
 * float at eboot 0x2237ab8 (1.0 normally, lower in slow motion) multiplies character animation
 * speed (FUN_00890170, FUN_00890790, ...) and timed effects (FUN_00881280). Its eight resets to 1.0
 * store 0.5 instead; the slow-motion store in the duel timer update (0x337376, FUN_003372e0) goes
 * through a stub that halves the requested scale; the two "back at normal speed" checks
 * (FUN_00250430, FUN_0080eeb0) compare with 0.5. Frame-counted logic (integer timers) still runs
 * twice as fast. */
typedef struct { uint64_t at; unsigned char length, from[72], to[72]; } EohPatch;
static unsigned char *eoh_patch_to(EohPatch *p, size_t count, uint64_t at) {
    for (size_t i=0;i<count;++i) if (p[i].at==at) return p[i].to;
    fail("internal: 60 FPS patch list");
    return NULL;
}
static void eoh_put_rel32(unsigned char *p, uint64_t next, uint64_t target) {
    int32_t rel=(int32_t)(int64_t)(target-next);
    memcpy(p,&rel,4);
}
/* Frame-counted game tasks (their timers count frames, not the time scale) run on every second
 * call at 60 FPS, so they keep their 30 FPS timing: each listed task function starts with a jump to
 * a stub that flips a counter and returns on every other call, else runs the moved first
 * instructions and jumps back. Task names and functions come from their registrations
 * (FUN_0092e300(task, name, ...) then functor[2] = function). SPARTAN_EOH_HALF_RATE: a comma list
 * of names to use instead of the default ones, or "none". */
/* gated: instead of its own every-other-call counter, the task follows EOH_UI_GATE (see the gated
 * stub below): menus and cutscenes read button presses, so they run on the frames the pad code
 * (runtime_pad_set_frame_gate) lets button changes through, and on every frame during a fight. */
typedef struct { const char *name; uint64_t at; unsigned char length, code[12]; int fallback, gated; } EohTask;
static const EohTask eoh_tasks[]={
    /* Fight intro. Not by default any more: half rate made the stage flyover move 30 times a second.
     * It runs every frame now; its two per-call steps (the flyover camera, FUN_0031f7f0, and the
     * fade wait +0x160 in FUN_00877110) are halved in eoh_frame_interval, and its other states wait
     * for fades or for intro actions, which already keep 30 FPS time. */
    {"ccSceneBattleBegin::UpdateState",0x877a50,7,{0x48,0x8b,0x8f,0x38,1,0,0},0,0},
    {"ccSpeakingLineManager::Ctrl",0x8fdff0,9,{0x48,0x83,0xc7,0x18,0xe9,0x27,0x31,0x56,0},1,0}, /* jmp at +4 */
    /* Subtitle card of a speaking line (vtable 0x1f8fbb0 slot 4). Its "shown" state (0x8fd0c0)
     * takes 3000/30.0 off the display time at +0x18c on every call and closes the card at 0, so at
     * 60 FPS cards vanished halfway through the line. One card at a time: the speaking line
     * manager (singleton) deletes the old card before FUN_008fdf30 makes the next. */
    {"ccUiSubtitle::Ctrl",0x8fce60,5,{0x55,0x48,0x89,0xe5,0x53},1,0},
    {"ccGimmickManager::Ctrl",0x353ca0,6,{0x55,0x48,0x89,0xe5,0x41,0x57},1,0},           /* stage hazards */
    {"ccStageObjectManager::CtrlBattle",0x85b660,6,{0x55,0x48,0x89,0xe5,0x41,0x56},1,0},
    /* ccUiManager::Ctrl only updates the menu button reader ([0x2237a40]+0x1f8, FUN_00936bf0), which
     * copies the engine pad's pressed/repeat masks. Not by default since 2026-11-19: gated (PR #35), a
     * menu updating every frame saw each press on two frames (measured: 2 frames per press), so
     * Speedwagon's line was skipped as soon as it began and cursors moved twice. */
    {"ccUiManager::Ctrl",0x9870f0,7,{0x48,0x8b,0xbf,0xf8,1,0,0},0,2}, /* gated: menu gate */
    {"ccUiLoading::Ctrl",0x85d480,5,{0x55,0x48,0x89,0xe5,0x53},1,0},
    /* Story cutscenes (ccSceneDemo, vtable 0x1f65870 slot 5): its update FUN_005fd010 steps the
     * scene's state machine (+0x140, FUN_0108db10), which runs the cutscene object (scene +0x398,
     * FUN_0060cf50). That object counts the cutscene frame at +0x44 as a whole number, one per
     * call, and hands it to every animation, camera and effect, so at 60 FPS story cutscenes and
     * their voice lines ran twice as fast (measured 2026-11-17: x0.51). On every second frame
     * they keep the PS4's 30 updates per second; drawing still runs every frame. */
    {"ccSceneDemo::Update",0x5fd010,5,{0x55,0x48,0x89,0xe5,0x53},1,1}, /* gated: "X to advance" boxes */
    /* Screen fades: not by default since 2026-11-19, they run every frame with half steps
     * (eoh_ui_steps_60fps). Half rate kept their length but updated them 30 times a second. */
    {"FadeMng Ctrl",0x9690c0,5,{0x55,0x48,0x89,0xe5,0x53},0,0},
    /* Hit stop, the global freeze and slow motion: FUN_003372e0 counts each player's hit stop
     * (+0x38.., set by FUN_003378c0 from the hit's frames at +0x250), the freeze (+0x60) and the
     * slow-motion length (+0x78) down by one per call, so at 60 FPS they last half as long.
     * Not by default: tried 2026-11-12, at half rate hits registered twice on consecutive frames
     * (openers 100,100 / 400,400 17 ms apart) and rush hits came every frame, because a hit stop
     * request is then picked up a frame late. Doubling the frames in FUN_003378c0 instead changed
     * nothing (rush still 14-15 hits), so hit stop does not set the rush's length. */
    {"ccDuelTimerManager::Update",0x3372e0,6,{0x55,0x48,0x89,0xe5,0x41,0x57},0,0},
    {"ccDuelManager::Update",0x32aae0,5,{0x55,0x48,0x89,0xe5,0x53},0,0},
    {"ccDuelEndDemo::Ctrl",0x8c69a0,5,{0x55,0x48,0x89,0xe5,0x53},0,0},
    {"ccLiveTalkManager::Ctrl",0x38b1b0,6,{0x55,0x48,0x89,0xe5,0x41,0x57},0,0},
    {"ccBattleScreenManager::Ctrl",0x2dc040,6,{0x55,0x48,0x89,0xe5,0x41,0x57},0,0},
};
static int eoh_task_listed(const char *list, const char *name) {
    size_t n=strlen(name);
    for (const char *s=list; (s=strstr(s,name)); s+=n)
        if ((s==list || s[-1]==',') && (s[n]==',' || !s[n])) return 1;
    return 0;
}
/* Code cave (zero padding after the code, 0x1e1bac8-0x1e1c000) used by the 60 FPS patches. */
enum { EOH_MACHINE_STUB=0x1e1bad0 /* 30 bytes, see MACHINE_INC */,
       EOH_STUBS=0x1e1bb40, EOH_SLOT=56, EOH_STUBS_END=0x1e1bda8 /* 11 half-rate slots (stubs up to 50 bytes) */,
       EOH_GIMMICK_STUB=0x1e1bda8 /* 54 bytes, see GIMMICK_CALL */,
       EOH_CAMERA_STUB=0x1e1bde0 /* 23 bytes */, EOH_INTRO_WAIT_STUB=0x1e1be00 /* 34 bytes */,
       EOH_CLOCK_STUBS=0x1e1be40 /* 186 bytes, see eoh_half_clock */,
       EOH_PARITY=0x1e1bf00 /* byte: flips once per game frame */, EOH_COUNT_STUB=0x1e1bf08,
       EOH_STATE_STUB=0x1e1bf18, EOH_INT_STUB=0x1e1bf40, EOH_ANIM_STUB=0x1e1bf60 /* 67 bytes */,
       /* 0x1e1bfa6-0x1e1bfbb and 0x1e1bfe4-0x1e1bffb are free (the guide stubs moved out) */
       EOH_DEMO_NOW=0x1e1bfa4 /* byte: a story cutscene runs with SPARTAN_EOH_DEMO_SMOOTH (scene hooks) */,
       EOH_FX_NOW=0x1e1bfa5 /* byte: story exploration runs, no fight or cutscene in it (scene hooks, eoh_fx_flag) */,
       EOH_UI_COUNTS=0x1e1bfc0 /* 4 dwords: UI animation steps by clock (see eoh_frame_interval) */,
       EOH_UI_FACTORS=0x1e1bfd0, EOH_UI_LAST=0x1e1bfe0 /* last raw step */,
       EOH_UI_GATE=0x1e1bffc /* byte, set by the pad code each frame: 0 skip, 1 run (half rate), 2 every frame */,
       EOH_MENU_GATE=0x1e1bffd /* byte, the same for menus; 1 on every frame outside fights with Fast menus */,
       EOH_FAST_NOW=0x1e1bffe /* byte: the Fast menus setting, copied by the pad code each frame */,
       EOH_INSIDE=0x1e1bfff /* byte: how many half-rate tasks are running right now */ };
static volatile int eoh_battle_now; /* a fight is running (ccSceneBattleMain), set by the scene hooks */
static int eoh_fx_used;   /* an exploration effect read stub is installed (60 FPS): EOH_FX_NOW is written then */
static uint64_t eoh_explore_scene;  /* the running ccSceneAdvFreeWalk (story exploration), 0: none (scene hooks) */
static int eoh_60fps_active;        /* set by eoh_frame_interval when 60 FPS is on (eoh_fps_sites_install) */
static int eoh_ui_gate_on;          /* a gated task is installed: the scene hooks are needed */
static const volatile unsigned char *eoh_fast_menus; /* the Fast menus setting (live byte) */
/* The own every-other-call switches of the half-rate tasks below (image offsets), set from the fight frame in an
 * online fight (eoh_net_parity). */
static uint64_t eoh_half_counter[16]; static int eoh_half_counter_count;
static void eoh_half_rate_tasks(unsigned char *image) {
    const char *list=getenv("SPARTAN_EOH_HALF_RATE");
    if (list && !strcmp(list,"none")) return;
    unsigned char *page=(unsigned char *)((uintptr_t)(image+EOH_STUBS) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4); /* stays writable: the stubs keep their counters */
    int used=0, gate_on=0;
    for (size_t i=0;i<sizeof(eoh_tasks)/sizeof(*eoh_tasks);++i) {
        const EohTask *t=&eoh_tasks[i];
        if (list ? !eoh_task_listed(list,t->name) : !t->fallback) continue;
        if (memcmp(image+t->at,t->code,t->length) || EOH_STUBS+(used+1)*EOH_SLOT>EOH_STUBS_END) {
            printf("Runtime: half-rate task %s skipped (unexpected code)\n",t->name);
            continue;
        }
        uint64_t stub=EOH_STUBS+(uint64_t)used++*EOH_SLOT, counter=stub+EOH_SLOT-1;
        if (!t->gated && eoh_half_counter_count<16) eoh_half_counter[eoh_half_counter_count++]=counter;
        unsigned char *s=image+stub;
        int n=0;
        if (t->gated) {
            /* movzx eax,byte [rip+GATE]; cmp al,1; ja body (every frame, as before); jb ret (skip);
             * else run the body with EOH_INSIDE raised like the other half-rate tasks. eax is free at
             * a function's entry. */
            if (!gate_on) {
                static unsigned char fast_env;
                const char *fast=getenv("SPARTAN_EOH_FAST_MENUS");
                fast_env=fast && !strcmp(fast,"1");
                image[EOH_UI_GATE]=image[EOH_MENU_GATE]=2;
                eoh_fast_menus=gpu_enabled ? spartanportgpu_eoh_fast_menus_flag() : &fast_env;
                runtime_pad_set_frame_gate(image+EOH_UI_GATE,image+EOH_MENU_GATE,image+EOH_PARITY,&eoh_battle_now,
                                           eoh_fast_menus,image+EOH_FAST_NOW);
                gate_on=eoh_ui_gate_on=1;
            }
            s[n++]=0x0f; s[n++]=0xb6; s[n++]=0x05;
            eoh_put_rel32(s+n,stub+n+4,t->gated==2 ? EOH_MENU_GATE : EOH_UI_GATE); n+=4;
            s[n++]=0x3c; s[n++]=0x01;
            s[n++]=0x77; s[n++]=0x1c;                                            /* ja body (+39) */
            s[n++]=0x72; s[n++]=0x19;                                            /* jb ret (+38) */
        } else {
        s[n++]=0x80; s[n++]=0x35; eoh_put_rel32(s+n,stub+7,counter); n+=4; s[n++]=1; /* xor byte [rip+counter],1 */
        s[n++]=0x74; s[n++]=0x01;                                                /* jz run */
        s[n++]=0xc3;                                                             /* ret: skipped this call */
        }
        /* run: call the task (rather than jump into it) with EOH_INSIDE raised, so UI animations it
         * updates keep their full step (eoh_frame_interval halves the step everywhere else). The
         * stack is entered at 8 mod 16 like the task itself; rax (the result) is left alone. */
        s[n++]=0xfe; s[n++]=0x05; eoh_put_rel32(s+n,stub+n+4,EOH_INSIDE); n+=4;  /* inc byte [rip+INSIDE] */
        s[n++]=0x48; s[n++]=0x83; s[n++]=0xec; s[n++]=0x08;                      /* sub rsp,8 */
        s[n++]=0xe8; eoh_put_rel32(s+n,stub+n+4,stub+n+4+4+6+1); n+=4;           /* call body */
        s[n++]=0x48; s[n++]=0x83; s[n++]=0xc4; s[n++]=0x08;                      /* add rsp,8 */
        s[n++]=0xfe; s[n++]=0x0d; eoh_put_rel32(s+n,stub+n+4,EOH_INSIDE); n+=4;  /* dec byte [rip+INSIDE] */
        s[n++]=0xc3;                                                             /* ret */
        memcpy(s+n,t->code,t->length);                                           /* body: the moved instructions */
        if (t->length==9 && t->code[4]==0xe9) {                                  /* ...ending in a jmp rel32 */
            int32_t rel; memcpy(&rel,t->code+5,4);
            eoh_put_rel32(s+n+5,stub+n+9,t->at+9+(int64_t)rel);
            n+=t->length;
        } else {
            n+=t->length;
            s[n]=0xe9; eoh_put_rel32(s+n+1,stub+n+5,t->at+t->length); n+=5;      /* jmp back */
        }
        if (n>EOH_SLOT-1) fail("internal: half-rate stub too long");
        s[EOH_SLOT-1]=0;
        unsigned char *code_page=(unsigned char *)((uintptr_t)(image+t->at) & ~(uintptr_t)0xfff);
        protect(code_page,0x2000,1|2|4);
        image[t->at]=0xe9; eoh_put_rel32(image+t->at+1,t->at+5,stub);
        for (unsigned j=5;j<t->length;++j) image[t->at+j]=0x90;
        protect(code_page,0x2000,1|4);
        printf("Runtime: %s runs on every second frame (30 FPS timing)\n",t->name);
    }
}
/* 60 FPS menu task group. The game runs every task through one of two identical run methods,
 * 0x92e540 (task vtable 0x1f90da0) and 0x92e700 (0x1f90de0): rdi = task, functor at +0x28, called
 * through functor vtable +0x10; the task's priority is at +0x18. Priority 0x41 is the menu and UI
 * update group (127 registrations: tips and tutorial windows, dialogs, results, menus, title,
 * pause, network menus, battle HUD layouts...). Their own frame counters ran twice as fast at 60 FPS
 * (measured 2026-11-18: the tips page flip took 233-250 ms against 450-483 ms at 30 FPS, while the
 * ccUiManager-driven carousel already matched). Both run methods now jump to a stub that asks
 * eoh_task_gate(task): 2 run now (other groups, fights, tasks that keep their own half-rate counter),
 * 1 run with EOH_INSIDE raised (a gated frame), 0 skip. The pad frame gate makes sure no button
 * press falls on a skipped frame. SPARTAN_EOH_TASK_LOG=1 prints each distinct group task once. */
static int eoh_task_log;
/* Menu classes (object vtables) measured correct at 60 updates a second: in Original pace they keep
 * running on every frame (smooth), in Fast menus they run twice as fast like the rest.
 * SPARTAN_EOH_MENU_SMOOTH=<hex vtables, comma separated>|none|all replaces the list (tests; all:
 * every group task but those with their own half-rate counter).
 *   0x1f843e0 Mode Select (carousel 1083-1200 ms at 60 against 1100-1180 at 30, 2026-11-18)
 *   0x1f77c20 tips and tutorial window (ccUiModeTutorial): its page and close fades step a fixed
 *             amount per update (eoh_ui_steps_60fps); its scroll bar and pages follow animations
 * Tried and taken back: no per-update counter in their objects (SPARTAN_EOH_MENU_WATCH), but at
 * 60 updates the highlight bar raced and smeared between rows (owner run 2026-11-18, counters
 * outside the watched bytes, likely the shared list layout):
 *   0x1f6c750 Free Battle menu, 0x1f83b70 character select, 0x1f83ec0 stage select,
 *   0x1f6dc20 Customize, 0x1f76690 player cards, 0x1f709d0/0x1f70b90 Gallery,
 *   0x1f76ec0/0x1f77100 Shop, 0x1f6cc20 menu background, 0x1f7ddb0 dialog.
 * Kept gated (they count frames): title 0x1f857a0 (+0x78 attract countdown), loading tips
 * 0x1f7e660 (+0x60, +0x64), online dialog 0x1f8f840 (+0x27c), tips manager 0x1e24da0 and
 * 0x1e21ba0 (+0xa4), sound effects 0x1f8fb80. */
static uint64_t eoh_smooth_vt[32]={0x1f843e0,0x1f77c20};
static unsigned eoh_smooth_count=2;
/* Every menu class updates on every frame by default (2026-11-19): menus, the button reader and the
 * guide must update at the same rate, or one press is seen twice (traced: Speedwagon's selection
 * line cut after 433 ms against 1400-1633 ms at 30 FPS; all at every frame: 1567 ms). The counters
 * they keep are fixed one by one (eoh_ui_steps_60fps, the guide limits). The list above is then
 * only used with SPARTAN_EOH_MENU_SMOOTH=<list> or none. */
static int eoh_smooth_all=1;
/* SPARTAN_EOH_MENU_WATCH=1 (tests, with SPARTAN_EOH_MENU_SMOOTH=all): finds the per-update steps a
 * menu class keeps in its own object, to tell which menus can update on every frame. Each run of a
 * group task compares the first 0x300 bytes of its object with the last run; a dword that moves by
 * the same amount on 8 runs in a row (a whole number by 1 to 4, or a float) prints one
 * "MenuCounter:" line per class, offset and step. Counters already kept at the original pace (state
 * machines, UI animations) move on every second run only at 60 updates, so they are not listed. */
enum { EOH_WATCH_WORDS=0xc0, EOH_WATCH_SLOTS=48, EOH_WATCH_SEEN=1024 };
typedef struct {
    uint64_t object, vt; unsigned used;
    uint32_t last[EOH_WATCH_WORDS]; int32_t step[EOH_WATCH_WORDS]; float fstep[EOH_WATCH_WORDS];
    unsigned char kind[EOH_WATCH_WORDS], run[EOH_WATCH_WORDS];
} EohWatch;
static EohWatch *eoh_watch;
static void eoh_watch_run(uint64_t object, uint64_t vt) {
    static unsigned clock;
    static uint64_t seen[EOH_WATCH_SEEN][2]; static unsigned seen_count;
    EohWatch *w=0, *oldest=eoh_watch;
    for (unsigned i=0;i<EOH_WATCH_SLOTS && !w;++i) {
        if (eoh_watch[i].object==object && eoh_watch[i].vt==vt) w=eoh_watch+i;
        else if (eoh_watch[i].used<oldest->used) oldest=eoh_watch+i;
    }
    const volatile uint32_t *now=(const volatile uint32_t *)(uintptr_t)object;
    if (!w) {
        w=oldest; memset(w,0,sizeof(*w)); w->object=object; w->vt=vt; w->used=++clock;
        for (unsigned i=0;i<EOH_WATCH_WORDS;++i) w->last[i]=now[i];
        return;
    }
    w->used=++clock;
    for (unsigned i=0;i<EOH_WATCH_WORDS;++i) {
        const uint32_t v=now[i], old=w->last[i];
        w->last[i]=v;
        const int32_t d=(int32_t)(v-old);
        float fv, fo; memcpy(&fv,&v,4); memcpy(&fo,&old,4);
        const float fd=fv-fo;
        unsigned char kind=0;
        if (d && d>=-4 && d<=4) kind=1;
        else if (v!=old && isnormal(fv) && isnormal(fo) && fabsf(fv)<1e6f && fabsf(fo)<1e6f) kind=2;
        const int same=kind && kind==w->kind[i] &&
                       (kind==1 ? d==w->step[i] : fabsf(fd-w->fstep[i])<=1e-3f*fabsf(w->fstep[i]));
        if (!same) { w->kind[i]=kind; w->step[i]=d; w->fstep[i]=fd; w->run[i]=kind ? 1 : 0; continue; }
        if (w->run[i]<255) ++w->run[i];
        if (w->run[i]!=8) continue;
        const uint64_t key=(vt<<16)^((uint64_t)i<<2)^kind,
                       key2=kind==1 ? (uint64_t)(int64_t)d : (uint64_t)llrintf(fd*10000.0f);
        unsigned j=0;
        while (j<seen_count && (seen[j][0]!=key || seen[j][1]!=key2)) ++j;
        if (j<seen_count) continue;
        if (seen_count<EOH_WATCH_SEEN) { seen[seen_count][0]=key; seen[seen_count][1]=key2; ++seen_count; }
        if (kind==1) printf("MenuCounter: vt=%llx off=0x%x int %+d (now %d)%c",(unsigned long long)vt,i*4,(int)d,(int)(int32_t)v,10);
        else printf("MenuCounter: vt=%llx off=0x%x float %+g (now %g)%c",(unsigned long long)vt,i*4,(double)fd,(double)fv,10);
        fflush(stdout);
    }
}
static ABI int eoh_task_gate(uint64_t task) {
    if (*(volatile int32_t *)(uintptr_t)(task+0x18)!=0x41) return 2;
    const unsigned mode=image[EOH_MENU_GATE];
    const uint64_t base=(uint64_t)(uintptr_t)image;
    const uint64_t functor=*(volatile uint64_t *)(uintptr_t)(task+0x28);
    const uint64_t fn=functor ? *(volatile uint64_t *)(uintptr_t)(functor+0x10)-base : 0;
    const uint64_t object=functor ? *(volatile uint64_t *)(uintptr_t)(functor+0x8) : 0;
    const uint64_t object_vt=object>base && object<base+0x40000000000ull ? *(volatile uint64_t *)(uintptr_t)object-base : 0;
    if (eoh_task_log) {
        static uint64_t seen[256][2]; static unsigned count;
        unsigned i=0;
        while (i<count && (seen[i][0]!=fn || seen[i][1]!=object_vt)) ++i;
        if (i==count && count<256) {
            seen[count][0]=fn; seen[count][1]=object_vt; ++count;
            printf("TaskGroup: fn=%llx object_vt=%llx gate=%u%c",(unsigned long long)fn,(unsigned long long)object_vt,mode,10);
            fflush(stdout);
        }
    }
    const int smooth=eoh_fast_menus && *eoh_fast_menus ? 1 : 2;
    int run=(int)mode;
    /* These keep their own every-other-call counter (eoh_tasks): gating them too would halve them twice. */
    if (mode==2 || fn==0x85d480 || fn==0x8fdff0 || object_vt==0x1f8fbb0) run=2;
    else if (eoh_smooth_all) run=smooth;
    else for (unsigned i=0;i<eoh_smooth_count;++i)
        if (object_vt==eoh_smooth_vt[i]) { run=smooth; break; }
    if (eoh_watch && run && object_vt) eoh_watch_run(object,object_vt);
    return run;
}
static void eoh_task_group_install(unsigned char *image) {
    if (!eoh_ui_gate_on) return;
    const char *log=getenv("SPARTAN_EOH_TASK_LOG");
    eoh_task_log=log && !strcmp(log,"1");
    const char *smooth=getenv("SPARTAN_EOH_MENU_SMOOTH");
    if (smooth && !strcmp(smooth,"all")) {
        eoh_smooth_all=1;
    } else if (smooth) {
        eoh_smooth_all=0;
        eoh_smooth_count=0;
        for (const char *p=smooth; *p && strcmp(smooth,"none") && eoh_smooth_count<32;) {
            char *end;
            const unsigned long long vt=strtoull(p,&end,16);
            if (end==p) break;
            eoh_smooth_vt[eoh_smooth_count++]=vt;
            p=*end==',' ? end+1 : end;
        }
        printf("Runtime: %u menu classes stay smooth (SPARTAN_EOH_MENU_SMOOTH)%c",eoh_smooth_count,10);
    }
    const char *watch=getenv("SPARTAN_EOH_MENU_WATCH");
    if (watch && !strcmp(watch,"1")) {
        eoh_watch=calloc(EOH_WATCH_SLOTS,sizeof(*eoh_watch));
        if (eoh_watch) puts("Runtime: TEST: menu objects watched for per-update counters (SPARTAN_EOH_MENU_WATCH)");
    }
    static const unsigned char run[10]={0x48,0x8b,0x7f,0x28,0x48,0x8b,0x07,0xff,0x60,0x10};
    static const uint64_t sites[2]={0x92e540,0x92e700};
    for (int i=0;i<2;++i) if (memcmp(image+sites[i],run,10)) {
        puts("Runtime: 60 FPS menu task group not gated (unexpected code)");
        return;
    }
    unsigned char *s=allocate(page_size);
    const uint64_t host=(uint64_t)(uintptr_t)eoh_task_gate, inside=(uint64_t)(uintptr_t)(image+EOH_INSIDE);
    unsigned n=0;
    s[n++]=0x57;                                                       /* push rdi (rsp 16-aligned) */
    s[n++]=0x48; s[n++]=0xb8; memcpy(s+n,&host,8); n+=8;               /* mov rax,eoh_task_gate */
    s[n++]=0xff; s[n++]=0xd0;                                          /* call rax */
    s[n++]=0x5f;                                                       /* pop rdi */
    s[n++]=0x3c; s[n++]=0x01;                                          /* cmp al,1 */
    const unsigned ja_at=n; s[n++]=0x77; s[n++]=0;                     /* ja go */
    const unsigned jb_at=n; s[n++]=0x72; s[n++]=0;                     /* jb ret */
    s[n++]=0x49; s[n++]=0xbb; memcpy(s+n,&inside,8); n+=8;             /* movabs r11,&EOH_INSIDE */
    s[n++]=0x41; s[n++]=0xfe; s[n++]=0x03;                             /* inc byte [r11] */
    s[n++]=0x48; s[n++]=0x83; s[n++]=0xec; s[n++]=0x08;                /* sub rsp,8 */
    const unsigned call_at=n; s[n++]=0xe8; n+=4;                       /* call go */
    s[n++]=0x48; s[n++]=0x83; s[n++]=0xc4; s[n++]=0x08;                /* add rsp,8 */
    s[n++]=0x49; s[n++]=0xbb; memcpy(s+n,&inside,8); n+=8;             /* movabs r11,&EOH_INSIDE */
    s[n++]=0x41; s[n++]=0xfe; s[n++]=0x0b;                             /* dec byte [r11] */
    const unsigned ret_at=n; s[n++]=0xc3;                              /* ret */
    const unsigned go=n; memcpy(s+n,run,10); n+=10;                    /* go: the original run method */
    s[ja_at+1]=(unsigned char)(go-(ja_at+2));
    s[jb_at+1]=(unsigned char)(ret_at-(jb_at+2));
    const int32_t rel=(int32_t)(go-(call_at+5)); memcpy(s+call_at+1,&rel,4);
    protect(s,page_size,1|4);
    for (int i=0;i<2;++i) {
        unsigned char *page=(unsigned char *)((uintptr_t)(image+sites[i]) & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        const int ok=install_jump(sites[i],10,s);
        protect(page,0x2000,1|4);
        if (!ok) fail("menu task group stub out of jump range");
    }
    puts("Runtime: 60 FPS menu task group (priority 0x41) follows the pad frame gate");
}

/* 60 FPS: menu steps of a fixed amount per update. Menus now update either 30 times a second
 * (gated, with EOH_INSIDE raised) or 60 (smooth menus, Fast menus, fights), so a fixed step per
 * update has to be half as large outside a half-rate task.
 * Fades: every reader of a UI animation's alpha (FUN_009725c0, 12 callers) adds a constant to it and
 * writes it back (FUN_009725a0): the tips and tutorial window's page and close fades (0.15 per
 * update, a page flip took 7 + 7 updates), the online battle info (0.1), the loading screen tips
 * (0.15, 0.25, 0.05) and a common menu element's fade-out (0.2, 0x81b820). Each site's 8-byte AVX
 * instruction reads its constant rip-relative; the stub runs it with the constant (inside a
 * half-rate task) or with half of it (outside). r11 is free at every site (a call precedes it). The
 * twelfth reader, FUN_007d6670, takes its step as an argument and has no callers.
 * The menu guide character (GuideCharParam, cmn_guide_layout: Speedwagon on the main menu, the Free
 * Battle hosts, ...) counts its frames on its owner's update. FUN_0081ce90 slides the speech bubble
 * out when the voice ends or once +0x15c passes 89 frames (3 s at 30 updates); FUN_0081d7c0 waits
 * until +0x194 reaches the wait at +0x198. At 60 updates a second (outside a half-rate task, or with
 * Fast menus: EOH_FAST_NOW, so Fast menus never cut a voice line's bubble) both limits are doubled.
 * SPARTAN_EOH_UI_STEPS=0 leaves the fades alone (to compare). */
static unsigned char *eoh_ui_steps_page; /* for SPARTAN_EOH_DUMP_PATCHES */
static void eoh_ui_steps_60fps(unsigned char *image, uint64_t size) {
    static const struct { uint64_t at; unsigned char op[4]; float step; } fades[]={
        {0x76baf8,{0xc5,0xfa,0x58,0x0d},-0.15f}, /* tips window page fades out: vaddss xmm1,xmm0,[c] */
        {0x76bbb8,{0xc5,0xfa,0x58,0x0d},0.15f},  /* the next page fades in */
        {0x76bd18,{0xc5,0xfa,0x58,0x0d},-0.15f}, /* the window closes */
        {0x7a422a,{0xc5,0xfa,0x58,0x0d},0.1f},   /* online battle info (ccUiNetBattleInfo) */
        {0x7a42ea,{0xc5,0xfa,0x58,0x0d},-0.1f},
        {0x7d50f0,{0xc5,0xfa,0x10,0x15},-0.15f}, /* loading tips (ccUiCmnTips): vmovss xmm2,[c], also +0x184 */
        {0x7d67e2,{0xc5,0xfa,0x58,0x05},0.25f},  /* loading tips (ccUiWitticismTips): vaddss xmm0,xmm0,[c] */
        {0x7d68a5,{0xc5,0xfa,0x58,0x05},-0.25f},
        {0x7d69f2,{0xc5,0xfa,0x58,0x05},0.05f},
        {0x7d6ab2,{0xc5,0xfa,0x58,0x05},-0.05f},
        {0x81b887,{0xc5,0xfa,0x58,0x0d},-0.2f},  /* common menu element fade-out */
    };
    enum { FADES=sizeof(fades)/sizeof(*fades), SLOT=80,
           CLOSE=0x81cf68, CLOSE_KEEP=0x81cf83, WAIT=0x81d7db, WAIT_MORE=0x81d838 };
    static const unsigned char close_code[5]={0x83,0xfa,0x59,0x7c,0x16},          /* cmp edx,0x59; jl KEEP */
                               wait_code[8]={0x3b,0x83,0x98,1,0,0,0x7c,0x55};     /* cmp eax,[rbx+0x198]; jl MORE */
    const char *e=getenv("SPARTAN_EOH_UI_STEPS");
    const int fades_on=!(e && !strcmp(e,"0"));
    int ok=CLOSE+5<=size && WAIT+8<=size && !memcmp(image+CLOSE,close_code,5) && !memcmp(image+WAIT,wait_code,8);
    for (unsigned i=0;i<FADES && ok;++i) {
        const unsigned char *at=image+fades[i].at;
        int32_t rel; float c;
        if (fades[i].at+8>size || memcmp(at,fades[i].op,4)) { ok=0; break; }
        memcpy(&rel,at+4,4);
        const uint64_t constant=fades[i].at+8+(int64_t)rel;
        if (constant+4>size) { ok=0; break; }
        memcpy(&c,image+constant,4);
        ok=c==fades[i].step;
    }
    if (!ok) { puts("Runtime: 60 FPS menu steps not adjusted (unexpected code)"); return; }
    unsigned char *s=allocate(page_size);
    const uint64_t inside=(uint64_t)(uintptr_t)(image+EOH_INSIDE), fast=(uint64_t)(uintptr_t)(image+EOH_FAST_NOW);
#define EMIT_ABS_JMP(k,target) do { const uint64_t t_=(uint64_t)(uintptr_t)(target); \
        s[(k)++]=0xff; s[(k)++]=0x25; memset(s+(k),0,4); (k)+=4; memcpy(s+(k),&t_,8); (k)+=8; } while (0)
#define EMIT_TEST(k,addr) do { const uint64_t a_=(addr); s[(k)++]=0x49; s[(k)++]=0xbb; memcpy(s+(k),&a_,8); (k)+=8; \
        s[(k)++]=0x41; s[(k)++]=0x80; s[(k)++]=0x3b; s[(k)++]=0; } while (0)        /* movabs r11,addr; cmp byte [r11],0 */
    unsigned k=0;
    /* Guide bubble limit: cmp edx,0x59 / jl KEEP, or 179 at 60 updates. */
    const unsigned close_stub=k;
    EMIT_TEST(k,inside); const unsigned c_je=k; s[k++]=0x74; s[k++]=0;           /* je doubled */
    EMIT_TEST(k,fast); const unsigned c_jne=k; s[k++]=0x75; s[k++]=0;            /* jne doubled */
    s[k++]=0x83; s[k++]=0xfa; s[k++]=0x59;                                       /* cmp edx,0x59 */
    const unsigned c_jl1=k; s[k++]=0x7c; s[k++]=0;                               /* jl keep */
    EMIT_ABS_JMP(k,image+CLOSE+5);
    const unsigned c_doubled=k;
    s[k++]=0x81; s[k++]=0xfa; s[k++]=0xb3; s[k++]=0; s[k++]=0; s[k++]=0;         /* cmp edx,179 */
    const unsigned c_jl2=k; s[k++]=0x7c; s[k++]=0;                               /* jl keep */
    EMIT_ABS_JMP(k,image+CLOSE+5);
    const unsigned c_keep=k; EMIT_ABS_JMP(k,image+CLOSE_KEEP);
    s[c_je+1]=(unsigned char)(c_doubled-(c_je+2)); s[c_jne+1]=(unsigned char)(c_doubled-(c_jne+2));
    s[c_jl1+1]=(unsigned char)(c_keep-(c_jl1+2)); s[c_jl2+1]=(unsigned char)(c_keep-(c_jl2+2));
    /* Guide wait: cmp eax,[rbx+0x198] / jl MORE, or twice the wait at 60 updates. */
    k=(k+15)&~15u;
    const unsigned wait_stub=k;
    EMIT_TEST(k,inside); const unsigned w_je=k; s[k++]=0x74; s[k++]=0;
    EMIT_TEST(k,fast); const unsigned w_jne=k; s[k++]=0x75; s[k++]=0;
    memcpy(s+k,wait_code,6); k+=6;                                               /* cmp eax,[rbx+0x198] */
    const unsigned w_jl1=k; s[k++]=0x7c; s[k++]=0;                               /* jl more */
    EMIT_ABS_JMP(k,image+WAIT+8);
    const unsigned w_doubled=k;
    static const unsigned char twice[13]={0x44,0x8b,0x9b,0x98,1,0,0,             /* mov r11d,[rbx+0x198] */
                                          0x45,0x01,0xdb,                        /* add r11d,r11d */
                                          0x44,0x39,0xd8};                       /* cmp eax,r11d */
    memcpy(s+k,twice,13); k+=13;
    const unsigned w_jl2=k; s[k++]=0x7c; s[k++]=0;
    EMIT_ABS_JMP(k,image+WAIT+8);
    const unsigned w_more=k; EMIT_ABS_JMP(k,image+WAIT_MORE);
    s[w_je+1]=(unsigned char)(w_doubled-(w_je+2)); s[w_jne+1]=(unsigned char)(w_doubled-(w_jne+2));
    s[w_jl1+1]=(unsigned char)(w_more-(w_jl1+2)); s[w_jl2+1]=(unsigned char)(w_more-(w_jl2+2));
    /* Fades: the instruction with the full step inside a half-rate task, else with half of it. */
    k=(k+15)&~15u;
    const unsigned fade_stubs=k;
    if (fade_stubs+FADES*SLOT>0x480 || page_size<0x480) fail("internal: menu step stubs overflow");
    for (unsigned i=0;i<FADES && fades_on;++i) {
        unsigned char *f=s+fade_stubs+i*SLOT;
        const float full=fades[i].step, half=full*0.5f;
        unsigned n=0;
        const uint64_t a=inside;
        f[n++]=0x49; f[n++]=0xbb; memcpy(f+n,&a,8); n+=8;                       /* movabs r11,&EOH_INSIDE */
        f[n++]=0x41; f[n++]=0x80; f[n++]=0x3b; f[n++]=0;                         /* cmp byte [r11],0 */
        f[n++]=0x75; f[n++]=22;                                                  /* jne full (+22) */
        memcpy(f+n,fades[i].op,4); { const int32_t r=64-(n+8); memcpy(f+n+4,&r,4); } n+=8;   /* [half] */
        { const uint64_t b=(uint64_t)(uintptr_t)(image+fades[i].at+8);
          f[n++]=0xff; f[n++]=0x25; memset(f+n,0,4); n+=4; memcpy(f+n,&b,8); n+=8; }
        memcpy(f+n,fades[i].op,4); { const int32_t r=60-(n+8); memcpy(f+n+4,&r,4); } n+=8;   /* full: [full] */
        { const uint64_t b=(uint64_t)(uintptr_t)(image+fades[i].at+8);
          f[n++]=0xff; f[n++]=0x25; memset(f+n,0,4); n+=4; memcpy(f+n,&b,8); n+=8; }
        if (n!=60) fail("internal: menu fade stub size");
        memcpy(f+60,&full,4); memcpy(f+64,&half,4);
    }
    /* Screen fades (FadeMng, FUN_009690c0): the alpha +0x34 moves by the step +0x38 (1 / the fade's
     * length in 30 FPS frames, FUN_00969200...) on every call. It used to run on every second frame
     * (30 updates a second, owner 2026-11-19: "fade to black still looks 30 fps"); now it runs every
     * frame and these stubs halve the step outside a half-rate task. */
    enum { FADE_IN=0x9690f3, FADE_OUT=0x969104, FADE_BACK=0x96910e };
    static const unsigned char fade_in[10]={0xc5,0xfa,0x10,0x43,0x38, 0xc5,0xfa,0x58,0x4b,0x34},   /* vmovss xmm0,[rbx+0x38]; vaddss xmm1,xmm0,[rbx+0x34] */
                               fade_out[10]={0xc5,0xfa,0x10,0x43,0x34, 0xc5,0xfa,0x5c,0x4b,0x38};  /* vmovss xmm0,[rbx+0x34]; vsubss xmm1,xmm0,[rbx+0x38] */
    const int screen_fades=fades_on && FADE_BACK<size && !memcmp(image+FADE_IN,fade_in,10) && !memcmp(image+FADE_OUT,fade_out,10);
    /* Instant fades (step 1: one 30 FPS frame) keep the full step: halved, the cut back from black
     * showed one half-lit frame at 60 FPS that the 30 FPS game never shows (Diavolo's DHA,
     * 2026-11-24: brightness 17 then 36 at 60 FPS, straight to 36 at 30 FPS). */
    const unsigned fade_in_stub=0x480, fade_out_stub=0x4ba, half_cell=0x4f8, instant_cell=0x4fc;
    if (screen_fades) {
        const float half=0.5f, instant=0.999f; memcpy(s+half_cell,&half,4); memcpy(s+instant_cell,&instant,4);
        for (int out=0;out<2;++out) {
            unsigned j=out ? fade_out_stub : fade_in_stub;
            s[j++]=0xc5; s[j++]=0xfa; s[j++]=0x10; s[j++]=0x43; s[j++]=0x38;         /* vmovss xmm0,[rbx+0x38]: the step */
            s[j++]=0xc5; s[j++]=0xf8; s[j++]=0x2f; s[j++]=0x05;                      /* vcomiss xmm0,[rip+instant] */
            { const int32_t r=(int32_t)instant_cell-(int32_t)(j+4); memcpy(s+j,&r,4); j+=4; }
            s[j++]=0x73; s[j++]=24;                                                  /* jae: full step (instant fade) */
            EMIT_TEST(j,inside); s[j++]=0x75; s[j++]=8;                              /* jne: full step inside */
            s[j++]=0xc5; s[j++]=0xfa; s[j++]=0x59; s[j++]=0x05;                      /* vmulss xmm0,xmm0,[rip+half] */
            { const int32_t r=(int32_t)half_cell-(int32_t)(j+4); memcpy(s+j,&r,4); j+=4; }
            if (!out) { s[j++]=0xc5; s[j++]=0xfa; s[j++]=0x58; s[j++]=0x4b; s[j++]=0x34; }   /* vaddss xmm1,xmm0,[rbx+0x34] */
            else { s[j++]=0xc5; s[j++]=0xfa; s[j++]=0x10; s[j++]=0x4b; s[j++]=0x34;            /* vmovss xmm1,[rbx+0x34] */
                   s[j++]=0xc5; s[j++]=0xf2; s[j++]=0x5c; s[j++]=0xc8; }                       /* vsubss xmm1,xmm1,xmm0 */
            EMIT_ABS_JMP(j,image+FADE_BACK);
            if (j>(out ? half_cell : fade_out_stub)) fail("internal: screen fade stub size");
        }
    }
#undef EMIT_ABS_JMP
#undef EMIT_TEST
    protect(s,page_size,1|4);
    int jumps=1;
    unsigned char *page=(unsigned char *)((uintptr_t)(image+CLOSE) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    jumps&=install_jump(CLOSE,5,s+close_stub);
    jumps&=install_jump(WAIT,8,s+wait_stub);
    protect(page,0x2000,1|4);
    for (unsigned i=0;i<FADES && fades_on;++i) {
        page=(unsigned char *)((uintptr_t)(image+fades[i].at) & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        jumps&=install_jump(fades[i].at,8,s+fade_stubs+i*SLOT);
        protect(page,0x2000,1|4);
    }
    if (screen_fades) {
        page=(unsigned char *)((uintptr_t)(image+FADE_IN) & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        jumps&=install_jump(FADE_IN,10,s+fade_in_stub);
        jumps&=install_jump(FADE_OUT,10,s+fade_out_stub);
        protect(page,0x2000,1|4);
        puts("Runtime: screen fades update every frame with half steps");
    } else {
        puts("Runtime: screen fades not adjusted (unexpected code or SPARTAN_EOH_UI_STEPS=0)");
    }
    if (!jumps) fail("menu step stubs out of jump range");
    eoh_ui_steps_page=s;
    printf("Runtime: menu guide bubble limits follow the menu's update rate%s\n",
           fades_on ? "; 11 menu fades step half as far at 60 updates a second" : " (menu fades left alone: SPARTAN_EOH_UI_STEPS=0)");
}

/* Key repeat (holding a direction in menus). The engine's pad layer (nucc, FUN_00cded50) is timed
 * in ms: a held button repeats after 200 ms, then every 10 ms (FUN_009e30e0(pad, 200, 10) at
 * 0x9dc921, stored at 0x22b8d40/44), and it sets the repeat bit at most once per update, so a held
 * direction repeats on every frame: 30 steps a second on the PS4, 60 at 60 FPS for a menu that
 * updates every frame. The interval is 33 ms at 60 FPS (SPARTAN_EOH_KEY_REPEAT_MS=<ms> overrides,
 * 10 is the original): every second frame at 60 FPS, the PS4's 30 steps a second. */
/* 60 FPS: a held direction in menus repeats 30 times a second, as on the PS4.
 * Measured 2026-11-25 (SPARTAN_EOH_MENU_PAD_LOG, character select): at 30 FPS a held direction moves
 * the cursor once per frame after the 200 ms delay (30 squares a second); at 60 FPS the menu button
 * reader's repeat mask (+0x2c, vtable 0x1f90f10, read by menus through slot +0x48) stayed set on
 * every frame, so the cursor moved 60 squares a second (owner: "pretty fast compared to native").
 * The reader's update (slot +0x28, FUN_00936bf0) is wrapped: after it runs, a repeat bit that was
 * passed on the frame before is held back for this frame, so a held direction repeats on every
 * second frame. A new press is always passed (its bit was not passed the frame before), and the
 * pressed mask (+0x24) is not touched. SPARTAN_EOH_MENU_REPEAT=0 leaves the reader alone. */
typedef ABI void (*EohReaderUpdate)(uint64_t);
static EohReaderUpdate eoh_reader_update;
static volatile long eoh_reader_calls, eoh_reader_held;
static ABI void eoh_reader_update_60fps(uint64_t reader) {
    /* One slot per reader (several may be updated every frame; one shared slot reset on every call
     * and held nothing back, 2026-11-25). */
    static struct { uint64_t reader; uint32_t passed; } seen[16];
    eoh_reader_update(reader);
    unsigned i=0;
    while (i<16 && seen[i].reader && seen[i].reader!=reader) ++i;
    if (i==16) i=(unsigned)((reader>>4)%16);                           /* full: reuse one */
    if (seen[i].reader!=reader) { seen[i].reader=reader; seen[i].passed=0; }
    uint32_t *repeat=(uint32_t *)(uintptr_t)(reader+0x2c);
    const uint32_t now=*repeat & ~seen[i].passed;
    if (now!=*repeat) __sync_fetch_and_add(&eoh_reader_held,1);
    __sync_fetch_and_add(&eoh_reader_calls,1);
    seen[i].passed=now;
    *repeat=now;
}
static void eoh_menu_repeat_60fps(unsigned char *image) {
    enum { SLOT=0x1f90f38, UPDATE=0x936bf0 };
    const char *e=getenv("SPARTAN_EOH_MENU_REPEAT");
    if (e && !strcmp(e,"0")) { puts("Runtime: 60 FPS menu repeat left alone (SPARTAN_EOH_MENU_REPEAT=0)"); return; }
    uint64_t cur=0; memcpy(&cur,image+SLOT,8);
    if (cur!=(uint64_t)(uintptr_t)(image+UPDATE)) { puts("Runtime: 60 FPS menu repeat not adjusted (unexpected table)"); return; }
    eoh_reader_update=(EohReaderUpdate)(uintptr_t)cur;
    const uint64_t to=(uint64_t)(uintptr_t)eoh_reader_update_60fps;
    unsigned char *page=(unsigned char *)((uintptr_t)(image+SLOT) & ~(uintptr_t)0xfff);
    protect(page,0x1000,2|4);                                          /* read-only data segment */
    memcpy(image+SLOT,&to,8);
    protect(page,0x1000,4);
    puts("Runtime: 60 FPS held menu directions repeat 30 times a second");
}
static void eoh_key_repeat_60fps(unsigned char *image, uint64_t size) {
    const char *e=getenv("SPARTAN_EOH_KEY_REPEAT_MS");
    if (!e || !*e) e="33";   /* default at 60 FPS since 2026-11-19; 10 is the original */
    enum { SITE=0x9dc926 };                                            /* mov edx,10 */
    static const unsigned char code[5]={0xba,0x0a,0,0,0};
    const int ms=atoi(e);
    if (ms<1 || ms>1000 || SITE+5>size || memcmp(image+SITE,code,5)) {
        puts("Runtime: key repeat interval left alone (SPARTAN_EOH_KEY_REPEAT_MS out of range or unexpected code)");
        return;
    }
    unsigned char *page=(unsigned char *)((uintptr_t)(image+SITE) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int32_t v=ms; memcpy(image+SITE+1,&v,4);
    protect(page,0x2000,1|4);
    printf("Runtime: menu key repeat every %d ms after the 200 ms delay (SPARTAN_EOH_KEY_REPEAT_MS)\n",ms);
}

/* Duel timers (vtable 0x1eaf2b0) measure frames against the battle clock [[0x2094a60]+0x28]+0x23c,
 * plus +0x240 when a timer asks for it: start FUN_00336e90 (47 callers), now FUN_00336ec0, expired
 * FUN_00336f00 (106), elapsed FUN_00336f40 (123), and two "in seconds" helpers that divide by 30.0
 * (FUN_00336f70, FUN_00337000), so the clock counts 30 per second on the PS4. They time Dual Combo
 * windows (DualComboModeFrame, FUN_004db820) and many other things. These six functions are the only
 * readers of the clock besides one "== 2" check (0x32fa0f), so they read half of it instead: each
 * "mov reg,[base+0x23c]" and "add reg,[base+0x240]" jumps to a stub that halves the value. r11 is
 * scratch (the functions are leaves and never use it). SPARTAN_EOH_HALF_CLOCK=0 turns this off. */
static void eoh_half_clock(unsigned char *image) {
    const char *e=getenv("SPARTAN_EOH_HALF_CLOCK");
    if (e && !strcmp(e,"0")) { puts("Runtime: duel timers keep the full battle clock (SPARTAN_EOH_HALF_CLOCK=0)"); return; }
    static const uint64_t loads[6]={0x336e9e,0x336ece,0x336f23,0x336f5a,0x336f7e,0x337015};
    static const uint64_t adds[6]={0x336ea8,0x336ed8,0x336f2f,0x336f64,0x336f88,0x33701f};
    for (int i=0;i<6;++i) {
        const unsigned char *l=image+loads[i], *a=image+adds[i];
        if (l[0]!=0x8b || memcmp(l+2,"\x3c\x02\0\0",4) || (l[1]&0xc0)!=0x80 || (l[1]&7)==4 ||
            a[0]!=0x03 || a[1]!=l[1] || memcmp(a+2,"\x40\x02\0\0",4)) {
            printf("Runtime: duel timer clock left alone: unexpected code at 0x%" PRIx64 "\n",loads[i]);
            return;
        }
    }
    uint64_t stub=EOH_CLOCK_STUBS;
    for (int i=0;i<6;++i) {
        const unsigned char modrm=image[loads[i]+1], dst=(modrm>>3)&7, base=modrm&7;
        unsigned char *s=image+stub;
        memcpy(s,image+loads[i],6);                                   /* mov dst,[base+0x23c] */
        s[6]=0xd1; s[7]=(unsigned char)(0xe8|dst);                    /* shr dst,1 */
        s[8]=0xe9; eoh_put_rel32(s+9,stub+13,loads[i]+6);             /* jmp back */
        const uint64_t load_stub=stub; stub+=13;
        s=image+stub;
        s[0]=0x44; s[1]=0x8b; s[2]=(unsigned char)(0x98|base);        /* mov r11d,[base+0x240] */
        memcpy(s+3,"\x40\x02\0\0",4);
        s[7]=0x41; s[8]=0xd1; s[9]=0xeb;                              /* shr r11d,1 */
        s[10]=0x44; s[11]=0x01; s[12]=(unsigned char)(0xd8|dst);      /* add dst,r11d */
        s[13]=0xe9; eoh_put_rel32(s+14,stub+18,adds[i]+6);            /* jmp back */
        const uint64_t add_stub=stub; stub+=18;
        unsigned char *page=(unsigned char *)((uintptr_t)(image+loads[i]) & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        image[loads[i]]=0xe9; eoh_put_rel32(image+loads[i]+1,loads[i]+5,load_stub); image[loads[i]+5]=0x90;
        image[adds[i]]=0xe9; eoh_put_rel32(image+adds[i]+1,adds[i]+5,add_stub); image[adds[i]+5]=0x90;
        protect(page,0x2000,1|4);
    }
    if (stub>EOH_CLOCK_STUBS+192) fail("internal: duel timer stubs overflow");
    puts("Runtime: duel timers count the battle clock at 30 per second (SPARTAN_EOH_HALF_CLOCK)");
}
/* On when SPARTAN_EOH_FRAME_INTERVAL is 1 (play-eoh-60fps.bat), off when it is set to anything
 * else, and otherwise as the in-game menu's Performance tab says (spartanport.ini eoh_60fps). The
 * menu shows what this launch runs at once the code below is confirmed to be Eyes of Heaven. */
/* The game's draw size: the in-game menu's Performance tab (spartanport.ini eoh_render_size), or
 * SPARTAN_EOH_RENDER_SIZE=<width>x<height> when set. nuccSys init
 * (FUN_009e1ff0) points its screen at a row of the display mode table at 0x12a0720 (0x18 bytes each:
 * mode, 0, 0, width, height, flags); row 0 is mode 3, 1920x1080. FUN_009e0d10 copies that row's
 * width and height to the screen size (+0x466/+0x468) and divides them by the 1920x1080 layout size
 * (+0x430/+0x432) for the scale factors (+0x474/+0x478). The video output (flip buffer) size comes
 * from the mode number in code: mode 3 -> 1920x1080 as immediates in FUN_009e0d10, stored at
 * +0x450..+0x456 and passed to FUN_00ca4850 (0x9e13cf), which opens video out and makes the flip
 * buffers. With the table alone the scene is 2560x1440 but is copied 1:1 into 1920x1080 flip buffers
 * (only its top-left shows), so those immediates change too. Passing the bigger size only to
 * FUN_00ca4850 (screen size kept) is worse: the scene
 * is then copied at 1920x1080, centred in the bigger flip buffer. */
static void eoh_render_size(unsigned char *image, uint64_t size) {
    const char *e=getenv("SPARTAN_EOH_RENDER_SIZE");
    const int forced=e && *e;
    enum { ROW=0x12a0720 };
    static const uint32_t expect[5]={3,0,0,1920,1080};
    unsigned w=1920,h=1080;
    if (forced) {
        if (sscanf(e,"%ux%u",&w,&h)!=2 || w<640 || h<360 || w>7680 || h>4320 || (w|h)&1) {
            printf("Runtime: SPARTAN_EOH_RENDER_SIZE=%s ignored (want an even size such as 2560x1440)\n",e);
            w=1920; h=1080;
        }
    } else {
        int mw=1920,mh=1080;
        if (spartanportgpu_eoh_render_size(&mw,&mh)) { w=(unsigned)mw; h=(unsigned)mh; }
    }
    const int change=w!=1920 || h!=1080;
    if (ROW+sizeof expect>size || memcmp(image+ROW,expect,sizeof expect)) {
        if (change) printf("Runtime: Eyes of Heaven draw size ignored: unexpected display mode table\n");
        return;
    }
    /* Immediates to replace: at+skip holds the old value. kind 0: imm16, 1: imm32, 2: float. 'w' or 'h'.
     * The last two: the graphics device (FUN_00cf8070) only opens video out at a size from a list of five
     * (DAT_022b9970: 1280x720, 1440x810, 1600x900, 1760x990, 1920x1080, as floats, filled by the
     * initializer at 0xcf8bf3, read nowhere else); 1280x720 becomes the new size, 1920x1080 stays. */
    static const struct { uint32_t at; unsigned char skip, kind, len, code[10]; char dim; } sites[]={
        /* Not 0x9e0da0/0x9e0da5: those pass mode 3's 1920x1080 to FUN_009ddd60, the layout size
         * (+0x430/+0x432) the UI scale divides by; changing them leaves the UI at its 1080p pixel size.
         * The screen size (+0x450/+0x452) must match the flip buffers: the final copy
         * (FUN_00a4c370, rect from FUN_00a4c6f0) draws the scene at the screen size. */
        {0x9e0f29,3,0,5,{0x66,0x41,0xba,0x38,4},'h'}, /* movw $0x438,%r10w  (+0x452, video out) */
        {0x9e0f2e,3,0,5,{0x66,0x41,0xb8,0x80,7},'w'}, /* movw $0x780,%r8w   (+0x450) */
        {0x9e15c2,3,0,5,{0x66,0x41,0xb9,0x38,4},'h'}, /* mode change 0x9e1570 (unreferenced) */
        {0x9e15c7,3,0,5,{0x66,0x41,0xb8,0x80,7},'w'},
        {0x9e0c37,3,0,5,{0x66,0xc7,7,0x80,7},'w'},    /* mode size helper 0x9e0c00 (unreferenced) */
        {0x9e0c3c,3,0,5,{0x66,0xc7,6,0x38,4},'h'},
        {0xcf8bf3,6,2,10,{0xc7,5,0x73,0x0d,0x5c,1,0,0,0xa0,0x44},'w'}, /* movl $1280.0f,DAT_022b9970 */
        {0xcf8bfd,6,2,10,{0xc7,5,0x6d,0x0d,0x5c,1,0,0,0x34,0x44},'h'}, /* movl $720.0f,DAT_022b9974 */
    };
    enum { SIZES=0x22b9970 };
    for (size_t i=0;i<sizeof sites/sizeof *sites;++i)
        if (sites[i].at+sites[i].len>size || memcmp(image+sites[i].at,sites[i].code,sites[i].len)) {
            printf("Runtime: SPARTAN_EOH_RENDER_SIZE ignored: unexpected code at 0x%x\n",(unsigned)sites[i].at);
            return;
        }
    /* The framework's screens (ccCmnScreen: the UI screen and the battle screens, made by
     * FUN_008e0bc0) take their rectangle from the display mode's size (+0x46a/+0x46c, the table row's
     * width and height again) but use it in layout units: their camera (FUN_00970140 ->
     * FUN_00a5f480) multiplies it by the render/layout scale. With a bigger render size every 2D
     * element was drawn in a 2560x1440-unit space scaled by 1.333 (viewport 3413x1920), so the
     * 1920x1080 layout sat (320, 180) units right and down. They read the layout size
     * (+0x430/+0x432) instead: the same value as before at 1920x1080. */
    static const struct { uint32_t at; unsigned char length, from[80], to[80]; } layout[]={
        {0x8e0c5e,7,{0x0f,0xb7,0x88,0x6a,4,0,0},{0x0f,0xb7,0x88,0x30,4,0,0}}, /* movzwl 0x46a(%rax),%ecx -> 0x430 */
        {0x8e0c93,7,{0x0f,0xb7,0x80,0x6c,4,0,0},{0x0f,0xb7,0x80,0x32,4,0,0}}, /* movzwl 0x46c(%rax),%eax -> 0x432 */
        /* The screens' task begin (FUN_008e64f0) sets a viewport of the layout size, in pixels: the
         * render size (+0x466/+0x468) instead. */
        {0x8e6521,7,{0x0f,0xb7,0x88,0x30,4,0,0},{0x0f,0xb7,0x88,0x66,4,0,0}},
        {0x8e652c,7,{0x0f,0xb7,0x80,0x32,4,0,0},{0x0f,0xb7,0x80,0x68,4,0,0}},
        /* The layer drawn through its own render target (FUN_00a265c0: Stands, drawn apart and blended
         * over the scene) multiplies its camera rectangle's position by the render/layout scale
         * (+0x474/+0x478) but not its size, unlike the other layer kinds (0xa238bf, 0xa25761,
         * 0xa26d74), so Stands were only right in the top-left 1920x1080 pixels. The same 80 bytes now
         * scale all four: xmm2 and xmm3 (free here, after a call) hold the two factors. */
        {0xa2660e,80,{0xc5,0xfa,0x10,0x80,0x64,2,0,0, 0xc5,0xfa,0x10,0x88,0x68,2,0,0,
                      0xc5,0xfa,0x59,0x81,0x74,4,0,0, 0xc5,0xfa,0x11,0x85,0x2c,0xff,0xff,0xff,
                      0xc5,0xf2,0x59,0x81,0x78,4,0,0, 0xc5,0xfa,0x11,0x85,0x28,0xff,0xff,0xff,
                      0xc5,0xfa,0x10,0x80,0x6c,2,0,0, 0xc5,0xfa,0x11,0x85,0x3c,0xff,0xff,0xff,
                      0xc5,0xfa,0x10,0x80,0x70,2,0,0, 0xc5,0xfa,0x11,0x85,0x38,0xff,0xff,0xff},
                     {0xc5,0xfa,0x10,0x91,0x74,4,0,0,                  /* vmovss 0x474(%rcx),%xmm2 */
                      0xc5,0xfa,0x10,0x99,0x78,4,0,0,                  /* vmovss 0x478(%rcx),%xmm3 */
                      0xc5,0xea,0x59,0x80,0x64,2,0,0, 0xc5,0xfa,0x11,0x85,0x2c,0xff,0xff,0xff, /* x */
                      0xc5,0xe2,0x59,0x80,0x68,2,0,0, 0xc5,0xfa,0x11,0x85,0x28,0xff,0xff,0xff, /* y */
                      0xc5,0xea,0x59,0x80,0x6c,2,0,0, 0xc5,0xfa,0x11,0x85,0x3c,0xff,0xff,0xff, /* width */
                      0xc5,0xe2,0x59,0x80,0x70,2,0,0, 0xc5,0xfa,0x11,0x85,0x38,0xff,0xff,0xff}}, /* height */
    };
    for (size_t i=0;i<sizeof layout/sizeof *layout;++i)
        if (layout[i].at+layout[i].length>size || memcmp(image+layout[i].at,layout[i].from,layout[i].length)) {
            printf("Runtime: SPARTAN_EOH_RENDER_SIZE ignored: unexpected code at 0x%x\n",(unsigned)layout[i].at);
            return;
        }
    /* The game is Eyes of Heaven with the expected code: the menu shows its resolution row. */
    spartanportgpu_eoh_render_size_status((int)w,(int)h,forced);
    if (!change) return;
    const uint32_t wh[2]={w,h};
    unsigned char *page=(unsigned char *)((uintptr_t)(image+ROW+12) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    memcpy(image+ROW+12,wh,sizeof wh);
    protect(page,0x2000,1|4);
    const float fw=(float)w, fh=(float)h;
    for (size_t i=0;i<sizeof sites/sizeof *sites;++i) {
        const uint32_t v=sites[i].dim=='w' ? w : h;
        const float f=sites[i].dim=='w' ? fw : fh;
        unsigned char *at=image+sites[i].at+sites[i].skip;
        page=(unsigned char *)((uintptr_t)at & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        if (sites[i].kind==2) memcpy(at,&f,4);
        else memcpy(at,&v,sites[i].kind ? 4 : 2);
        protect(page,0x2000,1|4);
    }
    for (size_t i=0;i<sizeof layout/sizeof *layout;++i) {
        page=(unsigned char *)((uintptr_t)(image+layout[i].at) & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        memcpy(image+layout[i].at,layout[i].to,layout[i].length);
        protect(page,0x2000,1|4);
    }
    /* Post effects draw full-screen quads through a struct (x, y, z, source x, source y, width,
     * height, ...): the quad is placed in the current viewport, in pixels, and samples the source
     * from (source x, source y), also in pixels (FUN_00cc07e0 builds the corners). Three places take
     * width and height from the render size but the source position from the camera rectangle's x
     * and y (+0x264/+0x268), which are layout units. With split screens (victory screen, Dual Combo:
     * the second panel's x is 960) each such quad read the scene 960 * (scale - 1) pixels too far
     * left, so the second panel began with a strip of the first panel's picture. These stores go
     * through a stub that multiplies by the render/layout scale (+0x474/+0x478) just before the
     * store into the quad (offsets mx, my); r11 is unused in both functions and xmm0 is reloaded
     * after each site. Sites: the decal effect FUN_00a43da0 (0xa44266) and FUN_00a48ad0 (0xa48d1a,
     * which also keeps unscaled copies at -0x128/-0x12c, and 0xa49285). */
    {
        static const struct { uint32_t at; unsigned char length, mx, my, code[48]; } quads[]={
            {0xa44266,32,8,24,{
                0xc5,0xfa,0x10,0x86,0x64,2,0,0,                    /* vmovss 0x264(%rsi),%xmm0 */
                0xc5,0xfa,0x11,0x85,0xd0,0xf8,0xff,0xff,           /* vmovss %xmm0,-0x730(%rbp) */
                0xc5,0xfa,0x10,0x86,0x68,2,0,0,                    /* vmovss 0x268(%rsi),%xmm0 */
                0xc5,0xfa,0x11,0x85,0xd4,0xf8,0xff,0xff}},         /* vmovss %xmm0,-0x72c(%rbp) */
            {0xa48d1a,48,16,40,{
                0xc5,0xfa,0x10,0x80,0x64,2,0,0,                    /* vmovss 0x264(%rax),%xmm0 */
                0xc5,0xfa,0x11,0x85,0xd8,0xfe,0xff,0xff,           /* vmovss %xmm0,-0x128(%rbp) */
                0xc5,0xfa,0x11,0x85,0x70,0xff,0xff,0xff,           /* vmovss %xmm0,-0x90(%rbp) */
                0xc5,0xfa,0x10,0x80,0x68,2,0,0,                    /* vmovss 0x268(%rax),%xmm0 */
                0xc5,0xfa,0x11,0x85,0xd4,0xfe,0xff,0xff,           /* vmovss %xmm0,-0x12c(%rbp) */
                0xc5,0xfa,0x11,0x85,0x74,0xff,0xff,0xff}},         /* vmovss %xmm0,-0x8c(%rbp) */
            {0xa49285,32,8,24,{
                0xc5,0xfa,0x10,0x80,0x64,2,0,0,                    /* vmovss 0x264(%rax),%xmm0 */
                0xc5,0xfa,0x11,0x85,0x70,0xff,0xff,0xff,           /* vmovss %xmm0,-0x90(%rbp) */
                0xc5,0xfa,0x10,0x80,0x68,2,0,0,                    /* vmovss 0x268(%rax),%xmm0 */
                0xc5,0xfa,0x11,0x85,0x74,0xff,0xff,0xff}},         /* vmovss %xmm0,-0x8c(%rbp) */
        };
        static const unsigned char mulx[9]={0xc4,0xc1,0x7a,0x59,0x83,0x74,4,0,0}; /* vmulss 0x474(%r11),%xmm0,%xmm0 */
        static const unsigned char muly[9]={0xc4,0xc1,0x7a,0x59,0x83,0x78,4,0,0}; /* vmulss 0x478(%r11),%xmm0,%xmm0 */
        enum { QUADS=sizeof quads/sizeof *quads };
        int ok=1;
        for (int i=0;i<QUADS;++i)
            ok=ok && quads[i].at+quads[i].length<=size && !memcmp(image+quads[i].at,quads[i].code,quads[i].length);
        if (!ok) {
            printf("Runtime: Eyes of Heaven split-screen effects not adjusted for the draw size (unexpected code)\n");
        } else {
            unsigned char *stubs=allocate(page_size);
            for (int i=0;i<QUADS;++i) {
                unsigned char *st=stubs+i*128;
                unsigned n=0;
                const unsigned mx=quads[i].mx, my=quads[i].my, length=quads[i].length;
                const uint64_t sys=(uint64_t)(uintptr_t)(image+0x22391d8);
                const uint64_t resume=(uint64_t)(uintptr_t)(image+quads[i].at+length);
                st[n++]=0x49; st[n++]=0xbb; memcpy(st+n,&sys,8); n+=8;      /* movabs r11,&DAT_022391d8 */
                st[n++]=0x4d; st[n++]=0x8b; st[n++]=0x1b;                   /* mov r11,[r11] */
                memcpy(st+n,quads[i].code,mx); n+=mx;
                memcpy(st+n,mulx,9); n+=9;
                memcpy(st+n,quads[i].code+mx,my-mx); n+=my-mx;
                memcpy(st+n,muly,9); n+=9;
                memcpy(st+n,quads[i].code+my,length-my); n+=length-my;
                st[n++]=0xff; st[n++]=0x25; memset(st+n,0,4); n+=4; memcpy(st+n,&resume,8); /* jmp [rip+0] */
            }
            protect(stubs,page_size,1|4);
            for (int i=0;i<QUADS;++i) {
                page=(unsigned char *)((uintptr_t)(image+quads[i].at) & ~(uintptr_t)0xfff);
                protect(page,0x2000,1|2|4);
                if (!install_jump(quads[i].at,quads[i].length,stubs+i*128)) fail("split-screen stub out of jump range");
                protect(page,0x2000,1|4);
            }
        }
    }
    /* Video memory. The graphics library (FUN_00cc5ff0, sizes from FUN_00cc5f90 / nuccSys config)
     * makes two fixed heaps of GPU-visible direct memory: 1 GiB (DAT_022b0910: textures, converted
     * images) and 512 MiB (DAT_022b0908). Render targets grow with the draw size and the heaps then
     * run out while character select loads: at 3840x2160 a 64 MiB texture allocation returned null
     * (fault at 0xcdd52e), at 2560x1440 the Xfbin parser waited for ever (0xad15ea). Both heaps are
     * doubled above 1920x1080: 1.5 GiB more, inside the retail 5056 MiB direct memory.
     * Check with SPARTAN_WATCH=22b0910>28,22b0908>28 (each heap's peak use in bytes). */
    if ((uint64_t)w*h>1920u*1080u) {
        static const unsigned char entry[7]={0x55,0x48,0x89,0xe5,0x41,0x56,0x53}; /* push rbp; mov rbp,rsp; push r14; push rbx */
        enum { HEAPS=0xcc5ff0 };
        if (HEAPS+7>size || memcmp(image+HEAPS,entry,7)) {
            printf("Runtime: Eyes of Heaven video memory not enlarged for the draw size (unexpected code)\n");
        } else {
            unsigned char *st=allocate(page_size);
            unsigned n=0;
            const uint64_t resume=(uint64_t)(uintptr_t)(image+HEAPS+7);
            st[n++]=0x48; st[n++]=0xd1; st[n++]=0x67; st[n++]=0x10;        /* shl qword [rdi+0x10],1 */
            st[n++]=0x48; st[n++]=0xd1; st[n++]=0x67; st[n++]=0x18;        /* shl qword [rdi+0x18],1 */
            memcpy(st+n,entry,7); n+=7;
            st[n++]=0xff; st[n++]=0x25; memset(st+n,0,4); n+=4; memcpy(st+n,&resume,8); /* jmp [rip+0] */
            protect(st,page_size,1|4);
            page=(unsigned char *)((uintptr_t)(image+HEAPS) & ~(uintptr_t)0xfff);
            protect(page,0x2000,1|2|4);
            if (!install_jump(HEAPS,7,st)) fail("video memory stub out of jump range");
            protect(page,0x2000,1|4);
            puts("Runtime: Eyes of Heaven video memory heaps doubled for the draw size (2 GiB + 1 GiB)");
        }
    }
    /* In case the list's initializer already ran: replace a filled-in 1280x720 entry too. */
    float listed[2]={0,0};
    if (SIZES+8<=size) memcpy(listed,image+SIZES,sizeof listed);
    if (listed[0]==1280.0f && listed[1]==720.0f) {
        memcpy(image+SIZES,&fw,4);
        memcpy(image+SIZES+4,&fh,4);
    }
    printf("Runtime: Eyes of Heaven draws at %ux%u (%s)\n",w,h,forced ? "SPARTAN_EOH_RENDER_SIZE" : "menu setting");
}

/* 60 FPS: things in combat that the game does once per frame with a fixed amount.
 * Regeneration: the health object's update (FUN_00519d40, vtable 0x1f5ca28) adds +0x90 (2.0) through
 * FUN_0051a300 on every call while the health is under the recoverable limit (+0x8c). Measured with
 * SPARTAN_EOH_HEALTH_LOG: one tick per 33 ms at 30 FPS, per 17 ms at 60 FPS. The call at 0x519eb1
 * now happens only on frames where EOH_PARITY is 0. r11 is free at a call site. */
static unsigned char *eoh_loop_stub; /* for SPARTAN_EOH_DUMP_PATCHES */
static void eoh_combat_60fps(unsigned char *image, uint64_t size) {
    enum { REGEN_CALL=0x519eb1, CHANGE=0x51a300 };
    static const unsigned char call[5]={0xe8,0x4a,0x04,0x00,0x00};        /* call FUN_0051a300 */
    if (REGEN_CALL+5>size || memcmp(image+REGEN_CALL,call,5)) {
        printf("Runtime: 60 FPS regeneration not adjusted (unexpected code)\n");
        return;
    }
    unsigned char *st=allocate(page_size);
    unsigned n=0;
    const uint64_t parity=(uint64_t)(uintptr_t)(image+EOH_PARITY), target=(uint64_t)(uintptr_t)(image+CHANGE);
    const uint64_t resume=(uint64_t)(uintptr_t)(image+REGEN_CALL+5);
    st[n++]=0x49; st[n++]=0xbb; memcpy(st+n,&parity,8); n+=8;          /* movabs r11,&EOH_PARITY */
    st[n++]=0x41; st[n++]=0x80; st[n++]=0x3b; st[n++]=0x00;            /* cmp byte [r11],0 */
    st[n++]=0x75; st[n++]=0x0d;                                        /* jne skip */
    st[n++]=0x49; st[n++]=0xbb; memcpy(st+n,&target,8); n+=8;          /* movabs r11,FUN_0051a300 */
    st[n++]=0x41; st[n++]=0xff; st[n++]=0xd3;                          /* call r11 */
    st[n++]=0xff; st[n++]=0x25; memset(st+n,0,4); n+=4; memcpy(st+n,&resume,8);   /* skip: jmp [rip+0] */
    protect(st,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+REGEN_CALL) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(REGEN_CALL,5,st);
    protect(page,0x2000,1|4);
    if (!ok) fail("regeneration stub out of jump range");
    puts("Runtime: 60 FPS regeneration ticks on every second frame");
    /* Continuous damage: while a character stays inside a damaging area or effect, the attack
     * delivers one small hit per frame (hit kind +0x1d8 == 2, routed by FUN_01127aa0 to
     * FUN_00514d90). Measured: 100 ticks in 3.3 s at 30 FPS, 200 ticks in 3.7 s at 60 FPS, twice the
     * damage. FUN_00513230 works out every hit's damage and applies it with the call at 0x513689
     * (xmm0: amount, r14: the hit). Kind-2 hits now do half the amount per tick, so the total per
     * second matches 30 FPS and no tick is dropped. Other hits are untouched. */
    {
        enum { DAMAGE_CALL=0x513689, APPLY=0x887930 };
        static const unsigned char dcall[5]={0xe8,0xa2,0x42,0x37,0x00};   /* call FUN_00887930 */
        if (DAMAGE_CALL+5>size || memcmp(image+DAMAGE_CALL,dcall,5)) {
            printf("Runtime: 60 FPS continuous damage not adjusted (unexpected code)\n");
            return;
        }
        unsigned char *s=allocate(page_size);
        unsigned k=0;
        static const float half=0.5f;
        memcpy(s+0x80,&half,4);
        const uint64_t half_at=(uint64_t)(uintptr_t)(s+0x80), apply=(uint64_t)(uintptr_t)(image+APPLY);
        const uint64_t back=(uint64_t)(uintptr_t)(image+DAMAGE_CALL+5);
        s[k++]=0x41; s[k++]=0x83; s[k++]=0xbe; s[k++]=0xd8; s[k++]=0x01; s[k++]=0; s[k++]=0; s[k++]=0x02; /* cmp dword [r14+0x1d8],2 */
        s[k++]=0x75; s[k++]=0x0f;                                          /* jne apply */
        s[k++]=0x49; s[k++]=0xbb; memcpy(s+k,&half_at,8); k+=8;            /* movabs r11,&half */
        s[k++]=0xc4; s[k++]=0xc1; s[k++]=0x7a; s[k++]=0x59; s[k++]=0x03;   /* vmulss xmm0,xmm0,[r11] */
        s[k++]=0x49; s[k++]=0xbb; memcpy(s+k,&apply,8); k+=8;              /* apply: movabs r11,FUN_00887930 */
        s[k++]=0x41; s[k++]=0xff; s[k++]=0xd3;                             /* call r11 */
        s[k++]=0xff; s[k++]=0x25; memset(s+k,0,4); k+=4; memcpy(s+k,&back,8);   /* jmp [rip+0] */
        protect(s,page_size,1|4);
        unsigned char *dpage=(unsigned char *)((uintptr_t)(image+DAMAGE_CALL) & ~(uintptr_t)0xfff);
        protect(dpage,0x2000,1|2|4);
        const int dok=install_jump(DAMAGE_CALL,5,s);
        protect(dpage,0x2000,1|4);
        if (!dok) fail("continuous damage stub out of jump range");
        puts("Runtime: 60 FPS continuous damage does half per tick");
    }
    /* Button-mash loops (action type "act_loop" in a character's ...act.xfbin, e.g. the rush that
     * ends Jotaro's square combo: loop_frame_min 20, loop_frame_max 30, add_frame 2 per press of
     * btn_s). The loop action's update FUN_004a5b70 adds 1 to its frame count (+0x1e0) on every call
     * and ends the loop once the count reaches the limit (+0x1dc: starts at the minimum, grows by
     * add_frame per btn_count presses, up to the maximum +0x1c8). Measured with SPARTAN_EOH_RUSH_LOG:
     * the loop lasted 31 game frames at 30 FPS (32 hits) and 25-29 game frames at 60 FPS (13-15
     * hits). A first fix counted on every second frame (EOH_PARITY): 60-61 game frames, 30-31 hits.
     * Two things were still short: the loop ran 60 or 61 game frames by the parity it started on
     * (31 frames at 30 FPS are 62), and where the 20-frame animation wraps, the half step lands in
     * the gap between ME_ATKHIT_OFF and the next ME_ATKHIT_ON for one game frame (hits 50 ms apart
     * there instead of 33), which a whole step at 30 FPS jumps over. So the count still goes up on
     * every call, and the loop ends when it reaches 2 * limit + 2 instead of limit: 63 game frames
     * for the full 30, whatever the parity. The stub compares (count - 2) >> 1 with the limit; ecx
     * is not used after the compare. The press check runs every frame as before.
     * SPARTAN_EOH_LOOP_FRAMES=0 leaves the code alone for one launch. */
    {
        enum { LOOP_COUNT=0x4a5ba7 };
        static const unsigned char count[15]={0x8b,0x8b,0xe0,0x01,0,0,        /* mov ecx,[rbx+0x1e0] */
                                              0x8d,0x51,0x01,                 /* lea edx,[rcx+1] */
                                              0x89,0x93,0xe0,0x01,0,0};       /* mov [rbx+0x1e0],edx */
        const char *loop=getenv("SPARTAN_EOH_LOOP_FRAMES");
        if (loop && !strcmp(loop,"0")) {
            puts("Runtime: 60 FPS button-mash loops left alone (SPARTAN_EOH_LOOP_FRAMES=0)");
            return;
        }
        if (LOOP_COUNT+15>size || memcmp(image+LOOP_COUNT,count,15)) {
            printf("Runtime: 60 FPS button-mash loops not adjusted (unexpected code)\n");
            return;
        }
        unsigned char *s=allocate(page_size);
        unsigned k=0;
        const uint64_t back=(uint64_t)(uintptr_t)(image+LOOP_COUNT+15);
        memcpy(s+k,count,15); k+=15;                                       /* the three instructions, unchanged */
        s[k++]=0x83; s[k++]=0xe9; s[k++]=0x02;                             /* sub ecx,2 */
        s[k++]=0xd1; s[k++]=0xf9;                                          /* sar ecx,1 */
        s[k++]=0xff; s[k++]=0x25; memset(s+k,0,4); k+=4; memcpy(s+k,&back,8);   /* back: jmp [rip+0] */
        protect(s,page_size,1|4);
        unsigned char *lpage=(unsigned char *)((uintptr_t)(image+LOOP_COUNT) & ~(uintptr_t)0xfff);
        protect(lpage,0x2000,1|2|4);
        const int lok=install_jump(LOOP_COUNT,15,s);
        protect(lpage,0x2000,1|4);
        if (!lok) fail("button-mash loop stub out of jump range");
        eoh_loop_stub=s;
        puts("Runtime: 60 FPS button-mash loops last twice the game frames (+2)");
    }
}

/* 60 FPS: repeating scripted damage keeps its 30 FPS pace.
 * FUN_01136570(entry, target, now) runs once per game frame for every entry in a player's list
 * (FUN_01135940, from the per-frame FUN_004fbb00). An entry gives the same damage record again
 * and again: when (now - start) is a multiple of its interval (+0x94, in game frames) it hands
 * the target a raw hit, and it is done once (now - start) / interval + 1 reaches its count
 * (+0x90). "now" is the battle frame counter (FUN_00336fb0), which the halved time scale does
 * not slow. The Dual Heat Attack uses it (interval 2: 15 hits in the toss, 49 in the main part):
 * 67 ms apart at 30 FPS, 33 ms at 60 FPS, so the damage ran out half way through the animation.
 * Found with the "Sub:" log (SPARTAN_EOH_RUSH_LOG): return addresses 0x8bfc8e, 0x11369f5,
 * 0x1135990, 0x4fbba2. The stub doubles the interval the routine works with (after its "at
 * least 1" clamp), which doubles both the gap and the total time and keeps the count.
 * SPARTAN_EOH_REPEAT_DAMAGE=0 leaves the code alone for one launch. */
static unsigned char *eoh_repeat_stub; /* for SPARTAN_EOH_DUMP_PATCHES */
static void eoh_repeat_damage_60fps(unsigned char *image, uint64_t size) {
    enum { INTERVAL=0x11365a1 };
    static const unsigned char load[19]={0x44,0x8b,0xab,0x94,0,0,0,      /* mov r13d,[rbx+0x94] */
                                         0x45,0x85,0xed,                  /* test r13d,r13d */
                                         0xb8,0x01,0,0,0,                 /* mov eax,1 */
                                         0x44,0x0f,0x4e,0xe8};            /* cmovle r13d,eax */
    const char *e=getenv("SPARTAN_EOH_REPEAT_DAMAGE");
    if (e && !strcmp(e,"0")) {
        puts("Runtime: 60 FPS repeating scripted damage left alone (SPARTAN_EOH_REPEAT_DAMAGE=0)");
        return;
    }
    if (INTERVAL+19>size || memcmp(image+INTERVAL,load,19)) {
        puts("Runtime: 60 FPS repeating scripted damage not adjusted (unexpected code)");
        return;
    }
    unsigned char *s=allocate(page_size);
    unsigned k=0;
    const uint64_t back=(uint64_t)(uintptr_t)(image+INTERVAL+19);
    memcpy(s+k,load,19); k+=19;                                        /* the four instructions, unchanged */
    s[k++]=0x45; s[k++]=0x01; s[k++]=0xed;                             /* add r13d,r13d */
    s[k++]=0xff; s[k++]=0x25; memset(s+k,0,4); k+=4; memcpy(s+k,&back,8);   /* back: jmp [rip+0] */
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+INTERVAL) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(INTERVAL,19,s);
    protect(page,0x2000,1|4);
    if (!ok) fail("repeating damage stub out of jump range");
    eoh_repeat_stub=s;
    puts("Runtime: 60 FPS repeating scripted damage keeps its 30 FPS pace");
}

/* 60 FPS: a knocked-down character lies on the floor as long as at 30 FPS.
 * Found with the 60 FPS audit (SPARTAN_EOH_AUDIT=1, tools/eoh-drive/audit_compare.py): action
 * 0x18, the knockdown that follows the fall (0x17), lasted 1400 ms at 30 FPS and 867 ms at 60 FPS
 * for every character. Its action object (vtable 0x1f45e60) sets a lying time at +0x190 when it
 * starts (0x4b0e51, a float parameter turned into game frames, 30 in the measured matches) and
 * its per-frame state (0x4b0ebc) takes 1 off it; the getting up waits for 0. The traced countdown
 * went 30 -> 0 in 30 game frames at 60 FPS (half a second). At 60 FPS the starting value is now
 * 2 * value + 1, so the countdown lasts as long as at 30 FPS; nothing else in that action reads
 * +0x190. With 2 * value alone the knockdown measured 1367 ms at 60 FPS (82 game frames) against
 * 1400 ms at 30 FPS (42): the getting up after it (a half-rate state counter) ends on a frame
 * parity, so the countdown gets the one game frame more.
 * SPARTAN_EOH_DOWN_TIME=0 leaves the code alone for one launch. */
static unsigned char *eoh_down_stub; /* for SPARTAN_EOH_DUMP_PATCHES */
static void eoh_down_time_60fps(unsigned char *image, uint64_t size) {
    enum { SET_TIME=0x4b0e4d };
    static const unsigned char set[10]={0xc5,0xfa,0x2c,0xc0,              /* vcvttss2si eax,xmm0 */
                                        0x89,0x83,0x90,0x01,0,0};         /* mov [rbx+0x190],eax */
    const char *e=getenv("SPARTAN_EOH_DOWN_TIME");
    if (e && !strcmp(e,"0")) {
        puts("Runtime: 60 FPS knockdown time left alone (SPARTAN_EOH_DOWN_TIME=0)");
        return;
    }
    if (SET_TIME+10>size || memcmp(image+SET_TIME,set,10)) {
        puts("Runtime: 60 FPS knockdown time not adjusted (unexpected code)");
        return;
    }
    unsigned char *s=allocate(page_size);
    unsigned k=0;
    const uint64_t back=(uint64_t)(uintptr_t)(image+SET_TIME+10);
    memcpy(s+k,set,4); k+=4;                                           /* vcvttss2si eax,xmm0 */
    s[k++]=0x8d; s[k++]=0x44; s[k++]=0x00; s[k++]=0x01;                /* lea eax,[rax+rax+1] */
    memcpy(s+k,set+4,6); k+=6;                                         /* mov [rbx+0x190],eax */
    s[k++]=0xff; s[k++]=0x25; memset(s+k,0,4); k+=4; memcpy(s+k,&back,8);   /* back: jmp [rip+0] */
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+SET_TIME) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(SET_TIME,10,s);
    protect(page,0x2000,1|4);
    if (!ok) fail("knockdown time stub out of jump range");
    eoh_down_stub=s;
    puts("Runtime: 60 FPS knockdown lying time doubled (same length as 30 FPS)");
}

/* 60 FPS: a guarded hit stuns the guard (blockstun) as long as at 30 FPS.
 * Found with the 60 FPS audit (2026-11-25, re-measured 2026-12-01 in runs 20261201-164810-30fps /
 * -165455-60fps, COM vs COM): action 0xf6 (guard hit; base class vtable 0x1f4be80, player 0x1f59e60,
 * Stand 0x1ebfdb0) lasted 465-1366 ms at 30 FPS and 216-367 ms at 60 FPS. Its start (FUN_004c8260)
 * reads StiffFrameGuard_L/M/H/Ex for the hit strength, turns it into whole frames (0x4c8472) and
 * puts it in the character state's stiff timer 2 ([character +0x6140] vtable +0x28); its update
 * (FUN_004c8820) asks for the time left (vtable +0x30) and goes back to guarding (0xf5) below 1.
 * The timer counts once per update, so at 60 FPS it ran out in half the time. At 60 FPS the frames
 * given to the timer are doubled here (only this call: the animation speed is worked out from the
 * float before it). SPARTAN_EOH_GUARD_STIFF=0 leaves the code alone for one launch. */
static void eoh_guard_stiff_60fps(unsigned char *image, uint64_t size) {
    enum { SET_STIFF=0x4c8472 };
    static const unsigned char set[10]={0xc5,0xfa,0x2c,0x55,0xcc,         /* vcvttss2si edx,[rbp-0x34] */
                                        0xbe,0x02,0,0,0};                 /* mov esi,2 */
    const char *e=getenv("SPARTAN_EOH_GUARD_STIFF");
    if (e && !strcmp(e,"0")) {
        puts("Runtime: 60 FPS guard stun left alone (SPARTAN_EOH_GUARD_STIFF=0)");
        return;
    }
    if (SET_STIFF+10>size || memcmp(image+SET_STIFF,set,10)) {
        puts("Runtime: 60 FPS guard stun not adjusted (unexpected code)");
        return;
    }
    unsigned char *s=allocate(page_size);
    unsigned k=0;
    const uint64_t back=(uint64_t)(uintptr_t)(image+SET_STIFF+10);
    memcpy(s+k,set,5); k+=5;                                           /* vcvttss2si edx,[rbp-0x34] */
    s[k++]=0x01; s[k++]=0xd2;                                          /* add edx,edx */
    memcpy(s+k,set+5,5); k+=5;                                         /* mov esi,2 */
    s[k++]=0xff; s[k++]=0x25; memset(s+k,0,4); k+=4; memcpy(s+k,&back,8);   /* back: jmp [rip+0] */
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+SET_STIFF) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(SET_STIFF,10,s);
    protect(page,0x2000,1|4);
    if (!ok) fail("guard stun stub out of jump range");
    puts("Runtime: 60 FPS guard stun doubled (same length as 30 FPS)");
}

/* 60 FPS: the Dual Combo's split-screen panels run their 30 FPS steps, and slide smoothly.
 * Found 2026-11-25 (owner asked to check Dual Combos; audit: action 0x104 0.5-0.7 s short at 60 FPS,
 * 3200 vs 2683 ms for one team). Traced (SPARTAN_EOH_AUDIT_TRACE=104, dcatrace30/60.txt): the Dual
 * Combo's first state (FUN_004dd780) waits until the panel object ([duel +0x248] +0x1e0, update
 * FUN_0008bad0, vtable 0x1e25ac0 +0x28, the only user) reaches state 3. The update counts calls at
 * +0x28: state 0 places the panels (one call), state 1 slides them by count^2 * 25 (0x14ecaa8) until
 * half the screen width (7 calls), state 2 shakes them with new random offsets while the count is at
 * most 5 (FUN_0008be90, 7 calls), state 3 is done: 16 calls, 533 ms at 30 FPS.
 * First fixes (2026-11-25/26): slide constant 25/4 and the shake on every second frame; still 467-483
 * against 533 ms (handoff60_full.txt), because state 0, the slide's last step and the Dual Combo's
 * check each took one 17 ms frame. Now FUN_0008bad0 itself runs on frames where EOH_PARITY is
 * SPARTAN_EOH_DUAL_COMBO_PARITY (default 1, the same frames as the Dual Combo states, so their order
 * is the 30 FPS one) with the original constant. On the other frames eoh_panels_between puts a
 * sliding pair half way to its next step (smooth 60 FPS slide) and leaves the other states alone
 * (the shake keeps its offsets for 33 ms, as at 30 FPS). SPARTAN_EOH_DUAL_COMBO_PANELS=0 leaves the
 * panels alone. */
static unsigned char *eoh_host_thunk(unsigned char *s, const void *fn);
typedef ABI void (*EohPanelUpdate)(uint64_t);
typedef ABI void (*EohPanelPlace)(float x, float y, uint64_t self, int panel);
static EohPanelUpdate eoh_panels_original;
static const unsigned char *eoh_panels_image;
static int eoh_panels_run_on=1;
static ABI void eoh_panels_update(uint64_t self) {
    if ((*(const volatile unsigned char *)(eoh_panels_image+EOH_PARITY)!=0)==eoh_panels_run_on) { eoh_panels_original(self); return; }
    if (*(const int *)(uintptr_t)(self+0x2c)!=1) return;              /* only the slide moves between steps */
    const uint64_t rate_obj=*(const uint64_t *)(eoh_panels_image+0x22391d8);
    if (!rate_obj) return;
    const float width=(float)*(const uint16_t *)(uintptr_t)(rate_obj+0x430);
    float k, half_k, left_k;
    memcpy(&k,eoh_panels_image+0x14ecaa8,4); memcpy(&half_k,eoh_panels_image+0x14ecaa4,4); memcpy(&left_k,eoh_panels_image+0x14ecaac,4);
    const float n=(float)*(const uint32_t *)(uintptr_t)(self+0x28), end=width*half_k;
    float now=n*n*k, next=(n+1.0f)*(n+1.0f)*k;
    if (now>end) now=end;
    if (next>end) next=end;                                          /* the step after the last shows the end */
    const float x=0.5f*(now+next);
    const EohPanelPlace place=(EohPanelPlace)(uintptr_t)(*(const uint64_t *)(uintptr_t)(*(const uint64_t *)(uintptr_t)self+0x50));
    place(width*left_k+x,0.0f,self,*(const int *)(uintptr_t)(self+0x20));
    place(width-x,0.0f,self,*(const int *)(uintptr_t)(self+0x24));
}
static void eoh_dual_combo_panels_60fps(unsigned char *image, uint64_t size) {
    enum { UPDATE=0x8bad0, SLIDE_K=0x14ecaa8 };
    static const unsigned char head[6]={0x55,0x48,0x89,0xe5,0x41,0x57};   /* push rbp; mov rbp,rsp; push r15 */
    unsigned char *page;
    const char *e=getenv("SPARTAN_EOH_DUAL_COMBO_PANELS");
    if (e && !strcmp(e,"0")) { puts("Runtime: 60 FPS Dual Combo panels left alone (SPARTAN_EOH_DUAL_COMBO_PANELS=0)"); return; }
    float k1; memcpy(&k1,image+SLIDE_K,4);
    if (SLIDE_K+4>size || k1!=25.0f || memcmp(image+UPDATE,head,6)) {
        puts("Runtime: 60 FPS Dual Combo panels not adjusted (unexpected code)");
        return;
    }
    const char *pe=getenv("SPARTAN_EOH_DUAL_COMBO_PARITY");
    eoh_panels_run_on=pe && !strcmp(pe,"0") ? 0 : 1;
    eoh_panels_image=image;
    {
        unsigned char *s=allocate(page_size);
        unsigned k=0;
        const uint64_t back=(uint64_t)(uintptr_t)(image+UPDATE+6);
        eoh_panels_original=(EohPanelUpdate)(uintptr_t)s;
        memcpy(s+k,head,6); k+=6;                                       /* trampoline: the moved prologue */
        s[k++]=0xff; s[k++]=0x25; memset(s+k,0,4); k+=4; memcpy(s+k,&back,8); k+=8;   /* jmp [rip+0] */
        unsigned char *entry=s+64;
        eoh_host_thunk(entry,(const void *)eoh_panels_update);          /* entry: jump to the host */
        protect(s,page_size,1|4);
        page=(unsigned char *)((uintptr_t)(image+UPDATE) & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        const int ok=install_jump(UPDATE,6,entry);
        protect(page,0x2000,1|4);
        if (!ok) fail("Dual Combo panel stub out of jump range");
    }
    printf("Runtime: 60 FPS Dual Combo panels step 30 times a second and slide smoothly (parity %d frames)\n",eoh_panels_run_on);
    /* A later Dual Combo state (FUN_004dc6b0) counts updates at +0x180 once an event (FUN_004dbc70)
     * has set its flag and a wait in frames at +0x184 (from the event's +0x24, stored at 0x4dbced),
     * and moves on when the count reaches the wait: 7 counts at 30 FPS against 4 at 60 in the trace.
     * The wait is doubled at 60 FPS. Since 2026-11-26 eoh_dual_combo_states_60fps runs that state
     * once per 33 ms, so the doubling is only used when that is switched off. With it on, the wait
     * gets one more count instead: at 30 FPS the partner's event reaches the state one frame (33 ms)
     * after it is sent and the switch shows a frame later; at 60 FPS both take 17 ms, so every
     * hand-over was 34 ms early (cuttrace60: Josuke's line 51 ms after the attack motion starts
     * against 69 at 30 FPS, Fugo's 682 against 735; owner: impact sound and hit slightly apart). */
    const char *gate=getenv("SPARTAN_EOH_DUAL_COMBO_STATES");
    const int states_gated=!(gate && !strcmp(gate,"0"));
    enum { WAIT_STORE=0x4dbced };
    static const unsigned char store[10]={0x8b,0x43,0x24,                    /* mov eax,[rbx+0x24] */
                                          0x41,0x89,0x86,0x84,0x01,0,0};     /* mov [r14+0x184],eax */
    if (WAIT_STORE+10>size || memcmp(image+WAIT_STORE,store,10)) {
        puts("Runtime: 60 FPS Dual Combo event wait not adjusted (unexpected code)");
        return;
    }
    unsigned char *s=allocate(page_size);
    unsigned k=0;
    const uint64_t back=(uint64_t)(uintptr_t)(image+WAIT_STORE+10);
    memcpy(s+k,store,3); k+=3;                                          /* mov eax,[rbx+0x24] */
    if (states_gated) { s[k++]=0xff; s[k++]=0xc0; }                     /* inc eax */
    else { s[k++]=0x01; s[k++]=0xc0; }                                  /* add eax,eax */
    memcpy(s+k,store+3,7); k+=7;                                        /* mov [r14+0x184],eax */
    s[k++]=0xff; s[k++]=0x25; memset(s+k,0,4); k+=4; memcpy(s+k,&back,8);   /* jmp [rip+0] */
    protect(s,page_size,1|4);
    page=(unsigned char *)((uintptr_t)(image+WAIT_STORE) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(WAIT_STORE,10,s);
    protect(page,0x2000,1|4);
    if (!ok) fail("Dual Combo wait stub out of jump range");
    puts(states_gated ? "Runtime: 60 FPS Dual Combo event waits get one more 33 ms count (30 FPS event delay)"
                      : "Runtime: 60 FPS Dual Combo event waits keep their 30 FPS length");
}

/* 60 FPS: the Dual Combo's turn-taking steps take one 30 FPS frame each.
 * Found 2026-11-26 (owner: in the finish cutscene "the stand kinda locks up unnaturally compared to
 * the impact frame"; the big-hit motion 0x255 was 1467 ms at 30 FPS against 1283 at 60). Traced with
 * SPARTAN_EOH_AUDIT_TRACE=104: the character and its Stand take turns (talk / animation, ccPlAct_
 * Provoke base, vtable 0x1f4fce0; Dual Combo 0x1f4fea0 and 0x1e93c80 share the states). Each state
 * update checks its condition once per call and switches at once: FUN_004dd780 (panels done),
 * FUN_004dc2b0 (animation end, DUAL_COMBO_EFF), FUN_004dc510 (talk count +0x150 past +0x17c),
 * FUN_004dc6b0 (partner's event flag +0x174/+0x178 and wait count +0x180 against +0x184),
 * FUN_004dc7c0 (animation end, finish). A hand-over takes about three calls: 100 ms at 30 FPS, 50
 * at 60; the talks also ended one 60 FPS frame early. Five hand-overs and two talks: -185 ms. The five
 * updates now run only on frames where EOH_PARITY is SPARTAN_EOH_DUAL_COMBO_PARITY (default 1, the
 * frames the trace sees the talk count move on); on the others they return 1 and do nothing.
 * SPARTAN_EOH_DUAL_COMBO_STATES=0 leaves them alone (and brings back the doubled event wait). */
static void eoh_dual_combo_states_60fps(unsigned char *image, uint64_t size) {
    static const struct { uint32_t at; unsigned len; unsigned char head[10]; } fn[5]={
        {0x4dd780,5,{0x55,0x48,0x89,0xe5,0x53}},                               /* push rbp; mov rbp,rsp; push rbx */
        {0x4dc2b0,6,{0x55,0x48,0x89,0xe5,0x41,0x57}},                          /* ... push r15 */
        {0x4dc510,10,{0x55,0x48,0x89,0xe5,0x8b,0x87,0x50,0x01,0x00,0x00}},     /* ... mov eax,[rdi+0x150] */
        {0x4dc6b0,5,{0x55,0x48,0x89,0xe5,0x53}},
        {0x4dc7c0,5,{0x55,0x48,0x89,0xe5,0x53}},
    };
    const char *e=getenv("SPARTAN_EOH_DUAL_COMBO_STATES");
    if (e && !strcmp(e,"0")) { puts("Runtime: 60 FPS Dual Combo states left alone (SPARTAN_EOH_DUAL_COMBO_STATES=0)"); return; }
    const char *pe=getenv("SPARTAN_EOH_DUAL_COMBO_PARITY");
    const int run_on=pe && !strcmp(pe,"0") ? 0 : 1;
    for (int j=0;j<5;j++)
        if (fn[j].at+fn[j].len>size || memcmp(image+fn[j].at,fn[j].head,fn[j].len)) {
            printf("Runtime: 60 FPS Dual Combo states not adjusted (unexpected code at 0x%x)\n",fn[j].at);
            return;
        }
    unsigned char *s=allocate(page_size);
    unsigned n=0;
    const uint64_t parity=(uint64_t)(uintptr_t)(image+EOH_PARITY);
    unsigned char *stub[5];
    for (int j=0;j<5;j++) {
        stub[j]=s+n;
        const uint64_t back=(uint64_t)(uintptr_t)(image+fn[j].at+fn[j].len);
        s[n++]=0x49; s[n++]=0xbb; memcpy(s+n,&parity,8); n+=8;          /* movabs r11,&EOH_PARITY */
        s[n++]=0x41; s[n++]=0x80; s[n++]=0x3b; s[n++]=0x00;             /* cmp byte [r11],0 */
        s[n++]=run_on ? 0x74 : 0x75; s[n++]=(unsigned char)(fn[j].len+14); /* je/jne skip */
        memcpy(s+n,fn[j].head,fn[j].len); n+=fn[j].len;                /* the moved prologue */
        s[n++]=0xff; s[n++]=0x25; memset(s+n,0,4); n+=4; memcpy(s+n,&back,8); n+=8;   /* jmp [rip+0] */
        s[n++]=0xb8; s[n++]=1; s[n++]=0; s[n++]=0; s[n++]=0;            /* skip: mov eax,1 */
        s[n++]=0xc3;                                                    /* ret */
    }
    protect(s,page_size,1|4);
    for (int j=0;j<5;j++) {
        unsigned char *page=(unsigned char *)((uintptr_t)(image+fn[j].at) & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        const int ok=install_jump(fn[j].at,fn[j].len,stub[j]);
        protect(page,0x2000,1|4);
        if (!ok) fail("Dual Combo state stub out of jump range");
    }
    printf("Runtime: 60 FPS Dual Combo states step 30 times a second (on parity %d frames)\n",run_on);
}

/* 60 FPS: camera quakes (screen shake on big hits) move and fade at their 30 FPS pace.
 * Found 2026-11-26 (owner: in the Dual Combo finish cutscene the big hit "looks as if the game
 * hitches" at 60 FPS instead of the normal impact shake). Every camera quake starts through
 * FUN_00968570 (strength x/y/z at +0xfc, fade rate at +0x108, length in time units at +0xe8; three
 * more slots of 0x24 bytes from +0x10c) and is applied by FUN_009686d0 (and its copy FUN_005c1280
 * for another camera class) on every update: each axis gets a new random offset in
 * [-strength, +strength] (FUN_00930e30), then the strength is multiplied by the fade rate
 * (FUN_009d1c30) and the elapsed time (+0xec) grows by 3000 / frame rate. The length is in time,
 * but at 60 FPS the camera jumped to a new spot every 17 ms instead of 33 ms and the strength
 * faded twice as fast, so the hit gave a short buzz over the hit stop. The first fix (held offsets
 * and fade on every second frame) was closer but still off (owner, 2026-11-26): the log showed the
 * elapsed time grows by the 30 FPS step (100) on every 60 FPS update, so quakes also ended in half
 * their time. Now, on frames where EOH_PARITY is 1, each quake repeats the offsets it picked on the
 * frame before, does not fade and does not advance its clock: one position, one fade step and one
 * time step per 33 ms, as on PS4. The 12 random calls and 4 fade calls in
 * both functions go through stubs. SPARTAN_EOH_QUAKE=0 leaves quakes alone;
 * SPARTAN_EOH_QUAKE_LOG=1 prints one Quake: line per quake update. */
typedef ABI float (*EohRandRange)(float);
static EohRandRange eoh_quake_random;
static const volatile unsigned char *eoh_quake_parity;
static int eoh_quake_log;
static struct { uint64_t at; uint32_t elapsed; float off[3]; } eoh_quake_hold[16];
static unsigned eoh_quake_next;
static const unsigned char *eoh_quake_image;
static long long eoh_audit_now_us(void);
static ABI float eoh_quake_rand(int axis, uint64_t amp_at, float amp) {
    /* amp_at: the quake slot's strength (x,y,z); elapsed time 0x10 before it, fade rate 0xc after. */
    uint32_t *const elapsed_at=(uint32_t *)(uintptr_t)(amp_at-0x10);
    const uint32_t elapsed=*elapsed_at;
    const int odd=*eoh_quake_parity!=0;
    /* The update adds 3000 / frame-rate byte ([0x22391d8]+0x902) to the elapsed time. */
    const uint64_t rate_obj=*(const uint64_t *)(eoh_quake_image+0x22391d8);
    const unsigned fps=rate_obj ? *(const unsigned char *)(uintptr_t)(rate_obj+0x902) : 0;
    const uint32_t step=fps ? 3000u/fps : 0;
    unsigned i=0;
    while (i<16 && eoh_quake_hold[i].at!=amp_at) i++;
    if (i==16) { i=eoh_quake_next++%16; eoh_quake_hold[i].at=amp_at; eoh_quake_hold[i].elapsed=UINT32_MAX; }
    const uint32_t was=eoh_quake_hold[i].elapsed;
    const int held=odd && was!=UINT32_MAX && elapsed>was && elapsed-was<=200;
    if (eoh_quake_log && axis==0)
        printf("Quake: %lld at=%llx elapsed=%u length=%u strength=%.4f rate=%.4f fps=%u parity=%d held=%d\n",
               eoh_audit_now_us()/1000,(unsigned long long)amp_at,elapsed,*(const uint32_t *)(uintptr_t)(amp_at-0x14),amp,
               *(const float *)(uintptr_t)(amp_at+0xc),fps,odd,held);
    if (held) {
        /* Measured 2026-11-26: the elapsed time grows by 100 (the 30 FPS step) on every update at
         * 60 FPS, so a quake ended in half its time. A held frame takes its step back: the update
         * adds it again after this call, so the quake's clock moves once per 33 ms. */
        if (axis==0 && step>3000u/60 && elapsed>=step) *elapsed_at=elapsed-step;
        return eoh_quake_hold[i].off[axis];
    }
    const float r=eoh_quake_random(amp);
    eoh_quake_hold[i].off[axis]=r;
    eoh_quake_hold[i].elapsed=elapsed;
    return r;
}
static void eoh_quake_60fps(unsigned char *image, uint64_t size) {
    enum { RANDOM=0x930e30, SCALE=0x9d1c30 };
    /* random calls: main slot (strength at rbx+0xfc) and extra slots (rax+r12+0x18c) */
    static const uint32_t main_sites[6]={0x96873a,0x96874c,0x96875e, 0x5c12ea,0x5c12fc,0x5c130e};
    static const uint32_t loop_sites[6]={0x968959,0x968977,0x968995, 0x5c14f9,0x5c1517,0x5c1535};
    static const uint32_t fade_sites[4]={0x968855,0x968abf, 0x5c1402,0x5c1630};
    const char *e=getenv("SPARTAN_EOH_QUAKE");
    if (e && !strcmp(e,"0")) { puts("Runtime: 60 FPS camera quakes left alone (SPARTAN_EOH_QUAKE=0)"); return; }
    const char *lg=getenv("SPARTAN_EOH_QUAKE_LOG");
    eoh_quake_log=lg && !strcmp(lg,"1");
    for (int j=0;j<16;j++) {
        const uint32_t at=j<6 ? main_sites[j] : j<12 ? loop_sites[j-6] : fade_sites[j-12];
        const uint64_t want=j<12 ? RANDOM : SCALE;
        int32_t rel; memcpy(&rel,image+at+1,4);
        if (at+5>size || image[at]!=0xe8 || (uint64_t)((int64_t)at+5+rel)!=want) {
            printf("Runtime: 60 FPS camera quakes not adjusted (unexpected code at 0x%x)\n",at);
            return;
        }
    }
    eoh_quake_random=(EohRandRange)(uintptr_t)(image+RANDOM);
    eoh_quake_parity=image+EOH_PARITY;
    eoh_quake_image=image;
    unsigned char *s=allocate(page_size);
    unsigned n=0;
    unsigned char *stub[16];
    const uint64_t host=(uint64_t)(uintptr_t)eoh_quake_rand;
    for (int j=0;j<12;j++) {
        stub[j]=s+n;
        if (j<6) { static const unsigned char lea[7]={0x48,0x8d,0xb3,0xfc,0,0,0}; memcpy(s+n,lea,7); n+=7; }   /* lea rsi,[rbx+0xfc] */
        else { static const unsigned char lea[8]={0x4a,0x8d,0xb4,0x20,0x8c,0x01,0,0}; memcpy(s+n,lea,8); n+=8; } /* lea rsi,[rax+r12+0x18c] */
        const uint32_t axis=(uint32_t)(j%3);
        s[n++]=0xbf; memcpy(s+n,&axis,4); n+=4;                         /* mov edi,axis */
        s[n++]=0x48; s[n++]=0xb8; memcpy(s+n,&host,8); n+=8;            /* movabs rax,eoh_quake_rand */
        s[n++]=0xff; s[n++]=0xe0;                                       /* jmp rax */
    }
    {   /* fade: on odd frames multiply by 1.0 instead of the fade rate */
        const uint64_t parity=(uint64_t)(uintptr_t)(image+EOH_PARITY), scale=(uint64_t)(uintptr_t)(image+SCALE);
        stub[12]=stub[13]=stub[14]=stub[15]=s+n;
        s[n++]=0x49; s[n++]=0xbb; memcpy(s+n,&parity,8); n+=8;          /* movabs r11,&EOH_PARITY */
        s[n++]=0x41; s[n++]=0x80; s[n++]=0x3b; s[n++]=0x00;             /* cmp byte [r11],0 */
        s[n++]=0x74; s[n++]=0x09;                                       /* je go */
        s[n++]=0xb8; s[n++]=0; s[n++]=0; s[n++]=0x80; s[n++]=0x3f;      /* mov eax,1.0f */
        s[n++]=0xc5; s[n++]=0xf9; s[n++]=0x6e; s[n++]=0xc0;             /* vmovd xmm0,eax */
        s[n++]=0x49; s[n++]=0xbb; memcpy(s+n,&scale,8); n+=8;           /* go: movabs r11,FUN_009d1c30 */
        s[n++]=0x41; s[n++]=0xff; s[n++]=0xe3;                          /* jmp r11 */
    }
    protect(s,page_size,1|4);
    for (int j=0;j<16;j++) {
        const uint32_t at=j<6 ? main_sites[j] : j<12 ? loop_sites[j-6] : fade_sites[j-12];
        const int64_t rel=(int64_t)(uintptr_t)stub[j]-(int64_t)(uintptr_t)(image+at+5);
        if (rel<INT32_MIN || rel>INT32_MAX) fail("camera quake stub out of call range");
        unsigned char *page=(unsigned char *)((uintptr_t)(image+at) & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        const int32_t r=(int32_t)rel; memcpy(image+at+1,&r,4);
        protect(page,0x2000,1|4);
    }
    puts("Runtime: 60 FPS camera quakes move and fade 30 times a second");
}

/* 60 FPS: a character's fight intro holds its last pose (name card fully shown) as long as at 30 FPS.
 * Found 2026-11-25 (owner: Narancia's title card cut off, Funny Valentine's "Part" line gone
 * quickly): every intro action 0x106 (vtable 0x1f4db10) ended a constant ~533 ms early at 60 FPS;
 * frame recordings at 30 and 60 FPS matched up to the final hold, which was half a second shorter.
 * Its update (FUN_004d1b30) sets a hold of 30 updates at +0x164 when the second motion starts
 * (0x4d1c41) and counts it down once per update until it goes below 0 (31 updates, 1033 ms at 30
 * FPS). At 60 FPS the hold is 61 (62 updates, 1033 ms). SPARTAN_EOH_INTRO_HOLD=0 leaves it alone. */
static void eoh_intro_hold_60fps(unsigned char *image, uint64_t size) {
    enum { SET_HOLD=0x4d1c41 };
    static const unsigned char set[10]={0xc7,0x83,0x64,0x01,0,0,0x1e,0,0,0};   /* mov dword [rbx+0x164],30 */
    const char *e=getenv("SPARTAN_EOH_INTRO_HOLD");
    if (e && !strcmp(e,"0")) {
        puts("Runtime: 60 FPS intro end hold left alone (SPARTAN_EOH_INTRO_HOLD=0)");
        return;
    }
    if (SET_HOLD+10>size || memcmp(image+SET_HOLD,set,10)) {
        puts("Runtime: 60 FPS intro end hold not adjusted (unexpected code)");
        return;
    }
    unsigned char *page=(unsigned char *)((uintptr_t)(image+SET_HOLD) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    image[SET_HOLD+6]=61;
    protect(page,0x2000,1|4);
    puts("Runtime: 60 FPS intro end hold keeps its 30 FPS length");
}

/* 60 FPS: a dash slows down and turns at its 30 FPS rate.
 * Found with the 60 FPS audit (2026-11-25, COM vs COM, Kakyoin and Narancia vs Hol Horse and Funny
 * Valentine, Morioh Town, 30 and 60 FPS): action 0x9 (ccPlAct_Dash, vtable 0x1f4ce50) lasted
 * 2500 / 1867 / 1733 ms at 30 FPS and 3300 / 2333 / 2233 ms at 60 FPS (every class, a dozen
 * dashes each; also in the 2026-11-17 audit), and the character's action clock (it follows the
 * dash speed) advanced half as much per second: the dash ran at about half speed. Its length in
 * frames is time-based (character clock +0x5790 / 100), but its speed +0x178 loses DecelertionLp
 * (+0x16c) on every update in the loop (FUN_004cedc0) and DecelertionEd (+0x170) at the end, and
 * its turn towards the target is capped per update by RecepDegree (+0x174, FUN_004cee20). At 60 FPS
 * these ran twice as often. Both slowdowns are halved where the dash start (FUN_004ce280) stores
 * them (parameter / character speed, 0x4ce3ab and 0x4ce429) and the turn cap where the turn reads
 * it (0x4ceee0).
 * The measured slowness itself turned out to be the half-speed whole-frame counter (see
 * EOH_INT_STUB); with this patch alone the dash lengths measured the same (2026-11-25, 3300 ms).
 * Measured 2026-12-02 (COM vs COM, SPARTAN_EOH_AUDIT_TRACE=9, runs 20261202-000331-30fps and
 * -001156-60fps): without halving, +0x178 lost 6 per update at 60 FPS as at 30 FPS (100 to 50 in
 * 150 ms instead of 300 ms); with it, the speed curve matched 30 FPS within one 60 FPS frame
 * (100 at 333 ms, 50 at 617 / 633 ms, 0 at 1266 / 1300 ms, dash 1817 / 1833 ms).
 * Two dash classes set the slowdowns again in their own start: vtable 0x1e6ddd0 (FUN_001acf10,
 * same code as the shared start, 0x1ad03b and 0x1ad0b9; its dash still lost 6 per update in that
 * run) and vtable 0x1e67420 (FUN_00197040 calls the shared start, then stores its own values at
 * 0x1970f8 and 0x197120 after a vdivss by [rbp-0x1c]). Every other dash class (vtables whose slot
 * +0x178 is the turn FUN_004cee20) uses the shared start FUN_004ce280, directly or by a jump.
 * All of them share the loop and the turn.
 * 2026-12-02 phase 1 sign-off: every reader of a P_Dash_* parameter name in the game (string
 * xrefs) was checked. Two more classes have their own code: ccPlAct_3_PSP_Dash (Pet Shop, start
 * FUN_001494d0 stores DecelertionEd at 0x1495fb, own turn reading +0x174 at 0x149e0f; it never
 * sets DecelertionLp) and ccPlAct_DashDHA_3GEB (Geb's dash inside a DHA, start FUN_0014de30 keeps
 * raw Lp/Ed/RecepDegree at +0x188/+0x18c/+0x190, read per update at 0x14e367/0x14e555/0x14e9d2).
 * Also P_Dash_DecelertionGauge (+0x180): past the dash length every update drains gauge 6 by it
 * (vtable slot +0x138, FUN_004cf540, shared by the Pet Shop class), so it is halved where read.
 * SPARTAN_EOH_DASH=0 leaves the code alone. */
static void eoh_dash_60fps(unsigned char *image, uint64_t size) {
    static const unsigned char decel[9]={0xc5,0xfa,0x10,0x03,             /* vmovss xmm0,[rbx] */
                                         0xc5,0xfa,0x5e,0x45,0xd8};       /* vdivss xmm0,xmm0,[rbp-0x28] */
    static const unsigned char decel_own[5]={0xc5,0xfa,0x5e,0x45,0xe4};   /* vdivss xmm0,xmm0,[rbp-0x1c] */
    static const unsigned char turn[9]={0xc4,0xc1,0x7a,0x10,0x86,0x74,0x01,0,0};  /* vmovss xmm0,[r14+0x174] */
    static const unsigned char gauge[8]={0xc5,0xfa,0x10,0x83,0x80,0x01,0,0};       /* vmovss xmm0,[rbx+0x180] */
    static const unsigned char geb_lp[8]={0xc5,0xfa,0x10,0x83,0x88,0x01,0,0};      /* vmovss xmm0,[rbx+0x188] */
    static const unsigned char geb_ed[8]={0xc5,0xfa,0x10,0x83,0x8c,0x01,0,0};      /* vmovss xmm0,[rbx+0x18c] */
    static const unsigned char geb_turn[9]={0xc4,0xc1,0x7a,0x10,0x86,0x90,0x01,0,0}; /* vmovss xmm0,[r14+0x190] */
    /* Each site: the instructions moved to the stub, then xmm0 is halved before it is used. */
    static const struct { uint32_t at; unsigned char length; const unsigned char *code; } sites[]={
        {0x4ce3ab,9,decel},     {0x4ce429,9,decel},       /* shared start: DecelertionLp, DecelertionEd */
        {0x1ad03b,9,decel},     {0x1ad0b9,9,decel},       /* Aerosmith (5_ARS_Dash_Stand)'s own start */
        {0x1970f3,5,decel_own}, {0x19711b,5,decel_own},   /* Harvest (4_SGC_HomingDash)'s own values */
        {0x1495fb,9,decel},                               /* Pet Shop (3_PSP_Dash)'s own start: Ed */
        {0x4ceee0,9,turn},                                /* shared turn cap RecepDegree */
        {0x149e0f,9,turn},                                /* Pet Shop's own turn */
        {0x14e367,8,geb_lp},    {0x14e555,8,geb_ed},      /* Geb's DHA dash (DashDHA_3GEB): raw Lp, Ed */
        {0x14e9d2,9,geb_turn},                            /* and its turn */
        {0x4cf597,8,gauge},     /* gauge drain per update past the dash length (DecelertionGauge) */
    };
    enum { SITES=sizeof sites/sizeof sites[0] };
    const char *e=getenv("SPARTAN_EOH_DASH");
    if (e && !strcmp(e,"0")) {
        puts("Runtime: 60 FPS dash left alone (SPARTAN_EOH_DASH=0)");
        return;
    }
    for (int i=0;i<SITES;++i)
        if (sites[i].at+sites[i].length>size || memcmp(image+sites[i].at,sites[i].code,sites[i].length)) {
            puts("Runtime: 60 FPS dash not adjusted (unexpected code)");
            return;
        }
    unsigned char *s=allocate(page_size);
    const float half=0.5f;
    memcpy(s,&half,4);
    unsigned starts[SITES], k=16;
    for (int i=0;i<SITES;++i) {
        starts[i]=k;
        memcpy(s+k,sites[i].code,sites[i].length); k+=sites[i].length;  /* the instructions, unchanged */
        const int32_t rel=(int32_t)(0-(int)(k+8));                       /* to the 0.5 at the page start */
        s[k++]=0xc5; s[k++]=0xfa; s[k++]=0x59; s[k++]=0x05; memcpy(s+k,&rel,4); k+=4;  /* vmulss xmm0,xmm0,[rip+half] */
        const uint64_t back=(uint64_t)(uintptr_t)(image+sites[i].at+sites[i].length);
        s[k++]=0xff; s[k++]=0x25; memset(s+k,0,4); k+=4; memcpy(s+k,&back,8); k+=8;  /* back: jmp [rip+0] */
    }
    protect(s,page_size,1|4);
    int ok=1;
    for (int i=0;i<SITES && ok;++i) {
        unsigned char *page=(unsigned char *)((uintptr_t)(image+sites[i].at) & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        ok=install_jump(sites[i].at,sites[i].length,s+starts[i]);
        protect(page,0x2000,1|4);
    }
    if (!ok) fail("dash stub out of jump range");
    puts("Runtime: 60 FPS dashes slow down and turn at their 30 FPS rate");
}

/* 60 FPS: computer opponents think at their 30 FPS pace.
 * The COM controller's per-frame update (ccPlayerControllerCom, vtable 0x1f52940 slot 9,
 * FUN_004ff470) clears the character's command block (+0x18 of the command object), then calls
 * its agent (+0x1e8, one ccComPlayerAgent subclass per character, vtables 0x1e25ed0...): think
 * (vtable +0x20, FUN_002e1210: clears the agent's own command list at +0x1200 and builds it again
 * from its policy, behaviours and sensors) and write (+0x28, FUN_002e11d0: copies that list,
 * 0x1c4 bytes, into the command block the character reads). Thinking once per game frame made the
 * COM decide, react and count its own timers twice as fast at 60 FPS: the 60 FPS audit measured
 * about 1.6x the damage per second and more combo hits in the same COM vs COM match-up.
 *
 * At 60 FPS the agent now thinks only on frames where EOH_PARITY is 0. On the other frames its
 * last commands are written again, as for the two 60 FPS frames that make one 30 FPS frame, except
 * button taps: a first version repeated the whole block, so a one-frame press (switch the lock-on
 * target, face the target) acted twice; Joseph's action 0x131 then flickered on and off every
 * frame and the lock-on camera shook. The block's fields line up with the controller's questions
 * (vtable 0x1f52940), and the human controller (vtable 0x1f81e80, same slots) answers each one
 * from the pad as held (FUN_008ad270's first mask), pressed or released. Between two thinks,
 * eoh_com_repeat clears every field that holds 1 and held 0 at the think before (a press that just
 * started), unless the human controller reads that slot as held. Other values (directions,
 * positions, targets, ids) and presses that go on are repeated.
 * SPARTAN_EOH_COM_THINK=0 leaves the code alone for one launch. */
enum { EOH_COM_BLOCK=0x1c4, EOH_COM_AGENTS=8 };
static struct { uint64_t agent; uint32_t cur[EOH_COM_BLOCK/4], prev[EOH_COM_BLOCK/4]; } eoh_com_seen[EOH_COM_AGENTS];
static int eoh_com_next;
/* Command object offsets (block offset + 0x18) the human controller reads as held buttons. */
static const uint16_t eoh_com_held[]={0x18,0x2c,0x34,0x78,0x84,0x8c,0x108,0x118,0x124,0x148,0x15c,0x160,0x164,
                                      0x170,0x18c,0x1d0};
static int eoh_com_slot(uint64_t agent) {
    int free_slot=-1;
    for (int i=0;i<EOH_COM_AGENTS;++i) {
        if (eoh_com_seen[i].agent==agent) return i;
        if (free_slot<0 && !eoh_com_seen[i].agent) free_slot=i;
    }
    const int i=free_slot>=0 ? free_slot : (eoh_com_next++ % EOH_COM_AGENTS);
    memset(&eoh_com_seen[i],0,sizeof(eoh_com_seen[i]));
    eoh_com_seen[i].agent=agent;
    return i;
}
static ABI void eoh_com_thought(uint64_t agent, uint64_t block) {   /* after a think and its write */
    const int i=eoh_com_slot(agent);
    memcpy(eoh_com_seen[i].prev,eoh_com_seen[i].cur,EOH_COM_BLOCK);
    memcpy(eoh_com_seen[i].cur,(const void *)(uintptr_t)block,EOH_COM_BLOCK);
}
static ABI void eoh_com_repeat(uint64_t agent, uint64_t block) {    /* after the write between thinks */
    const int i=eoh_com_slot(agent);
    uint32_t *b=(uint32_t *)(uintptr_t)block;
    for (unsigned w=0;w<EOH_COM_BLOCK/4;++w) {
        if (b[w]!=1 || eoh_com_seen[i].prev[w]!=0) continue;
        int held=0;
        for (size_t h=0;h<sizeof(eoh_com_held)/sizeof(*eoh_com_held);++h) held|=eoh_com_held[h]==w*4+0x18;
        if (!held) b[w]=0;
    }
}
static unsigned char *eoh_com_stub; /* for SPARTAN_EOH_DUMP_PATCHES */
static void eoh_com_think_60fps(unsigned char *image, uint64_t size) {
    enum { THINK=0x4ff4be };
    static const unsigned char think[9]={0x49,0x8b,0x07,                  /* mov rax,[r15] */
                                         0x4c,0x89,0xff,                  /* mov rdi,r15 */
                                         0xff,0x50,0x20};                 /* call [rax+0x20]: think */
    static const unsigned char write[12]={0x49,0x8b,0x07,                 /* mov rax,[r15] */
                                          0x4c,0x89,0xff,                 /* mov rdi,r15 */
                                          0x4c,0x89,0xf6,                 /* mov rsi,r14 */
                                          0xff,0x50,0x28};                /* call [rax+0x28]: write */
    const char *e=getenv("SPARTAN_EOH_COM_THINK");
    if (e && !strcmp(e,"0")) {
        puts("Runtime: 60 FPS computer opponents left alone (SPARTAN_EOH_COM_THINK=0)");
        return;
    }
    if (THINK+21>size || memcmp(image+THINK,think,9) || memcmp(image+THINK+9,write,12)) {
        puts("Runtime: 60 FPS computer opponents not adjusted (unexpected code)");
        return;
    }
    /* rsp is as at the original calls; r14 (the block) and r15 (the agent) are callee-saved. */
    unsigned char *s=allocate(page_size);
    unsigned k=0;
    const uint64_t parity=(uint64_t)(uintptr_t)(image+EOH_PARITY), back=(uint64_t)(uintptr_t)(image+THINK+21);
    const uint64_t thought=(uint64_t)(uintptr_t)eoh_com_thought, repeat=(uint64_t)(uintptr_t)eoh_com_repeat;
    s[k++]=0x48; s[k++]=0xb8; memcpy(s+k,&parity,8); k+=8;             /* mov rax,&EOH_PARITY */
    s[k++]=0x80; s[k++]=0x38; s[k++]=0x00;                             /* cmp byte [rax],0 */
    s[k++]=0x75; s[k++]=0x00;                                          /* jne odd (set below) */
    const unsigned jodd=k;
    memcpy(s+k,think,9); k+=9;                                         /* think */
    memcpy(s+k,write,12); k+=12;                                       /* write */
    s[k++]=0x4c; s[k++]=0x89; s[k++]=0xff;                             /* mov rdi,r15 */
    s[k++]=0x4c; s[k++]=0x89; s[k++]=0xf6;                             /* mov rsi,r14 */
    s[k++]=0x48; s[k++]=0xb8; memcpy(s+k,&thought,8); k+=8;            /* mov rax,eoh_com_thought */
    s[k++]=0xff; s[k++]=0xd0;                                          /* call rax */
    s[k++]=0xff; s[k++]=0x25; memset(s+k,0,4); k+=4; memcpy(s+k,&back,8); k+=8;   /* jmp [rip+0] */
    s[jodd-1]=(unsigned char)(k-jodd);                                 /* odd: */
    memcpy(s+k,write,12); k+=12;                                       /* write the last commands again */
    s[k++]=0x4c; s[k++]=0x89; s[k++]=0xff;                             /* mov rdi,r15 */
    s[k++]=0x4c; s[k++]=0x89; s[k++]=0xf6;                             /* mov rsi,r14 */
    s[k++]=0x48; s[k++]=0xb8; memcpy(s+k,&repeat,8); k+=8;             /* mov rax,eoh_com_repeat */
    s[k++]=0xff; s[k++]=0xd0;                                          /* call rax */
    s[k++]=0xff; s[k++]=0x25; memset(s+k,0,4); k+=4; memcpy(s+k,&back,8); k+=8;   /* jmp [rip+0] */
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+THINK) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(THINK,21,s);
    protect(page,0x2000,1|4);
    if (!ok) fail("computer opponent stub out of jump range");
    eoh_com_stub=s;
    puts("Runtime: 60 FPS computer opponents think on every second frame (taps not repeated)");
}

/* 60 FPS: an action that reserves a stage object waits a frame for the reservation.
 * Joseph's action 0x131 (vtable 0x1ecc450: turn to a stage object, then use it with motion
 * 0x2df) reserves the object at its start (FUN_002da2b0: a request with 20 frames on the
 * object's reservation at +0x530), and its check FUN_004a4850 ends the action at once when the
 * object's reservation count (+0x53c) is still 0. The object grants requests in its own update,
 * which the stage hazard fix runs only on every second game frame at 60 FPS, so the check often
 * came first: the 60 FPS audit saw the action end on its first frame about 100 times a minute
 * (Joseph flickering between it and standing for 15-40 s), against twice in a whole 30 FPS match,
 * where the action ran its full 2 s. At 60 FPS the check now takes the game's own "not yet"
 * path (return 1, state unchanged, as when FUN_004a4990 says not ready) once when the count is
 * 0, and ends the action only if it is still 0 a frame later.
 * SPARTAN_EOH_RESERVE_WAIT=0 leaves the code alone for one launch. */
static struct { uint64_t action; long long at; } eoh_reserve_waited[16];
/* Online: main-loop frames, counted at the loop's top (eoh_frame_top) and put back by a rewind. A clock gave each
 * PC, and each replay, its own answer: a 26 ms frame on one PC made the wait one frame longer there only. */
static uint32_t eoh_main_frames;
static int eoh_main_frames_on;
/* In an online fight the fight frame is the clock (eoh_net_fight_frame, set by eoh_net_install): main-loop frames also
 * count the frames in which one PC waits for the other's buttons or stands still to stay level, so a wait between two
 * checks made "the frame before" two main-loop frames back on that PC only (one PC gave up, the other waited again). */
static long long (*eoh_reserve_fight_frame)(void);
static ABI int eoh_reserve_wait(uint64_t action) {
    long long now, gap;
    const long long fight=eoh_reserve_fight_frame ? eoh_reserve_fight_frame() : -1;
    if (fight>=0) { now=fight; gap=2; }                                     /* this fight frame or the one before */
    else if (eoh_main_frames_on) { now=eoh_main_frames; gap=2; }           /* this frame or the one before */
    else {
        struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t);
        now=(long long)t.tv_sec*1000000+t.tv_nsec/1000; gap=25000;
    }
    int slot=0;
    for (int i=0;i<16;++i) {
        if (eoh_reserve_waited[i].action==action) { slot=i; break; }
        if (eoh_reserve_waited[i].at<eoh_reserve_waited[slot].at) slot=i;
    }
    if (eoh_reserve_waited[slot].action==action && now-eoh_reserve_waited[slot].at<gap) return 0;   /* waited last frame: give up */
    eoh_reserve_waited[slot].action=action;
    eoh_reserve_waited[slot].at=now;
    return 1;
}
static unsigned char *eoh_reserve_stub; /* for SPARTAN_EOH_DUMP_PATCHES */
static void eoh_reserve_wait_60fps(unsigned char *image, uint64_t size) {
    enum { CHECK=0x4a4916, GRANTED=0x4a4921, NOT_YET=0x4a497b, GIVE_UP=0x4a4951 };
    static const unsigned char check[11]={0x41,0x83,0xbc,0x24,0x3c,0x05,0,0,0,   /* cmp dword [r12+0x53c],0 */
                                          0x74,0x30};                          /* je GIVE_UP */
    const char *e=getenv("SPARTAN_EOH_RESERVE_WAIT");
    if (e && !strcmp(e,"0")) {
        puts("Runtime: 60 FPS stage object reservations left alone (SPARTAN_EOH_RESERVE_WAIT=0)");
        return;
    }
    if (CHECK+11>size || memcmp(image+CHECK,check,11)) {
        puts("Runtime: 60 FPS stage object reservations not adjusted (unexpected code)");
        return;
    }
    unsigned char *s=allocate(page_size);
    unsigned k=0;
    const uint64_t granted=(uint64_t)(uintptr_t)(image+GRANTED), not_yet=(uint64_t)(uintptr_t)(image+NOT_YET),
                   give_up=(uint64_t)(uintptr_t)(image+GIVE_UP), host=(uint64_t)(uintptr_t)eoh_reserve_wait;
    memcpy(s+k,check,9); k+=9;                                         /* cmp dword [r12+0x53c],0 */
    s[k++]=0x74; s[k++]=0x0e;                                          /* je zero (past the 14-byte jmp) */
    s[k++]=0xff; s[k++]=0x25; memset(s+k,0,4); k+=4; memcpy(s+k,&granted,8); k+=8;   /* jmp GRANTED */
    /* zero: (k == 25) rbx, r12 and r14 are callee-saved; rsp is 16-byte aligned here. */
    s[k++]=0x4c; s[k++]=0x89; s[k++]=0xf7;                             /* mov rdi,r14: the action */
    s[k++]=0x48; s[k++]=0xb8; memcpy(s+k,&host,8); k+=8;               /* mov rax,eoh_reserve_wait */
    s[k++]=0xff; s[k++]=0xd0;                                          /* call rax */
    s[k++]=0x85; s[k++]=0xc0;                                          /* test eax,eax */
    s[k++]=0x74; s[k++]=0x13;                                          /* je give_up */
    s[k++]=0xbb; s[k++]=0x01; s[k++]=0; s[k++]=0; s[k++]=0;            /* mov ebx,1: not yet */
    s[k++]=0xff; s[k++]=0x25; memset(s+k,0,4); k+=4; memcpy(s+k,&not_yet,8); k+=8;  /* jmp NOT_YET */
    s[k++]=0xff; s[k++]=0x25; memset(s+k,0,4); k+=4; memcpy(s+k,&give_up,8); k+=8;  /* give_up: jmp GIVE_UP */
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+CHECK) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(CHECK,11,s);
    protect(page,0x2000,1|4);
    if (!ok) fail("stage object reservation stub out of jump range");
    eoh_reserve_stub=s;
    puts("Runtime: 60 FPS stage object reservations get one frame to be granted");
}

/* 60 FPS: the team-attack sequencer keeps its 30 FPS pace.
 * FUN_00522ea0 is the per-frame update shared by four sequencer classes (vtable thunks at
 * 0x5248a0, 0x526510, 0x527940, 0x528140), one of which runs the Dual Heat Attack. On every call
 * it adds 3000 / 30.0 = 100 to the state timer (object at +0x18: +0x3c the count, +0x40 the
 * state's length) and then runs the state's update, which moves on once the count reaches the
 * length. Nothing there is time-scaled, so at 60 FPS each timed state lasted half as long: the
 * Dual Heat Attack's opening cut-in (state FUN_005237f0, actions 0xe4 and 0xe5) went on to the
 * dash (0xe6) after 89 game frames in both modes, with the 90-frame cut-in animation only at
 * frame 44 at 60 FPS. The same state also plays a sound when the count reaches frame 12, so the
 * step is not halved (the test would then pass on two calls); instead the whole update runs on
 * every second game frame (EOH_PARITY == 0). States that wait for something else are checked one
 * game frame late at most. SPARTAN_EOH_TEAM_SEQUENCE=0 leaves the code alone for one launch. */
static unsigned char *eoh_sequence_stub; /* for SPARTAN_EOH_DUMP_PATCHES */
static void eoh_team_sequence_60fps(unsigned char *image, uint64_t size) {
    enum { UPDATE=0x522ea0 };
    static const unsigned char entry[6]={0x55,0x48,0x89,0xe5,0x53,0x50};   /* push rbp; mov rbp,rsp; push rbx; push rax */
    const char *e=getenv("SPARTAN_EOH_TEAM_SEQUENCE");
    if (e && !strcmp(e,"0")) {
        puts("Runtime: 60 FPS team-attack sequencer left alone (SPARTAN_EOH_TEAM_SEQUENCE=0)");
        return;
    }
    if (UPDATE+6>size || memcmp(image+UPDATE,entry,6)) {
        puts("Runtime: 60 FPS team-attack sequencer not adjusted (unexpected code)");
        return;
    }
    unsigned char *s=allocate(page_size);
    unsigned k=0;
    const uint64_t parity=(uint64_t)(uintptr_t)(image+EOH_PARITY), back=(uint64_t)(uintptr_t)(image+UPDATE+6);
    s[k++]=0x48; s[k++]=0xb8; memcpy(s+k,&parity,8); k+=8;             /* mov rax,&EOH_PARITY */
    s[k++]=0x80; s[k++]=0x38; s[k++]=0x00;                             /* cmp byte [rax],0 */
    s[k++]=0x74; s[k++]=0x01;                                          /* je run */
    s[k++]=0xc3;                                                       /* ret: skipped this frame */
    memcpy(s+k,entry,6); k+=6;                                         /* run: the moved instructions */
    s[k++]=0xff; s[k++]=0x25; memset(s+k,0,4); k+=4; memcpy(s+k,&back,8);   /* back: jmp [rip+0] */
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+UPDATE) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(UPDATE,6,s);
    protect(page,0x2000,1|4);
    if (!ok) fail("team-attack sequencer stub out of jump range");
    eoh_sequence_stub=s;
    puts("Runtime: 60 FPS team-attack sequencer updates on every second frame");
}

/* 60 FPS: motion blur keeps its 30 FPS length.
 * The game's motion blur (layer nuccLayerMotionBlur, on in cinematics such as Dual Heat Attacks
 * through the TLS flag +0x278) smears each pixel along how far it moved since the camera's previous
 * matrices: the velocity pass FUN_00ae6c30 (shader 0x1100000d) reprojects depth with
 * invViewProjMatrix and viewProjMatrixPrev, and the blur pass (pixel shader 0xb77ad2a7) takes 16
 * steps of 1/120 of that motion. FUN_00a5fcb0, called once per frame from the game loop
 * (FUN_00970320, game.cpp), copies the camera's view (+0x140) and projection (+0x100) into those
 * previous slots (+0x00, +0x40). At 60 FPS they were one 60 FPS frame old, so every smear was half
 * as long as on the PS4 (2026-11-23, Diavolo's DHA: in the time erase the enemy came in as a clear
 * model where the original shows a smeared ghost), and in scenes still updated on every second frame
 * the blur went on and off from one frame to the next. The previous slots now get the matrices from
 * two frames back (1/30 s, as on the PS4), kept per camera; a second call within a frame gives the
 * same answer, and a camera unseen for 100 ms starts again from its current matrices.
 * SPARTAN_EOH_BLUR_HISTORY=0 leaves the code alone for one launch. */
static unsigned char *eoh_blur_stub; /* for SPARTAN_EOH_DUMP_PATCHES */
/* Camera cuts: the blur must not measure motion across a cut. The game never resets it there, so
 * the PS4 smears the first frame of every new shot (33 ms); with the history above the first two
 * 60 FPS frames were smeared full-screen and then snapped sharp (owner, 2026-11-24: stage crawl and
 * intro cuts look like the picture loses focus and re-hooks). A cut is a one-frame jump of the view:
 * the camera turns more than 10 degrees, the zoom changes more than 15 %, or the camera moves 4 times
 * further than in the frame before (and over 1 unit). Then the blur gets the new shot's own matrices
 * (no smear) and the history starts again from there (owner's pick: no smear at cuts). */
static volatile long eoh_blur_cuts;
static int eoh_view_cut(const float *was, const float *now, float last_move, float *move) {
    float dot=0.0f;
    for (int r=0;r<3;++r) for (int c=0;c<3;++c) dot+=was[r*4+c]*now[r*4+c];   /* trace(R1 R2^T) */
    float cosine=(dot-1.0f)*0.5f;
    if (cosine>1.0f) cosine=1.0f;
    if (cosine<-1.0f) cosine=-1.0f;
    /* camera position: translation in row 3 (row vectors) or column 3 */
    const int rows=fabsf(now[3])+fabsf(now[7])+fabsf(now[11])<1e-4f;
    float pw[3], pn[3];
    for (int j=0;j<3;++j) {
        pw[j]=0.0f; pn[j]=0.0f;
        for (int k=0;k<3;++k) {
            pw[j]-=rows ? was[12+k]*was[j*4+k] : was[k*4+j]*was[k*4+3];
            pn[j]-=rows ? now[12+k]*now[j*4+k] : now[k*4+j]*now[k*4+3];
        }
    }
    *move=sqrtf((pw[0]-pn[0])*(pw[0]-pn[0])+(pw[1]-pn[1])*(pw[1]-pn[1])+(pw[2]-pn[2])*(pw[2]-pn[2]));
    const float zoom_was=was[16+5], zoom_now=now[16+5];   /* projection [1][1] */
    const float zoom=zoom_was!=0.0f ? fabsf(zoom_now/zoom_was-1.0f) : 0.0f;
    const int cut=cosine<0.98481f /* 10 degrees */ || zoom>0.15f || (*move>1.0f && *move>4.0f*last_move);
    if (cut && __sync_fetch_and_add(&eoh_blur_cuts,1)<20) {
        printf("Motion blur: camera cut (turn %.1f deg, zoom %.0f %%, move %.1f vs %.1f) - no smear\n",
               (double)(acosf(cosine)*57.29578f),(double)(zoom*100.0f),(double)*move,(double)last_move);
        fflush(stdout);
    }
    return cut;
}
/* SPARTAN_EOH_CAMERA_TRACE=1: one line per call with the time (ms, the Scene log's clock), the
 * camera, its zoom (projection [1][1] = 1 / tan(half the vertical field of view)), the camera's
 * position and whether the blur took it as a cut; to find frames drawn through another camera. */
static long long eoh_scene_us(void);
static int eoh_demo_log;   /* SPARTAN_EOH_DEMO_LOG=1, see eoh_demo_log_install */
static void eoh_demo_cam_note(uint64_t camera, int cut, float move);
static int eoh_camera_trace=-1;
static void eoh_view_position(const float *m, float *p) {
    const int rows=fabsf(m[3])+fabsf(m[7])+fabsf(m[11])<1e-4f;
    for (int j=0;j<3;++j) {
        p[j]=0.0f;
        for (int k=0;k<3;++k) p[j]-=rows ? m[12+k]*m[j*4+k] : m[k*4+j]*m[k*4+3];
    }
}
static ABI void eoh_camera_prev(uint64_t camera) {
    static struct { uint64_t camera; long long us; float move; unsigned char saved[128], given[128]; } slots[8];
    if (eoh_camera_trace<0) { const char *t=getenv("SPARTAN_EOH_CAMERA_TRACE"); eoh_camera_trace=t && *t && strcmp(t,"0"); }
    struct timespec now; clock_gettime(CLOCK_MONOTONIC,&now);
    const long long us=(long long)now.tv_sec*1000000+now.tv_nsec/1000;
    unsigned char *c=(unsigned char *)(uintptr_t)camera, current[128];
    memcpy(current,c+0x140,64);      /* view, for +0x00 */
    memcpy(current+64,c+0x100,64);   /* projection, for +0x40 */
    int slot=-1, oldest=0;
    for (int i=0;i<8;++i) {
        if (slots[i].camera==camera) { slot=i; break; }
        if (slots[i].us<slots[oldest].us) oldest=i;
    }
    if (eoh_camera_trace>0 && (slot<0 || us-slots[slot].us>100000)) {
        float p[3], now[32]; memcpy(now,current,128); eoh_view_position(now,p);
        printf("Camera trace: %lld cam=%llx zoom %.4f aspect %.4f pos %.1f %.1f %.1f NEW\n",eoh_scene_us()/1000,
               (unsigned long long)camera,(double)now[16+5],(double)now[16+0],(double)p[0],(double)p[1],(double)p[2]);
    }
    if (slot<0 || us-slots[slot].us>100000) {        /* new or not seen lately: as the original */
        if (slot<0) slot=oldest;
        slots[slot].camera=camera;
        memcpy(slots[slot].given,current,128);
        memcpy(slots[slot].saved,current,128);
        slots[slot].move=0.0f;
        slots[slot].us=us;
    } else if (us-slots[slot].us>=4000) {            /* the next frame: last frame's matrices */
        float was[32], now[32], move=0.0f;
        memcpy(was,slots[slot].saved,128); memcpy(now,current,128);
        const int cut=eoh_view_cut(was,now,slots[slot].move,&move);
        if (cut)                                          /* a cut: the new shot's own matrices */
            memcpy(slots[slot].given,current,128);
        else
            memcpy(slots[slot].given,slots[slot].saved,128);
        if (eoh_demo_log) eoh_demo_cam_note(camera,cut,move);
        if (eoh_camera_trace>0) {
            float p[3]; eoh_view_position(now,p);
            printf("Camera trace: %lld cam=%llx zoom %.4f aspect %.4f pos %.1f %.1f %.1f move %.1f%s\n",eoh_scene_us()/1000,
                   (unsigned long long)camera,(double)now[16+5],(double)now[16+0],(double)p[0],(double)p[1],(double)p[2],
                   (double)move,cut ? " CUT" : "");
        }
        memcpy(slots[slot].saved,current,128);
        slots[slot].move=move;
        slots[slot].us=us;
    }                                                 /* else called again within this frame */
    memcpy(c,slots[slot].given,128);
}
static void eoh_motion_blur_60fps(unsigned char *image, uint64_t size) {
    enum { SAVE=0xa5fcb0 };
    static const unsigned char entry[16]={0x55,0x48,0x89,0xe5,0x53,0x50,            /* push rbp; mov rbp,rsp; push rbx; push rax */
                                          0x48,0x89,0xfb,0x48,0x8d,0xb3,0x40,0x01,0,0}; /* mov rbx,rdi; lea rsi,[rbx+0x140] */
    const char *e=getenv("SPARTAN_EOH_BLUR_HISTORY");
    if (e && !strcmp(e,"0")) {
        puts("Runtime: 60 FPS motion blur left alone (SPARTAN_EOH_BLUR_HISTORY=0)");
        return;
    }
    /* Options > Graphics > Motion blur: only Full keeps the 30 FPS length; Reduced is the game's own
     * 60 FPS blur and Off zeroes the motion in the shaders (vk_eoh_motion.h), so the camera's
     * matrices are left alone for both. */
    if (gpu_enabled && spartanportgpu_eoh_motion_blur()!=0) {
        printf("Runtime: motion blur %s (Options > Graphics)\n",spartanportgpu_eoh_motion_blur()==2 ? "off" : "reduced");
        return;
    }
    if (SAVE+16>size || memcmp(image+SAVE,entry,16)) {
        puts("Runtime: 60 FPS motion blur not adjusted (unexpected code)");
        return;
    }
    unsigned char *s=allocate(page_size);
    unsigned k=0;
    const uint64_t host=(uint64_t)(uintptr_t)eoh_camera_prev;
    /* Entered by a tail jump with rsp at 8 mod 16, like a call; rdi is the camera. */
    s[k++]=0x48; s[k++]=0x83; s[k++]=0xec; s[k++]=0x08;                /* sub rsp,8 */
    s[k++]=0x48; s[k++]=0xb8; memcpy(s+k,&host,8); k+=8;               /* mov rax,eoh_camera_prev */
    s[k++]=0xff; s[k++]=0xd0;                                          /* call rax */
    s[k++]=0x48; s[k++]=0x83; s[k++]=0xc4; s[k++]=0x08;                /* add rsp,8 */
    s[k++]=0xc3;                                                       /* ret: the copies are done */
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+SAVE) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(SAVE,6,s);
    protect(page,0x2000,1|4);
    if (!ok) fail("motion blur stub out of jump range");
    eoh_blur_stub=s;
    puts("Runtime: 60 FPS motion blur measures motion over two frames (30 FPS length)");
}

/* 60 FPS: camera and object animations do not blend across cuts.
 * Animation tracks hold values at whole frames (100 time units per frame) and the readers blend the
 * two values around the current time with ratio = (time - first) / (second - first): keyed 3D
 * vectors FUN_009edce0 (format 6, 16-byte keys: frame, x, y, z), keyed rotations FUN_009eda40
 * (format 10, 20-byte keys: frame and a quaternion), keyed numbers FUN_011faec0 (format 12, 8-byte
 * keys: frame, value; e.g. a camera's zoom), baked vectors FUN_00ad65e0 (format 0x15, a header with
 * the step, then x, y, z per step; scales) and baked rotations FUN_00ad5710 (format 0x11, the step,
 * then four shorts per step; camera angles and most bones). Keyed readers: +0x8 the first key,
 * +0x10 the current. Track formats from the game's own files (data/spc/5dvl01gha1.xfbin, read with
 * C:\eoh-pc\work\dha-re\xfbtool\anm.py): a camera is keyed position + baked rotation + keyed zoom.
 * At 30 FPS the time lands on whole frames, so a cut made with two values one frame apart is never
 * shown blended; at 60 FPS the time also lands half way and that frame shows the camera half way
 * across the cut. Owner, 2026-11-24, Diavolo's Dual Heat Attack ("What you just saw and touched..."):
 * after the fade to black one dim frame showed Kars from a wrong, closer angle before the torso shot,
 * in all 10 recorded 60 FPS DHAs and never at 30 FPS. That cut (frame 99 -> 100) moves the camera
 * 834 units, turns it 138.6 degrees and zooms 65.5 -> 22.6; with position and zoom snapped but not
 * the baked rotation the frame looked at Kars' waist (test 2026-11-24 04:16).
 * Stubs at each reader's "ratio is ready" point send the ratio through eoh_key_ratio*: a segment one
 * frame long that changes at least 4 times as fast as the segments next to it, and is not part of a
 * steady ease (eoh_cut_ease), is a cut, and then shows the new value (as the 30 FPS frame at its end
 * does). Anything else blends as before; a false cut only makes one frame step like 30 FPS.
 * SPARTAN_EOH_CAMERA_CUTS=0 leaves the code alone. */
enum { EOH_FRAME_UNITS=100, EOH_CUT_KINDS=6,   /* animation time per frame */
       EOH_KEY_GAP_MAX=0x100000 };   /* keys further apart than ~10000 frames are not keys (past the end) */
static volatile long long eoh_cut_counts[EOH_CUT_KINDS];
static volatile long eoh_cut_logged[EOH_CUT_KINDS];
static const char *const eoh_cut_kinds[EOH_CUT_KINDS]={"position","rotation","number","baked vector","baked rotation","baked number"};
static float eoh_cut_distance(const float *a, const float *b, int kind) {
    if (kind==2) return fabsf(a[0]-b[0]);
    if (kind!=1) {
        const float x=a[0]-b[0], y=a[1]-b[1], z=a[2]-b[2];
        return sqrtf(x*x+y*y+z*z);
    }
    float dot=fabsf(a[0]*b[0]+a[1]*b[1]+a[2]*b[2]+a[3]*b[3]);
    if (dot>1.0f) dot=1.0f;
    return 2.0f*acosf(dot);   /* the angle between the two rotations */
}
/* A steady ease: the change keeps shrinking (or growing) by about the same factor, 2 to 20 per
 * frame, from the segment to its neighbour and on to the next one. Fast eases look like cuts to
 * the 4x test (Bucciarati's intro zipper scales 30 -> 7 -> 1.7 per frame, the fight's "Round 1"
 * banner 60 -> 15 -> ...) and snapping them made a visible hitch (owner, 2026-11-24: "bounce").
 * Checked on the game's own animations (dha-re\xfbtool\rulec.py): of about 7000 snaps in the
 * team's DHAs, intros and endings this drops 370 smooth ones and keeps every camera cut. */
static int eoh_cut_ease(float speed, float close, float further) {
    if (!(close>1e-9f) || !(further>1e-9f)) return 0;
    const float r1=speed/close, r2=close/further;
    return r2>2.0f && r2<20.0f && r1>0.5f*r2 && r1<2.0f*r2;
}
/* speed: the segment's change; before/after: its neighbours' and before2/after2 the next ones out
 * (negative when there is none), all per frame. */
/* SPARTAN_EOH_CUT_TRACE=1: every one-frame segment that changes at least twice as fast as its
 * faster neighbour, whatever the decision, with the time (ms, as in the Scene log), the track's
 * data address (one address = one track of one object) and all neighbours. No cap. */
static long long eoh_scene_us(void);
static int eoh_cut_trace=-1;
static void eoh_cut_trace_line(const void *track, int kind, unsigned from, float ratio, float speed, float before,
                               float after, float before2, float after2, const char *what) {
    printf("Cut trace: %lld a=%lld %s track=%llx at %u ratio %.3f change %g before %g after %g before2 %g after2 %g -> %s\n",
           eoh_scene_us()/1000,eoh_audit_now_us()/1000,eoh_cut_kinds[kind],(unsigned long long)(uintptr_t)track,from,(double)ratio,(double)speed,
           (double)before,(double)after,(double)before2,(double)after2,what);
}
static float eoh_cut_decide(float ratio, float speed, float before, float after, float before2, float after2,
                            int kind, unsigned from, const void *track) {
    if (eoh_cut_trace<0) { const char *e=getenv("SPARTAN_EOH_CUT_TRACE"); eoh_cut_trace=e && *e && strcmp(e,"0"); }
    const float around=before>after ? before : after;
    const int traced=eoh_cut_trace && around>=0.0f && speed>1e-4f && speed>2.0f*around+1e-6f;
    if (around<0.0f || !(speed>1e-4f) || !(speed>4.0f*around+1e-6f)) {
        if (traced) eoh_cut_trace_line(track,kind,from,ratio,speed,before,after,before2,after2,"blend (under 4x)");
        return ratio;
    }
    if (eoh_cut_ease(speed,after,after2) || eoh_cut_ease(speed,before,before2)) {
        if (traced) eoh_cut_trace_line(track,kind,from,ratio,speed,before,after,before2,after2,"blend (ease)");
        return ratio;
    }
    __sync_fetch_and_add(&eoh_cut_counts[kind],1);
    if (traced) eoh_cut_trace_line(track,kind,from,ratio,speed,before,after,before2,after2,"hold");
    else if (__sync_fetch_and_add(&eoh_cut_logged[kind],1)<40) {
        printf("Camera cut: %s at %u ratio %.2f -> 0 (held), change %g vs %g around\n",eoh_cut_kinds[kind],from,
               (double)ratio,(double)speed,(double)around);
        fflush(stdout);
    }
    return 0.0f;   /* hold the old value up to the cut, as the 30 FPS frame at the segment's start does */
}
/* Keyed tracks: keys of `words` 32-bit words, the frame first (100 per frame). */
static float eoh_key_ratio(const uint32_t *key, uint64_t reader, float ratio, int kind, unsigned words) {
    if (!(ratio>0.0f && ratio<1.0f)) return ratio;
    const uint32_t *next=key+words, *after=next+words;
    if (next[0]-key[0]!=EOH_FRAME_UNITS) return ratio;     /* only keys one frame apart */
    const float speed=eoh_cut_distance((const float *)(key+1),(const float *)(next+1),kind);
    float before=-1.0f, before2=-1.0f, later=-1.0f, later2=-1.0f;
    uint64_t first=0;
    memcpy(&first,(const void *)(uintptr_t)(reader+8),8);
    if ((uint64_t)(uintptr_t)key>first) {
        const uint32_t *prev=key-words;
        const uint32_t gap=key[0]-prev[0];
        if (gap && gap<EOH_KEY_GAP_MAX) {
            before=eoh_cut_distance((const float *)(prev+1),(const float *)(key+1),kind)*EOH_FRAME_UNITS/(float)gap;
            if ((uint64_t)(uintptr_t)prev>first) {
                const uint32_t *prev2=prev-words;
                const uint32_t gap2=prev[0]-prev2[0];
                if (gap2 && gap2<EOH_KEY_GAP_MAX)
                    before2=eoh_cut_distance((const float *)(prev2+1),(const float *)(prev+1),kind)*EOH_FRAME_UNITS/(float)gap2;
            }
        }
    }
    if (after[0]>next[0] && after[0]-next[0]<EOH_KEY_GAP_MAX) {  /* the segments after, when there are */
        later=eoh_cut_distance((const float *)(next+1),(const float *)(after+1),kind)*EOH_FRAME_UNITS/(float)(after[0]-next[0]);
        const uint32_t *after2=after+words;
        if (after2[0]>after[0] && after2[0]-after[0]<EOH_KEY_GAP_MAX)
            later2=eoh_cut_distance((const float *)(after+1),(const float *)(after2+1),kind)*EOH_FRAME_UNITS/(float)(after2[0]-after[0]);
    }
    return eoh_cut_decide(ratio,speed,before,later,before2,later2,kind,key[0],(const void *)(uintptr_t)first);
}
static ABI float eoh_key_ratio_vec(const uint32_t *key, uint64_t reader, float ratio) { return eoh_key_ratio(key,reader,ratio,0,4); }
static ABI float eoh_key_ratio_rot(const uint32_t *key, uint64_t reader, float ratio) { return eoh_key_ratio(key,reader,ratio,1,5); }
static ABI float eoh_key_ratio_num(const uint32_t *key, uint64_t reader, float ratio) { return eoh_key_ratio(key,reader,ratio,2,2); }
/* Baked vectors (FUN_00ad65e0): a header with the step between values (+0), then x, y, z per step. */
static ABI float eoh_key_ratio_baked(const float *value, const uint32_t *header, float ratio) {
    if (!(ratio>0.0f && ratio<1.0f) || header[0]!=EOH_FRAME_UNITS) return ratio;
    const float *values=(const float *)(header+1);
    const float speed=eoh_cut_distance(value,value+3,0);
    const float before=value>values ? eoh_cut_distance(value-3,value,0) : -1.0f;
    const float before2=value-3>values ? eoh_cut_distance(value-6,value-3,0) : -1.0f;
    /* Past the last value these read the data that follows (inside the loaded file): a value
     * there that is not a number only drops the ease test. */
    float later=eoh_cut_distance(value+3,value+6,0), later2=eoh_cut_distance(value+6,value+9,0);
    if (!(later>=0.0f && later<1e30f)) later=-1.0f;
    if (!(later2>=0.0f && later2<1e30f)) later2=-1.0f;
    return eoh_cut_decide(ratio,speed,before,later,before2,later2,3,(unsigned)((value-values)/3)*EOH_FRAME_UNITS,header);
}
/* Baked rotations (FUN_00ad5710, format 0x11): a header with the step (+0), then a quaternion of
 * four shorts (x / 32767) per step. Cameras keep their angles here (Diavolo's DHA: 138.6 degrees
 * in one frame at its frame 99 -> 100 cut; with only positions and zoom snapped the in-between
 * frame looked at Kars' waist), and most bones and the DHA's black board do too. */
static float eoh_short4_angle(const int16_t *a, const int16_t *b) {
    float dot=0.0f, na=0.0f, nb=0.0f;
    for (int i=0;i<4;++i) {
        dot+=(float)a[i]*(float)b[i]; na+=(float)a[i]*(float)a[i]; nb+=(float)b[i]*(float)b[i];
    }
    if (!(na>0.0f) || !(nb>0.0f)) return 0.0f;
    float c=fabsf(dot)/sqrtf(na*nb);
    if (c>1.0f) c=1.0f;
    return 2.0f*acosf(c);
}
static ABI float eoh_key_ratio_short4(const int16_t *value, const uint32_t *header, uint32_t index, float ratio) {
    if (!(ratio>0.0f && ratio<1.0f) || header[0]!=EOH_FRAME_UNITS) return ratio;
    const float speed=eoh_short4_angle(value,value+4);
    const float before=index>=1 ? eoh_short4_angle(value-4,value) : -1.0f;
    const float before2=index>=2 ? eoh_short4_angle(value-8,value-4) : -1.0f;
    const float later=eoh_short4_angle(value+4,value+8);    /* past the end: the data that follows */
    const float later2=eoh_short4_angle(value+8,value+12);
    return eoh_cut_decide(ratio,speed,before,later,before2,later2,4,index*EOH_FRAME_UNITS,header);
}
/* 60 FPS: every animation on one beat. The animation clock step FUN_009e9690 (player, step) adds
 * (int)(step * speed +0x48) to the time at +0x3c (old time to +0x170); every nuccAnm player goes
 * through it (vtables 0x1f85c98 and 0x1f92e58, direct call from FUN_007ba920). At 30 FPS a player
 * moves 100 per frame and always sits on a whole frame; at 60 FPS a normal-speed player moves 50, so
 * one started on an in-between frame stays half a frame out of step with the rest for its whole
 * life and its cuts land one 60 FPS frame before or after theirs. Found with SPARTAN_EOH_CUT_TRACE
 * (2026-11-24): in Diavolo's DHA a second animation (likely Kars' damage animation) made its 953-unit
 * cut one frame before the camera's; two animations of one character intro started a frame apart.
 * Rule: on frames where EOH_PARITY is 0 a normal-speed player (step 50) sits on a whole frame; one
 * that would not holds for that one frame (step 0: its current pose stays up 17 ms longer, like the
 * 30 FPS game showing a frame for 33 ms) and is in step from then on. Other speeds (slow motion,
 * half-rate tasks stepping 100) are left alone. SPARTAN_EOH_ANIM_BEAT=0 leaves the clock alone. */
static unsigned char *eoh_beat_parity;
static volatile long eoh_beat_holds, eoh_beat_logged;
/* Only players stepped once on every frame are put on the beat. A player stepped every second frame
 * (an effect in a half-rate task, at the halved time scale) sees the same parity on every call, so
 * it would be held on every call and freeze (owner, 2026-11-25: Hol Horse's gun flashes, Kakyoin's
 * barrier and Emerald Splash hung in the air; log: one player held at time 100 every 33 ms). So the
 * table below keeps, per player, the "beat" it was last stepped in (a beat ends when EOH_PARITY
 * changes): one stepped in the beat just before this one alternated; any other is left alone.
 * It was a direct-mapped table by address (a collision cost one decision). Online that split the
 * fight: players in the shared heap sit at different addresses on the two PCs (rb-run43 logs: the
 * same first hold at 0x10062b2b20 on one, 0x10062acd40 on the other), so a collision, and with it a
 * hold, happened on one PC only; the animation then ran one 60 FPS frame apart and its events with it
 * (rb-run42, rb-run43: an action start taking 8 random numbers 1-2 frames apart; one became a split).
 * Now each player's answer depends only on its own steps: open addressing (all colliding players
 * kept, a lookup only stops at a never-used slot), entries older than the last beat reused, the
 * table rebuilt from the live entries every EOH_BEAT_REBUILD beats or when half full. It goes back
 * with the fight on a rewind (eoh_rewind_keeps). In an online fight the beat is the fight frame: a
 * PC that waits for the other's buttons runs main-loop frames in which the game's own task flips
 * EOH_PARITY without the fight moving, so counting flips would run ahead on that PC only. */
enum { EOH_BEAT_SLOTS=8192 /* a power of two */, EOH_BEAT_REBUILD=64, EOH_BEAT_BACK=30 /* more than a rewind */ };
typedef struct { uint64_t player; uint32_t beat, unused; } EohBeatSeen;
static struct { uint32_t beat, parity, used, online; EohBeatSeen e[EOH_BEAT_SLOTS]; } eoh_beat_seen;
static EohBeatSeen eoh_beat_spare[EOH_BEAT_SLOTS];  /* for the rebuild only */
static volatile int eoh_beat_lock;
static unsigned eoh_beat_home(uint64_t player) { return (unsigned)((player*0x9e3779b97f4a7c15ull)>>51)&(EOH_BEAT_SLOTS-1); }
static void eoh_beat_rebuild(void) {
    const uint32_t now=eoh_beat_seen.beat;
    unsigned kept=0;
    memcpy(eoh_beat_spare,eoh_beat_seen.e,sizeof(eoh_beat_spare));
    memset(eoh_beat_seen.e,0,sizeof(eoh_beat_seen.e));
    for (unsigned k=0;k<EOH_BEAT_SLOTS;++k) {
        const EohBeatSeen s=eoh_beat_spare[k];
        if (!s.player || s.beat+1<now) continue;                 /* empty, or not stepped in the last beat */
        unsigned i=eoh_beat_home(s.player);
        while (eoh_beat_seen.e[i].player) i=(i+1)&(EOH_BEAT_SLOTS-1);
        eoh_beat_seen.e[i]=s; ++kept;
    }
    eoh_beat_seen.used=kept;
}
/* The beat now: in an online fight the fight frame +1 (eoh_reserve_fight_frame, the same on both PCs whatever
 * either waited); elsewhere one more each time EOH_PARITY changed since the last call. Into or out of an online
 * fight, or when a new one starts (the frame goes far back; a rewind puts the table back with it), the table starts
 * empty. */
static void eoh_beat_advance(int parity) {
    const long long fight=eoh_reserve_fight_frame ? eoh_reserve_fight_frame() : -1;
    const uint32_t online=fight>=0, was=eoh_beat_seen.beat;
    uint32_t beat=was;
    if (online) beat=(uint32_t)fight+1;
    else if (!beat || (uint32_t)parity!=eoh_beat_seen.parity) ++beat;
    eoh_beat_seen.parity=(uint32_t)parity;
    eoh_beat_seen.beat=beat;
    if (online!=eoh_beat_seen.online || (online && beat+EOH_BEAT_BACK<was)) {
        memset(eoh_beat_seen.e,0,sizeof(eoh_beat_seen.e));
        eoh_beat_seen.used=0; eoh_beat_seen.online=online;
    } else if (beat!=was && (beat%EOH_BEAT_REBUILD==0 || eoh_beat_seen.used>EOH_BEAT_SLOTS/2)) eoh_beat_rebuild();
}
/* Marks the player stepped in this beat; returns the beat it was stepped in before (0: never). */
static uint32_t eoh_beat_mark(uint64_t player, int parity) {
    eoh_beat_advance(parity);
    const uint32_t now=eoh_beat_seen.beat;
    unsigned i=eoh_beat_home(player), reuse=EOH_BEAT_SLOTS;
    for (unsigned n=0;n<EOH_BEAT_SLOTS;++n,i=(i+1)&(EOH_BEAT_SLOTS-1)) {
        EohBeatSeen *s=eoh_beat_seen.e+i;
        if (s->player==player) { const uint32_t was=s->beat; s->beat=now; return was; }
        if (!s->player) break;                                    /* never used: the player is not in the table */
        if (reuse==EOH_BEAT_SLOTS && s->beat+1<now) reuse=i;      /* not stepped in the last beat: free again */
    }
    if (reuse==EOH_BEAT_SLOTS) {
        if (eoh_beat_seen.e[i].player) return 0;                  /* full (the rebuild keeps it at most half full) */
        reuse=i; ++eoh_beat_seen.used;
    }
    eoh_beat_seen.e[reuse].player=player; eoh_beat_seen.e[reuse].beat=now;
    return 0;
}
/* The Situation Finish's camera animation player ([manager +0x80], made by FUN_000ced00) is stepped
 * by a full 30 FPS frame (100) on every 60 FPS frame, and the finish's timeline reads its time
 * (FUN_000ce620): the whole finish ran at double speed (2026-11-28, sflog30/sflog60: hit sound
 * 6,734 ms after the start at 30 FPS, 3,367 at 60). That player gets half the step. */
static uint64_t eoh_sitfin_manager;
static ABI int eoh_anim_beat(uint64_t player, int time, int step) {
    if (eoh_sitfin_manager && step==EOH_FRAME_UNITS && eoh_beat_parity &&
        player==*(const uint64_t *)(uintptr_t)(eoh_sitfin_manager+0x80)) return EOH_FRAME_UNITS/2;
    if (step!=EOH_FRAME_UNITS/2 || !eoh_beat_parity) return step;
    const int next=time+step, phase=((next%EOH_FRAME_UNITS)+EOH_FRAME_UNITS)%EOH_FRAME_UNITS;
    if (phase!=0 && phase!=EOH_FRAME_UNITS/2) return step;         /* not on a half-frame grid at all */
    const int parity=*eoh_beat_parity!=0;
    while (__sync_lock_test_and_set(&eoh_beat_lock,1)) {}
    const uint32_t was=eoh_beat_mark(player,parity), now=eoh_beat_seen.beat;
    __sync_lock_release(&eoh_beat_lock);
    if (!was || was+1!=now) return step;                           /* new, or not stepped on every frame */
    if ((phase==0)==(parity==0)) return step;                      /* in step */
    __sync_fetch_and_add(&eoh_beat_holds,1);
    if (eoh_cut_trace>0 || __sync_fetch_and_add(&eoh_beat_logged,1)<40) {
        printf("Animation beat: %lld a=%lld player=%llx time %d held one frame (parity %d)\n",eoh_scene_us()/1000,
               eoh_audit_now_us()/1000,(unsigned long long)player,time,parity);
        fflush(stdout);
    }
    return 0;
}
/* Baked numbers (FUN_01224090, format 0x16, e.g. material values): a header with the step (+0), then
 * one float per step. The DHA comic cut-in's background ring (data/demo/dual_cmn.xfbin, dual_cmn_cut_
 * main_ui / sub_ui, de_ring01) jumps by 2.954 between its frames 65 and 66; at 60 FPS the frame in
 * between drew the comic background and splatters wrong for 17 ms (owner, 2026-11-24: "kanji
 * stutter"; camera trace and frame timing put it at that frame). Format 0x18 (FUN_01224050) does
 * not blend at all. */
static ABI float eoh_key_ratio_float1(const float *value, const uint32_t *header, uint32_t index, float ratio) {
    if (!(ratio>0.0f && ratio<1.0f) || header[0]!=EOH_FRAME_UNITS) return ratio;
    const float speed=fabsf(value[1]-value[0]);
    const float before=index>=1 ? fabsf(value[0]-value[-1]) : -1.0f;
    const float before2=index>=2 ? fabsf(value[-1]-value[-2]) : -1.0f;
    float later=fabsf(value[2]-value[1]), later2=fabsf(value[3]-value[2]);   /* past the end: data that follows */
    if (!(later<1e30f)) later=-1.0f;
    if (!(later2<1e30f)) later2=-1.0f;
    return eoh_cut_decide(ratio,speed,before,later,before2,later2,5,index*EOH_FRAME_UNITS,header);
}
enum { EOH_CUT_STUB=448 };   /* bytes of camera cut and animation beat stubs */
static unsigned char *eoh_cut_stub; /* for SPARTAN_EOH_DUMP_PATCHES */
static void eoh_camera_cuts_60fps(unsigned char *image, uint64_t size) {
    enum { VEC_STORE=0x9edd54, VEC_BACK=0x9edd59, ROT_STORE=0x9edaa4, ROT_BACK=0x9edaa9,
           BAKED_STORE=0xad662e, BAKED_BACK=0xad6633, NUM_LOAD=0x11faf04, NUM_BACK=0x11faf0c, ONE=0x161972c,
           SHORT4_STORE=0xad5762, SHORT4_BACK=0xad576a, BEAT_ADD=0x9e96ba, BEAT_BACK=0x9e96c1,
           FLOAT1_ONE=0x12240b2, FLOAT1_BACK=0x12240ba, ONE_F1=0x1625758 };
    static const unsigned char vec_store[10]={0xc5,0xfa,0x11,0x45,0xa4, 0xc5,0xfa,0x10,0x40,0x04},  /* vmovss [rbp-0x5c],xmm0; vmovss xmm0,[rax+4] */
                               rot_store[10]={0xc5,0xfa,0x11,0x45,0x8c, 0xc5,0xfa,0x10,0x43,0x04},  /* vmovss [rbp-0x74],xmm0; vmovss xmm0,[rbx+4] */
                               baked_store[9]={0xc5,0xfa,0x11,0x45,0x8c, 0x4c,0x8d,0x75,0xb0},      /* vmovss [rbp-0x74],xmm0; lea r14,[rbp-0x50] */
                               num_load[10]={0xc5,0xfa,0x10,0x0d,0x20,0xe8,0x41,0x00, 0xc5,0xf2},  /* vmovss xmm1,[rip+0x41e820] (1.0) */
                               short4_store[8]={0xc5,0xfa,0x11,0x85,0x6c,0xff,0xff,0xff},           /* vmovss [rbp-0x94],xmm0 */
                               beat_add[7]={0x44,0x01,0xf8, 0x41,0x89,0x46,0x3c},                 /* add eax,r15d; mov [r14+0x3c],eax */
                               float1_one[8]={0xc5,0xfa,0x10,0x0d,0x9e,0x16,0x40,0x00};           /* vmovss xmm1,[rip+...] (1.0) */
    const char *e=getenv("SPARTAN_EOH_CAMERA_CUTS");
    if (e && !strcmp(e,"0")) {
        puts("Runtime: 60 FPS camera cuts left alone (SPARTAN_EOH_CAMERA_CUTS=0)");
        return;
    }
    if (VEC_STORE+10>size || ROT_STORE+10>size || BAKED_STORE+9>size || NUM_LOAD+10>size || ONE+4>size ||
        SHORT4_STORE+8>size || memcmp(image+VEC_STORE,vec_store,10) || memcmp(image+ROT_STORE,rot_store,10) ||
        memcmp(image+BAKED_STORE,baked_store,9) || memcmp(image+NUM_LOAD,num_load,10) ||
        memcmp(image+SHORT4_STORE,short4_store,8) || BEAT_ADD+7>size || FLOAT1_ONE+8>size || ONE_F1+4>size ||
        memcmp(image+FLOAT1_ONE,float1_one,8)) {
        puts("Runtime: 60 FPS camera cuts not adjusted (unexpected code)");
        return;
    }
    unsigned char *s=allocate(page_size);
    unsigned k=0;
#define EMIT_CALL(fn) do { const uint64_t h_=(uint64_t)(uintptr_t)(fn); \
        s[k++]=0x48; s[k++]=0xb8; memcpy(s+k,&h_,8); k+=8; s[k++]=0xff; s[k++]=0xd0; } while (0)   /* mov rax,fn; call rax */
#define EMIT_BACK(at) do { const uint64_t b_=(uint64_t)(uintptr_t)(image+(at)); \
        s[k++]=0xff; s[k++]=0x25; memset(s+k,0,4); k+=4; memcpy(s+k,&b_,8); k+=8; } while (0)     /* jmp [rip+0] */
    /* Keyed vectors (FUN_009edce0): rax the key (needed after), rbx the reader, rsp at 0 mod 16. */
    const unsigned vec=k;
    s[k++]=0x50;                                                       /* push rax */
    s[k++]=0x48; s[k++]=0x83; s[k++]=0xec; s[k++]=0x08;                /* sub rsp,8 */
    s[k++]=0x48; s[k++]=0x89; s[k++]=0xc7;                             /* mov rdi,rax */
    s[k++]=0x48; s[k++]=0x89; s[k++]=0xde;                             /* mov rsi,rbx */
    EMIT_CALL(eoh_key_ratio_vec);                                      /* xmm0: the ratio, in and out */
    s[k++]=0x48; s[k++]=0x83; s[k++]=0xc4; s[k++]=0x08;                /* add rsp,8 */
    s[k++]=0x58;                                                       /* pop rax */
    memcpy(s+k,vec_store,5); k+=5;                                     /* vmovss [rbp-0x5c],xmm0 */
    EMIT_BACK(VEC_BACK);
    /* Keyed rotations (FUN_009eda40): rbx the key (kept by the call), rdi the reader (free after),
     * rsp at 0 mod 16. */
    const unsigned rot=k=(k+15)&~15u;
    s[k++]=0x48; s[k++]=0x89; s[k++]=0xfe;                             /* mov rsi,rdi */
    s[k++]=0x48; s[k++]=0x89; s[k++]=0xdf;                             /* mov rdi,rbx */
    EMIT_CALL(eoh_key_ratio_rot);
    memcpy(s+k,rot_store,5); k+=5;                                     /* vmovss [rbp-0x74],xmm0 */
    EMIT_BACK(ROT_BACK);
    /* Baked vectors (FUN_00ad65e0): rsi this step's value (needed after), rbx the header, rsp at
     * 0 mod 16. */
    const unsigned baked=k=(k+15)&~15u;
    s[k++]=0x56;                                                       /* push rsi */
    s[k++]=0x48; s[k++]=0x83; s[k++]=0xec; s[k++]=0x08;                /* sub rsp,8 */
    s[k++]=0x48; s[k++]=0x89; s[k++]=0xf7;                             /* mov rdi,rsi */
    s[k++]=0x48; s[k++]=0x89; s[k++]=0xde;                             /* mov rsi,rbx */
    EMIT_CALL(eoh_key_ratio_baked);
    s[k++]=0x48; s[k++]=0x83; s[k++]=0xc4; s[k++]=0x08;                /* add rsp,8 */
    s[k++]=0x5e;                                                       /* pop rsi */
    memcpy(s+k,baked_store,5); k+=5;                                   /* vmovss [rbp-0x74],xmm0 */
    EMIT_BACK(BAKED_BACK);
    /* Keyed numbers (FUN_011faec0, a leaf: rsp at 8 mod 16): rax the key and rsi the output (needed
     * after), rdi the reader; then the moved load of 1.0 into xmm1. */
    const unsigned num=k=(k+15)&~15u;
    s[k++]=0x50;                                                       /* push rax */
    s[k++]=0x56;                                                       /* push rsi */
    s[k++]=0x48; s[k++]=0x83; s[k++]=0xec; s[k++]=0x08;                /* sub rsp,8 */
    s[k++]=0x48; s[k++]=0x89; s[k++]=0xfe;                             /* mov rsi,rdi */
    s[k++]=0x48; s[k++]=0x89; s[k++]=0xc7;                             /* mov rdi,rax */
    EMIT_CALL(eoh_key_ratio_num);
    s[k++]=0x48; s[k++]=0x83; s[k++]=0xc4; s[k++]=0x08;                /* add rsp,8 */
    s[k++]=0x5e;                                                       /* pop rsi */
    s[k++]=0x58;                                                       /* pop rax */
    { const uint64_t one=(uint64_t)(uintptr_t)(image+ONE);
      s[k++]=0x48; s[k++]=0xb9; memcpy(s+k,&one,8); k+=8; }            /* mov rcx,&1.0 */
    s[k++]=0xc5; s[k++]=0xfa; s[k++]=0x10; s[k++]=0x09;                /* vmovss xmm1,[rcx] */
    EMIT_BACK(NUM_BACK);
    /* Baked rotations (FUN_00ad5710): rbx the header, r13 the step's index, eax its first short
     * (needed after), rsp at 0 mod 16. */
    const unsigned short4=k=(k+15)&~15u;
    s[k++]=0x50;                                                       /* push rax */
    s[k++]=0x48; s[k++]=0x83; s[k++]=0xec; s[k++]=0x08;                /* sub rsp,8 */
    s[k++]=0x4a; s[k++]=0x8d; s[k++]=0x7c; s[k++]=0xeb; s[k++]=0x04;   /* lea rdi,[rbx+r13*8+4]: this step's value */
    s[k++]=0x48; s[k++]=0x89; s[k++]=0xde;                             /* mov rsi,rbx */
    s[k++]=0x44; s[k++]=0x89; s[k++]=0xea;                             /* mov edx,r13d */
    EMIT_CALL(eoh_key_ratio_short4);
    s[k++]=0x48; s[k++]=0x83; s[k++]=0xc4; s[k++]=0x08;                /* add rsp,8 */
    s[k++]=0x58;                                                       /* pop rax */
    memcpy(s+k,short4_store,8); k+=8;                                  /* vmovss [rbp-0x94],xmm0 */
    EMIT_BACK(SHORT4_BACK);
    /* Animation clock step (FUN_009e9690, see eoh_anim_beat): r14 the player, eax its old time
     * (also still at [r14+0x3c]), r15d the step (needed after), rsp at 0 mod 16. */
    const unsigned beat=k=(k+15)&~15u;
    s[k++]=0x4c; s[k++]=0x89; s[k++]=0xf7;                             /* mov rdi,r14 */
    s[k++]=0x89; s[k++]=0xc6;                                          /* mov esi,eax */
    s[k++]=0x44; s[k++]=0x89; s[k++]=0xfa;                             /* mov edx,r15d */
    EMIT_CALL(eoh_anim_beat);
    s[k++]=0x41; s[k++]=0x89; s[k++]=0xc7;                             /* mov r15d,eax */
    s[k++]=0x41; s[k++]=0x8b; s[k++]=0x46; s[k++]=0x3c;                /* mov eax,[r14+0x3c] */
    memcpy(s+k,beat_add,7); k+=7;                                      /* add eax,r15d; mov [r14+0x3c],eax */
    EMIT_BACK(BEAT_BACK);
    /* Baked numbers (FUN_01224090, a leaf: rsp at 8 mod 16): rcx the header, eax the index, rsi the
     * output (all needed after), xmm0 the ratio; then the moved load of 1.0 into xmm1. */
    const unsigned float1=k=(k+15)&~15u;
    s[k++]=0x50; s[k++]=0x51; s[k++]=0x56;                             /* push rax; push rcx; push rsi */
    s[k++]=0x48; s[k++]=0x8d; s[k++]=0x7c; s[k++]=0x81; s[k++]=0x04;   /* lea rdi,[rcx+rax*4+4]: this step's value */
    s[k++]=0x48; s[k++]=0x89; s[k++]=0xce;                             /* mov rsi,rcx */
    s[k++]=0x89; s[k++]=0xc2;                                          /* mov edx,eax */
    EMIT_CALL(eoh_key_ratio_float1);
    s[k++]=0x5e; s[k++]=0x59; s[k++]=0x58;                             /* pop rsi; pop rcx; pop rax */
    { const uint64_t one=(uint64_t)(uintptr_t)(image+ONE_F1);
      s[k++]=0x49; s[k++]=0xbb; memcpy(s+k,&one,8); k+=8; }            /* mov r11,&1.0 */
    s[k++]=0xc4; s[k++]=0xc1; s[k++]=0x7a; s[k++]=0x10; s[k++]=0x0b;   /* vmovss xmm1,[r11] */
    EMIT_BACK(FLOAT1_BACK);
#undef EMIT_CALL
#undef EMIT_BACK
    if (k>EOH_CUT_STUB) fail("internal: camera cut stub size");
    protect(s,page_size,1|4);
    int ok=1;
    const char *b=getenv("SPARTAN_EOH_ANIM_BEAT");
    const int beat_on=!(b && !strcmp(b,"0")) && !memcmp(image+BEAT_ADD,beat_add,7);
    if (beat_on) eoh_beat_parity=image+EOH_PARITY;
    { const char *t=getenv("SPARTAN_EOH_CUT_TRACE"); eoh_cut_trace=t && *t && strcmp(t,"0"); }
    const uint64_t sites[7]={VEC_STORE,ROT_STORE,BAKED_STORE,NUM_LOAD,SHORT4_STORE,FLOAT1_ONE,BEAT_ADD};
    const unsigned lengths[7]={5,5,5,8,8,8,7}, offsets[7]={vec,rot,baked,num,short4,float1,beat};
    for (int i=0;i<6+beat_on && ok;++i) {
        unsigned char *page=(unsigned char *)((uintptr_t)(image+sites[i]) & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        ok=install_jump(sites[i],lengths[i],s+offsets[i]);
        protect(page,0x2000,1|4);
    }
    if (!ok) fail("camera cut stub out of jump range");
    eoh_cut_stub=s;
    puts("Runtime: 60 FPS animations hold across one-frame cuts (keyed positions, rotations, numbers; baked vectors, rotations, numbers)");
    puts(beat_on ? "Runtime: 60 FPS animations all step on one beat (normal-speed ones started between frames wait one frame)"
                 : "Runtime: 60 FPS animation beat left alone (SPARTAN_EOH_ANIM_BEAT=0)");
}

/* 60 FPS: hit stop, the global freeze and slow motion keep their 30 FPS length.
 * ccDuelTimerManager::Update (FUN_003372e0) counts down, by one per call: each player's hit stop
 * (+0x38.., in FUN_00337530), the freeze (+0x60) and the slow-motion length (+0x78). Measured with
 * SPARTAN_EOH_RUSH_LOG (frames in which a character's animation does not move): the same number of
 * game frames in both modes (Jotaro's finisher: 9), so half the time at 60 FPS. Running the whole
 * task at half rate picked requests up a frame late and hits registered twice (see eoh_tasks), so
 * the task still runs every frame and takes new requests at once; only the three countdowns wait
 * for frames where EOH_PARITY is 0:
 *   0x337302  freeze: "no new request" path decrements +0x60 only on those frames;
 *   0x337324  call FUN_00337530: on other frames eoh_hitstop_odd does its request part only;
 *   0x33739f  slow motion: on other frames the countdown and its end check are skipped.
 * r11 is free at all three places. SPARTAN_EOH_HIT_STOP=0 leaves the code alone for one launch. */
static unsigned char *eoh_hitstop_stub; /* for SPARTAN_EOH_DUMP_PATCHES */
static ABI void eoh_hitstop_odd(uint64_t timer) {
    for (int i=0;i<4;++i) {
        int32_t *flag=(int32_t *)(uintptr_t)(timer+0x18+4*i), *request=(int32_t *)(uintptr_t)(timer+0x28+4*i);
        int32_t *left=(int32_t *)(uintptr_t)(timer+0x38+4*i);
        if (*flag) { *flag=0; *left=*request; *request=-1; }
    }
}
static void eoh_hitstop_60fps(unsigned char *image, uint64_t size) {
    enum { FREEZE=0x337302, FREEZE_LOAD=0x337308, FREEZE_DONE=0x337321, STOP_CALL=0x337324, STOPS=0x337530,
           SLOW=0x33739f, SLOW_STORE_LEFT=0x3373a5, SLOW_SKIP=0x3373c5 };
    static const unsigned char freeze[6]={0x83,0x7b,0x58,0x00,0x74,0x16};    /* cmp dword [rbx+0x58],0; je 0x33731e */
    static const unsigned char call[5]={0xe8,0x07,0x02,0x00,0x00};           /* call FUN_00337530 */
    static const unsigned char slow[6]={0x8b,0x43,0x78,0x8d,0x48,0xff};      /* mov eax,[rbx+0x78]; lea ecx,[rax-1] */
    const char *e=getenv("SPARTAN_EOH_HIT_STOP");
    if (e && !strcmp(e,"0")) { puts("Runtime: 60 FPS hit stop, freeze and slow motion left alone (SPARTAN_EOH_HIT_STOP=0)"); return; }
    if (SLOW+6>size || memcmp(image+FREEZE,freeze,6) || memcmp(image+STOP_CALL,call,5) || memcmp(image+SLOW,slow,6)) {
        printf("Runtime: 60 FPS hit stop, freeze and slow motion not adjusted (unexpected code)\n");
        return;
    }
    unsigned char *s=allocate(page_size);
    const uint64_t parity=(uint64_t)(uintptr_t)(image+EOH_PARITY), host=(uint64_t)(uintptr_t)eoh_hitstop_odd;
    uint64_t to;
    unsigned n=0;
#define ABS_JUMP(target) do { to=(uint64_t)(uintptr_t)(image+(target)); s[n++]=0xff; s[n++]=0x25; memset(s+n,0,4); n+=4; memcpy(s+n,&to,8); n+=8; } while (0)
#define PARITY_TEST() do { s[n++]=0x49; s[n++]=0xbb; memcpy(s+n,&parity,8); n+=8; s[n++]=0x41; s[n++]=0x80; s[n++]=0x3b; s[n++]=0x00; } while (0)
    /* freeze, at +0 */
    unsigned char *freeze_stub=s+n;
    memcpy(s+n,freeze,4); n+=4;                                        /* cmp dword [rbx+0x58],0 */
    s[n++]=0x74; s[n++]=0x0e;                                          /* je count */
    ABS_JUMP(FREEZE_LOAD);                                             /* a new request: as before */
    PARITY_TEST();                                                     /* count: movabs r11,&EOH_PARITY; cmp byte [r11],0 */
    s[n++]=0x75; s[n++]=0x03;                                          /* jne done */
    s[n++]=0xff; s[n++]=0x4b; s[n++]=0x60;                             /* dec dword [rbx+0x60] */
    ABS_JUMP(FREEZE_DONE);                                             /* done */
    /* hit stop: called in place of FUN_00337530 */
    n=64;
    unsigned char *stop_stub=s+n;
    PARITY_TEST();
    s[n++]=0x75; s[n++]=0x0e;                                          /* jne odd */
    ABS_JUMP(STOPS);                                                   /* the original, as a tail call */
    s[n++]=0x48; s[n++]=0xb8; memcpy(s+n,&host,8); n+=8;               /* odd: mov rax,eoh_hitstop_odd */
    s[n++]=0xff; s[n++]=0xe0;                                          /* jmp rax */
    /* slow motion */
    n=128;
    unsigned char *slow_stub=s+n;
    memcpy(s+n,slow,3); n+=3;                                          /* mov eax,[rbx+0x78] */
    PARITY_TEST();
    s[n++]=0x74; s[n++]=0x0e;                                          /* je count */
    ABS_JUMP(SLOW_SKIP);                                               /* not this frame */
    memcpy(s+n,slow+3,3); n+=3;                                        /* count: lea ecx,[rax-1] */
    ABS_JUMP(SLOW_STORE_LEFT);
#undef ABS_JUMP
#undef PARITY_TEST
    protect(s,page_size,1|4);
    const int64_t rel=(int64_t)(uintptr_t)stop_stub-(int64_t)(uintptr_t)(image+STOP_CALL+5);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+FREEZE) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    int ok=rel>=INT32_MIN && rel<=INT32_MAX;
    if (ok) ok=install_jump(FREEZE,6,freeze_stub) && install_jump(SLOW,6,slow_stub);
    if (ok) { const int32_t r=(int32_t)rel; memcpy(image+STOP_CALL+1,&r,4); }
    protect(page,0x2000,1|4);
    if (!ok) fail("hit stop stub out of jump range");
    eoh_hitstop_stub=s;
    puts("Runtime: 60 FPS hit stop, freeze and slow motion count down on every second frame");
}

/* A jump from guest code to a host function (sysv_abi): movabs rax,fn; jmp rax. The stub sits in
 * low memory so a rel32 jump or call from the eboot reaches it. */
static unsigned char *eoh_host_thunk(unsigned char *s, const void *fn) {
    const uint64_t to=(uint64_t)(uintptr_t)fn;
    s[0]=0x48; s[1]=0xb8; memcpy(s+2,&to,8);                           /* movabs rax,fn */
    s[10]=0xff; s[11]=0xe0;                                            /* jmp rax */
    return s;
}
typedef ABI int32_t (*EohGuestMethod)(uint64_t self);
/* The virtual method at byte offset `offset` of a guest object's vtable. */
static EohGuestMethod eoh_method(uint64_t self, unsigned offset) {
    const uint64_t *vtable=(const uint64_t *)(uintptr_t)*(const uint64_t *)(uintptr_t)self;
    return (EohGuestMethod)(uintptr_t)vtable[offset/8];
}

/* Start-up hang 1 (black screen right after "guest thread 'Toolkit::NP' created"): a lost wakeup in
 * the game's NP Toolkit start. FUN_00b640e0 (main thread) locks the mutex of a condition variable
 * object (toolkit+0x68; vtable 0x1f9a060: +0x20 signal, +0x38 lock, +0x40 unlock), creates the
 * "Toolkit::NP" thread (FUN_00b64490) and waits on the condition with no time limit. On success the
 * thread takes that mutex before it signals, so the signal cannot come early. On failure, which
 * happens on every PC start (the network start-up FUN_00b7a530 fails), it calls FUN_00b640c0,
 * which signals without the mutex and exits: when that runs before the main thread is waiting, the
 * signal is lost and the game waits forever. FUN_00b640c0 is replaced by eoh_np_failed, which takes
 * the mutex first (on every path into FUN_00b640c0 the thread does not hold it). The error code is
 * SPARTAN_EOH_NP_FIX=0 leaves the code alone for one launch (to test). */
static ABI void eoh_np_failed(uint64_t toolkit, int64_t code) {
    enum { PTHREAD_EXIT=0x12919b0 };
    static int logged;
    /* No error code in the line: both failure paths overwrite 0x228a218 with the result of the
     * toolkit's clean-up before they get here, so it reads 0. */
    if (!__atomic_exchange_n(&logged,1,__ATOMIC_RELAXED))
        puts("Runtime: network toolkit thread ended early (no PlayStation Network); the game goes on offline");
    const uint64_t condition=*(uint64_t *)(uintptr_t)(toolkit+0x68);
    eoh_method(condition,0x38)(condition);   /* lock: waits until the main thread is really waiting */
    eoh_method(condition,0x20)(condition);   /* signal */
    eoh_method(condition,0x40)(condition);   /* unlock */
    int64_t value=code;
    typedef ABI void (*GuestExit)(void *);
    ((GuestExit)(uintptr_t)(image+PTHREAD_EXIT))(&value);   /* scePthreadExit(&code), as the original */
}
static void eoh_np_start_handshake(unsigned char *image, uint64_t size) {
    enum { FAILED=0xb640c0 };
    static const unsigned char original[22]={0x55,0x48,0x89,0xe5,0x48,0x83,0xec,0x10,0x48,0x89,0x75,0xf8,
                                             0x48,0x8b,0x7f,0x68,0x48,0x8b,0x07,0xff,0x50,0x20};
    const char *e=getenv("SPARTAN_EOH_NP_FIX");
    if (e && !strcmp(e,"0")) { puts("Runtime: network toolkit start-up left alone (SPARTAN_EOH_NP_FIX=0)"); return; }
    if (FAILED+sizeof(original)>size || memcmp(image+FAILED,original,sizeof(original))) {
        puts("Runtime: network toolkit start-up not adjusted (unexpected code)");
        return;
    }
    unsigned char *s=allocate(page_size);
    eoh_host_thunk(s,(const void *)eoh_np_failed);
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+FAILED) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(FAILED,8,s);
    protect(page,0x2000,1|4);
    if (!ok) fail("network toolkit stub out of jump range");
    puts("Runtime: network toolkit start-up signals the main thread safely");
}

/* Start-up hang 2 (loading indicator forever): the .xfbin parser misses the end of the file.
 * FUN_009db220 loads a file through a shared buffer (vtable 0x1f969d0: +0x38 bytes written so far,
 * +0x78 "ended"). The "Xfbin read" thread (FUN_00a6f210) commits its last piece under the buffer
 * lock and only afterwards sets "ended" (call at 0xa6f282, FUN_00ad2210), without the lock. The
 * parser loop FUN_00a66670 asks FUN_00ad13d0 "finished?" (written == my position && ended) and, if
 * not, reads a 12-byte chunk header with FUN_00ad1550, which polls every 1 ms until bytes come and
 * never looks at "ended". Asked between the last commit and "ended", the parser waits forever.
 * FUN_00ad13d0 (called from 0xa666b3 only) is replaced by eoh_xfbin_finished: for a threaded reader
 * (lock at reader+0x20) it answers "not finished" only when there are bytes to read, else waits
 * until "ended" is set and then reads "written" again (the reader commits before it sets "ended",
 * so that value is final; the original, which read "written" first, could also stop early).
 * Reader: +0 position, +0x10 bytes fetched, +0x18 buffer, +0x20 lock, +0x28 abort flag.
 * SPARTAN_EOH_XFBIN_FIX=0 leaves the code alone for one launch (to test). */
static unsigned eoh_xfbin_caught;
static ABI uint32_t eoh_xfbin_finished(uint64_t reader) {
    enum { SLEEP_MS=0xcb8d10 };
    typedef ABI void (*GuestSleep)(int ms);
    const uint64_t buffer=*(uint64_t *)(uintptr_t)(reader+0x18);
    const uint32_t *position=(const uint32_t *)(uintptr_t)reader;
    if (!*(uint64_t *)(uintptr_t)(reader+0x20))   /* not threaded: as the original */
        return (uint32_t)eoh_method(buffer,0x38)(buffer)==*position && eoh_method(buffer,0x78)(buffer);
    int waited=0;
    for (;;) {
        const uint32_t written=(uint32_t)eoh_method(buffer,0x38)(buffer);
        if (written>*position) return 0;                                    /* bytes to read */
        if (*(volatile uint32_t *)(uintptr_t)(reader+0x10)) return 0;        /* bytes already fetched */
        if (*(volatile int32_t *)(uintptr_t)(reader+0x28)==1) return 0;      /* aborted: the read reports it */
        if (eoh_method(buffer,0x78)(buffer)) {
            const int finished=(uint32_t)eoh_method(buffer,0x38)(buffer)==*position;
            if (finished && waited) {
                const unsigned n=__atomic_add_fetch(&eoh_xfbin_caught,1,__ATOMIC_RELAXED);
                if (n<=20) printf("Runtime: .xfbin end of file caught late (%u so far; this load would have hung before)\n",n);
            }
            return (uint32_t)finished;
        }
        waited=1;
        ((GuestSleep)(uintptr_t)(image+SLEEP_MS))(1);
    }
}
/* SPARTAN_TEST_XFBIN_END_DELAY_MS=<ms> (tests only): the "Xfbin read" thread waits that long between
 * its last commit and setting "ended", which makes hang 2 likely on every start without the fix. */
static int eoh_xfbin_end_delay_ms;
static ABI void eoh_xfbin_end_delayed(uint64_t stream) {
    enum { SET_ENDED=0xad2210 };
    typedef ABI void (*GuestEnd)(uint64_t);
    SDL_Delay((Uint32)eoh_xfbin_end_delay_ms);
    ((GuestEnd)(uintptr_t)(image+SET_ENDED))(stream);
}
/* Mods folder: .cpk archives in <install>/mods (next to the user folder; SPARTAN_MODS_DIR overrides)
 * are bound over the game's own archives, so a file inside them replaces the game's file of the
 * same path. The game already has five patch archive slots (sim:data/patch/1..5/data.cpk, the
 * table at 0x129e8a0, 0x100 apart) that its archive setup FUN_00862940 binds before the base
 * archives, but it asks for patch level 0 and the getters only answer for levels 1..5, so on this
 * version nothing is bound (checked 2026-11-19: no open of data/patch at all). With mods present:
 *   0x862780 (path of the first slot): decl edi -> xor edi,edi, so it returns slot 1's path;
 *   0x8627a0 (how many slots): returns the number of mod archives (up to 5);
 *   0x8627b0 (bind priority): returns 1 + the slot number of the path being bound (the caller
 *   keeps it in rbx), so mods rank above the game's archives (priority 0) and later mods (by file
 *   name) above earlier ones.
 * Each slot's path is mounted onto one mod archive. Without a mods folder nothing is changed. */
/* Tells the menu (Options > Game > Mods) the folder and the archives loaded in this launch, one per line. */
static void eoh_mods_report(const char *dir, char (*names)[256], int loaded) {
    if (!gpu_enabled) return;
    static char list[5*260];
    size_t n=0;
    list[0]=0;
    for (int i=0;i<loaded && n<sizeof(list);++i) n+=(size_t)snprintf(list+n,sizeof(list)-n,"%s\n",names[i]);
    spartanportgpu_eoh_mods_report(dir,list);
}
static void eoh_mods_install(unsigned char *image, uint64_t size) {
    enum { SLOT_PATH=0x862780, SLOT_COUNT=0x8627a0, SLOT_PRIORITY=0x8627b0, SLOT_TABLE=0x200ea40,
           SLOT1=0x129e8a0, MAX_MODS=5 };
    (void)size;
    char dir[600];
    const char *env=getenv("SPARTAN_MODS_DIR");
    if (env && *env) snprintf(dir,sizeof(dir),"%s",env);
    else {
        const char *user=runtime_file_user_dir();
        const char *slash=strrchr(user,'/'), *back=strrchr(user,'\\');
        if (back>slash) slash=back;
        if (slash) snprintf(dir,sizeof(dir),"%.*s/mods",(int)(slash-user),user);
        else snprintf(dir,sizeof(dir),"mods");
    }
    DIR *d=opendir(dir);
    if (!d) { eoh_mods_report(dir,NULL,0); return; }
    static char names[64][256]; int count=0;
    for (struct dirent *e; (e=readdir(d)) && count<64;) {
        size_t n=strlen(e->d_name);
        if (n<5 || n>=sizeof(names[0])) continue;
        const char *ext=e->d_name+n-4;
        if (ext[0]!='.' || (ext[1]|32)!='c' || (ext[2]|32)!='p' || (ext[3]|32)!='k') continue;
        snprintf(names[count++],sizeof(names[0]),"%s",e->d_name);
    }
    closedir(d);
    if (!count) { eoh_mods_report(dir,NULL,0); return; }
    qsort(names,(size_t)count,sizeof(names[0]),(int (*)(const void *,const void *))strcmp);
    if (count>MAX_MODS) {
        printf("Mods: %d archives in %s; only the first %d (by name) are loaded\n",count,dir,MAX_MODS);
        count=MAX_MODS;
    }
    static const unsigned char path_code[7]={0xff,0xcf,0x83,0xff,0x04,0x77,0x0f};
    static const unsigned char count_code[11]={0xff,0xcf,0x83,0xff,0x05,0x19,0xc0,0x83,0xe0,0x01,0xc3};
    static const unsigned char priority_code[22]={0x83,0xff,0x05,0x77,0x0e,0x48,0x63,0xc7,0x48,0x8d,0x0d,0xe1,0xc8,
                                                  0xa3,0x00,0x8b,0x04,0x81,0xc3,0x31,0xc0,0xc3};
    uint64_t slot1=0;
    memcpy(&slot1,image+SLOT_TABLE,8);
    if (memcmp(image+SLOT_PATH,path_code,7) || memcmp(image+SLOT_COUNT,count_code,11) ||
        memcmp(image+SLOT_PRIORITY,priority_code,22) || slot1!=(uint64_t)(uintptr_t)(image+SLOT1) ||
        memcmp(image+SLOT1,"sim:data/patch/1/data.cpk",26)) {
        puts("Mods: not loaded (unexpected code at the patch archive slots)");
        return;
    }
    for (int i=0;i<count;++i) {
        char guest[64], host[900];
        snprintf(guest,sizeof(guest),"/app0/data/patch/%d/data.cpk",i+1);
        snprintf(host,sizeof(host),"%s/%s",dir,names[i]);
        if (runtime_file_mount(guest,host)) { printf("Mods: cannot use %s\n",host); count=i; break; }
        printf("Mods: %s (slot %d)\n",names[i],i+1);
    }
    eoh_mods_report(dir,names,count);
    if (!count) return;
    unsigned char priority[20]={0x48,0x89,0xd8,                 /* mov rax,rbx: the slot path being bound */
                                0x48,0x8d,0x0d,0,0,0,0,         /* lea rcx,[rip+SLOT1] */
                                0x48,0x29,0xc8,                 /* sub rax,rcx */
                                0x48,0xc1,0xe8,0x08,            /* shr rax,8: slot number - 1 */
                                0xff,0xc0,                      /* inc eax */
                                0xc3};                          /* ret */
    const int32_t rel=(int32_t)((int64_t)SLOT1-(int64_t)(SLOT_PRIORITY+10));
    memcpy(priority+6,&rel,4);
    const unsigned char how_many[6]={0xb8,(unsigned char)count,0,0,0,0xc3};  /* mov eax,count; ret */
    unsigned char *page=(unsigned char *)((uintptr_t)(image+SLOT_PATH) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    image[SLOT_PATH]=0x31; image[SLOT_PATH+1]=0xff;             /* xor edi,edi */
    memcpy(image+SLOT_COUNT,how_many,sizeof(how_many));
    memcpy(image+SLOT_PRIORITY,priority,sizeof(priority));
    protect(page,0x2000,1|4);
    printf("Mods: %d archive(s) from %s bound over the game's files\n",count,dir);
}
/* Start-up hang 3 (loading icon forever in ccSceneDlcPossessCheck, 2026-11-19): the add-on check's
 * "done" flag is lost. FUN_00922930 (ccDlcAccessor_PS4) starts "DlcThread" (FUN_00922550, through
 * FUN_00cb8c30) and only afterwards stores busy=1 (+0x2c) and done=0 (+0x78), at 0x9229a0/0x9229a7.
 * The thread does the check (FUN_00922590) and stores done=1. The +0x10/+0x18 calls around both are
 * not a lock (FUN_009d6ee0/FUN_009d6f10 push and pop the thread's current heap), so with no add-ons
 * the thread can finish before the starter's two stores; done=0 then overwrites done=1, the thread
 * is gone and the scene polls FUN_009229d0 (done != 0) forever. The stub stores busy=1 and done=0
 * first, then starts the thread with the same arguments. SPARTAN_EOH_DLC_FIX=0 leaves the code
 * alone for one launch (to test; SPARTAN_TEST_CREATE_DELAY=DlcThread:200 makes the hang likely). */
static void eoh_dlc_check_order(unsigned char *image, uint64_t size) {
    enum { START=0x922977, DONE=0x9229ae, NAME=0x160b200, BODY=0x922550, CREATE=0xcb8c30 };
    static const unsigned char original[55]={
        0x48,0x8d,0x7b,0x30,                          /* lea rdi,[rbx+0x30] */
        0x48,0x8d,0x05,0x7e,0x88,0xce,0x00,           /* lea rax,"DlcThread" */
        0x48,0x89,0x04,0x24,                          /* mov [rsp],rax */
        0x48,0x8d,0x35,0xc3,0xfb,0xff,0xff,           /* lea rsi,FUN_00922550 */
        0x31,0xc9,                                    /* xor ecx,ecx */
        0x41,0xb8,0x00,0x80,0x00,0x00,                /* mov r8d,0x8000 */
        0x45,0x31,0xc9,                               /* xor r9d,r9d */
        0x48,0x89,0xda,                               /* mov rdx,rbx */
        0xe8,0x90,0x62,0x39,0x00,                     /* call FUN_00cb8c30 */
        0xc7,0x43,0x2c,0x01,0x00,0x00,0x00,           /* mov dword [rbx+0x2c],1 */
        0xc7,0x43,0x78,0x00,0x00,0x00,0x00};          /* mov dword [rbx+0x78],0 */
    const char *e=getenv("SPARTAN_EOH_DLC_FIX");
    if (e && !strcmp(e,"0")) { puts("Runtime: add-on check start left alone (SPARTAN_EOH_DLC_FIX=0)"); return; }
    if (DONE>size || memcmp(image+START,original,sizeof(original))) {
        puts("Runtime: add-on check start not adjusted (unexpected code)");
        return;
    }
    unsigned char *s=allocate(page_size);
    unsigned n=0;
    uint64_t v;
#define MOVABS(reg_byte, value) do { v=(uint64_t)(value); s[n++]=0x48; s[n++]=(reg_byte); memcpy(s+n,&v,8); n+=8; } while (0)
    memcpy(s+n,original+41,14); n+=14;                                 /* busy=1, done=0: before the thread exists */
    memcpy(s+n,original,4); n+=4;                                      /* lea rdi,[rbx+0x30] */
    MOVABS(0xb8,(uintptr_t)(image+NAME));                              /* movabs rax,"DlcThread" */
    memcpy(s+n,original+11,4); n+=4;                                   /* mov [rsp],rax */
    MOVABS(0xbe,(uintptr_t)(image+BODY));                              /* movabs rsi,FUN_00922550 */
    memcpy(s+n,original+22,14); n+=14;                                 /* xor ecx; mov r8d; xor r9d; mov rdx,rbx */
    MOVABS(0xb8,(uintptr_t)(image+CREATE));                            /* movabs rax,FUN_00cb8c30 */
    s[n++]=0xff; s[n++]=0xd0;                                          /* call rax */
    v=(uint64_t)(uintptr_t)(image+DONE);
    s[n++]=0xff; s[n++]=0x25; memset(s+n,0,4); n+=4; memcpy(s+n,&v,8); n+=8;   /* jmp [rip+0]: back after the stores */
#undef MOVABS
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+START) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(START,sizeof(original),s);   /* the rest becomes nops */
    protect(page,0x2000,1|4);
    if (!ok) fail("add-on check stub out of jump range");
    puts("Runtime: add-on check marks itself busy before its thread starts");
}
/* Demo Viewer menu slowdown (2026-12-03): while its half-second opening slide plays, the menu closes
 * the movie player on every frame (FUN_006ee3a0 -> FUN_007c37a0), open or not. Closing
 * (FUN_00a6c0b0) sleeps the main thread for 2000/30 = 66 ms, so the graphics card is done with the
 * movie's pictures before they are freed: 31 waits = 2 s at 15 FPS (PS4: 16 waits, 1 s). With no
 * player (+0x30 == 0) there is nothing to wait for: the check that skips stopping it now skips the
 * wait too. Closing a real movie waits as before. SPARTAN_EOH_MOVIE_WAIT_FIX=0 leaves the code alone
 * for one launch (to test). */
static void eoh_movie_close_wait(unsigned char *image, uint64_t size) {
    enum { CHECK=0xa6c0bf, SKIP=0xa6c0c7, NEXT=0xa6c0c8, AFTER=0xa6c0f7 };
    static const unsigned char check[9]={
        0x48,0x8b,0x7b,0x30,                          /* mov rdi,[rbx+0x30] */
        0x48,0x85,0xff,                               /* test rdi,rdi */
        0x74,0x05};                                   /* je the wait */
    static const unsigned char after[7]={0x48,0x8d,0xbb,0x98,0x03,0x00,0x00};   /* lea rdi,[rbx+0x398] */
    const char *e=getenv("SPARTAN_EOH_MOVIE_WAIT_FIX");
    if (e && !strcmp(e,"0")) { puts("Runtime: movie close wait left alone (SPARTAN_EOH_MOVIE_WAIT_FIX=0)"); return; }
    if (AFTER+sizeof(after)>size || memcmp(image+CHECK,check,sizeof(check)) || memcmp(image+AFTER,after,sizeof(after))) {
        puts("Runtime: movie close wait not adjusted (unexpected code)");
        return;
    }
    unsigned char *page=(unsigned char *)((uintptr_t)(image+SKIP) & ~(uintptr_t)0xfff);
    protect(page,0x1000,1|2|4);
    image[SKIP]=AFTER-NEXT;                                            /* je past the wait */
    protect(page,0x1000,1|4);
    puts("Runtime: closing a movie only waits when one is open");
}
static void eoh_xfbin_end_wait(unsigned char *image, uint64_t size) {
    enum { FINISHED=0xad13d0, END_CALL=0xa6f282 };
    static const unsigned char original[8]={0x55,0x48,0x89,0xe5,0x53,0x50,0x48,0x89};   /* push rbp; mov rbp,rsp; push rbx; push rax */
    static const unsigned char end_call[5]={0xe8,0x89,0x2f,0x06,0x00};                  /* call FUN_00ad2210 */
    const char *e=getenv("SPARTAN_EOH_XFBIN_FIX");
    const int fix=!(e && !strcmp(e,"0"));
    const char *d=getenv("SPARTAN_TEST_XFBIN_END_DELAY_MS");
    eoh_xfbin_end_delay_ms=d ? atoi(d) : 0;
    if (END_CALL+5>size || memcmp(image+FINISHED,original,sizeof(original)) || memcmp(image+END_CALL,end_call,5)) {
        puts("Runtime: .xfbin end-of-file wait not adjusted (unexpected code)");
        return;
    }
    if (!fix && eoh_xfbin_end_delay_ms<=0) { puts("Runtime: .xfbin end-of-file check left alone (SPARTAN_EOH_XFBIN_FIX=0)"); return; }
    unsigned char *s=allocate(page_size);
    if (fix) eoh_host_thunk(s,(const void *)eoh_xfbin_finished);
    if (eoh_xfbin_end_delay_ms>0) eoh_host_thunk(s+64,(const void *)eoh_xfbin_end_delayed);
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+FINISHED) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    int ok=!fix || install_jump(FINISHED,6,s);
    protect(page,0x2000,1|4);
    if (ok && eoh_xfbin_end_delay_ms>0) {
        const int64_t rel=(int64_t)(uintptr_t)(s+64)-(int64_t)(uintptr_t)(image+END_CALL+5);
        ok=rel>=INT32_MIN && rel<=INT32_MAX;
        if (ok) {
            unsigned char *end_page=(unsigned char *)((uintptr_t)(image+END_CALL) & ~(uintptr_t)0xfff);
            protect(end_page,0x2000,1|2|4);
            const int32_t r=(int32_t)rel;
            memcpy(image+END_CALL+1,&r,4);
            protect(end_page,0x2000,1|4);
        }
    }
    if (!ok) fail(".xfbin end-of-file stub out of jump range");
    if (fix) puts("Runtime: .xfbin loads wait for the end of the file before finishing");
    else puts("Runtime: .xfbin end-of-file check left alone (SPARTAN_EOH_XFBIN_FIX=0)");
    if (eoh_xfbin_end_delay_ms>0)
        printf("Runtime: TEST: .xfbin readers wait %d ms before marking the end (SPARTAN_TEST_XFBIN_END_DELAY_MS)\n",eoh_xfbin_end_delay_ms);
}

/* Test switch SPARTAN_EOH_SITUATION_TEST=1: Morioh Town's stage finish (Situation Finish
 * "SF_4_HAND", the ghostly hands; ASBR calls these Dramatic Finishes) happens on any finishing blow,
 * so its timing can be compared at 30 and 60 FPS without luck. Found 2026-11-26: ccSituationFinish
 * Manager (FUN_000cdb40) asks each stage handler (+0x310.., three in EoH: SF_1_GODDES sa01a,
 * SF_3_WATER_TANK sa03c, SF_4_HAND sa04a) when a hit would finish the loser: the stage must match
 * (+0x8), the hit's kind must equal the handler's +0xc (0x65 for the hand; compare at 0xcdd66), then
 * the handler's check (vtable +0x10; the hand's FUN_00f17020) wants the loser inside a box around
 * (2166, -1538, 153) (2500 x 600 x 2000) and knocked toward it within +0x2c (90) degrees. Off by
 * default; with it the kind compare is skipped and the hand's check always passes. */
/* SPARTAN_EOH_SITUATION_LOG=1: one "SitFin:" line (audit clock, ms) when a Situation Finish starts
 * (FUN_000ced00, the manager's start: stage file index +0xd8, handler +0x88), so its length can be
 * read up to the ccSceneBattleRoundEnd Scene line at 30 and 60 FPS. */
typedef ABI void (*EohSitFinStart)(uint64_t);
static EohSitFinStart eoh_sitfin_original;
static long long eoh_audit_now_us(void);
static int eoh_sitfin_log;
static ABI void eoh_sitfin_start(uint64_t manager) {
    if (eoh_sitfin_log) {
        printf("SitFin: %lld start stage=%d handler=%d\n",eoh_audit_now_us()/1000,
               *(const int *)(uintptr_t)(manager+0xd8),*(const int *)(uintptr_t)(manager+0x88));
        fflush(stdout);
    }
    eoh_sitfin_original(manager);
    eoh_sitfin_manager=manager;      /* its +0x80 is the finish's camera animation (eoh_anim_beat) */
}
/* SPARTAN_EOH_SITUATION_LOG=1 also logs the Dramatic Finish signal (the "finish chance" icon over the
 * stage spot; ccUiBattleSituationFinish, vtable 0x1e987f0, update FUN_002541d0, found 2026-11-29).
 * +0x120 is the manager's "a finish is possible now" (FUN_000ce410), +0x128 the icon state: 0 waits
 * until the spot is on screen (then sound 0x18), 1 pops in (scale +0x118 -0.3 per update from 2 to
 * 0), then 2 and 3 pulse it (+0.005 per update up to 0.15, -0.005 back to 0: 30 updates each, 1 s
 * at 30 updates a second); its alpha +0x11c grows 0.1 per update to 1. These steps are per update,
 * so if it updates on every 60 FPS frame the pulse runs twice as fast. One "SfIcon:" line per
 * change of state or of the possible flag: the updates and ms the state lasted, scale, alpha. */
typedef ABI void (*EohSfIconUpdate)(uint64_t);
static EohSfIconUpdate eoh_sficon_original;
static ABI void eoh_sficon_update(uint64_t ui) {
    static struct { uint64_t ui; int state, possible; unsigned updates; long long since; } seen[4];
    eoh_sficon_original(ui);
    unsigned i=0;
    while (i<4 && seen[i].ui && seen[i].ui!=ui) ++i;
    if (i==4) i=0;
    const long long now=eoh_audit_now_us();
    if (seen[i].ui!=ui) { seen[i].ui=ui; seen[i].state=-1; seen[i].possible=-1; seen[i].updates=0; seen[i].since=now; }
    const int state=*(const int *)(uintptr_t)(ui+0x128), possible=*(const int *)(uintptr_t)(ui+0x120);
    ++seen[i].updates;
    if (state==seen[i].state && possible==seen[i].possible) return;
    printf("SfIcon: %lld ui=%llx player=%d possible=%d state=%d->%d updates=%u ms=%.1f scale=%.3f alpha=%.2f parity=%u\n",
           now/1000,(unsigned long long)ui,*(const int *)(uintptr_t)(ui+0x108),possible,seen[i].state,state,
           seen[i].updates,(double)(now-seen[i].since)/1000.0,(double)*(const float *)(uintptr_t)(ui+0x118),
           (double)*(const float *)(uintptr_t)(ui+0x11c),(unsigned)image[EOH_PARITY]);
    fflush(stdout);
    seen[i].state=state; seen[i].possible=possible; seen[i].updates=0; seen[i].since=now;
}
static void eoh_sficon_log(unsigned char *image, uint64_t size) {
    enum { UPDATE=0x2541d0 };
    static const unsigned char head[6]={0x55,0x48,0x89,0xe5,0x41,0x57};   /* push rbp; mov rbp,rsp; push r15 */
    if (UPDATE+6>size || memcmp(image+UPDATE,head,6)) { puts("Runtime: Dramatic Finish signal log unavailable (unexpected code)"); return; }
    unsigned char *s=allocate(page_size);
    const uint64_t back=(uint64_t)(uintptr_t)(image+UPDATE+6);
    memcpy(s,head,6);
    s[6]=0xff; s[7]=0x25; memset(s+8,0,4); memcpy(s+12,&back,8);
    eoh_sficon_original=(EohSfIconUpdate)(uintptr_t)s;
    eoh_host_thunk(s+64,(const void *)eoh_sficon_update);
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+UPDATE) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(UPDATE,6,s+64);
    protect(page,0x2000,1|4);
    if (!ok) fail("Dramatic Finish signal log stub out of jump range");
    puts("Runtime: Dramatic Finish signal log on (SPARTAN_EOH_SITUATION_LOG=1)");
}
/* Always installed: the start hook also tells eoh_anim_beat which player is the finish's camera. */
static void eoh_situation_log(unsigned char *image, uint64_t size) {
    enum { START=0xced00 };
    static const unsigned char head[6]={0x55,0x48,0x89,0xe5,0x41,0x57};
    const char *e=getenv("SPARTAN_EOH_SITUATION_LOG");
    eoh_sitfin_log=e && !strcmp(e,"1");
    if (START+6>size || memcmp(image+START,head,6)) { puts("Runtime: Situation Finish log unavailable (unexpected code)"); return; }
    unsigned char *s=allocate(page_size);
    const uint64_t back=(uint64_t)(uintptr_t)(image+START+6);
    unsigned k=0;
    memcpy(s,head,6); k=6;
    s[k++]=0xff; s[k++]=0x25; memset(s+k,0,4); k+=4; memcpy(s+k,&back,8);
    eoh_sitfin_original=(EohSitFinStart)(uintptr_t)s;
    eoh_host_thunk(s+64,(const void *)eoh_sitfin_start);
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+START) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(START,6,s+64);
    protect(page,0x2000,1|4);
    if (!ok) fail("Situation Finish log stub out of jump range");
    if (eoh_sitfin_log) eoh_sficon_log(image,size);
    puts(eoh_sitfin_log ? "Runtime: Situation Finish start hooked (log on, SPARTAN_EOH_SITUATION_LOG=1)"
                        : "Runtime: Situation Finish start hooked (60 FPS camera step)");
}
typedef ABI uint64_t (*EohHandCheck)(uint64_t handler, uint64_t pair);
static EohHandCheck eoh_hand_check_original;
static const volatile unsigned char *eoh_always_finish;
static ABI uint64_t eoh_hand_check(uint64_t handler, uint64_t pair) {
    if (eoh_always_finish && *eoh_always_finish) return 1;
    return eoh_hand_check_original(handler,pair);
}
static void eoh_situation_test(unsigned char *image, uint64_t size) {
    enum { KIND_JNE=0xcdd6a, HAND_CHECK=0xf17020 };
    enum { KIND_AT=0xcdd63, KIND_EQUAL=0xcdd6c, KIND_FAIL=0xcdd83 };
    eoh_situation_log(image,size);
    /* Test only: SPARTAN_EOH_SITUATION_TEST=1 turns it on (it was in Options > Cheats from 2026-11-28
     * to 2026-12-02; taken out of the menu and the ini for the beta). Both changes read the byte. */
    static unsigned char env_flag;
    { const char *e=getenv("SPARTAN_EOH_SITUATION_TEST"); env_flag=e && !strcmp(e,"1"); }
    eoh_always_finish=gpu_enabled ? spartanportgpu_eoh_always_finish_flag() : &env_flag;
    static const unsigned char kind[9]={0x8b,0x45,0xac, 0x41,0x3b,0x47,0x0c, 0x75,0x17},  /* mov eax,[rbp-0x54]; cmp eax,[r15+0xc]; jne */
                               head[6]={0x55,0x48,0x89,0xe5,0x41,0x57};
    if (HAND_CHECK+6>size || memcmp(image+KIND_AT,kind,9) || memcmp(image+HAND_CHECK,head,6)) {
        puts("Runtime: Situation Finish cheat unavailable (unexpected code)");
        return;
    }
    unsigned char *s=allocate(page_size);
    unsigned n=0;
    const uint64_t flag=(uint64_t)(uintptr_t)eoh_always_finish, equal=(uint64_t)(uintptr_t)(image+KIND_EQUAL),
                   fail_at=(uint64_t)(uintptr_t)(image+KIND_FAIL), back=(uint64_t)(uintptr_t)(image+HAND_CHECK+6);
    /* the hit-kind compare (eax is reloaded at the loop head, free here) */
    unsigned char *kind_stub=s;
    s[n++]=0x48; s[n++]=0xb8; memcpy(s+n,&flag,8); n+=8;                /* movabs rax,&flag */
    s[n++]=0x80; s[n++]=0x38; s[n++]=0x00;                              /* cmp byte [rax],0 */
    s[n++]=0x75; s[n++]=7+2;                                            /* jne equal (past the compare and its jne) */
    memcpy(s+n,kind,7); n+=7;                                           /* mov eax,[rbp-0x54]; cmp eax,[r15+0xc] */
    s[n++]=0x75; s[n++]=14;                                             /* jne fail */
    s[n++]=0xff; s[n++]=0x25; memset(s+n,0,4); n+=4; memcpy(s+n,&equal,8); n+=8;   /* equal: jmp [rip+0] */
    s[n++]=0xff; s[n++]=0x25; memset(s+n,0,4); n+=4; memcpy(s+n,&fail_at,8); n+=8; /* fail: jmp [rip+0] */
    /* the hand's check: a trampoline to the original, and the host wrapper */
    unsigned char *tramp=s+128;
    memcpy(tramp,head,6);
    tramp[6]=0xff; tramp[7]=0x25; memset(tramp+8,0,4); memcpy(tramp+12,&back,8);
    eoh_hand_check_original=(EohHandCheck)(uintptr_t)tramp;
    unsigned char *hand_stub=s+192;
    eoh_host_thunk(hand_stub,(const void *)eoh_hand_check);
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+KIND_AT) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    int ok=install_jump(KIND_AT,9,kind_stub);
    protect(page,0x2000,1|4);
    page=(unsigned char *)((uintptr_t)(image+HAND_CHECK) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    ok=ok && install_jump(HAND_CHECK,6,hand_stub);
    protect(page,0x2000,1|4);
    if (!ok) fail("Situation Finish cheat stub out of jump range");
    printf("Runtime: Situation Finish cheat ready (Options > Cheats, live; now %s)\n",*eoh_always_finish ? "on" : "off");
}

/* Options > General "Skip start-up logos" (ini eoh_skip_logos, SPARTAN_EOH_SKIP_LOGOS=1), live. Asked
 * for 2026-11-28 (owner: the logos must be gone completely, not shortened). ccSceneBootLogo (10.6 s)
 * runs the steps of the table at 0x1f85ed0: step 0 (FUN_00863f70) waits for boot_logo.xfbin, sets the
 * logo index +0x184 to -1 and calls FUN_008649d0; FUN_008649d0 adds 1 to the index and starts the
 * next logo step from the list at +0x188 (+0x190 logos, 3 or 4 by region), or after the last one
 * step 9 (FUN_00864560), which goes to the next scene (FUN_0096cfe0). With the option on, the index
 * is put at the last logo before the add, so step 0 goes straight to step 9: no logo is drawn and the
 * screen stays black, as after the last logo's fade-out, until the next scene fades in.
 * The first version (2026-11-28) forced the "button pressed" bit in the logo wait FUN_00864b80; that
 * restarted the fade-in on every frame and hung on the first logo (owner, 2026-11-29). */
typedef ABI void (*EohLogoNext)(uint64_t scene);
static EohLogoNext eoh_logo_next_original;
static const volatile unsigned char *eoh_skip_logos_flag;
static ABI void eoh_logo_next(uint64_t scene) {
    if (eoh_skip_logos_flag && *eoh_skip_logos_flag) {
        const int32_t count=*(const int32_t *)(uintptr_t)(scene+0x190);
        int32_t *const index=(int32_t *)(uintptr_t)(scene+0x184);
        if (count>0 && *index<count-1) *index=count-1;
    }
    eoh_logo_next_original(scene);
}
/* The game asks the console for its language once at start (sceSystemServiceParamGetInt(1) at 0x9e2487) and reads
 * its texts and pictures from that language's folder: English, French, Spanish and Italian are on the European disc. */
static void eoh_game_language(unsigned char *image, uint64_t size) {
    static const unsigned char ask[6]={0xbf,0x01,0,0,0,0xe8};   /* mov edi,1; call */
    if (!gpu_enabled || size<0x9e248c || memcmp(image+0x9e2482,ask,6)) return;
    const int id=spartanportgpu_eoh_game_language();
    runtime_set_language(id);
    printf("Runtime: game language %d (%s)\n",id,id==1 ? "English" : id==2 ? "French" : id==3 ? "Spanish" : id==5 ? "Italian" : "other");
}
static void eoh_skip_logos(unsigned char *image, uint64_t size) {
    enum { NEXT=0x8649d0 };
    static const unsigned char head[6]={0x55,0x48,0x89,0xe5,0x41,0x56};   /* push rbp; mov rbp,rsp; push r14 */
    static unsigned char env_flag;
    { const char *e=getenv("SPARTAN_EOH_SKIP_LOGOS"); env_flag=e && !strcmp(e,"1"); }
    eoh_skip_logos_flag=gpu_enabled ? spartanportgpu_eoh_skip_logos_flag() : &env_flag;
    if (NEXT+6>size || memcmp(image+NEXT,head,6)) { puts("Runtime: skip start-up logos unavailable (unexpected code)"); return; }
    unsigned char *s=allocate(page_size);
    const uint64_t back=(uint64_t)(uintptr_t)(image+NEXT+6);
    memcpy(s,head,6);
    s[6]=0xff; s[7]=0x25; memset(s+8,0,4); memcpy(s+12,&back,8);
    eoh_logo_next_original=(EohLogoNext)(uintptr_t)s;
    eoh_host_thunk(s+64,(const void *)eoh_logo_next);
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+NEXT) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(NEXT,6,s+64);
    protect(page,0x2000,1|4);
    if (!ok) fail("skip logos stub out of jump range");
    printf("Runtime: skip start-up logos ready (Options > General, from the next start; now %s)\n",*eoh_skip_logos_flag ? "on" : "off");
}
/* Run-time 60 <-> 30 FPS, for online matches against a 30 FPS player (CC2's way, as Storm Connections does it: the
 * 60 FPS player plays that match at 30; D:/EoH recomp/mixed-fps-plan.md). Every change the 60 FPS mode makes to the
 * game is a change of bytes in the game image: byte swaps, jumps to host stubs (the stubs live outside the image),
 * the cave page at 0x1e1bb00. Its installers run inside watch windows (eoh_mode_watch) that copy the image before and
 * list what changed after, with both modes' bytes; changes whose 30 FPS form is not the original (the input-delay
 * formula, eoh_net_install) are added by hand (eoh_mode_add). eoh_mode_apply writes one mode's bytes range by range
 * (later windows first going to 30, so overlaps undo cleanly), checking that each range still holds what the other
 * mode wrote, and turns the host-side switches with them. It runs only at a safe moment: the main loop's top
 * (eoh_frame_top), no fight, the drawing threads asleep. */
typedef struct { uint64_t at; uint32_t length; unsigned char cave, *b30, *b60; } EohModeRange;
static EohModeRange *eoh_mode_list;
static unsigned eoh_mode_count, eoh_mode_room;
static unsigned char *eoh_mode_copy, *eoh_mode_seen;   /* the image while a window is open; per 4 KB page: copied */
static int eoh_mode_usable=-1;                          /* -1 not decided, 0 off, 1 the 60 FPS mode can be switched */
static int eoh_mode_gate_was;                           /* the pad frame gate was on at 60 FPS */
static volatile int eoh_mode_now=60, eoh_mode_want=60;
enum { EOH_MODE_CAVE=0x1e1b000, EOH_MODE_CAVE_END=0x1e1c000, EOH_TIME_SCALE=0x2237ab8 };
static void eoh_mode_add(uint64_t at, uint32_t length, const unsigned char *b30, const unsigned char *b60) {
    if (eoh_mode_count==eoh_mode_room) {
        eoh_mode_room=eoh_mode_room ? eoh_mode_room*2 : 256;
        if (!(eoh_mode_list=realloc(eoh_mode_list,eoh_mode_room*sizeof(*eoh_mode_list)))) fail("out of memory");
    }
    EohModeRange *r=eoh_mode_list+eoh_mode_count++;
    r->at=at; r->length=length; r->cave=at<EOH_MODE_CAVE_END && at+length>EOH_MODE_CAVE;
    if (!(r->b30=malloc(2*(size_t)length))) fail("out of memory");
    r->b60=r->b30+length;
    memcpy(r->b30,b30,length); memcpy(r->b60,b60,length);
}
static int eoh_mode_page_readable(const unsigned char *p) {
#ifdef _WIN32
    MEMORY_BASIC_INFORMATION m;
    if (!VirtualQuery(p,&m,sizeof(m)) || m.State!=MEM_COMMIT) return 0;
    return m.Protect && !(m.Protect&(PAGE_NOACCESS|PAGE_GUARD));
#else
    (void)p; return 1;
#endif
}
/* Opens (begin) or closes a watch window around 60 FPS installers; closing lists what they changed. */
static void eoh_mode_watch(uint64_t size, int begin, const char *what) {
    const uint64_t pages=(size+0xfff)>>12;
    if (begin) {
        if (!(eoh_mode_copy=malloc(size)) || !(eoh_mode_seen=calloc(pages,1))) fail("out of memory");
        for (uint64_t p=0;p<pages;++p) {
            const uint64_t at=p<<12, n=size-at<0x1000 ? size-at : 0x1000;
            if (!eoh_mode_page_readable(image+at)) continue;
            memcpy(eoh_mode_copy+at,image+at,n); eoh_mode_seen[p]=1;
        }
        return;
    }
    if (!eoh_mode_copy) return;
    const unsigned before=eoh_mode_count;
    uint64_t start=0, last=0, bytes=0;
    int open=0;
    for (uint64_t p=0;p<pages;++p) {
        const uint64_t at=p<<12, n=size-at<0x1000 ? size-at : 0x1000;
        if (!eoh_mode_seen[p] || !memcmp(eoh_mode_copy+at,image+at,n)) continue;
        for (uint64_t i=at;i<at+n;++i) {
            if (eoh_mode_copy[i]==image[i]) continue;
            if (open && i-last<=16) { last=i; continue; }
            if (open) { eoh_mode_add(start,(uint32_t)(last+1-start),eoh_mode_copy+start,image+start); bytes+=last+1-start; }
            start=last=i; open=1;
        }
    }
    if (open) { eoh_mode_add(start,(uint32_t)(last+1-start),eoh_mode_copy+start,image+start); bytes+=last+1-start; }
    free(eoh_mode_copy); free(eoh_mode_seen); eoh_mode_copy=eoh_mode_seen=NULL;
    printf("Runtime: 60 FPS changes recorded for switching (%s): %u ranges, %llu bytes\n",what,eoh_mode_count-before,
           (unsigned long long)bytes);
}
/* After all installers: every recorded byte not covered by a later range must still be what the 60 FPS mode wrote. */
static void eoh_mode_check(void) {
    if (!eoh_60fps_active) { eoh_mode_now=eoh_mode_want=30; return; }   /* a 30 FPS launch stays at 30 */
    if (eoh_mode_usable==0) return;
    for (unsigned i=0;i<eoh_mode_count;++i) {
        const EohModeRange *r=eoh_mode_list+i;
        if (r->cave) continue;
        for (uint32_t k=0;k<r->length;++k) {
            const uint64_t a=r->at+k;
            int later=0;
            for (unsigned j=i+1;j<eoh_mode_count && !later;++j)
                later=a>=eoh_mode_list[j].at && a<eoh_mode_list[j].at+eoh_mode_list[j].length;
            if (!later && image[a]!=r->b60[k]) {
                printf("Runtime: 60 FPS cannot be switched off in a match: 0x%llx was changed after the 60 FPS mode\n",
                       (unsigned long long)a);
                eoh_mode_usable=0;
                return;
            }
        }
    }
    eoh_mode_gate_was=eoh_ui_gate_on;
    eoh_mode_usable=1;
    printf("Runtime: 60 FPS can be switched to 30 for a match against a 30 FPS player (%u ranges)\n",eoh_mode_count);
}
/* Writes bytes into the game image page by page, keeping each page's protection. */
static void eoh_mode_put(uint64_t at, const unsigned char *bytes, uint32_t length) {
    while (length) {
        const uint32_t n=(uint32_t)(0x1000-((at)&0xfff))<length ? (uint32_t)(0x1000-(at&0xfff)) : length;
#ifdef _WIN32
        DWORD old, tmp;
        if (!VirtualProtect(image+at,n,PAGE_EXECUTE_READWRITE,&old)) fail("VirtualProtect failed");
        memcpy(image+at,bytes,n);
        VirtualProtect(image+at,n,old,&tmp);
        FlushInstructionCache(GetCurrentProcess(),image+at,n);
#else
        protect((void *)((uintptr_t)(image+at)&~(uintptr_t)0xfff),0x1000,1|2|4);
        memcpy(image+at,bytes,n);
#endif
        at+=n; bytes+=n; length-=n;
    }
}
/* Writes the 30 or 60 FPS bytes and turns the host-side switches. Returns 0 (nothing changed) when a range does not
 * hold what the other mode wrote. */
static int eoh_mode_apply(int sixty) {
    unsigned done=0;
    int bad=-1;
    for (unsigned k=0;k<eoh_mode_count && bad<0;++k,++done) {
        const EohModeRange *r=eoh_mode_list+(sixty ? k : eoh_mode_count-1-k);
        const unsigned char *from=sixty ? r->b30 : r->b60, *to=sixty ? r->b60 : r->b30;
        if (!r->cave && memcmp(image+r->at,from,r->length)) { bad=(int)(r-eoh_mode_list); break; }
        eoh_mode_put(r->at,to,r->length);
    }
    if (bad>=0) {
        while (done--) {   /* put back what was written, newest first */
            const EohModeRange *r=eoh_mode_list+(sixty ? done : eoh_mode_count-1-done);
            eoh_mode_put(r->at,sixty ? r->b30 : r->b60,r->length);
        }
        printf("Runtime: 60 FPS switch to %d FPS refused: 0x%llx does not hold what the other mode wrote\n",sixty ? 60 : 30,
               (unsigned long long)eoh_mode_list[bad].at);
        return 0;
    }
    eoh_60fps_active=sixty;
    runtime_r2_vblanks=sixty ? 1 : 0;
    eoh_ui_gate_on=sixty ? eoh_mode_gate_was : 0;
    if (eoh_mode_gate_was)   /* at 30 FPS the pad must not hold buttons for a second frame (runtime_pad.c frame_gate) */
        runtime_pad_set_frame_gate(sixty ? image+EOH_UI_GATE : NULL,image+EOH_MENU_GATE,image+EOH_PARITY,&eoh_battle_now,
                                   eoh_fast_menus,image+EOH_FAST_NOW);
    memset(&eoh_beat_seen,0,sizeof(eoh_beat_seen));
    float scale;   /* the battle time scale: its resets store 0.5 at 60 FPS; one may not come before the next fight */
    memcpy(&scale,image+EOH_TIME_SCALE,4);
    if (sixty ? scale==1.0f : scale==0.5f) { scale=sixty ? 0.5f : 1.0f; memcpy(image+EOH_TIME_SCALE,&scale,4); }
    eoh_mode_now=sixty ? 60 : 30;
    return 1;
}
static int eoh_mode_room_state;
static void eoh_mode_decide(int final);
/* At the main loop's top (eoh_frame_top): switches when asked, outside fights, once the drawing threads sleep. */
static void eoh_mode_frame(void) {
    static int most, tries;
    const int sleeping=runtime_eventflag_sleepers();
    if (sleeping>most) most=sleeping;
    static unsigned poll;
    if (eoh_mode_room_state==1 && !(++poll%8)) eoh_mode_decide(0);   /* online character select: the room's frame rate */
    if (eoh_mode_want==eoh_mode_now) return;
    if (eoh_mode_usable!=1) {
        printf("Runtime: 60 FPS switch to %d FPS not possible (see the start of this log)\n",eoh_mode_want);
        eoh_mode_want=eoh_mode_now;
        return;
    }
    if (eoh_battle_now || (eoh_reserve_fight_frame && eoh_reserve_fight_frame()>=0)) return;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC,&t0);
    for (;;) {
        if (runtime_eventflag_sleepers()>=most) break;
        clock_gettime(CLOCK_MONOTONIC,&t1);
        if ((t1.tv_sec-t0.tv_sec)*1000.0+(t1.tv_nsec-t0.tv_nsec)/1e6>20.0) {
            if (++tries<600) return;   /* next frame */
            printf("Runtime: 60 FPS switch to %d FPS given up: the drawing threads never all slept (%d of %d)\n",
                   eoh_mode_want,runtime_eventflag_sleepers(),most);
            eoh_mode_want=eoh_mode_now; tries=0;
            return;
        }
        sched_yield();
    }
    const int to=eoh_mode_want;
    const int ok=eoh_mode_apply(to==60);
    clock_gettime(CLOCK_MONOTONIC,&t1);
    if (ok) printf("Runtime: switched to %d FPS (%u ranges, %.2f ms, waited %d frames for the drawing threads)\n",to,
                   eoh_mode_count,(t1.tv_sec-t0.tv_sec)*1000.0+(t1.tv_nsec-t0.tv_nsec)/1e6,tries);
    else eoh_mode_want=eoh_mode_now;
    tries=0;
    fflush(stdout);
}
/* Online: mixed 30 / 60 FPS matches the Storm Connections way (owner, 2026-12-08): when anyone in the room plays at 30
 * FPS, a 60 FPS copy plays that room's matches at 30 and goes back to 60 when it leaves the room. Each copy tells
 * the others its setting through the port's own hello (spartanportgpu_net_hello_set, p2p_transport.cpp): format,
 * EOH_NET_VERSION, the launch frame rate, whether it can switch. Character select decides (eoh_mode_decide, polled
 * from eoh_mode_frame while eoh_mode_room_state is 1); battle loading keeps the choice for the room's matches and
 * rematches (2); the online menu, mode select and title end it (0). EOH_NET_VERSION goes up with any change that
 * makes a fight run differently from the build before, so two different builds can tell (phase 3 refuses them).
 * 2 (beta 6, 2026-12-22): fights run the same as in beta 5, but the owner wants everyone online on the safer version,
 * so version 1 no longer meets this one.
 * 3 (beta 7, 2026-12-25): fights run the same as in beta 6, but beta 6 can crash at a fight's start (its guess at the
 * sound's memory, runtime_r2.c), which would end the other player's match too (owner: yes). */
enum { EOH_HELLO_FORMAT=1, EOH_NET_VERSION=3, EOH_HELLO_SIZE=24 };
static int eoh_mode_setting=60;     /* the frame rate this copy was launched at */
static int eoh_mode_room_low;       /* hello byte 22: the lowest launch rate of this copy and the players it hears, 0 none */
static int eoh_mode_room_state;     /* 0 not in an online room, 1 deciding (character select), 2 kept for the matches */
static int eoh_mode_match;          /* this room's frame rate as decided, 0 none yet */
static int eoh_mode_test;           /* SPARTAN_EOH_FPS_SWITCH_TEST: 0 off, 1 "30", 2 "round" (they replace the online rule) */
/* Hello bytes: 0 format, 1 EOH_NET_VERSION (SPARTAN_NET_TEST_VERSION=N sends N instead, to test the refusal), 2 the
 * launch frame rate, 3 can switch to 30, 4 "Online: 60 FPS players only" is on (live: sent again while deciding).
 * Older builds send 4 bytes; the missing ones read as 0. Bytes 5-17: the live fight check's newest final fingerprint
 * (eoh_net_check): c5, fight frame (4 bytes), fingerprint (8); builds before 2026-12-14 send none. Bytes 18-21: the
 * time sync value of eoh_net_level (5a, this copy's fight frame rate, 1/16 frames as int16), also sent in the button
 * stamp; the stamp's does not arrive at a 1-frame input delay. Byte 22 (in a room): the lowest launch frame rate of this
 * copy and the players whose hello it hears itself (eoh_mode_room_low). In a four-player room the other players only
 * talk to the host until the fight, so they hear only the host's hello: without this byte a 30 FPS player made only the
 * host drop to 30 (four-mixed1, 2026-12-14: B and C stayed at 60, the live check stopped the match at frame 60). Only
 * rates heard directly go in it, so a 30 FPS player who leaves stops counting at once (no copies keeping each other at
 * 30). Older builds send no byte 22 (read as 0). */
static int32_t eoh_check_frame;     /* eoh_net_check: the fight frame of the fingerprint in the hello, 0 none */
static uint64_t eoh_check_hash;
static int eoh_level_on;            /* eoh_net_level: its value is in the hello */
static int16_t eoh_level_value; static unsigned char eoh_level_rate;
static int eoh_mode_60_only(void) { return eoh_mode_setting==60 && gpu_enabled && spartanportgpu_eoh_online_60_only(); }
/* The online version this copy says it has: EOH_NET_VERSION, or SPARTAN_NET_TEST_VERSION=N to test what another
 * version sees. It goes in the hello and in the matching ID the copy signs in with (eoh_net_match_id). */
static int eoh_net_version(void) {
    static int version=-1;
    if (version<0) { const char *e=getenv("SPARTAN_NET_TEST_VERSION"); version=e && atoi(e)>0 ? atoi(e)&255 : EOH_NET_VERSION; }
    return version;
}
static void eoh_mode_hello_send(void) {
    const int version=eoh_net_version();
    unsigned char hello[23]={EOH_HELLO_FORMAT,(unsigned char)version,(unsigned char)eoh_mode_setting,
                             (unsigned char)(eoh_mode_usable==1),(unsigned char)eoh_mode_60_only()};
    if (eoh_check_frame>0) { hello[5]=0xc5; memcpy(hello+6,&eoh_check_frame,4); memcpy(hello+10,&eoh_check_hash,8); }
    if (eoh_level_on) { hello[18]=0x5a; hello[19]=eoh_level_rate; memcpy(hello+20,&eoh_level_value,2); }
    hello[22]=(unsigned char)(eoh_mode_room_state ? eoh_mode_room_low : 0);
    spartanportgpu_net_hello_set(hello,23);
}
static void eoh_mode_hello(void) {
    eoh_mode_setting=eoh_mode_now;
    eoh_mode_hello_send();
}
/* Phase 3 (owner, 2026-12-08): a room is refused, with a notice, when the other copy has another online version (the
 * fights would not stay in step) or when "60 FPS players only" is on and one player is at 30. Refusing drops the game's
 * traffic from the other copy (spartanportgpu_net_refuse), so the game ends the room as a lost connection on both
 * sides; leaving the room lets traffic through again. */
static int eoh_mode_refused;
static void eoh_mode_refuse_wait(const char *why, const char *title, const char *detail, const char *wait) {
    if (eoh_mode_refused) return;
    eoh_mode_refused=1;
    spartanportgpu_net_refuse(1);
    printf("Online FPS: this room is refused: %s\n",why);
    fflush(stdout);
    /* The game only gives up on the room after its own time-out (about 40 s at character select, its 40 s watchdog
     * on the other player's data; ending the signaling connection at once did not shorten it, rb-run64), so the
     * notice says so and stays until the time-out box shows (eoh_mode_scene) or the room ends. */
    if (gpu_enabled) {
        char text[400];
        snprintf(text,sizeof text,"%s %s",detail,wait);
        spartanportgpu_notice_for("ONLINE",title,text,60);
    }
}
static void eoh_mode_refuse(const char *why, const char *title, const char *detail) {
    eoh_mode_refuse_wait(why,title,detail,"The game goes back to the menu in about 40 seconds.");
}
#ifdef SPARTAN_ONLINE_BUILD
/* The online libraries' messages for the player (server offline, this version no longer accepted, matchmaking
 * full): shown on screen long enough to be read past the start-up logos (spartanportnet_set_notice_hook). */
static char eoh_net_off_title[64], eoh_net_off_text[400];
static volatile int eoh_net_off;    /* online stopped at start-up: the message comes back at the online menu */
static void eoh_net_notice(const char *title, const char *detail) {
    spartanportgpu_notice_for("ONLINE",title,detail,!strcmp(title,"Back online") ? 6 : 20);
    if (!strcmp(title,"Online play is off") && !eoh_net_off) {
        snprintf(eoh_net_off_title,sizeof eoh_net_off_title,"%s",title);
        snprintf(eoh_net_off_text,sizeof eoh_net_off_text,"%s",detail);
        eoh_net_off=1;
    }
}
#endif
static void eoh_mode_decide(int final) {
    unsigned char heard[4][EOH_HELLO_SIZE];
    int peers=0;
    eoh_mode_hello_send();
    const int n=spartanportgpu_net_hello_heard(3000,&heard[0][0],EOH_HELLO_SIZE,4,&peers);
    int rate=eoh_mode_setting, lowest=0, other_version=0, stuck=0, other_60_only=0, direct=0;
    for (int i=0;i<n;++i) {
        if (heard[i][0]!=EOH_HELLO_FORMAT) { other_version=-1; continue; }
        if (heard[i][1]!=EOH_NET_VERSION) other_version=heard[i][1];
        if (heard[i][4]) other_60_only=1;
        if (heard[i][2]==30 || heard[i][2]==60) {
            if (!direct || heard[i][2]<direct) direct=heard[i][2];
            if (heard[i][2]==60 && !heard[i][3]) stuck=1;   /* a 60 FPS copy that cannot drop to 30 */
        }
    }
    lowest=direct;
    /* byte 22: what the players this copy hears hear themselves (a four-player room's host); only a rate under this copy's
     * own counts, else a 30 FPS copy reads its own rate back from the host as another player's */
    for (int i=0;i<n;++i)
        if (heard[i][0]==EOH_HELLO_FORMAT && heard[i][22]==30 && eoh_mode_setting>30 && (!lowest || heard[i][22]<lowest))
            lowest=heard[i][22];
    const int relayed=lowest && lowest!=direct;   /* the lowest rate is a player this copy does not hear itself */
    const int room_low=direct && direct<eoh_mode_setting ? direct : eoh_mode_setting;
    if (room_low!=eoh_mode_room_low) { eoh_mode_room_low=room_low; eoh_mode_hello_send(); }
    if (eoh_mode_refused) return;
    if (other_version) {
        static char why[96];
        snprintf(why,sizeof why,"the other player has online version %d, this copy %d",other_version,EOH_NET_VERSION);
        eoh_mode_refuse(why,"Different port version",
                        "The other player has another version of the PC port, so this room cannot be played. "
                        "Both players need the newest version.");
        return;
    }
    if (lowest==30 && eoh_mode_60_only()) {
        eoh_mode_refuse(relayed ? "a player in this room is at 30 FPS and \"60 FPS players only\" is on"
                                : "the other player is at 30 FPS and \"60 FPS players only\" is on",
                        "Leaving this room",relayed ? "A player in this room plays at 30 FPS, and you chose \"60 FPS "
                        "players only\" in the port's menu (F1, then Game)." : "The other player plays at 30 FPS, and you chose "
                        "\"60 FPS players only\" in the port's menu (F1, then Game).");
        return;
    }
    if (other_60_only && eoh_mode_setting==30) {
        eoh_mode_refuse("the other player only plays against 60 FPS players",
                        "Leaving this room","The other player only plays against 60 FPS players, and you play "
                        "at 30 FPS.");
        return;
    }
    if (lowest && lowest<rate) rate=lowest;
    /* Once this room dropped to 30 it stays there until the players leave it ("a 60 FPS player drops to 30 for that
     * room"): a copy counts only players whose game traffic came in the last 3 s, and in a four-player room's
     * character select that list shrank for a moment (four-mixed2: the host went 30 -> 60 -> 30); at the final decision
     * such a moment would leave one copy at 60. */
    if (eoh_mode_match && eoh_mode_match<rate) rate=eoh_mode_match;
    if (n && rate!=eoh_mode_match) {
        eoh_mode_match=rate;
        if (relayed) printf("Online FPS: a player in this room is set to %d FPS (heard through the other player%s, %d FPS): %s\n",
                            lowest,n>1 ? "s" : "",direct,
                            rate==eoh_mode_now ? "nothing to switch" : rate==30 ? "switching to 30 FPS for this room's matches"
                                                                     : "switching back to 60 FPS");
        else printf("Online FPS: the other player%s set to %d FPS: %s\n",n>1 ? "s are" : " is",lowest,
                    rate==eoh_mode_now ? "nothing to switch" : rate==30 ? "switching to 30 FPS for this room's matches"
                                                             : "switching back to 60 FPS");
        if (rate!=eoh_mode_now) {
            if (rate==30 && eoh_mode_usable!=1) printf("Online FPS: this copy cannot switch to 30 FPS: the match will not stay in step\n");
            else {
                eoh_mode_want=rate;
                if (rate==30 && gpu_enabled)
                    spartanportgpu_notice("ONLINE","Matches at 30 FPS",relayed ? "A player in this room plays at 30 "
                                          "FPS, so this room's matches run at 30 FPS. You are back at 60 when you leave."
                                          : "The other player plays at 30 FPS, so "
                                          "this room's matches run at 30 FPS. You are back at 60 when you leave.");
            }
        }
    }
    if (final) {
        if (!n) printf("Online FPS: %s: this copy plays the match at %d FPS%s\n",
                       peers ? "no hello from the other player (an older port?)" : "no other player heard",
                       eoh_mode_now,peers && eoh_mode_now==60 ? "; a 30 FPS player would not stay in step" : "");
        else printf("Online FPS: this match runs at %d FPS (this copy set to %d, %s %d)%s\n",eoh_mode_want,
                    eoh_mode_setting,relayed ? "the room's lowest, heard through the others," : n>1 ? "the other players' lowest"
                    : "the other player",lowest,
                    other_version ? " - the other player has a different online version: the match may not stay in step" : "");
        if (stuck && rate==30)
            printf("Online FPS: the other player is at 60 FPS and cannot switch to 30: the match will not stay in step\n");
        fflush(stdout);
    }
    fflush(stdout);
}
static void eoh_mode_leave_room(void) {
    eoh_mode_room_state=0; eoh_mode_match=0; eoh_mode_room_low=0;
    eoh_mode_hello_send();   /* byte 22 goes back to 0 */
    if (eoh_mode_refused) {
        eoh_mode_refused=0;
        spartanportgpu_net_refuse(0);
        if (gpu_enabled) spartanportgpu_notice_clear();
        printf("Online FPS: left the refused room: the other players' traffic goes through again\n");
        fflush(stdout);
    }
    if (eoh_mode_now!=eoh_mode_setting || eoh_mode_want!=eoh_mode_setting) {
        printf("Online FPS: left the room: back to %d FPS\n",eoh_mode_setting);
        fflush(stdout);
        eoh_mode_want=eoh_mode_setting;
    }
}
/* Scene hooks: the online rule above, or the tests SPARTAN_EOH_FPS_SWITCH_TEST=30 (drop to 30 FPS at the online menu)
 * and =round (30 at the mode select, back to 60 at the online menu). */
static void eoh_mode_scene(const char *name) {
#ifdef SPARTAN_ONLINE_BUILD
    /* the start-up message is easy to miss behind the logos: say it again at the game's own online check, which runs
     * after the logos and whenever the player picks Network; with online off the game then shows its "offline or not
     * signed in to PlayStation Network" box and never opens its online menu (reject2, 2026-12-15) */
    if (eoh_net_off && gpu_enabled && !strcmp(name,"ccSceneNetOnlineCheck"))
        spartanportgpu_notice_for("ONLINE",eoh_net_off_title,eoh_net_off_text,15);
#endif
    if (eoh_mode_refused && gpu_enabled && !strcmp(name,"ccSceneNetworkDisconnectDetection"))
        spartanportgpu_notice_clear();   /* the game's own "timed out" box takes over from the refusal notice */
    static int read;
    if (!read) {
        read=1;
        const char *e=getenv("SPARTAN_EOH_FPS_SWITCH_TEST");
        eoh_mode_test=!e ? 0 : !strcmp(e,"30") ? 1 : !strcmp(e,"round") ? 2 : 0;
        if (eoh_mode_test) printf("Runtime: 60 FPS switch test %s (SPARTAN_EOH_FPS_SWITCH_TEST)\n",e);
    }
    if (eoh_mode_test) {
        if (eoh_mode_usable!=1) return;
        if (eoh_mode_test==1 && !strcmp(name,"ccSceneNetworkMenu")) eoh_mode_want=30;
        if (eoh_mode_test==2 && !strcmp(name,"ccSceneModeSelect") && eoh_mode_now==60) eoh_mode_want=30;
        if (eoh_mode_test==2 && !strcmp(name,"ccSceneNetworkMenu")) eoh_mode_want=60;
        return;
    }
    if (!strcmp(name,"ccSceneNetworkPlayerBattleRoot")) {
        if (eoh_mode_refused) { eoh_mode_refused=0; spartanportgpu_net_refuse(0); }   /* a new room: start open */
        eoh_mode_room_state=1; eoh_mode_match=0; eoh_mode_room_low=0; return;
    }
    if (!eoh_mode_room_state) return;
    if (!strcmp(name,"ccSceneBattleSelect") || !strcmp(name,"ccSceneNetworkBattleSelectChar") ||
        !strcmp(name,"ccSceneNetworkBattleSelectStage")) eoh_mode_room_state=1;
    else if (!strcmp(name,"ccSceneBattleLoading") && eoh_mode_room_state==1) { eoh_mode_decide(1); eoh_mode_room_state=2; }
    else if (!strcmp(name,"ccSceneNetworkMenu") || !strcmp(name,"ccSceneModeSelect") || !strcmp(name,"ccSceneTitle"))
        eoh_mode_leave_room();
}
/* Leaving a room ends ccSceneNetworkPlayerBattleRoot (the online menu under it never starts again): back to the launch
 * rate. Called from eoh_scene_end. */
static void eoh_mode_scene_end(const char *name) {
    if (!eoh_mode_test && eoh_mode_room_state && !strcmp(name,"ccSceneNetworkPlayerBattleRoot")) eoh_mode_leave_room();
    /* SPARTAN_NET_TEST_TROUBLE=drop: the cable goes back in once the battle is over, so the next room can be played */
    if (!strcmp(name,"ccSceneNetworkPlayerBattleRoot")) spartanportgpu_net_test_cut(0);
}
static void eoh_frame_interval(unsigned char *image, uint64_t size) {
    const char *e=getenv("SPARTAN_EOH_FRAME_INTERVAL");
    const int forced=e && *e;
    const int on=forced ? atoi(e)==1 : spartanportgpu_eoh_60fps()!=0;
    enum { CAVE=0x1e1bb00, SLOW_STORE=0x337376, SLOW_DONE=0x3373c5, HALF=0x1e1bb20, ACTION_STUB=0x1e1bb28,
           ACTION_ADD=0x4f1e4c, ANIM_STEP=0x9716a8, COUNT_UP=0x8de7c0, STATE_INC=0xe611d0,
           INT_ADD=0x4f1e21, MACHINE_INC=0x881a4e,
           CAMERA_STEP=0x31f872, INTRO_WAIT=0x877142, GIMMICK_CALL=0xfe2740 };
    EohPatch p[]={
        {0xca780e,6,{0x8b,0x88,0xd8,0,0,0},{0xb9,1,0,0,0,0x90}}, /* mov ecx,[rax+0xd8] -> mov ecx,1 */
        /* The vsync thread's counter (FUN_00ca77b0, ebx): "if (n >= interval) skip; if (++n == interval) { wake the main
         * loop; n = 0; }". At 30 FPS it can hold 1 when an online room switches the mode back to 60 (eoh_mode_apply):
         * then 1 >= 1 skipped for ever, the main loop never woke and the game froze (rb-run56, 2026-12-08). jae to the
         * wake instead: a counter left at or past the interval wakes the loop once and restarts. A 60 FPS launch never
         * gets there (n is 0 at every check). */
        {0xca7816,2,{0x73,0x1c},{0x73,0x06}},
        /* Title screen idle countdown to the attract video (ccUiTitle +0x78, set by FUN_0084ffe0 to the
         * FPS byte times 20, counted down by one per update at 0x850014): the title updates on every
         * frame at 60 FPS, so the video started after 10 s instead of 20. imul $20 -> imul $40. */
        {0x84fff1,3,{0x6b,0xc0,0x14},{0x6b,0xc0,0x28}},
        {0xcb863a,6,{0x8b,0x80,0xd8,0,0,0},{0xb8,1,0,0,0,0x90}}, /* mov eax,[rax+0xd8] -> mov eax,1 */
        {0xcb866a,6,{0x8b,0x80,0xd8,0,0,0},{0xb8,1,0,0,0,0x90}},
        {0xcb869a,6,{0x8b,0x80,0xd8,0,0,0},{0xb8,1,0,0,0,0x90}},
        /* mov dword [reg+0x128], 1.0 -> 0.5 (the time scale) */
        {0x3372ca,10,{0xc7,0x80,0x28,1,0,0,0,0,0x80,0x3f},{0xc7,0x80,0x28,1,0,0,0,0,0,0x3f}},
        {0x337336,10,{0xc7,0x80,0x28,1,0,0,0,0,0x80,0x3f},{0xc7,0x80,0x28,1,0,0,0,0,0,0x3f}},
        {0x3373b4,10,{0xc7,0x80,0x28,1,0,0,0,0,0x80,0x3f},{0xc7,0x80,0x28,1,0,0,0,0,0,0x3f}},
        {0x8c62ef,10,{0xc7,0x80,0x28,1,0,0,0,0,0x80,0x3f},{0xc7,0x80,0x28,1,0,0,0,0,0,0x3f}},
        {0x925cdd,10,{0xc7,0x83,0x28,1,0,0,0,0,0x80,0x3f},{0xc7,0x83,0x28,1,0,0,0,0,0,0x3f}},
        {0x874d55,11,{0x41,0xc7,0x87,0x28,1,0,0,0,0,0x80,0x3f},{0x41,0xc7,0x87,0x28,1,0,0,0,0,0,0x3f}},
        {0x2d8ffe,11,{0x41,0xc7,0x86,0x28,1,0,0,0,0,0x80,0x3f},{0x41,0xc7,0x86,0x28,1,0,0,0,0,0,0x3f}},
        {0x249f45,11,{0x41,0xc7,0x87,0x28,1,0,0,0,0,0x80,0x3f},{0x41,0xc7,0x87,0x28,1,0,0,0,0,0,0x3f}},
        /* the 1.0 constants of the two "time scale back to normal" checks (vucomiss) */
        {0x15389e8,4,{0,0,0x80,0x3f},{0,0,0,0x3f}},
        {0x15e5cac,4,{0,0,0x80,0x3f},{0,0,0,0x3f}},
        /* The Dramatic Finish signal over the stage spot (ccUiBattleSituationFinish, update FUN_002541d0)
         * steps its pop-in, pulse and fade-in by a fixed amount per update, and it updates on every
         * frame: at 60 FPS the pulse took 516 ms each way instead of 1033 (log 2026-11-29, owner: it
         * "blinks"). Its four step constants (each read only there) are halved: pulse -/+0.005,
         * pop-in -0.3, alpha +0.1. */
        {0x1539544,4,{0x0a,0xd7,0xa3,0xbb},{0x0a,0xd7,0x23,0xbb}},
        {0x1539548,4,{0x0a,0xd7,0xa3,0x3b},{0x0a,0xd7,0x23,0x3b}},
        {0x1539550,4,{0x9a,0x99,0x99,0xbe},{0x9a,0x99,0x19,0xbe}},
        {0x1539564,4,{0xcd,0xcc,0xcc,0x3d},{0xcd,0xcc,0x4c,0x3d}},
        /* stub in the zero padding after the code: halve a positive normal float in eax, store it */
        {CAVE,27,{0},{0x85,0xc0,                    /* test eax,eax */
                      0x74,0x0c,                    /* jz store */
                      0x3d,0,0,0x80,0,              /* cmp eax,0x800000 */
                      0x72,0x05,                    /* jb store (tiny or negative) */
                      0x2d,0,0,0x80,0,              /* sub eax,0x800000: exponent - 1 */
                      0x89,0x81,0x28,1,0,0,         /* store: mov [rcx+0x128],eax */
                      0xe9,0,0,0,0}},               /* jmp SLOW_DONE */
        /* mov [rcx+0x128],eax; jmp SLOW_DONE -> jmp CAVE */
        {SLOW_STORE,8,{0x89,0x81,0x28,1,0,0,0xeb,0x47},{0xe9,0,0,0,0,0x90,0x90,0x90}},
        /* Action frames (intros, Dual Heat Attacks, Dual Combos): the action controller update
         * FUN_004f1df0 adds the character's own speed (vtable +0xb0, not the battle time scale) to
         * the action frame accumulator at +0x4d54 every frame; it adds half of it now. */
        {HALF,4,{0},{0,0,0,0x3f}},
        {ACTION_STUB,21,{0},{0xc5,0xfa,0x59,0x05,0,0,0,0,          /* vmulss xmm0,xmm0,[rip+HALF] */
                             0xc5,0xfa,0x58,0x83,0x54,0x4d,0,0,    /* vaddss xmm0,xmm0,[rbx+0x4d54] */
                             0xe9,0,0,0,0}},                       /* jmp ACTION_ADD+8 */
        {ACTION_ADD,8,{0xc5,0xfa,0x58,0x83,0x54,0x4d,0,0},{0xe9,0,0,0,0,0x90,0x90,0x90}},
        /* UI animations (ccUiAnm update FUN_00971550) advance by a step per call: 3000 / the game's
         * FPS byte (config +0x902, 30) on the fixed clock (+0xd4 != 0), or that times the battle time
         * scale (FUN_00925990) on the time-scaled clock (+0xd4 == 0). At 60 FPS the fixed clock ran
         * twice as fast; the time-scaled one is already right outside half-rate tasks, because the
         * time scale is halved. The step is multiplied by a factor/256 picked by clock and by
         * EOH_INSIDE (a half-rate task, called every second frame, needs twice the step):
         *   fixed: ui_speed/2, inside ui_speed;  time-scaled: ui_speed, inside 2*ui_speed.
         * EOH_UI_COUNTS counts the steps in that order (fixed, fixed inside, time-scaled,
         * time-scaled inside) and EOH_UI_LAST keeps the last raw step, for SPARTAN_WATCH.
         * Measured at boot and title (2026-11-09): only fixed-clock steps of 100, two animations.
         * SPARTAN_EOH_UI_SPEED (default 1: the original pace) speeds these animations up. */
        {EOH_ANIM_STUB,67,{0},{0x89,0x05,0,0,0,0,                  /* mov [rip+LAST],eax */
                               0x31,0xc9,                          /* xor ecx,ecx */
                               0x83,0xbb,0xd4,0,0,0,0,             /* cmp dword [rbx+0xd4],0 */
                               0x75,0x03,                          /* jne fixed */
                               0x83,0xc9,0x02,                     /* or ecx,2: time-scaled clock */
                               0x80,0x3d,0,0,0,0,0,                /* fixed: cmp byte [rip+INSIDE],0 */
                               0x74,0x03,                          /* je outside */
                               0x83,0xc9,0x01,                     /* or ecx,1: inside a half-rate task */
                               0x4c,0x8d,0x1d,0,0,0,0,             /* outside: lea r11,[rip+COUNTS] */
                               0x41,0xff,0x04,0x8b,                /* inc dword [r11+rcx*4] */
                               0x41,0x0f,0xaf,0x44,0x8b,0x10,      /* imul eax,[r11+rcx*4+16] (factor) */
                               0xc1,0xe8,0x08,                     /* shr eax,8 */
                               0x41,0x89,0xc7,                     /* mov r15d,eax */
                               0x48,0x8b,0xbb,0xf0,0,0,0,          /* mov rdi,[rbx+0xf0] */
                               0xe9,0,0,0,0}},                     /* jmp ANIM_STEP+10 */
        {EOH_UI_FACTORS,16,{0},{0}},
        {ANIM_STEP,10,{0x41,0x89,0xc7,0x48,0x8b,0xbb,0xf0,0,0,0},{0xe9,0,0,0,0,0x90,0x90,0x90,0x90,0x90}},
        /* Counters that advance once per frame, now on every second frame (EOH_PARITY == 0), or on
         * every call inside a half-rate task (EOH_INSIDE != 0), which already runs every second
         * frame. The once-per-frame task "LocalCountUp" (0x8de7c0) flips EOH_PARITY. */
        {EOH_COUNT_STUB,14,{0},{0xff,0x87,0xa4,0x26,0,0,           /* inc dword [rdi+0x26a4] */
                                0x80,0x35,0,0,0,0,1,              /* xor byte [rip+PARITY],1 */
                                0xc3}},
        {COUNT_UP,7,{0xff,0x87,0xa4,0x26,0,0,0xc3},{0xe9,0,0,0,0,0x90,0x90}},
        /* State machines (FUN_00e61120, 253 users: demo scenes such as fight intros and Dual Heat
         * Attacks, menus, ...) count the frames spent in a state at +0x5c. */
        {EOH_STATE_STUB,30,{0},{0x80,0x3d,0,0,0,0,0,               /* cmp byte [rip+INSIDE],0 */
                                0x75,0x09,                        /* jne count */
                                0x80,0x3d,0,0,0,0,0,              /* cmp byte [rip+PARITY],0 */
                                0x75,0x03,                        /* jne skip */
                                0xff,0x43,0x5c,                   /* count: inc dword [rbx+0x5c] */
                                0x4c,0x8d,0x73,0x50,              /* skip: lea r14,[rbx+0x50] */
                                0xe9,0,0,0,0}},                   /* jmp STATE_INC+7 */
        {STATE_INC,7,{0xff,0x43,0x5c,0x4c,0x8d,0x73,0x50},{0xe9,0,0,0,0,0x90,0x90}},
        /* The action controller's whole-frame counter (+0x4ce8 += step +0x4cf0, FUN_004f1df0): a
         * fight intro lasts until the intro action 0x11c ends (FUN_00876ff0). */
        {EOH_INT_STUB,29,{0},{0x80,0x3d,0,0,0,0,0,                 /* cmp byte [rip+INSIDE],0 */
                              0x75,0x09,                          /* jne add */
                              0x80,0x3d,0,0,0,0,0,                /* cmp byte [rip+PARITY],0 */
                              0x75,0x06,                          /* jne back */
                              0x03,0x83,0xf0,0x4c,0,0,            /* add: add eax,[rbx+0x4cf0] */
                              0xe9,0,0,0,0}},                     /* back: jmp INT_ADD+6 */
        {INT_ADD,6,{0x03,0x83,0xf0,0x4c,0,0},{0xe9,0,0,0,0,0x90}},
        /* The other state machine (FUN_00881xxx, 98 users, all battle code: characters, team moves,
         * stage objects): its update FUN_00881a40 counts the frames spent in a state at +0x68 when no
         * state change is pending. The Dual Combo cut-in (FUN_004db2c0) lasts its voice line's length
         * in 30 FPS frames (ms * 30 / 1000, at least 10, kept at +0x17c), checked against that count
         * (FUN_004dc510); its exit FUN_004db670 stops the line (FUN_008feb80), so at 60 FPS the line
         * was cut half way. */
        {EOH_MACHINE_STUB,30,{0},{0x85,0xc0,                     /* test eax,eax (state changed?) */
                                  0x75,0x15,                     /* jne back */
                                  0x80,0x3d,0,0,0,0,0,           /* cmp byte [rip+INSIDE],0 */
                                  0x75,0x09,                     /* jne count */
                                  0x80,0x3d,0,0,0,0,0,           /* cmp byte [rip+PARITY],0 */
                                  0x75,0x03,                     /* jne back */
                                  0xff,0x43,0x68,                /* count: inc dword [rbx+0x68] */
                                  0xe9,0,0,0,0}},                /* back: jmp MACHINE_INC+7 */
        /* test eax,eax / jne +3 / inc dword [rbx+0x68] -> jmp EOH_MACHINE_STUB */
        {MACHINE_INC,7,{0x85,0xc0,0x75,0x03,0xff,0x43,0x68},{0xe9,0,0,0,0,0x90,0x90}},
        /* The menu guide character's frame limits: see eoh_ui_steps_60fps. */
        /* Stage flyover camera (ccBattleBeginDemo, FUN_0031f7f0, called by the fight intro and the
         * mass battle intro): advances its clip by 3000/30.0 = 100 per call. Half that per call now,
         * unless it runs inside a half-rate task. */
        {EOH_CAMERA_STUB,23,{0},{0xc5,0xfa,0x2c,0xf0,              /* vcvttss2si esi,xmm0 */
                                 0x80,0x3d,0,0,0,0,0,              /* cmp byte [rip+INSIDE],0 */
                                 0x75,0x02,                        /* jne step */
                                 0xd1,0xee,                        /* shr esi,1 */
                                 0xff,0x50,0x38,                   /* step: call [rax+0x38] */
                                 0xe9,0,0,0,0}},                   /* jmp CAMERA_STEP+7 */
        {CAMERA_STEP,7,{0xc5,0xfa,0x2c,0xf0,0xff,0x50,0x38},{0xe9,0,0,0,0,0x90,0x90}},
        /* The fight intro's fade wait (FUN_00877110: +0x160 frames, counted down per call). */
        {EOH_INTRO_WAIT_STUB,34,{0},{0x8d,0x48,0xff,               /* lea ecx,[rax-1] */
                                     0x80,0x3d,0,0,0,0,0,          /* cmp byte [rip+INSIDE],0 */
                                     0x75,0x0b,                    /* jne store */
                                     0x80,0x3d,0,0,0,0,0,          /* cmp byte [rip+PARITY],0 */
                                     0x74,0x02,                    /* je store */
                                     0x89,0xc1,                    /* mov ecx,eax: not this frame */
                                     0x89,0x8b,0x60,1,0,0,         /* store: mov [rbx+0x160],ecx */
                                     0xe9,0,0,0,0}},               /* jmp INTRO_WAIT+9 */
        {INTRO_WAIT,9,{0x8d,0x48,0xff,0x89,0x8b,0x60,1,0,0},{0xe9,0,0,0,0,0x90,0x90,0x90,0x90}},
        /* Stage hazards (gimmicks): FUN_003459e0 gives every hazard a task "ccGimmick::ccBase::Ctrl"
         * that calls its virtual Ctrl (vtable +0x48, kept as 0x49) through the caller at 0xfe2740,
         * which only the four gimmick tasks use. Ctrl counts frames everywhere (spawn intervals
         * +0x640 FUN_0037a370, the dinosaur's action timer +0x1900 FUN_00371240, animation step
         * 3000/30.0 FUN_003444d0, the healing point's lifetime +0x684 FUN_0037ff90), so it runs on
         * every second game frame (EOH_PARITY == 0) with EOH_INSIDE raised. By parity, not by a
         * per-call counter: the caller runs once per hazard. The collision tasks and Draw (other
         * functions at +0x10) run every frame. */
        {EOH_GIMMICK_STUB,54,{0},{0x48,0x83,0x7f,0x10,0x49,        /* cmp qword [rdi+0x10],0x49 */
                                  0x75,0x24,                       /* jne body (not Ctrl) */
                                  0x80,0x3d,0,0,0,0,0,             /* cmp byte [rip+PARITY],0 */
                                  0x74,0x01,                       /* je run */
                                  0xc3,                            /* ret: skipped this frame */
                                  0xfe,0x05,0,0,0,0,               /* run: inc byte [rip+INSIDE] */
                                  0x48,0x83,0xec,0x08,             /* sub rsp,8 */
                                  0xe8,0x0b,0,0,0,                 /* call body */
                                  0x48,0x83,0xc4,0x08,             /* add rsp,8 */
                                  0xfe,0x0d,0,0,0,0,               /* dec byte [rip+INSIDE] */
                                  0xc3,                            /* ret */
                                  0x55,0x48,0x89,0xe5,0x53,0x50,   /* body: push rbp; mov rbp,rsp; push rbx; push rax */
                                  0xe9,0,0,0,0}},                  /* jmp GIMMICK_CALL+6 */
        /* push rbp; mov rbp,rsp; push rbx; push rax -> jmp EOH_GIMMICK_STUB */
        {GIMMICK_CALL,6,{0x55,0x48,0x89,0xe5,0x53,0x50},{0xe9,0,0,0,0,0x90}},
    };
    const size_t count=sizeof(p)/sizeof(*p);
#define TO(at) eoh_patch_to(p,count,(at))
    eoh_put_rel32(TO(CAVE)+23,CAVE+27,SLOW_DONE);
    eoh_put_rel32(TO(SLOW_STORE)+1,SLOW_STORE+5,CAVE);
    eoh_put_rel32(TO(ACTION_STUB)+4,ACTION_STUB+8,HALF);
    eoh_put_rel32(TO(ACTION_STUB)+17,ACTION_STUB+21,ACTION_ADD+8);
    eoh_put_rel32(TO(ACTION_ADD)+1,ACTION_ADD+5,ACTION_STUB);
    const char *ui=getenv("SPARTAN_EOH_UI_SPEED");
    double ui_speed=ui && *ui ? atof(ui) : 1.0;
    if (!(ui_speed>=0.25 && ui_speed<=4.0)) {
        printf("Runtime: SPARTAN_EOH_UI_SPEED=%s ignored (use 0.25 to 4)\n",ui);
        ui_speed=1.0;
    }
    const int32_t ui_factor[4]={(int32_t)(ui_speed*128+0.5),(int32_t)(ui_speed*256+0.5),
                                (int32_t)(ui_speed*256+0.5),(int32_t)(ui_speed*512+0.5)};
    memcpy(TO(EOH_UI_FACTORS),ui_factor,sizeof(ui_factor));
    eoh_put_rel32(TO(EOH_ANIM_STUB)+2,EOH_ANIM_STUB+6,EOH_UI_LAST);
    eoh_put_rel32(TO(EOH_ANIM_STUB)+22,EOH_ANIM_STUB+27,EOH_INSIDE);
    eoh_put_rel32(TO(EOH_ANIM_STUB)+35,EOH_ANIM_STUB+39,EOH_UI_COUNTS);
    eoh_put_rel32(TO(EOH_ANIM_STUB)+63,EOH_ANIM_STUB+67,ANIM_STEP+10);
    eoh_put_rel32(TO(ANIM_STEP)+1,ANIM_STEP+5,EOH_ANIM_STUB);
    eoh_put_rel32(TO(EOH_COUNT_STUB)+8,EOH_COUNT_STUB+13,EOH_PARITY);
    eoh_put_rel32(TO(COUNT_UP)+1,COUNT_UP+5,EOH_COUNT_STUB);
    eoh_put_rel32(TO(EOH_STATE_STUB)+2,EOH_STATE_STUB+7,EOH_INSIDE);
    eoh_put_rel32(TO(EOH_STATE_STUB)+11,EOH_STATE_STUB+16,EOH_PARITY);
    eoh_put_rel32(TO(EOH_STATE_STUB)+26,EOH_STATE_STUB+30,STATE_INC+7);
    eoh_put_rel32(TO(STATE_INC)+1,STATE_INC+5,EOH_STATE_STUB);
    eoh_put_rel32(TO(EOH_INT_STUB)+2,EOH_INT_STUB+7,EOH_INSIDE);
    eoh_put_rel32(TO(EOH_INT_STUB)+11,EOH_INT_STUB+16,EOH_PARITY);
    eoh_put_rel32(TO(EOH_INT_STUB)+25,EOH_INT_STUB+29,INT_ADD+6);
    eoh_put_rel32(TO(INT_ADD)+1,INT_ADD+5,EOH_INT_STUB);
    /* The step +0x4cf0 is 3000 / 30 * the battle time scale (set every frame at 0x887293), so at
     * 60 FPS it is already 50 and adding it on every frame keeps the 30 FPS pace. Adding it only on
     * every second frame (as this stub did from 2026-11-09, never checked in game) ran every
     * action's whole-frame counter at half speed: the 2026-11-25 audit measured about 1490 per
     * second at 60 FPS against 2980 at 30 for ~80 actions, which made dashes 30% longer (they
     * end on this counter) and cut fight intros short (Narancia's title card). The jne to "back"
     * becomes two nops: the step is added on every call. SPARTAN_EOH_ACTION_COUNT_HALF=1 brings
     * the old every-second-frame add back for comparisons. */
    {
        const char *h=getenv("SPARTAN_EOH_ACTION_COUNT_HALF");
        if (!(h && !strcmp(h,"1"))) { TO(EOH_INT_STUB)[16]=0x90; TO(EOH_INT_STUB)[17]=0x90; }
        else puts("Runtime: TEST: action frame counters advance on every second frame (SPARTAN_EOH_ACTION_COUNT_HALF=1)");
    }
    eoh_put_rel32(TO(EOH_MACHINE_STUB)+6,EOH_MACHINE_STUB+11,EOH_INSIDE);
    eoh_put_rel32(TO(EOH_MACHINE_STUB)+15,EOH_MACHINE_STUB+20,EOH_PARITY);
    eoh_put_rel32(TO(EOH_MACHINE_STUB)+26,EOH_MACHINE_STUB+30,MACHINE_INC+7);
    eoh_put_rel32(TO(MACHINE_INC)+1,MACHINE_INC+5,EOH_MACHINE_STUB);
    eoh_put_rel32(TO(EOH_CAMERA_STUB)+6,EOH_CAMERA_STUB+11,EOH_INSIDE);
    eoh_put_rel32(TO(EOH_CAMERA_STUB)+19,EOH_CAMERA_STUB+23,CAMERA_STEP+7);
    eoh_put_rel32(TO(CAMERA_STEP)+1,CAMERA_STEP+5,EOH_CAMERA_STUB);
    eoh_put_rel32(TO(EOH_INTRO_WAIT_STUB)+5,EOH_INTRO_WAIT_STUB+10,EOH_INSIDE);
    eoh_put_rel32(TO(EOH_INTRO_WAIT_STUB)+14,EOH_INTRO_WAIT_STUB+19,EOH_PARITY);
    eoh_put_rel32(TO(EOH_INTRO_WAIT_STUB)+30,EOH_INTRO_WAIT_STUB+34,INTRO_WAIT+9);
    eoh_put_rel32(TO(INTRO_WAIT)+1,INTRO_WAIT+5,EOH_INTRO_WAIT_STUB);
    eoh_put_rel32(TO(EOH_GIMMICK_STUB)+9,EOH_GIMMICK_STUB+14,EOH_PARITY);
    eoh_put_rel32(TO(EOH_GIMMICK_STUB)+19,EOH_GIMMICK_STUB+23,EOH_INSIDE);
    eoh_put_rel32(TO(EOH_GIMMICK_STUB)+38,EOH_GIMMICK_STUB+42,EOH_INSIDE);
    eoh_put_rel32(TO(EOH_GIMMICK_STUB)+50,EOH_GIMMICK_STUB+54,GIMMICK_CALL+6);
    eoh_put_rel32(TO(GIMMICK_CALL)+1,GIMMICK_CALL+5,EOH_GIMMICK_STUB);
#undef TO
    for (size_t i=0;i<count;++i)
        if (p[i].at+p[i].length>size || memcmp(image+p[i].at,p[i].from,p[i].length)) {
            if (on) printf("Runtime: 60 FPS mode ignored: unexpected code at 0x%" PRIx64 " (not the EU 1.00 eboot?)\n",p[i].at);
            return;
        }
    spartanportgpu_eoh_60fps_status(on,forced);
    if (!on) {
        printf("Runtime: Eyes of Heaven at 30 FPS (%s)\n",forced ? "SPARTAN_EOH_FRAME_INTERVAL" : "menu setting off");
        return;
    }
    /* SPARTAN_EOH_HAZARDS_EVERY_FRAME=1 leaves the gimmick task caller alone for this launch (stage
     * hazards and AI navigation objects then update every frame, twice the original rate), to compare. */
    const char *hazards=getenv("SPARTAN_EOH_HAZARDS_EVERY_FRAME");
    const int hazards_every_frame=hazards && atoi(hazards)==1;
    eoh_mode_watch(size,1,NULL);   /* everything below is the 60 FPS mode: recorded for switching (eoh_mode_apply) */
    for (size_t i=0;i<count;++i) {
        if (hazards_every_frame && p[i].at==GIMMICK_CALL) continue;
        unsigned char *page=(unsigned char *)((uintptr_t)(image+p[i].at) & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        memcpy(image+p[i].at,p[i].to,p[i].length);
        protect(page,0x2000,1|4);
    }
    /* The cave page holds EOH_PARITY (written every frame) and the half-rate counters. */
    protect((unsigned char *)((uintptr_t)(image+CAVE) & ~(uintptr_t)0xfff),0x1000,1|2|4);
    eoh_60fps_active=1;
    runtime_r2_vblanks=1;   /* the reads above use 1: rollback fights count one refresh per frame too (runtime_r2.c, frame_wait) */
    printf("Runtime: Eyes of Heaven at 60 FPS with the battle time scale halved (%s)\n",forced ? "SPARTAN_EOH_FRAME_INTERVAL=1" : "menu setting");
    printf("Runtime: UI animations at %.2fx the original pace (SPARTAN_EOH_UI_SPEED)\n",ui_speed);
    printf("Runtime: stage hazards update %s\n",hazards_every_frame ? "every frame (SPARTAN_EOH_HAZARDS_EVERY_FRAME)" : "every second frame");
    eoh_half_clock(image);
    eoh_half_rate_tasks(image);
    eoh_task_group_install(image);
    eoh_ui_steps_60fps(image,size);
    eoh_key_repeat_60fps(image,size);
    eoh_menu_repeat_60fps(image);
    eoh_combat_60fps(image,size);
    eoh_hitstop_60fps(image,size);
    eoh_repeat_damage_60fps(image,size);
    eoh_team_sequence_60fps(image,size);
    eoh_motion_blur_60fps(image,size);
    eoh_camera_cuts_60fps(image,size);
    eoh_down_time_60fps(image,size);
    eoh_dash_60fps(image,size);
    eoh_intro_hold_60fps(image,size);
    eoh_guard_stiff_60fps(image,size);
    eoh_dual_combo_panels_60fps(image,size);
    eoh_quake_60fps(image,size);
    eoh_dual_combo_states_60fps(image,size);
    eoh_com_think_60fps(image,size);
    eoh_reserve_wait_60fps(image,size);
    eoh_mode_watch(size,0,"launch");
}
static void protect(void *p, size_t size, unsigned flags) {
#ifdef _WIN32
    DWORD old, mode = PAGE_NOACCESS;
    if (flags & 1) mode = (flags & 2) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
    else if (flags & 2) mode = PAGE_READWRITE;
    else if (flags & 4) mode = PAGE_READONLY;
    if (!VirtualProtect(p, size, mode, &old)) fail("VirtualProtect failed");
    FlushInstructionCache(GetCurrentProcess(), p, size);
#else
    int mode = ((flags & 4) ? PROT_READ : 0) | ((flags & 2) ? PROT_WRITE : 0) | ((flags & 1) ? PROT_EXEC : 0);
    if (mprotect(p, size, mode)) fail("mprotect failed");
#endif
}
static ABI __attribute__((noreturn)) void unresolved(uint32_t id, uintptr_t argument) {
    if (id >= import_count) fail("bad import trap index");
    printf("STOP: first unsupported PS4 import: %s (index %u)\n", names[id], id);
    printf("API: %s\n", runtime_import_name(names[id]));
    printf("Caller return offset: 0x%" PRIxPTR "; first argument: 0x%" PRIxPTR "\n",
           (uintptr_t)__builtin_return_address(0) - (uintptr_t)image, argument);
    uintptr_t caller=(uintptr_t)__builtin_return_address(0)-(uintptr_t)image;
    for (uint64_t m=0;m<module_count;++m)
        if (caller>=modules[m].base && caller-modules[m].base<modules[m].size)
            printf("Caller in linked module %" PRIu64 " (%s): +0x%" PRIxPTR "\n",m,m==0 ? "libc.prx" : "system module",caller-modules[m].base);
    runtime_report();
    puts(entered_game ? "Original guest entry instructions executed; game initialization is incomplete." :
                        "Native libc initialization is incomplete; game entry has not run.");
    fflush(NULL);
    _exit(20); /* no destructors: GPU, audio and guest threads are still running */
}
#ifndef _WIN32
/* enter_on_stack(entry, arg0, arg1, stack_top): call entry(arg0,arg1) on a new stack. */
void enter_on_stack(void *entry, void *arg0, void *arg1, void *top);
__asm__(".text\n.globl enter_on_stack\nenter_on_stack:\n"
        " push %rbp\n mov %rsp,%rbp\n and $-16,%rcx\n mov %rcx,%rsp\n"
        " mov %rdi,%rax\n mov %rsi,%rdi\n mov %rdx,%rsi\n call *%rax\n"
        " mov %rbp,%rsp\n pop %rbp\n ret\n");
#endif
static ABI void guest_exit(void) { puts("Runtime: process finalizer callback reached"); }
#ifdef _WIN32
static void describe_address(char *out, size_t size, uintptr_t address) {
    HMODULE module=NULL;
    char name[MAX_PATH]="?";
    int site=isa_table ? isa_rewrite_site_of_stub(isa_table,address) : -1;
    if (site>=0 || (image && address-(uintptr_t)image<0x20000000)) {
        int n=snprintf(out,size,"guest offset 0x%" PRIxPTR,address-(uintptr_t)image);
        if (site>=0 && n>=0 && (size_t)n<size)
            snprintf(out+n,size-n," While emulating site 0x%" PRIx64 " (%s)",isa_table->sites[site].offset,isa_kind_name(isa_table->sites[site].kind));
        return;
    }
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)address,&module) && module) {
        GetModuleFileNameA(module,name,sizeof(name));
        const char *base=strrchr(name,'\\');
        snprintf(out,size,"%s+0x%" PRIxPTR,base ? base+1 : name,address-(uintptr_t)module);
        return;
    }
    snprintf(out,size,"%p",(void *)address);
}
static int fatal_reported;
static LONG fatal_exception(EXCEPTION_POINTERS *info) {
    if (__atomic_exchange_n(&fatal_reported,1,__ATOMIC_ACQ_REL)) { Sleep(INFINITE); }
    const EXCEPTION_RECORD *record=info->ExceptionRecord;
    const CONTEXT *c=info->ContextRecord;
    char where[MAX_PATH+64];
    describe_address(where,sizeof(where),(uintptr_t)c->Rip);
    if (record->ExceptionCode==EXCEPTION_ACCESS_VIOLATION && record->NumberParameters>=2)
        fprintf(stderr,"Fault: %s access to %p at %s (thread %lu)\n",
                record->ExceptionInformation[0]==1 ? "write" : record->ExceptionInformation[0]==8 ? "execute" : "read",
                (void *)record->ExceptionInformation[1],where,GetCurrentThreadId());
    else
        fprintf(stderr,"Fault: exception 0x%08lx at %s (thread %lu)\n",record->ExceptionCode,where,GetCurrentThreadId());
    fprintf(stderr,"  rax=%016llx rbx=%016llx rcx=%016llx rdx=%016llx\n  rsi=%016llx rdi=%016llx rbp=%016llx rsp=%016llx\n",
            c->Rax,c->Rbx,c->Rcx,c->Rdx,c->Rsi,c->Rdi,c->Rbp,c->Rsp);
    if (gpu_enabled) spartanportgpu_dump_guest_writes(info);
    /* Code addresses on the stack (return addresses), nearest first: a call through a null pointer
     * leaves no usable frame, but its return address is at [rsp]. */
    {
        uintptr_t words[96];
        SIZE_T got=0;
        if (ReadProcessMemory(GetCurrentProcess(),(void *)(uintptr_t)c->Rsp,words,sizeof(words),&got) && got>=8) {
            int shown=0;
            for (size_t i=0;i<got/8 && shown<12;++i) {
                const uintptr_t w=words[i];
                HMODULE module=NULL;
                const int in_image=image && w>(uintptr_t)image && w<(uintptr_t)image+0x1e1c000; /* code */
                if (!in_image && !(w>0x10000 && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)w,&module) && module)) continue;
                describe_address(where,sizeof(where),w);
                fprintf(stderr,"  [rsp+0x%zx] %s\n",i*8,where);
                ++shown;
            }
        }
    }
    /* rbp chain (guest and host code keep frame pointers). */
    uintptr_t rbp=(uintptr_t)c->Rbp;
    for (int depth=0; depth<24 && rbp; ++depth) {
        uintptr_t frame[2];
        SIZE_T got=0;
        if (!ReadProcessMemory(GetCurrentProcess(),(void *)rbp,frame,sizeof(frame),&got) || got!=sizeof(frame) || frame[0]<=rbp) break;
        describe_address(where,sizeof(where),frame[1]);
        fprintf(stderr,"  #%d %s\n",depth,where);
        rbp=frame[0];
    }
    /* Guest return addresses found on the stack, innermost first (some may be stale): frames without rbp. */
    uint64_t words[512]; SIZE_T got_words=0;
    ReadProcessMemory(GetCurrentProcess(),(const void *)(uintptr_t)c->Rsp,words,sizeof(words),&got_words);
    fprintf(stderr,"  thread '%s', guest code on its stack:",runtime_thread_current_name());
    for (size_t i=0, found=0;i<got_words/8 && found<24;++i) {
        const uint32_t offset=runtime_guest_code_offset(words[i]);
        if (offset) { fprintf(stderr," 0x%x",offset); ++found; }
    }
    fputc(10,stderr);
    if (isa_table) isa_rewrite_report(isa_table,stderr);
    fflush(NULL);
    TerminateProcess(GetCurrentProcess(),3);
    return EXCEPTION_CONTINUE_SEARCH;
}
/* CONTEXT <-> IsaRegs (gpr in x86 numbering). */
static void isa_context_regs(CONTEXT *c, IsaRegs *regs, int to_context) {
    DWORD64 *g[16]={&c->Rax,&c->Rcx,&c->Rdx,&c->Rbx,&c->Rsp,&c->Rbp,&c->Rsi,&c->Rdi,
                    &c->R8,&c->R9,&c->R10,&c->R11,&c->R12,&c->R13,&c->R14,&c->R15};
    for (int i=0;i<16;++i) { if (to_context) *g[i]=regs->gpr[i]; else regs->gpr[i]=*g[i]; }
    if (to_context) c->EFlags=(DWORD)regs->rflags; else regs->rflags=c->EFlags;
}
static LONG CALLBACK vectored_fault(EXCEPTION_POINTERS *info) {
    const EXCEPTION_RECORD *record=info->ExceptionRecord;
    DWORD code=record->ExceptionCode;
    if (code==EXCEPTION_BREAKPOINT && isa_table) {
        /* An int3 ISA site: emulated here; any other breakpoint goes on to the report below. */
        IsaRegs regs;
        uintptr_t rip;
        isa_context_regs(info->ContextRecord,&regs,0);
        if (isa_rewrite_trap(isa_table,(uintptr_t)record->ExceptionAddress,&regs,&rip)) {
            isa_context_regs(info->ContextRecord,&regs,1);
            info->ContextRecord->Rip=(DWORD64)rip;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    if (code==EXCEPTION_ACCESS_VIOLATION && record->NumberParameters>=2) {
        /* Rollback step R1's watched pages (src/runtime_r1.c); GPU tracking still hears of the write. */
        const int watched=record->ExceptionInformation[0]==1 &&
            runtime_r1_fault(record->ExceptionInformation[1],(uintptr_t)info->ContextRecord->Rip,(uintptr_t)info->ContextRecord->Rsp);
        /* GPU page tracking (write-protected guest pages) is resolved first. */
        if (gpu_enabled && spartanportgpu_handle_fault(info,(void *)record->ExceptionInformation[1])) return EXCEPTION_CONTINUE_EXECUTION;
        if (watched) return EXCEPTION_CONTINUE_EXECUTION;
        if (runtime_fault_recover) {
            /* A speculative guest memory read (GPU draw preparation) faulted: the thread resumes
             * in spartanport_longjmp, outside the exception dispatcher, back at its recovery point. */
            unsigned long long *buffer=*runtime_fault_recover;
            runtime_fault_recover=NULL;
            CONTEXT *c=info->ContextRecord;
            c->Rsp=((c->Rsp-128)&~(DWORD64)15)-40;
            c->Rcx=(DWORD64)(uintptr_t)buffer;
            c->Rdx=1;
            c->Rip=(DWORD64)(uintptr_t)spartanport_longjmp;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    if (code==EXCEPTION_ACCESS_VIOLATION || code==EXCEPTION_ILLEGAL_INSTRUCTION || code==EXCEPTION_PRIV_INSTRUCTION ||
        code==EXCEPTION_STACK_OVERFLOW || code==EXCEPTION_INT_DIVIDE_BY_ZERO || code==EXCEPTION_DATATYPE_MISALIGNMENT) {
        /* Faults in guest code, the loader or the runtime end the process with a report; drivers
         * and system libraries may handle their own exceptions. */
        uintptr_t rip=(uintptr_t)info->ContextRecord->Rip;
        HMODULE self=GetModuleHandleA(NULL), module=NULL;
        int ours=(image && rip-(uintptr_t)image<0x20000000) ||
                 (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)rip,&module) && module==self) ||
                 !module;
        if (ours) return fatal_exception(info);
    }
    /* SPARTAN_STRICT_HANDLES=1: a closed or invalid handle used anywhere is reported (diagnostics). */
    if (code==0xC0000008 /* STATUS_INVALID_HANDLE */) return fatal_exception(info);
    return EXCEPTION_CONTINUE_SEARCH;
}
static LONG WINAPI unhandled_fault(EXCEPTION_POINTERS *info) { return fatal_exception(info); }
/* Guest code reads its TCB with `mov rax, gs:[0]` (link_*.py rewrote fs:[0]); on Windows
 * the displacement becomes the TEB TLS slot that holds the guest TCB (runtime_thread.c). */
uint32_t runtime_thread_tcb_offset(void);
static uint64_t patch_tcb_loads(const Segment *segments, uint64_t count) {
    static const unsigned char load[]={0x65,0x48,0x8b,0x04,0x25,0,0,0,0};
    uint32_t displacement=runtime_thread_tcb_offset();
    uint64_t patched=0;
    for (uint64_t s=0;s<count;++s) {
        if (!(segments[s].flags&1) || segments[s].size<sizeof(load)) continue;
        unsigned char *at=image+segments[s].address, *end=at+segments[s].size-sizeof(load);
        for (; at<=end; ++at)
            if (at[0]==0x65 && !memcmp(at,load,sizeof(load))) { memcpy(at+5,&displacement,4); ++patched; at+=sizeof(load)-1; }
    }
    return patched;
}
#endif
#ifndef _WIN32
/* ucontext gregs of IsaRegs.gpr (x86 numbering). */
static const int isa_gregs[16]={REG_RAX,REG_RCX,REG_RDX,REG_RBX,REG_RSP,REG_RBP,REG_RSI,REG_RDI,
                                REG_R8,REG_R9,REG_R10,REG_R11,REG_R12,REG_R13,REG_R14,REG_R15};
static void fault(int sig, siginfo_t *info, void *context) {
    if (sig == SIGTRAP && isa_table) {
        /* An int3 ISA site (RIP is past the CC byte); any other trap ends in the report below. */
        greg_t *g = ((ucontext_t *)context)->uc_mcontext.gregs;
        IsaRegs regs;
        uintptr_t rip;
        for (int i = 0; i < 16; ++i) regs.gpr[i] = (uint64_t)g[isa_gregs[i]];
        regs.rflags = (uint64_t)g[REG_EFL];
        if (isa_rewrite_trap(isa_table, (uintptr_t)g[REG_RIP] - 1, &regs, &rip)) {
            for (int i = 0; i < 16; ++i) g[isa_gregs[i]] = (greg_t)regs.gpr[i];
            g[REG_EFL] = (greg_t)regs.rflags;
            g[REG_RIP] = (greg_t)rip;
            return;
        }
    }
    /* GPU page tracking (write-protected guest pages) is resolved first. */
    if (gpu_enabled && sig == SIGSEGV && spartanportgpu_handle_fault(context, info->si_addr)) return;
    /* A speculative guest memory read (runtime_memory.c) failed: resume its recovery point. */
    if ((sig == SIGSEGV || sig == SIGBUS) && runtime_fault_recover) {
        sigjmp_buf *recover = runtime_fault_recover;
        runtime_fault_recover = NULL;
        sigset_t unblock;
        sigemptyset(&unblock);
        sigaddset(&unblock, sig);
        pthread_sigmask(SIG_UNBLOCK, &unblock, NULL);
        siglongjmp(*recover, 1);
    }
    /* The process is terminating: dladdr/snprintf are acceptable here. */
    ucontext_t *uc = context;
    uintptr_t rip = (uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
    char line[512];
    Dl_info where;
    int site = isa_table ? isa_rewrite_site_of_stub(isa_table, rip) : -1;
    char emulating[64] = "";
    if (site >= 0)
        snprintf(emulating, sizeof(emulating), " While emulating site 0x%" PRIx64 " (%s)",
                 isa_table->sites[site].offset, isa_kind_name(isa_table->sites[site].kind));
    if (site >= 0 || rip - (uintptr_t)image < 0x10000000)
        snprintf(line, sizeof(line), "Guest fault (signal %d) at guest offset 0x%lx, address %p%s\n",
                 sig, (unsigned long)(rip - (uintptr_t)image), info->si_addr, emulating);
    else if (dladdr((void *)rip, &where) && where.dli_fname)
        snprintf(line, sizeof(line), "Host fault (signal %d) in %s+0x%lx (%s), address %p\n", sig, where.dli_fname,
                 (unsigned long)(rip - (uintptr_t)where.dli_fbase), where.dli_sname ? where.dli_sname : "?", info->si_addr);
    else
        snprintf(line, sizeof(line), "Fault (signal %d) at RIP %p, address %p\n", sig, (void *)rip, info->si_addr);
    { ssize_t written_=write(2, line, strlen(line)); (void)written_; }
    if (gpu_enabled) spartanportgpu_dump_guest_writes(context);
    /* Host call chain (frames with unwind info; guest frames end it). */
    void *frames[32];
    int depth = backtrace(frames, 32);
    for (int i = 2; i < depth; ++i) {
        if (dladdr(frames[i], &where) && where.dli_fname)
            snprintf(line, sizeof(line), "  #%d %s+0x%lx (%s)\n", i, where.dli_fname,
                     (unsigned long)((uintptr_t)frames[i] - (uintptr_t)where.dli_fbase), where.dli_sname ? where.dli_sname : "?");
        else
            snprintf(line, sizeof(line), "  #%d %p\n", i, frames[i]);
        ssize_t written_=write(2, line, strlen(line)); (void)written_;
    }
    if (isa_table) { isa_rewrite_report(isa_table, stderr); fflush(stderr); }
    _exit(128 + sig);
}
#endif
#ifndef _WIN32
/* Watchdog: dump RIP and the rbp frame chain of every thread (guest offsets
 * when inside the image). Reads use process_vm_readv so bad frames cannot fault. */
static uintptr_t exe_base;
static void write_hex(char *out, uint64_t v) {
    const char digits[] = "0123456789abcdef";
    for (int i = 0; i < 16; ++i) out[i] = digits[(v >> (60 - i * 4)) & 15];
}
static void dump_frames(ucontext_t *uc) {
    char line[] = "  tid=0000000000000000 rip=0000000000000000 image-relative=0000000000000000 host-relative=0000000000000000\n";
    uintptr_t rip=(uintptr_t)uc->uc_mcontext.gregs[REG_RIP], rbp=(uintptr_t)uc->uc_mcontext.gregs[REG_RBP];
    uint64_t tid=(uint64_t)gettid();
    /* First argument register: the lock address when a thread waits on a futex. */
    char arg[]="  tid=0000000000000000 rdi=0000000000000000\n";
    write_hex(arg+6,tid); write_hex(arg+27,(uint64_t)uc->uc_mcontext.gregs[REG_RDI]);
    { ssize_t written_=write(2,arg,sizeof(arg)-1); (void)written_; }
    for (int depth=0; depth<24; ++depth) {
        write_hex(line+6,tid); write_hex(line+27,rip); write_hex(line+59,rip-(uintptr_t)image); write_hex(line+90,rip-exe_base);
        { ssize_t written_=write(2,line,sizeof(line)-1); (void)written_; }
        uintptr_t frame[2];
        struct iovec local={frame,sizeof(frame)}, remote={(void *)rbp,sizeof(frame)};
        if (!rbp || process_vm_readv(getpid(),&local,1,&remote,1,0)!=(ssize_t)sizeof(frame)) break;
        if (frame[0]<=rbp) break;
        rbp=frame[0]; rip=frame[1];
    }
}
static void thread_dump(int sig, siginfo_t *info, void *context) { (void)sig; (void)info; dump_frames(context); }
static void watchdog(int sig, siginfo_t *info, void *context) {
    (void)info;
    const char head[]="STOP: watchdog timeout; thread stacks:\n";
    { ssize_t written_=write(2,head,sizeof(head)-1); (void)written_; }
    dump_frames(context);
    int dir=open("/proc/self/task",O_RDONLY|O_DIRECTORY);
    char buffer[4096];
    long n;
    pid_t self=gettid();
    while (dir>=0 && (n=syscall(SYS_getdents64,dir,buffer,sizeof(buffer)))>0)
        for (long at=0; at<n;) {
            struct { uint64_t ino; int64_t off; unsigned short reclen; unsigned char type; char name[]; } *d=(void *)(buffer+at);
            pid_t tid=(pid_t)strtol(d->name,NULL,10);
            if (tid>0 && tid!=self) { syscall(SYS_tgkill,getpid(),tid,SIGUSR2); usleep(20000); }
            at+=d->reclen;
        }
    usleep(100000);
    _exit(128 + sig);
}
#endif
/* param.sfo lookup: string or integer value of key, 0 when absent. */
static int sfo_value(const char *path, const char *key, char *text, size_t text_size, uint32_t *number) {
    FILE *f=fopen(path,"rb");
    if (!f) return 0;
    unsigned char data[65536];
    size_t n=fread(data,1,sizeof(data),f); fclose(f);
    if (n<20 || memcmp(data,"\0PSF",4)) return 0;
    uint32_t keys, values, count;
    memcpy(&keys,data+8,4); memcpy(&values,data+12,4); memcpy(&count,data+16,4);
    for (uint32_t i=0;i<count && 20+i*16+16<=n;++i) {
        const unsigned char *e=data+20+i*16;
        uint16_t key_offset, format; uint32_t length, offset;
        memcpy(&key_offset,e,2); memcpy(&format,e+2,2); memcpy(&length,e+4,4); memcpy(&offset,e+12,4);
        if (keys+key_offset>=n || values+offset+length>n || strcmp((const char *)data+keys+key_offset,key)) continue;
        if (format==0x0404 && number && length>=4) { memcpy(number,data+values+offset,4); return 1; }
        if (text && text_size) {
            size_t copy=length<text_size-1 ? length : text_size-1;
            memcpy(text,data+values+offset,copy); text[copy]=0;
        }
        return 1;
    }
    return 0;
}
static int mapped(Segment *segments, uint64_t count, uint64_t address, uint64_t bytes) {
    for (uint64_t i = 0; i < count; ++i)
        if (address >= segments[i].address && bytes <= segments[i].size &&
            address - segments[i].address <= segments[i].size - bytes) return 1;
    return 0;
}
extern ABI float spartanport_orbs_gain(void *player, float requested);
extern void spartanport_orbs_status(int supported);
extern uintptr_t spartanport_cheat_flag(unsigned id);
extern uintptr_t spartanport_actor_slots_address(void);
extern void spartanport_actor_status(int supported);
extern void spartanport_cheat_status(unsigned id);
extern uintptr_t spartanport_damage_multiplier(int taken);
extern uintptr_t spartanport_orb_pickup_multiplier(unsigned kind);
extern void spartanport_stat_multipliers_status(int damage, int orb_pickup);
extern uintptr_t spartanport_qte_state_address(void);
extern void spartanport_qte_status(int supported);
extern uintptr_t spartanport_auto_qte_flag(void);
extern uintptr_t spartanport_switch_state_address(void);
extern void spartanport_switch_status(int supported);
extern ABI int spartanport_switch_input(const unsigned char *branch, uintptr_t caller);
extern ABI const unsigned char *spartanport_switch_queue(const unsigned char *branch);

/* The hooks below find their sites by signature (src/signature.h), so they work in any region
 * and version of the game whose code matches; a site that is not found leaves its feature off. */
static void find_save_preview(Segment *segments, uint64_t count, uint64_t size) {
    const SpartanSignature site={
        "4c 8d 3d ?? ?? ?? ?? 48 8d 35 ?? ?? ?? ?? 48 8d 15 ?? ?? ?? ?? 31 c0 44 89 e9 4c 89 ff e8 ?? ?? ?? ??",0};
    runtime_savedata_preview_path(NULL);
    uint64_t at=spartanport_signature_find(image,size,&site);
    if (at==UINT64_MAX || !mapped(segments,count,at,33)) return;
    const char *expected[]={NULL,"%sSAVEDATA/SAVEPT%02u.PNG","/app0/EXEC/ICONS/"};
    uint64_t target[3];
    for (unsigned i=0;i<3;++i) {
        int32_t relative; memcpy(&relative,image+at+i*7+3,4);
        int64_t offset=(int64_t)at+(i+1)*7+relative;
        size_t length=i ? strlen(expected[i])+1 : 128;
        if (offset<0 || !mapped(segments,count,(uint64_t)offset,length)) return;
        target[i]=(uint64_t)offset;
        if (i && memcmp(image+target[i],expected[i],length)) return;
    }
    int writable=0;
    for (uint64_t i=0;i<count;++i)
        if ((segments[i].flags&2) && target[0]>=segments[i].address &&
            target[0]-segments[i].address<segments[i].size &&
            128<=segments[i].size-(target[0]-segments[i].address)) writable=1;
    if (!writable) return;
    runtime_savedata_preview_path((const char *)image+target[0]);
    puts("Save preview: pending manual-save image located");
}
static void install_cheats(Segment *segments, uint64_t count, uint64_t size) {
    const char *names[] = {"health", "magic", "item meter", "Rage of Sparta", "red orbs",
                           "Very Hard unlock", "infinite double jumps"};
    uint64_t at[SPARTAN_CHEAT_HOOK_COUNT];
    for (unsigned i = 0; i < SPARTAN_CHEAT_HOOK_COUNT; ++i)
        at[i] = spartanport_signature_find(image, size, &spartanport_cheat_hooks[i].site);
    for (unsigned id = 0; id < SPARTAN_CHEAT_COUNT; ++id) {
        int valid = 1;
        for (unsigned i = 0; i < SPARTAN_CHEAT_HOOK_COUNT; ++i) {
            const SpartanCheatHook *hook = &spartanport_cheat_hooks[i];
            if (hook->id != id) continue;
            if (at[i] == UINT64_MAX || !mapped(segments, count, at[i], hook->length) ||
                !spartanport_cheat_signature_match(hook, image + at[i], size - at[i])) valid = 0;
        }
        if (!valid) {
            printf("Cheats: %s unavailable (code not found in this eboot.bin)\n", names[id]);
            continue;
        }
        unsigned char *stubs = allocate(page_size);
        int32_t relative[SPARTAN_CHEAT_HOOK_COUNT] = {0};
        for (unsigned i = 0; i < SPARTAN_CHEAT_HOOK_COUNT; ++i) {
            const SpartanCheatHook *hook = &spartanport_cheat_hooks[i];
            if (hook->id != id) continue;
            unsigned char *stub = stubs + i * 256;
            int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + at[i] + 5);
            if (delta < INT32_MIN || delta > INT32_MAX) { valid = 0; break; }
            relative[i] = (int32_t)delta;
            spartanport_cheat_build_stub(stub, hook, spartanport_cheat_flag(id),
                                 (uintptr_t)(image + at[i] + hook->length));
        }
        if (!valid) {
            printf("Cheats: %s unavailable (hook outside relative-jump range)\n", names[id]);
            continue;
        }
        protect(stubs, page_size, 5);
        for (unsigned i = 0; i < SPARTAN_CHEAT_HOOK_COUNT; ++i) {
            const SpartanCheatHook *hook = &spartanport_cheat_hooks[i];
            if (hook->id != id) continue;
            image[at[i]] = 0xe9;
            memcpy(image + at[i] + 1, &relative[i], 4);
            memset(image + at[i] + 5, 0x90, hook->length - 5);
        }
        spartanport_cheat_status(id);
        printf("Cheats: %s ready (live toggle, initially disabled unless saved)\n", names[id]);
    }
}

/* The engine's frame rate setter, called once at start-up with 59.94 (the frame rate patches
 * change that constant): it stores the maximum frame rate as a float and rounded, and the frame
 * timing reads both every frame. Writing them changes the engine rate live (SyncEngineFps). */
extern void spartanport_engine_fps_globals(uintptr_t fps, uintptr_t rounded);
static const SpartanSignature engine_fps_setter={
    "48 8d 05 ?? ?? ?? ?? c5 fa 11 00 c5 fa 58 0d ?? ?? ?? ?? c5 fa 2c c1 48 8d 0d ?? ?? ?? ?? 89 01",0};
static uint64_t engine_fps_at, engine_rounded_at; /* image offsets; 0: not found */
/* Before the image is protected: the search reads the gaps between segments too. */
static void find_engine_fps(Segment *segments, uint64_t count, uint64_t size) {
    const uint64_t at=spartanport_signature_find(image,size,&engine_fps_setter);
    if (at==UINT64_MAX) {
        puts("Engine FPS: live frame rate unavailable (code not found in this eboot.bin)");
        return;
    }
    int32_t fps_displacement, rounded_displacement;
    memcpy(&fps_displacement,image+at+3,4);      /* lea rax, [rip+fps] */
    memcpy(&rounded_displacement,image+at+26,4); /* lea rcx, [rip+rounded] */
    const uint64_t fps=(uint64_t)((int64_t)at+7+fps_displacement);
    const uint64_t rounded=(uint64_t)((int64_t)at+30+rounded_displacement);
    if (!mapped(segments,count,fps,4) || !mapped(segments,count,rounded,4)) {
        puts("Engine FPS: live frame rate unavailable (globals outside the image)");
        return;
    }
    engine_fps_at=fps;
    engine_rounded_at=rounded;
}
/* After it: the present thread reads the globals every vblank, and the image is not
 * accessible between the two protect passes. */
static void publish_engine_fps(void) {
    if (!engine_fps_at) return;
    spartanport_engine_fps_globals((uintptr_t)(image+engine_fps_at),(uintptr_t)(image+engine_rounded_at));
    puts("Engine FPS: live frame rate ready (menu, R3 + L1 + R1 or F9)");
}

/* The upgrade menu's open flag (src/graphics_hook.h): Texture Quality skips its LOD bias while it
 * is set (texture_cache.cpp), so the red orb medallion stays sharp. */
extern void spartanport_power_up_menu_global(uintptr_t flag);
static uint64_t power_up_menu_at; /* image offset; 0: not found */
/* inShell, inPauseMenu, inPowerUpMenu (image offsets; 0: not found): bloom stays on while a menu
 * is open (install_graphics). */
static uint64_t menu_flags_at[3];
/* Before the image is protected, like find_engine_fps. */
static void find_power_up_menu(Segment *segments, uint64_t count, uint64_t size) {
    const uint64_t at=spartanport_signature_find(image,size,&spartanport_power_up_menu_site);
    if (at==UINT64_MAX) {
        puts("Texture Quality: upgrade menu exception unavailable (code not found in this eboot.bin)");
        return;
    }
    for (unsigned m=0;m<3;++m) {
        const uint64_t flag=spartanport_rip_target(image,at+m*(SPARTAN_POWER_UP_MENU_LEA/2));
        if (mapped(segments,count,flag,4)) menu_flags_at[m]=flag;
    }
    if (!menu_flags_at[2]) {
        puts("Texture Quality: upgrade menu exception unavailable (global outside the image)");
        return;
    }
    power_up_menu_at=menu_flags_at[2];
}
static void publish_power_up_menu(void) {
    if (!power_up_menu_at) return;
    spartanport_power_up_menu_global((uintptr_t)(image+power_up_menu_at));
    puts("Texture Quality: upgrade menu keeps full detail");
}

/* Damage hook for the enemy health bar (src/actor_hook.h). Always
 * installed when the code matches: it only records values; the overlay decides what to show. */
static void install_actor_watch(Segment *segments, uint64_t count, uint64_t size) {
    const uint64_t at = spartanport_signature_find(image, size, &spartanport_actor_site);
    if (at == UINT64_MAX || !mapped(segments, count, at, SPARTAN_ACTOR_HOOK_LENGTH) ||
        !spartanport_actor_signature_match(image + at, size - at)) {
        printf("Health display: unavailable (code not found in this eboot.bin)\n");
        return;
    }
    unsigned char *stub = allocate(page_size);
    const int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + at + 5);
    if (delta < INT32_MIN || delta > INT32_MAX) {
        printf("Health display: unavailable (hook outside relative-jump range)\n");
        return;
    }
    spartanport_actor_build_stub(stub, spartanport_actor_slots_address(), (uintptr_t)(image + at + SPARTAN_ACTOR_HOOK_LENGTH));
    protect(stub, page_size, 5);
    const int32_t relative = (int32_t)delta;
    image[at] = 0xe9;
    memcpy(image + at + 1, &relative, 4);
    memset(image + at + 5, 0x90, SPARTAN_ACTOR_HOOK_LENGTH - 5);
    spartanport_actor_status(1);
    printf("Health display: damage hook ready (enemy health bar in the menu)\n");
}

/* Kratos' object (src/player_hook.h), for the Cronos blade pull cap in runtime_pad.c. */
static void install_player_hook(Segment *segments, uint64_t count, uint64_t size) {
    const uint64_t at = spartanport_signature_find(image, size, &spartanport_player_site);
    if (at == UINT64_MAX || !mapped(segments, count, at, SPARTAN_PLAYER_HOOK_LENGTH) ||
        !spartanport_player_match(image + at, size - at)) {
        printf("Player hook: unavailable (code not found in this eboot.bin)\n");
        return;
    }
    int32_t displacement;
    memcpy(&displacement, image + at + 3, 4);
    const int64_t rate = (int64_t)at + SPARTAN_PLAYER_HOOK_LENGTH + displacement;
    unsigned char *stub = allocate(page_size);
    const int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + at + 5);
    if (rate < 0 || !mapped(segments, count, (uint64_t)rate, 4) || delta < INT32_MIN || delta > INT32_MAX) {
        printf("Player hook: unavailable (operand or hook outside range)\n");
        return;
    }
    spartanport_player_stub(stub, (uintptr_t)&runtime_player_object, (uintptr_t)(image + rate),
                            (uintptr_t)(image + at + SPARTAN_PLAYER_HOOK_LENGTH));
    protect(stub, page_size, 5);
    const int32_t relative = (int32_t)delta;
    image[at] = 0xe9;
    memcpy(image + at + 1, &relative, 4);
    memset(image + at + 5, 0x90, SPARTAN_PLAYER_HOOK_LENGTH - 5);
    printf("Player hook: ready at image+0x%" PRIx64 "\n", at);
}

/* Wall seam fix (src/ledge_hook.h): present only when the launcher's "Wall Seam Fix" patch swapped
 * 31 c9 for 33 c9 after the ledge ray call. */
static _Alignas(64) SpartanLedgeCache ledge_cache;
static void install_wall_seam_fix(Segment *segments, uint64_t count, uint64_t size) {
    const uint64_t seam = spartanport_signature_find(image, size, &spartanport_ledge_site);
    if (seam == UINT64_MAX) return;
    int32_t call, lea;
    memcpy(&call, image + seam + 1, 4);
    memcpy(&lea, image + seam + 18, 4);
    const int64_t callee = (int64_t)seam + 5 + call, result = (int64_t)seam + 22 + lea;
    unsigned char *stub = allocate(page_size);
    const int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + seam + 5);
    if (callee < 0 || result < 0 || !mapped(segments, count, (uint64_t)callee, 1) ||
        !mapped(segments, count, (uint64_t)result, SPARTAN_LEDGE_RESULT_WORDS * 4) ||
        delta < INT32_MIN || delta > INT32_MAX) {
        puts("Wall seam fix: skipped (call, result or hook outside range)");
        return;
    }
    ledge_cache.result = (uintptr_t)(image + result);
    spartanport_ledge_stub(stub, (uintptr_t)&ledge_cache, (uintptr_t)spartanport_ledge_ray,
                           (uintptr_t)(image + callee), (uintptr_t)(image + seam + 5));
    protect(stub, page_size, 5);
    const int32_t relative = (int32_t)delta;
    image[seam] = 0xe9;
    memcpy(image + seam + 1, &relative, 4);
    printf("Wall seam fix: ready at image+0x%" PRIx64 "\n", seam);
}

/* QTE prompts (src/qte_hook.h): a frame count in the prompt's update and an answer in its
 * rotation check, for the stick prompts in runtime_pad.c and Automatic QTE. Both or neither;
 * they do nothing until one of those answers a prompt. Returns 1 when installed. */
static int install_qte_hooks(Segment *segments, uint64_t count, uint64_t size) {
    const uint64_t sites[2] = {spartanport_signature_find(image, size, &spartanport_qte_update_site),
                               spartanport_signature_find(image, size, &spartanport_qte_rotation_site)};
    const unsigned char *originals[2] = {spartanport_qte_update_original, spartanport_qte_rotation_original};
    for (unsigned i = 0; i < 2; ++i) {
        if (sites[i] == UINT64_MAX || !mapped(segments, count, sites[i], SPARTAN_QTE_BLOCK_NEXT) ||
            memcmp(image + sites[i], originals[i], SPARTAN_QTE_HOOK_LENGTH)) {
            printf("Stick prompts: unavailable (code not found in this eboot.bin)\n");
            return 0;
        }
    }
    const uint64_t block = spartanport_qte_block(image + sites[1], sites[1]);
    if (!mapped(segments, count, block, SPARTAN_QTE_TYPE_OFFSET + 2)) {
        printf("Stick prompts: unavailable (prompt state outside the image)\n");
        return 0;
    }
    unsigned char *stubs = allocate(page_size);
    int32_t relative[2];
    for (unsigned i = 0; i < 2; ++i) {
        const int64_t delta = (int64_t)(uintptr_t)(stubs + i * 128) - (int64_t)(uintptr_t)(image + sites[i] + 5);
        if (delta < INT32_MIN || delta > INT32_MAX) {
            printf("Stick prompts: unavailable (hook outside relative-jump range)\n");
            return 0;
        }
        relative[i] = (int32_t)delta;
    }
    SpartanQteState *state = (SpartanQteState *)spartanport_qte_state_address();
    spartanport_qte_build_update_stub(stubs, (uintptr_t)&state->heartbeat,
                               (uintptr_t)(image + sites[0] + SPARTAN_QTE_HOOK_LENGTH));
    spartanport_qte_build_rotation_stub(stubs + 128, (uintptr_t)&state->pass, spartanport_auto_qte_flag(),
                                 (uintptr_t)(image + sites[1] + SPARTAN_QTE_HOOK_LENGTH));
    protect(stubs, page_size, 5);
    for (unsigned i = 0; i < 2; ++i) {
        image[sites[i]] = 0xe9;
        memcpy(image + sites[i] + 1, &relative[i], 4);
        memset(image + sites[i] + 5, 0x90, SPARTAN_QTE_HOOK_LENGTH - 5);
    }
    state->block = (uint64_t)(uintptr_t)(image + block);
    printf("Stick prompts: rotation prompt hooks ready\n");
    return 1;
}

/* Automatic QTE (src/qte_hook.h): the button check of timed prompts, the press query of repeated
 * presses, the held buttons of charged presses and the Circle struggle; rotations go through the
 * rotation stub above. Each site on its own: one that is not found leaves that kind to the player. */
enum { AUTO_QTE_SITES = 4 };
static void install_auto_qte_hooks(Segment *segments, uint64_t count, uint64_t size, int rotation) {
    const SpartanSignature *signatures[AUTO_QTE_SITES] = {&spartanport_qte_timed_site, &spartanport_qte_repeat_site,
                                                       &spartanport_qte_charged_site, &spartanport_qte_circle_site};
    const unsigned lengths[AUTO_QTE_SITES] = {SPARTAN_QTE_TIMED_LENGTH, 5, SPARTAN_QTE_CHARGED_LENGTH,
                                              SPARTAN_QTE_CIRCLE_LENGTH};
    const char *names[AUTO_QTE_SITES] = {"button", "repeated press", "held press", "Circle struggle"};
    const uintptr_t automatic = spartanport_auto_qte_flag();
    SpartanQteState *state = (SpartanQteState *)spartanport_qte_state_address();
    _Static_assert((int)AUTO_QTE_SITES == (int)SPARTAN_QTE_COUNTS, "one frame count per site");
    unsigned char *stubs = allocate(page_size);
    uint64_t sites[AUTO_QTE_SITES];
    int32_t relative[AUTO_QTE_SITES] = {0};
    int ready = 0;
    for (unsigned i = 0; i < AUTO_QTE_SITES; ++i) {
        sites[i] = spartanport_signature_find(image, size, signatures[i]);
        if (sites[i] == UINT64_MAX || !mapped(segments, count, sites[i], lengths[i])) {
            printf("Automatic QTE: %s prompts unavailable (code not found in this eboot.bin)\n", names[i]);
            sites[i] = UINT64_MAX;
            continue;
        }
        unsigned char *stub = stubs + i * 128;
        const int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + sites[i] + 5);
        if (delta < INT32_MIN || delta > INT32_MAX) {
            printf("Automatic QTE: %s prompts unavailable (hook outside relative-jump range)\n", names[i]);
            sites[i] = UINT64_MAX;
            continue;
        }
        relative[i] = (int32_t)delta;
        const uintptr_t resume = (uintptr_t)(image + sites[i] + lengths[i]);
        /* The sites are in SPARTAN_QTE_COUNT_* order: each stub counts its kind's frames. */
        const uintptr_t frames = (uintptr_t)&state->kinds[i];
        if (i == 0) spartanport_qte_build_timed_stub(stub, frames, automatic, resume);
        else if (i == 1) spartanport_qte_build_repeat_stub(stub, frames, automatic,
                                                    (uintptr_t)(image + spartanport_qte_call_target(image + sites[i], sites[i])));
        else if (i == 2) spartanport_qte_build_charged_stub(stub, frames, automatic, resume);
        else spartanport_qte_build_circle_stub(stub, frames, automatic, resume,
                                        (uintptr_t)(image + sites[i] + SPARTAN_QTE_CIRCLE_SKIP));
    }
    protect(stubs, page_size, 5);
    for (unsigned i = 0; i < AUTO_QTE_SITES; ++i) {
        if (sites[i] == UINT64_MAX) continue;
        image[sites[i]] = i == 1 ? 0xe8 : 0xe9;  /* the repeat site stays a call */
        memcpy(image + sites[i] + 1, &relative[i], 4);
        memset(image + sites[i] + 5, 0x90, lengths[i] - 5);
        ++ready;
    }
    if (!ready && !rotation) return;
    spartanport_qte_status(1);
    printf("Automatic QTE: ready for %d of %d prompt kinds (menu, Game)\n", ready + rotation, AUTO_QTE_SITES + 1);
}

/* Switch attacks (src/switch_hook.h): L1 + a d-pad direction and L1 + Cross take the branches to
 * the switch attacks. Installed only with SPARTAN_SWITCH_ATTACKS=1; all three or none. */
static void install_switch_hooks(Segment *segments, uint64_t count, uint64_t size) {
    const char *setting = getenv("SPARTAN_SWITCH_ATTACKS");
    if (!setting || strcmp(setting, "1")) return;
    uint64_t sites[SPARTAN_SWITCH_SITES];
    for (unsigned i = 0; i < SPARTAN_SWITCH_SITES; ++i) {
        const SpartanSwitchSite *site = &spartanport_switch_sites[i];
        sites[i] = spartanport_signature_find(image, size, &site->site);
        if (sites[i] == UINT64_MAX || !mapped(segments, count, sites[i], site->length) ||
            memcmp(image + sites[i], site->original, site->length)) {
            printf("Switch attacks: unavailable (%s not found in this eboot.bin)\n", site->name);
            return;
        }
    }
    const uint64_t pass_at = spartanport_signature_find(image, size, &spartanport_switch_pass_site);
    const uint64_t caller = spartanport_signature_find(image, size, &spartanport_switch_caller_site);
    if (pass_at == UINT64_MAX || caller == UINT64_MAX || !mapped(segments, count, pass_at - 1, 5)) {
        printf("Switch attacks: unavailable (input check not found in this eboot.bin)\n");
        return;
    }
    int32_t pass_rel;
    memcpy(&pass_rel, image + pass_at, 4);
    const uint64_t pass = pass_at + 4 + (int64_t)pass_rel;
    const size_t stub_size = round_page(SPARTAN_SWITCH_SITES * SPARTAN_SWITCH_SLOT);
    unsigned char *stubs = allocate(stub_size);
    int32_t relative[SPARTAN_SWITCH_SITES];
    for (unsigned i = 0; i < SPARTAN_SWITCH_SITES; ++i) {
        const int64_t delta = (int64_t)(uintptr_t)(stubs + i * SPARTAN_SWITCH_SLOT) -
                              (int64_t)(uintptr_t)(image + sites[i] + 5);
        if (delta < INT32_MIN || delta > INT32_MAX) {
            printf("Switch attacks: unavailable (hook outside relative-jump range)\n");
            return;
        }
        relative[i] = (int32_t)delta;
    }
    ((SpartanSwitchState *)spartanport_switch_state_address())->caller = (uint64_t)(uintptr_t)(image + caller);
    const uintptr_t calls[SPARTAN_SWITCH_SITES] = {(uintptr_t)&spartanport_switch_input, (uintptr_t)&spartanport_switch_queue, 0};
    for (unsigned i = 0; i < SPARTAN_SWITCH_SITES; ++i)
        spartanport_switch_build_stub(stubs + i * SPARTAN_SWITCH_SLOT, &spartanport_switch_sites[i], spartanport_switch_state_address(),
                               calls[i], (uintptr_t)(image + pass),
                               (uintptr_t)(image + sites[i] + spartanport_switch_sites[i].length));
    protect(stubs, stub_size, 5);
    for (unsigned i = 0; i < SPARTAN_SWITCH_SITES; ++i) {
        image[sites[i]] = 0xe9;
        memcpy(image + sites[i] + 1, &relative[i], 4);
        memset(image + sites[i] + 5, 0x90, spartanport_switch_sites[i].length - 5);
    }
    spartanport_switch_status(1);
    printf("Switch attacks: hooks ready (input check 0x%llx, input queue 0x%llx, d-pad select 0x%llx)\n",
           (unsigned long long)sites[0], (unsigned long long)sites[1], (unsigned long long)sites[2]);
}

static void install_orb_multiplier(Segment *segments, uint64_t count, uint64_t size) {
    uint64_t calls[3];
    const uint64_t setter_at = spartanport_orb_find(image, size, calls);
    if (setter_at == UINT64_MAX) {
        printf("Red orbs: multiplier unavailable (code not found in this eboot.bin)\n");
        return;
    }
    for (unsigned i = 0; i < 3; ++i) {
        if (!mapped(segments, count, calls[i], 5)) return;
    }
    /* SysV call sites: preserve the receiver across the helper, then tail-call the original
     * setter. Its cap and upgrade notifications remain in the game's own code. */
    unsigned char *stub = allocate(page_size);
    uintptr_t helper = (uintptr_t)spartanport_orbs_gain, setter = (uintptr_t)(image + setter_at);
    unsigned char code[26];
    spartanport_orb_build_stub(code, helper, setter);
    int32_t displacements[3];
    for (unsigned i = 0; i < 3; ++i) {
        int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + calls[i] + 5);
        if (delta < INT32_MIN || delta > INT32_MAX) {
            printf("Red orbs: multiplier unavailable (hook outside relative-call range)\n");
            return;
        }
        displacements[i] = (int32_t)delta;
    }
    memcpy(stub, code, sizeof(code));
    protect(stub, page_size, 5);
    for (unsigned i = 0; i < 3; ++i)
        memcpy(image + calls[i] + 1, &displacements[i], 4);
    spartanport_orbs_status(1);
    printf("Red orbs: live multiplier ready (3 validated gain paths, 0.1x to 100x)\n");
}
/* Writes a jump from image+at to `stub`; the rest of the replaced bytes become nops (the stub
 * replays them). 0 when the stub is out of relative-jump range. */
static int install_jump(uint64_t at, unsigned length, unsigned char *stub) {
    const int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + at + 5);
    if (delta < INT32_MIN || delta > INT32_MAX) return 0;
    const int32_t relative = (int32_t)delta;
    image[at] = 0xe9;
    memcpy(image + at + 1, &relative, 4);
    memset(image + at + 5, 0x90, length - 5);
    return 1;
}

/* SPARTAN_EOH_VOICE_LOG=1: one "Voice:" line per character effect cue start and stop, cut-in voice
 * name and speaking line (voice + subtitle) request, with the time since start (ms), the arguments
 * and the caller's image offset, to find what cuts Dual Combo lines short. The "play" cues turned
 * out to be effects (DUAL_COMBO_EFF, AURA_F_L, BLOOD_1); voices go with the speaking line. Hooked
 * (each starts with the 6 bytes push rbp / mov rbp,rsp / push r15, replayed by the stub):
 *   play   FUN_003964a0(channel, id, cue, ...)       character effect channel (268 callers)
 *   start  FUN_00395430(channel, id, cue, ...)       its inner play; logged on return with the handle
 *   stop   FUN_00397310(channel, handle, mode)        stop a cue (17 callers)
 *   named  FUN_008a8c70(name, character, other)       cut-in voices ("%s_dualcombo_cutin_main00")
 *   line   FUN_008fe880(text, ?, frames, speaker...)   speaking line / subtitle request
 *   line   FUN_008fe7b0(text, mode, 1, -1)             menu and other speaking lines (frames in rcx)
 *   end    FUN_008fe140(manager, id)                   a speaking line ends (stopped or finished)
 *   sound  FUN_008d3980(manager, sheet, cue, slot)    sound manager play by id (menu voices...)
 *   named  FUN_008d3af0(manager, name, slot)          sound manager play by cue name */
static struct timespec eoh_voice_start;
static unsigned char *eoh_voice_stubs; /* for SPARTAN_EOH_DUMP_PATCHES */
static uint64_t eoh_voice_image_size;
static void eoh_voice_string(uint64_t p, char *out, size_t n) {
    out[0]=0;
    if (!p) { snprintf(out,n,"(null)"); return; }
    char buf[96]={0};
#ifdef _WIN32
    SIZE_T got=0;
    if (!ReadProcessMemory(GetCurrentProcess(),(const void *)(uintptr_t)p,buf,sizeof(buf)-1,&got) || !got) { snprintf(out,n,"(bad 0x%llx)",(unsigned long long)p); return; }
#else
    snprintf(out,n,"(0x%llx)",(unsigned long long)p); return;
#endif
    size_t i=0;
    for (;i+1<n && i<sizeof(buf)-1 && buf[i];++i) out[i]=(buf[i]>=32 && buf[i]<127) ? buf[i] : '?';
    out[i]=0;
}
static ABI void eoh_voice_log(uint32_t kind, uint64_t a, uint64_t b, uint64_t c, uint64_t caller) {
    struct timespec now; clock_gettime(CLOCK_MONOTONIC,&now);
    long long ms=(long long)(now.tv_sec-eoh_voice_start.tv_sec)*1000+(now.tv_nsec-eoh_voice_start.tv_nsec)/1000000;
    uint64_t at=caller-(uint64_t)(uintptr_t)image;
    char where[32];
    if (caller && at<eoh_voice_image_size) snprintf(where,sizeof(where),"0x%llx",(unsigned long long)at);
    else snprintf(where,sizeof(where),"-");
    char text[96];
    switch (kind) {
    case 0: eoh_voice_string(c,text,sizeof(text));
        printf("Voice: %lld play ch=%llx id=0x%x cue=%s caller=%s\n",ms,(unsigned long long)a,(unsigned)b,text,where); break;
    case 1: eoh_voice_string(a,text,sizeof(text));
        printf("Voice: %lld start cue=%s handle=%u\n",ms,text,(unsigned)b); break;
    case 2: printf("Voice: %lld stop ch=%llx handle=%u mode=%d caller=%s\n",ms,(unsigned long long)a,(unsigned)b,(int)c,where); break;
    case 3: eoh_voice_string(a,text,sizeof(text));
        printf("Voice: %lld named cue=%s character=%llx other=%llx caller=%s\n",ms,text,(unsigned long long)b,(unsigned long long)c,where); break;
    case 5: printf("Voice: %lld line end id=%d caller=%s\n",ms,(int)b,where); break;
    case 6: printf("Voice: %lld sound sheet=%d cue=%d caller=%s\n",ms,(int)b,(int)c,where); break;
    case 7: eoh_voice_string(b,text,sizeof(text));
        printf("Voice: %lld sound cue=%s slot=%d caller=%s\n",ms,text,(int)c,where); break;
    default: eoh_voice_string(a,text,sizeof(text));
        printf("Voice: %lld line text=%s frames=%d caller=%s\n",ms,text,(int)c,where); break;
    }
    fflush(stdout);
}
static const unsigned char eoh_voice_prologue[6]={0x55,0x48,0x89,0xe5,0x41,0x57};
/* Entry logger: save the argument and scratch registers, call eoh_voice_log(kind, rdi, rsi, rdx,
 * return address), restore, replay the prologue, jump back. 9 pushes keep rsp 16-byte aligned. */
static unsigned eoh_voice_entry_stub(unsigned char *s, uint32_t kind, uint64_t resume) {
    static const unsigned char head[]={0x57,0x56,0x52,0x51,0x41,0x50,0x41,0x51,0x50,0x41,0x52,0x41,0x53,
                                       0x4c,0x8b,0x44,0x24,0x48,       /* mov r8,[rsp+0x48]: caller */
                                       0x48,0x89,0xd1,                 /* mov rcx,rdx */
                                       0x48,0x89,0xf2,                 /* mov rdx,rsi */
                                       0x48,0x89,0xfe,                 /* mov rsi,rdi */
                                       0xbf};                          /* mov edi,kind */
    static const unsigned char tail[]={0xff,0xd0,                      /* call rax */
                                       0x41,0x5b,0x41,0x5a,0x58,0x41,0x59,0x41,0x58,0x59,0x5a,0x5e,0x5f};
    unsigned n=0;
    memcpy(s+n,head,sizeof(head)); n+=sizeof(head);
    memcpy(s+n,&kind,4); n+=4;
    s[n++]=0x48; s[n++]=0xb8; const uint64_t host=(uint64_t)(uintptr_t)eoh_voice_log; memcpy(s+n,&host,8); n+=8;
    memcpy(s+n,tail,sizeof(tail)); n+=sizeof(tail);
    memcpy(s+n,eoh_voice_prologue,6); n+=6;
    s[n++]=0xff; s[n++]=0x25; memset(s+n,0,4); n+=4; memcpy(s+n,&resume,8); n+=8;   /* jmp [rip+0] */
    return n;
}
/* Return logger for FUN_00395430 (4 register arguments, no stack arguments): call the original
 * through a trampoline, then log (1, cue, handle). */
static unsigned eoh_voice_return_stub(unsigned char *s, uint64_t resume) {
    unsigned n=0;
    s[n++]=0x52;                                                       /* push rdx (cue) */
    s[n++]=0xe8; const int32_t to_tramp=37-6; memcpy(s+n,&to_tramp,4); n+=4;  /* call tramp */
    s[n++]=0x5a;                                                       /* pop rdx */
    s[n++]=0x50;                                                       /* push rax (handle) */
    s[n++]=0x48; s[n++]=0x89; s[n++]=0xd6;                             /* mov rsi,rdx */
    s[n++]=0x89; s[n++]=0xc2;                                          /* mov edx,eax */
    s[n++]=0xbf; s[n++]=1; s[n++]=0; s[n++]=0; s[n++]=0;               /* mov edi,1 */
    s[n++]=0x45; s[n++]=0x31; s[n++]=0xc0;                             /* xor r8d,r8d */
    s[n++]=0x31; s[n++]=0xc9;                                          /* xor ecx,ecx */
    s[n++]=0x48; s[n++]=0xb8; const uint64_t host=(uint64_t)(uintptr_t)eoh_voice_log; memcpy(s+n,&host,8); n+=8;
    s[n++]=0xff; s[n++]=0xd0;                                          /* call rax */
    s[n++]=0x58;                                                       /* pop rax */
    s[n++]=0xc3;                                                       /* ret */
    if (n!=37) fail("internal: voice return stub layout");
    memcpy(s+n,eoh_voice_prologue,6); n+=6;                            /* tramp: */
    s[n++]=0xff; s[n++]=0x25; memset(s+n,0,4); n+=4; memcpy(s+n,&resume,8); n+=8;
    return n;
}
static void eoh_voice_log_install(uint64_t size) {
    const char *e=getenv("SPARTAN_EOH_VOICE_LOG");
    if (!e || strcmp(e,"1")) return;
    static const struct { uint64_t at; uint32_t kind; } hooks[]={
        {0x3964a0,0},{0x395430,1},{0x397310,2},{0x8a8c70,3},{0x8fe880,4},{0x8fe7b0,4},{0x8fe140,5},{0x8d3980,6},{0x8d3af0,7}};
    const size_t count=sizeof(hooks)/sizeof(*hooks);
    for (size_t i=0;i<count;++i)
        if (hooks[i].at+6>size || memcmp(image+hooks[i].at,eoh_voice_prologue,6)) {
            printf("Runtime: voice log unavailable: unexpected code at 0x%" PRIx64 "\n",hooks[i].at);
            return;
        }
    unsigned char *stubs=allocate(page_size);
    unsigned used=0;
    uint64_t entry[sizeof(hooks)/sizeof(*hooks)];
    for (size_t i=0;i<count;++i) {
        entry[i]=used;
        const uint64_t resume=(uint64_t)(uintptr_t)(image+hooks[i].at+6);
        used+=hooks[i].kind==1 ? eoh_voice_return_stub(stubs+used,resume) : eoh_voice_entry_stub(stubs+used,hooks[i].kind,resume);
        used=(used+15)&~15u;
    }
    protect(stubs,page_size,1|4);
    for (size_t i=0;i<count;++i) {
        unsigned char *page=(unsigned char *)((uintptr_t)(image+hooks[i].at) & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        const int ok=install_jump(hooks[i].at,6,stubs+entry[i]);
        protect(page,0x2000,1|4);
        if (!ok) fail("voice log stub out of jump range");
    }
    eoh_voice_stubs=stubs;
    eoh_voice_image_size=size;
    clock_gettime(CLOCK_MONOTONIC,&eoh_voice_start);
    printf("Runtime: voice log on (SPARTAN_EOH_VOICE_LOG=1), stubs at %p\n",(void *)stubs);
}

/* SPARTAN_EOH_HEALTH_LOG=1: one "Health:" line per health change, to compare damage and healing
 * between 30 and 60 FPS. Every change goes through FUN_0051a300(health, clamp) with the signed
 * amount in xmm0 (negative: damage; callers 0x519eb1, 0x519fcb, 0x51a03d, 0x51a1c5). The health
 * object holds the current value at +0x18 and one bar's size at +0x84. The line has the time since
 * the log started (ms), the object, the amount, the value before it, the bar size and the caller. */
static struct timespec eoh_health_start;
static uint64_t eoh_health_image_size;
static volatile long long eoh_rush_until=-1;   /* SPARTAN_EOH_RUSH_LOG: -1 off, else log frames until this time (ms) */
static int eoh_health_read(uint64_t at, uint64_t *value) {
#ifdef _WIN32
    SIZE_T got=0;
    return at && ReadProcessMemory(GetCurrentProcess(),(const void *)(uintptr_t)at,value,8,&got) && got==8;
#else
    if (!at) return 0;
    memcpy(value,(const void *)(uintptr_t)at,8);
    return 1;
#endif
}
static ABI void eoh_health_log(uint64_t health, uint32_t clamp, uint64_t caller, uint64_t frame, float amount) {
    struct timespec now; clock_gettime(CLOCK_MONOTONIC,&now);
    long long ms=(long long)(now.tv_sec-eoh_health_start.tv_sec)*1000+(now.tv_nsec-eoh_health_start.tv_nsec)/1000000;
    float before=0, bar=0;
    if (health) { memcpy(&before,(const void *)(uintptr_t)(health+0x18),4); memcpy(&bar,(const void *)(uintptr_t)(health+0x84),4); }
    if (amount<0 && eoh_rush_until>=0) eoh_rush_until=ms+3000;   /* SPARTAN_EOH_RUSH_LOG window */
    const uint64_t at=caller-(uint64_t)(uintptr_t)image;
    /* Up the frame-pointer chain: the callers of the caller (rbp is the caller's frame here). */
    uint64_t up[4]={0,0,0,0};
    for (int i=0;i<4 && frame;++i) {
        uint64_t ret=0, next=0;
        if (!eoh_health_read(frame+8,&ret) || !eoh_health_read(frame,&next)) break;
        ret-=(uint64_t)(uintptr_t)image;
        up[i]=ret<eoh_health_image_size ? ret : 0;
        frame=next>frame ? next : 0;
    }
    printf("Health: %lld obj=%llx amount=%.3f before=%.3f bar=%.3f clamp=%u caller=0x%llx up=0x%llx,0x%llx,0x%llx,0x%llx\n",ms,
           (unsigned long long)health,(double)amount,(double)before,(double)bar,clamp,
           (unsigned long long)(at<eoh_health_image_size ? at : 0),
           (unsigned long long)up[0],(unsigned long long)up[1],(unsigned long long)up[2],(unsigned long long)up[3]);
    fflush(stdout);
}
static void eoh_health_log_install(uint64_t size) {
    const char *e=getenv("SPARTAN_EOH_HEALTH_LOG");
    if (!e || strcmp(e,"1")) return;
    enum { CHANGE=0x51a300 };
    static const unsigned char prologue[6]={0x55,0x48,0x89,0xe5,0x53,0x50};   /* push rbp; mov rbp,rsp; push rbx; push rax */
    if (CHANGE+6>size || memcmp(image+CHANGE,prologue,6)) {
        printf("Runtime: health log unavailable: unexpected code at 0x%x\n",(unsigned)CHANGE);
        return;
    }
    /* 9 pushes keep rsp 16-byte aligned; xmm0 (the amount) is kept across the call. rdi and esi
     * already hold the first two arguments, xmm0 the float. */
    static const unsigned char head[]={0x57,0x56,0x52,0x51,0x41,0x50,0x41,0x51,0x50,0x41,0x52,0x41,0x53,
                                       0x48,0x83,0xec,0x10,            /* sub rsp,16 */
                                       0xf3,0x0f,0x7f,0x04,0x24,       /* movdqu [rsp],xmm0 */
                                       0x48,0x8b,0x54,0x24,0x58,       /* mov rdx,[rsp+0x58]: caller */
                                       0x48,0x89,0xe9,                 /* mov rcx,rbp: the caller's frame */
                                       0x48,0xb8};                     /* mov rax,host */
    static const unsigned char tail[]={0xff,0xd0,                      /* call rax */
                                       0xf3,0x0f,0x6f,0x04,0x24,       /* movdqu xmm0,[rsp] */
                                       0x48,0x83,0xc4,0x10,            /* add rsp,16 */
                                       0x41,0x5b,0x41,0x5a,0x58,0x41,0x59,0x41,0x58,0x59,0x5a,0x5e,0x5f};
    unsigned char *s=allocate(page_size);
    unsigned n=0;
    const uint64_t host=(uint64_t)(uintptr_t)eoh_health_log, resume=(uint64_t)(uintptr_t)(image+CHANGE+6);
    memcpy(s+n,head,sizeof(head)); n+=sizeof(head);
    memcpy(s+n,&host,8); n+=8;
    memcpy(s+n,tail,sizeof(tail)); n+=sizeof(tail);
    memcpy(s+n,prologue,6); n+=6;
    s[n++]=0xff; s[n++]=0x25; memset(s+n,0,4); n+=4; memcpy(s+n,&resume,8);   /* jmp [rip+0] */
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+CHANGE) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(CHANGE,6,s);
    protect(page,0x2000,1|4);
    if (!ok) fail("health log stub out of jump range");
    eoh_health_image_size=size;
    clock_gettime(CLOCK_MONOTONIC,&eoh_health_start);
    printf("Runtime: health log on (SPARTAN_EOH_HEALTH_LOG=1)\n");
}

/* SPARTAN_EOH_RUSH_LOG=1 (diagnostic, needs SPARTAN_EOH_HEALTH_LOG=1): one "Frame:" line per
 * character per game frame for 3 s after every loss of health, to see how an attack's animation
 * advances at 30 and 60 FPS. Hook on the entry of FUN_004fbb00 (ccPlayerUnit Phase1, rdi: the
 * character). The line has the time (ms, same clock as "Health:"), EOH_PARITY, the character, its
 * vtable, the action controller (character + 0xaa8): action id +0x4c90, whole-frame counter +0x4ce8,
 * timer +0x4cf4, frame accumulator +0x4d54 and its floor +0x4d58; the character's +0xc4, +0x54c
 * (animation speed) and +0xaa4; the battle time scale (0x2237ab8); and eight dwords of the
 * animation object ([character + 0x6158] + 0x60: +0x6c is the time the events compare against). */
static unsigned char *eoh_rush_stub; /* for SPARTAN_EOH_DUMP_PATCHES */
static uint32_t eoh_rush_read(uint64_t at) {
    uint64_t v=0;
    return eoh_health_read(at,&v) ? (uint32_t)v : 0xdeadbeef;
}
static float eoh_rush_float(uint64_t at) {
    const uint32_t v=eoh_rush_read(at);
    float f; memcpy(&f,&v,4);
    return f;
}
static ABI void eoh_rush_log(uint64_t who) {
    if (eoh_rush_until<0 || !who) return;
    struct timespec now; clock_gettime(CLOCK_MONOTONIC,&now);
    const long long ms=(long long)(now.tv_sec-eoh_health_start.tv_sec)*1000+(now.tv_nsec-eoh_health_start.tv_nsec)/1000000;
    if (ms>eoh_rush_until) return;
    uint64_t vtable=0, anim=0;
    eoh_health_read(who,&vtable);
    eoh_health_read(who+0x6158,&anim);
    const uint64_t act=who+0xaa8;
    uint32_t a[8];
    for (int i=0;i<8;++i) a[i]=anim ? eoh_rush_read(anim+0x60+4*i) : 0;
    printf("Frame: %lld parity=%u who=%llx vt=0x%llx act=0x%x count=%d timer=%.3f acc=%.3f floor=%d c4=%d speed=%.3f aa4=%.3f scale=%.3f anim=%x,%x,%x,%x,%x,%x,%x,%x\n",
           ms,(unsigned)image[EOH_PARITY],(unsigned long long)who,
           (unsigned long long)(vtable-(uint64_t)(uintptr_t)image),
           eoh_rush_read(act+0x4c90),(int)eoh_rush_read(act+0x4ce8),(double)eoh_rush_float(act+0x4cf4),
           (double)eoh_rush_float(act+0x4d54),(int)eoh_rush_read(act+0x4d58),
           (int)eoh_rush_read(who+0xc4),(double)eoh_rush_float(who+0x54c),(double)eoh_rush_float(who+0xaa4),
           (double)eoh_rush_float((uint64_t)(uintptr_t)image+0x2237ab8),
           a[0],a[1],a[2],a[3],a[4],a[5],a[6],a[7]);
}
static ABI void eoh_hit_log(uint64_t limiter, uint32_t target, uint64_t caller, uint64_t frame) {
    struct timespec now; clock_gettime(CLOCK_MONOTONIC,&now);
    const long long ms=(long long)(now.tv_sec-eoh_health_start.tv_sec)*1000+(now.tv_nsec-eoh_health_start.tv_nsec)/1000000;
    uint64_t up[3]={0,0,0};
    for (int i=0;i<3 && frame;++i) {
        uint64_t ret=0, next=0;
        if (!eoh_health_read(frame+8,&ret) || !eoh_health_read(frame,&next)) break;
        ret-=(uint64_t)(uintptr_t)image;
        up[i]=ret<eoh_health_image_size ? ret : 0;
        frame=next>frame ? next : 0;
    }
    printf("Hit: %lld parity=%u limiter=%llx target=%u interval=%.3f max=%d caller=0x%llx up=0x%llx,0x%llx,0x%llx\n",
           ms,(unsigned)image[EOH_PARITY],(unsigned long long)limiter,target,
           (double)eoh_rush_float(limiter+8),(int)eoh_rush_read(limiter+0xc),
           (unsigned long long)(caller-(uint64_t)(uintptr_t)image),
           (unsigned long long)up[0],(unsigned long long)up[1],(unsigned long long)up[2]);
}
/* "Dmg:" lines: FUN_01127aa0(receiver, record, ...) applies one queued hit to a player. One line
 * per call with the record's fields that say who attacked and how, the frame stamp on the record
 * and the battle frame counter now, and six return addresses. */
static ABI void eoh_dmg_log(uint64_t receiver, uint64_t rec, uint64_t caller, uint64_t frame) {
    struct timespec now; clock_gettime(CLOCK_MONOTONIC,&now);
    const long long ms=(long long)(now.tv_sec-eoh_health_start.tv_sec)*1000+(now.tv_nsec-eoh_health_start.tv_nsec)/1000000;
    uint64_t up[6]={0,0,0,0,0,0};
    for (int i=0;i<6 && frame;++i) {
        uint64_t ret=0, next=0;
        if (!eoh_health_read(frame+8,&ret) || !eoh_health_read(frame,&next)) break;
        ret-=(uint64_t)(uintptr_t)image;
        up[i]=ret<eoh_health_image_size ? ret : 0;
        frame=next>frame ? next : 0;
    }
    uint64_t mgr=0, timer=0;
    uint32_t counter=0;
    if (eoh_health_read((uint64_t)(uintptr_t)image+0x2094a60,&mgr) && mgr && eoh_health_read(mgr+0x28,&timer) && timer)
        counter=eoh_rush_read(timer+0x238);
    printf("Dmg: %lld parity=%u recv=%llx rec=%llx kind=%u src=%u id1e4=%u id1ec=%u dmgid=%d type=%u atk510=%u n520=%d max524=%d stamp=%u now=%u caller=0x%llx up=0x%llx,0x%llx,0x%llx,0x%llx,0x%llx,0x%llx\n",
           ms,(unsigned)image[EOH_PARITY],(unsigned long long)receiver,(unsigned long long)rec,
           eoh_rush_read(rec+0x1d8),eoh_rush_read(rec+0x1dc),eoh_rush_read(rec+0x1e4),eoh_rush_read(rec+0x1ec),
           (int)(short)eoh_rush_read(rec+0x208),eoh_rush_read(rec+0x20c),eoh_rush_read(rec+0x510),
           (int)eoh_rush_read(rec+0x520),(int)eoh_rush_read(rec+0x524),eoh_rush_read(rec+0x548),counter,
           (unsigned long long)(caller-(uint64_t)(uintptr_t)image),
           (unsigned long long)up[0],(unsigned long long)up[1],(unsigned long long)up[2],
           (unsigned long long)up[3],(unsigned long long)up[4],(unsigned long long)up[5]);
}
/* "Sub:" lines: FUN_007f7120(damage manager, record) adds a raw hit record to a player. One
 * line per call with the record kind, damage id, attacker and eight return addresses, to find
 * the code that issues a scripted multi-hit attack. */
static ABI void eoh_submit_log(uint64_t manager, uint64_t rec, uint64_t caller, uint64_t frame) {
    (void)manager;
    struct timespec now; clock_gettime(CLOCK_MONOTONIC,&now);
    const long long ms=(long long)(now.tv_sec-eoh_health_start.tv_sec)*1000+(now.tv_nsec-eoh_health_start.tv_nsec)/1000000;
    uint64_t up[8]={0,0,0,0,0,0,0,0};
    for (int i=0;i<8 && frame;++i) {
        uint64_t ret=0, next=0;
        if (!eoh_health_read(frame+8,&ret) || !eoh_health_read(frame,&next)) break;
        ret-=(uint64_t)(uintptr_t)image;
        up[i]=ret<eoh_health_image_size ? ret : 0;
        frame=next>frame ? next : 0;
    }
    printf("Sub: %lld parity=%u kind=%u dmgid=%d id1e4=%u caller=0x%llx up=0x%llx,0x%llx,0x%llx,0x%llx,0x%llx,0x%llx,0x%llx,0x%llx\n",
           ms,(unsigned)image[EOH_PARITY],eoh_rush_read(rec+0x1d8),(int)(short)eoh_rush_read(rec+0x208),eoh_rush_read(rec+0x1e4),
           (unsigned long long)(caller-(uint64_t)(uintptr_t)image),
           (unsigned long long)up[0],(unsigned long long)up[1],(unsigned long long)up[2],(unsigned long long)up[3],
           (unsigned long long)up[4],(unsigned long long)up[5],(unsigned long long)up[6],(unsigned long long)up[7]);
}
/* SPARTAN_EOH_AUDIT=1: 60 FPS speed audit. Compare a 30 FPS and a 60 FPS run of the same match-up
 * (tools/eoh-drive/audit_compare.py); anything that runs about twice as fast at 60 FPS is a missed
 * frame counter. Same Phase1 hook as the rush log (one call per character per game frame).
 *  - "Act:" one line per action change of a character: the action id that ended, how long it ran
 *    (ms of game time: gaps over 100 ms, pauses and loads, count as 100 ms), the game frames it
 *    ran, its whole-frame counter (+0x4ce8) on its last frame, and the next action id.
 *  - "AuditChar:" / "AuditScan:" at the end of the run (and when a character's slot is reused):
 *    for every dword of the character object (0x6160 bytes) that changed at least once a second,
 *    how much it rose and fell per second, read as a float and as an int. A gauge or timer that
 *    fills per frame shows twice the rate at 60 FPS. */
enum { EOH_AUDIT_SLOTS=8, EOH_AUDIT_SCAN=0x6160, EOH_AUDIT_WORDS=EOH_AUDIT_SCAN/4 };
typedef struct {
    uint64_t who, vt;
    uint32_t act, last_count;
    long long act_start_us, act_frames;
    long long last_us, active_us, frames, seen_us;
    int have_prev;
    unsigned char prev[EOH_AUDIT_SCAN], cur[EOH_AUDIT_SCAN];
    double fpos[EOH_AUDIT_WORDS], fneg[EOH_AUDIT_WORDS], ipos[EOH_AUDIT_WORDS], ineg[EOH_AUDIT_WORDS];
    unsigned fchg[EOH_AUDIT_WORDS], ichg[EOH_AUDIT_WORDS];
    int trace_have;
    uint32_t trace_prev[0x100];
    uint32_t target;
    long long target_frame;
} EohAuditSlot;
static EohAuditSlot *eoh_audit;
static uint32_t eoh_audit_trace[16];
static int eoh_audit_trace_count;
static long long eoh_audit_now_us(void) {
    struct timespec now; clock_gettime(CLOCK_MONOTONIC,&now);
    return (long long)(now.tv_sec-eoh_health_start.tv_sec)*1000000+(now.tv_nsec-eoh_health_start.tv_nsec)/1000;
}
static int eoh_audit_copy(uint64_t at, void *out, size_t n) {
#ifdef _WIN32
    SIZE_T got=0;
    return ReadProcessMemory(GetCurrentProcess(),(const void *)(uintptr_t)at,out,n,&got) && got==n;
#else
    memcpy(out,(const void *)(uintptr_t)at,n);
    return 1;
#endif
}
static void eoh_audit_print_slot(EohAuditSlot *s) {
    if (!s->who || s->active_us<5000000) return;   /* under 5 s of game time: too short to compare */
    const double sec=s->active_us/1e6;
    printf("AuditChar: who=%llx vt=0x%llx seconds=%.1f frames=%lld\n",(unsigned long long)s->who,
           (unsigned long long)s->vt,sec,s->frames);
    for (unsigned i=0;i<EOH_AUDIT_WORDS;++i) {
        if (s->fchg[i]<sec && s->ichg[i]<sec) continue;
        printf("AuditScan: who=%llx off=0x%x fup=%.4g fdown=%.4g fchg=%.2f iup=%.4g idown=%.4g ichg=%.2f\n",
               (unsigned long long)s->who,i*4,s->fpos[i]/sec,s->fneg[i]/sec,s->fchg[i]/sec,
               s->ipos[i]/sec,s->ineg[i]/sec,s->ichg[i]/sec);
    }
    fflush(stdout);
}
static void eoh_audit_report(void) {
    if (!eoh_audit) return;
    for (int i=0;i<EOH_AUDIT_SLOTS;++i) eoh_audit_print_slot(&eoh_audit[i]);
    printf("Runtime: 60 FPS audit summary written (SPARTAN_EOH_AUDIT=1)\n");
}
static ABI void eoh_audit_frame(uint64_t who) {
    if (!eoh_audit || !who) return;
    const long long us=eoh_audit_now_us();
    EohAuditSlot *s=NULL, *oldest=&eoh_audit[0];
    for (int i=0;i<EOH_AUDIT_SLOTS;++i) {
        if (eoh_audit[i].who==who) { s=&eoh_audit[i]; break; }
        if (eoh_audit[i].seen_us<oldest->seen_us) oldest=&eoh_audit[i];
    }
    if (!s) {   /* a new character: reuse the slot seen longest ago */
        eoh_audit_print_slot(oldest);
        memset(oldest,0,sizeof(*oldest));
        s=oldest;
        s->who=who;
        eoh_health_read(who,&s->vt);
        s->vt-=(uint64_t)(uintptr_t)image;
        s->act=eoh_rush_read(who+0xaa8+0x4c90);
        s->act_start_us=0;
        s->last_us=us;
    }
    long long gap=us-s->last_us;
    if (gap>100000) gap=100000;
    s->active_us+=gap;
    s->last_us=s->seen_us=us;
    ++s->frames;
    const uint32_t act=eoh_rush_read(who+0xaa8+0x4c90);
    /* "Target:" one line per change of the character's lock-on target id ([character + 0x6140] +
     * 0x488, FUN_0049dd20; actions save it at +0x490 when they start and end when it changed). */
    {
        uint64_t tobj=0;
        if (eoh_health_read(who+0x6140,&tobj) && tobj) {
            const uint32_t tid=eoh_rush_read(tobj+0x488);
            if (tid!=s->target) {
                if (s->frames>1)
                    printf("Target: %lld who=%llx %d>%d after=%lld\n",us/1000,(unsigned long long)who,
                           (int)s->target,(int)tid,s->frames-s->target_frame);
                s->target=tid;
                s->target_frame=s->frames;
            }
        }
    }
    /* The action objects: controller + 0x18 + 8 * id (FUN_004f48d0), ids up to 0x15b. */
    uint64_t obj=0, objvt=0;
    if (act<=0x15b && eoh_health_read(who+0xaa8+0x18+8*(uint64_t)act,&obj) && obj) eoh_health_read(obj,&objvt);
    if (act!=s->act) {
        printf("Act: %lld who=%llx vt=0x%llx id=0x%x ms=%.1f frames=%lld count=%d next=0x%x nextvt=0x%llx\n",us/1000,
               (unsigned long long)who,(unsigned long long)s->vt,s->act,(s->active_us-s->act_start_us)/1000.0,
               s->act_frames,(int)s->last_count,act,
               (unsigned long long)(objvt ? objvt-(uint64_t)(uintptr_t)image : 0));
        s->act=act;
        s->act_start_us=s->active_us;
        s->act_frames=0;
        s->trace_have=0;
    }
    /* SPARTAN_EOH_AUDIT_TRACE=<hex id>,...: while a character is in one of these actions, one
     * "ActTrace:" line per frame with the action object's dwords (first 0x400 bytes) that changed
     * since the frame before, to find the counter that ends the action. */
    if (obj && eoh_audit_trace_count) {
        int traced=0;
        for (int i=0;i<eoh_audit_trace_count;++i) traced|=eoh_audit_trace[i]==act;
        if (traced) {
            uint32_t now_words[0x100];
            if (eoh_audit_copy(obj,now_words,sizeof(now_words))) {
                char line[2048]; int len=0;
                if (s->trace_have) {
                    for (int i=0;i<0x100 && len<(int)sizeof(line)-64;++i) {
                        if (now_words[i]==s->trace_prev[i]) continue;
                        float fa, fb; memcpy(&fa,&s->trace_prev[i],4); memcpy(&fb,&now_words[i],4);
                        const int32_t ia=(int32_t)s->trace_prev[i], ib=(int32_t)now_words[i];
                        if (ia>-100000 && ia<100000 && ib>-100000 && ib<100000)
                            len+=snprintf(line+len,sizeof(line)-len," +%x:%d>%d",i*4,ia,ib);
                        else if (isfinite(fa) && isfinite(fb) && fabsf(fb)<1e6f)
                            len+=snprintf(line+len,sizeof(line)-len," +%x:%g>%g",i*4,(double)fa,(double)fb);
                    }
                }
                uint64_t anim=0;   /* the current motion: [character + 0x6158] + 0x204 (FUN_00890110) */
                eoh_health_read(who+0x6158,&anim);
                /* acc: the frame accumulator (+0x4d54 of the controller); speed: the character's own
                 * speed +0xaa4 (FUN_00890190 returns it unless paused); anim: its animation speed
                 * +0x54c; scale: the battle time scale (0x2237ab8); parity: EOH_PARITY. */
                printf("ActTrace: %lld who=%llx id=0x%x f=%lld count=%d motion=0x%x acc=%.3f speed=%.3f anim=%.3f scale=%.3f parity=%u%s\n",
                       us/1000,(unsigned long long)who,act,s->act_frames,(int)eoh_rush_read(who+0xaa8+0x4ce8),
                       anim ? eoh_rush_read(anim+0x204) : 0,(double)eoh_rush_float(who+0xaa8+0x4d54),
                       (double)eoh_rush_float(who+0xaa4),(double)eoh_rush_float(who+0x54c),
                       (double)eoh_rush_float((uint64_t)(uintptr_t)image+0x2237ab8),(unsigned)image[EOH_PARITY],len ? line : "");
                memcpy(s->trace_prev,now_words,sizeof(now_words));
                s->trace_have=1;
            }
        }
    }
    ++s->act_frames;
    s->last_count=eoh_rush_read(who+0xaa8+0x4ce8);
    if (!eoh_audit_copy(who,s->cur,EOH_AUDIT_SCAN)) { s->have_prev=0; return; }
    if (s->have_prev) {
        for (unsigned i=0;i<EOH_AUDIT_WORDS;++i) {
            uint32_t a, b;
            memcpy(&a,s->prev+4*i,4); memcpy(&b,s->cur+4*i,4);
            if (a==b) continue;
            float fa, fb; memcpy(&fa,&a,4); memcpy(&fb,&b,4);
            if (isfinite(fa) && isfinite(fb) && fabsf(fa)<1e7f && fabsf(fb)<1e7f &&
                (fabsf(fa)>1e-6f || fa==0) && (fabsf(fb)>1e-6f || fb==0)) {
                const double d=(double)fb-(double)fa;
                if (d>0) s->fpos[i]+=d; else s->fneg[i]-=d;
                ++s->fchg[i];
            }
            const int32_t ia=(int32_t)a, ib=(int32_t)b;
            if (ia>-1000000 && ia<1000000 && ib>-1000000 && ib<1000000) {
                const double d=(double)ib-(double)ia;
                if (d>0) s->ipos[i]+=d; else s->ineg[i]-=d;
                ++s->ichg[i];
            }
        }
    }
    memcpy(s->prev,s->cur,EOH_AUDIT_SCAN);
    s->have_prev=1;
}
/* The Phase1 hook's host: the audit, then the rush log (each does nothing when it is off). */
static ABI void eoh_phase1_log(uint64_t who) {
    eoh_audit_frame(who);
    eoh_rush_log(who);
}
/* SPARTAN_EOH_AUDIT_REQUEST=<hex id>,... (with SPARTAN_EOH_AUDIT=1): one "ActReq:" line per call
 * of the action change request FUN_004f3b50(controller, id, params) that asks for one of these
 * ids or comes while the character is in one of them, with the current id and six return
 * addresses, to find what keeps switching a character into or out of an action. */
static uint32_t eoh_audit_request[16];
static int eoh_audit_request_count;
static ABI void eoh_actreq_log(uint64_t ctrl, uint32_t id, uint64_t caller, uint64_t frame) {
    const uint32_t now=eoh_rush_read(ctrl+0x4c90);
    int wanted=0;
    for (int i=0;i<eoh_audit_request_count;++i) wanted|=eoh_audit_request[i]==id || eoh_audit_request[i]==now;
    if (!wanted) return;
    uint64_t up[6]={0,0,0,0,0,0};
    for (int i=0;i<6 && frame;++i) {
        uint64_t ret=0, next=0;
        if (!eoh_health_read(frame+8,&ret) || !eoh_health_read(frame,&next)) break;
        ret-=(uint64_t)(uintptr_t)image;
        up[i]=ret<0x3000000 ? ret : 0;
        frame=next>frame ? next : 0;
    }
    printf("ActReq: %lld who=%llx now=0x%x id=0x%x caller=0x%llx up=0x%llx,0x%llx,0x%llx,0x%llx,0x%llx,0x%llx\n",
           eoh_audit_now_us()/1000,(unsigned long long)(ctrl-0xaa8),now,id,
           (unsigned long long)(caller-(uint64_t)(uintptr_t)image),
           (unsigned long long)up[0],(unsigned long long)up[1],(unsigned long long)up[2],
           (unsigned long long)up[3],(unsigned long long)up[4],(unsigned long long)up[5]);
}
static void eoh_rush_log_install(uint64_t size) {
    const char *e=getenv("SPARTAN_EOH_RUSH_LOG"), *a=getenv("SPARTAN_EOH_AUDIT");
    int rush=e && !strcmp(e,"1");
    const int audit=a && !strcmp(a,"1");
    if (!rush && !audit) return;
    enum { PHASE1=0x4fbb00 };
    static const unsigned char prologue[7]={0x55,0x48,0x89,0xe5,0x41,0x56,0x53};   /* push rbp; mov rbp,rsp; push r14; push rbx */
    if (PHASE1+7>size || memcmp(image+PHASE1,prologue,7)) {
        printf("Runtime: rush log and 60 FPS audit unavailable (unexpected code at 0x%x)\n",(unsigned)PHASE1);
        return;
    }
    if (rush && !eoh_health_image_size) {
        printf("Runtime: rush log unavailable (needs SPARTAN_EOH_HEALTH_LOG=1)\n");
        rush=0;
        if (!audit) return;
    }
    if (audit) {
        eoh_audit=calloc(EOH_AUDIT_SLOTS,sizeof(EohAuditSlot));
        if (!eoh_audit) fail("cannot allocate the 60 FPS audit");
        if (!eoh_health_image_size) clock_gettime(CLOCK_MONOTONIC,&eoh_health_start);
        const char *t=getenv("SPARTAN_EOH_AUDIT_TRACE");
        while (t && *t && eoh_audit_trace_count<16) {
            char *end;
            const unsigned long id=strtoul(t,&end,16);
            if (end==t) break;
            eoh_audit_trace[eoh_audit_trace_count++]=(uint32_t)id;
            t=*end==',' ? end+1 : end;
        }
        printf("Runtime: 60 FPS audit on (SPARTAN_EOH_AUDIT=1): Act: lines, AuditScan: lines at the end\n");
    }
    unsigned char *s=allocate(page_size);
    unsigned n=0;
    const uint64_t host=(uint64_t)(uintptr_t)eoh_phase1_log, resume=(uint64_t)(uintptr_t)(image+PHASE1+7);
    s[n++]=0x57;                                                   /* push rdi (rsp is 16-byte aligned after it) */
    s[n++]=0x48; s[n++]=0xb8; memcpy(s+n,&host,8); n+=8;           /* mov rax,host */
    s[n++]=0xff; s[n++]=0xd0;                                      /* call rax */
    s[n++]=0x5f;                                                   /* pop rdi */
    memcpy(s+n,prologue,7); n+=7;
    s[n++]=0xff; s[n++]=0x25; memset(s+n,0,4); n+=4; memcpy(s+n,&resume,8);   /* jmp [rip+0] */
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+PHASE1) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(PHASE1,7,s);
    protect(page,0x2000,1|4);
    if (!ok) fail("rush log stub out of jump range");
    const char *req=audit ? getenv("SPARTAN_EOH_AUDIT_REQUEST") : NULL;
    while (req && *req && eoh_audit_request_count<16) {
        char *end;
        const unsigned long id=strtoul(req,&end,16);
        if (end==req) break;
        eoh_audit_request[eoh_audit_request_count++]=(uint32_t)id;
        req=*end==',' ? end+1 : end;
    }
    if (eoh_audit_request_count) {
        enum { REQUEST=0x4f3b50 };
        static const unsigned char entry[6]={0x55,0x48,0x89,0xe5,0x41,0x57};   /* push rbp; mov rbp,rsp; push r15 */
        if (REQUEST+6<=size && !memcmp(image+REQUEST,entry,6)) {
            unsigned char *h=s+320;
            unsigned k=0;
            const uint64_t req_host=(uint64_t)(uintptr_t)eoh_actreq_log, back=(uint64_t)(uintptr_t)(image+REQUEST+6);
            protect(s,page_size,1|2);
            h[k++]=0x57; h[k++]=0x56; h[k++]=0x52; h[k++]=0x51; h[k++]=0x41; h[k++]=0x50;   /* push rdi,rsi,rdx,rcx,r8 (16-byte aligned) */
            h[k++]=0x48; h[k++]=0x8b; h[k++]=0x54; h[k++]=0x24; h[k++]=0x28; /* mov rdx,[rsp+0x28]: caller */
            h[k++]=0x48; h[k++]=0x89; h[k++]=0xe9;                         /* mov rcx,rbp: the caller's frame */
            h[k++]=0x48; h[k++]=0xb8; memcpy(h+k,&req_host,8); k+=8;       /* mov rax,host */
            h[k++]=0xff; h[k++]=0xd0;                                      /* call rax */
            h[k++]=0x41; h[k++]=0x58; h[k++]=0x59; h[k++]=0x5a; h[k++]=0x5e; h[k++]=0x5f;   /* pop r8,rcx,rdx,rsi,rdi */
            memcpy(h+k,entry,6); k+=6;
            h[k++]=0xff; h[k++]=0x25; memset(h+k,0,4); k+=4; memcpy(h+k,&back,8);   /* jmp [rip+0] */
            protect(s,page_size,1|4);
            unsigned char *rpage=(unsigned char *)((uintptr_t)(image+REQUEST) & ~(uintptr_t)0xfff);
            protect(rpage,0x2000,1|2|4);
            const int rok=install_jump(REQUEST,6,h);
            protect(rpage,0x2000,1|4);
            if (!rok) fail("action request log stub out of jump range");
            printf("Runtime: action request log on for %d ids (SPARTAN_EOH_AUDIT_REQUEST)\n",eoh_audit_request_count);
        }
    }
    if (!rush) {   /* the audit alone: Phase1 only */
        eoh_rush_stub=s;
        return;
    }
    /* "Hit:" lines: FUN_00314d90(limiter, target id) counts a hit on an attack collision and
     * starts its cooldown (limiter +8: the interval, float; +0xc: the most hits). One line per
     * call with the time, EOH_PARITY, the limiter, the target, both values, the caller and three
     * return addresses up the frame chain, to see which code paces a multi-hit attack. */
    {
        enum { COUNT_HIT=0x314d90 };
        static const unsigned char entry[6]={0x55,0x48,0x89,0xe5,0x53,0x50};   /* push rbp; mov rbp,rsp; push rbx; push rax */
        if (COUNT_HIT+6<=size && !memcmp(image+COUNT_HIT,entry,6)) {
            unsigned char *h=s+128;
            unsigned k=0;
            const uint64_t hit_host=(uint64_t)(uintptr_t)eoh_hit_log, back=(uint64_t)(uintptr_t)(image+COUNT_HIT+6);
            protect(s,page_size,1|2);
            h[k++]=0x57; h[k++]=0x56;                                      /* push rdi; push rsi */
            h[k++]=0x48; h[k++]=0x83; h[k++]=0xec; h[k++]=0x08;            /* sub rsp,8 (16-byte aligned) */
            h[k++]=0x48; h[k++]=0x8b; h[k++]=0x54; h[k++]=0x24; h[k++]=0x18; /* mov rdx,[rsp+0x18]: caller */
            h[k++]=0x48; h[k++]=0x89; h[k++]=0xe9;                         /* mov rcx,rbp: the caller's frame */
            h[k++]=0x48; h[k++]=0xb8; memcpy(h+k,&hit_host,8); k+=8;       /* mov rax,host */
            h[k++]=0xff; h[k++]=0xd0;                                      /* call rax */
            h[k++]=0x48; h[k++]=0x83; h[k++]=0xc4; h[k++]=0x08;            /* add rsp,8 */
            h[k++]=0x5e; h[k++]=0x5f;                                      /* pop rsi; pop rdi */
            memcpy(h+k,entry,6); k+=6;
            h[k++]=0xff; h[k++]=0x25; memset(h+k,0,4); k+=4; memcpy(h+k,&back,8);   /* jmp [rip+0] */
            protect(s,page_size,1|4);
            unsigned char *hpage=(unsigned char *)((uintptr_t)(image+COUNT_HIT) & ~(uintptr_t)0xfff);
            protect(hpage,0x2000,1|2|4);
            const int hok=install_jump(COUNT_HIT,6,h);
            protect(hpage,0x2000,1|4);
            if (!hok) fail("hit log stub out of jump range");
        }
    }
    {
        enum { APPLY_DMG=0x1127aa0 };
        static const unsigned char entry[6]={0x55,0x48,0x89,0xe5,0x41,0x57};   /* push rbp; mov rbp,rsp; push r15 */
        if (APPLY_DMG+6<=size && !memcmp(image+APPLY_DMG,entry,6)) {
            unsigned char *h=s+192;
            unsigned k=0;
            const uint64_t dmg_host=(uint64_t)(uintptr_t)eoh_dmg_log, back=(uint64_t)(uintptr_t)(image+APPLY_DMG+6);
            protect(s,page_size,1|2);
            h[k++]=0x57; h[k++]=0x56; h[k++]=0x52; h[k++]=0x51; h[k++]=0x41; h[k++]=0x50;   /* push rdi,rsi,rdx,rcx,r8 (16-byte aligned) */
            h[k++]=0x48; h[k++]=0x8b; h[k++]=0x54; h[k++]=0x24; h[k++]=0x28; /* mov rdx,[rsp+0x28]: caller */
            h[k++]=0x48; h[k++]=0x89; h[k++]=0xe9;                         /* mov rcx,rbp: the caller's frame */
            h[k++]=0x48; h[k++]=0xb8; memcpy(h+k,&dmg_host,8); k+=8;       /* mov rax,host */
            h[k++]=0xff; h[k++]=0xd0;                                      /* call rax */
            h[k++]=0x41; h[k++]=0x58; h[k++]=0x59; h[k++]=0x5a; h[k++]=0x5e; h[k++]=0x5f;   /* pop r8,rcx,rdx,rsi,rdi */
            memcpy(h+k,entry,6); k+=6;
            h[k++]=0xff; h[k++]=0x25; memset(h+k,0,4); k+=4; memcpy(h+k,&back,8);   /* jmp [rip+0] */
            protect(s,page_size,1|4);
            unsigned char *dpage=(unsigned char *)((uintptr_t)(image+APPLY_DMG) & ~(uintptr_t)0xfff);
            protect(dpage,0x2000,1|2|4);
            const int dok=install_jump(APPLY_DMG,6,h);
            protect(dpage,0x2000,1|4);
            if (!dok) fail("damage log stub out of jump range");
        }
    }
    {
        enum { SUBMIT_DMG=0x7f7120 };
        static const unsigned char entry[6]={0x55,0x48,0x89,0xe5,0x53,0x50};   /* push rbp; mov rbp,rsp; push rbx; push rax */
        if (SUBMIT_DMG+6<=size && !memcmp(image+SUBMIT_DMG,entry,6)) {
            unsigned char *h=s+256;
            unsigned k=0;
            const uint64_t sub_host=(uint64_t)(uintptr_t)eoh_submit_log, back=(uint64_t)(uintptr_t)(image+SUBMIT_DMG+6);
            protect(s,page_size,1|2);
            h[k++]=0x57; h[k++]=0x56; h[k++]=0x52; h[k++]=0x51; h[k++]=0x41; h[k++]=0x50;   /* push rdi,rsi,rdx,rcx,r8 (16-byte aligned) */
            h[k++]=0x48; h[k++]=0x8b; h[k++]=0x54; h[k++]=0x24; h[k++]=0x28; /* mov rdx,[rsp+0x28]: caller */
            h[k++]=0x48; h[k++]=0x89; h[k++]=0xe9;                         /* mov rcx,rbp: the caller's frame */
            h[k++]=0x48; h[k++]=0xb8; memcpy(h+k,&sub_host,8); k+=8;       /* mov rax,host */
            h[k++]=0xff; h[k++]=0xd0;                                      /* call rax */
            h[k++]=0x41; h[k++]=0x58; h[k++]=0x59; h[k++]=0x5a; h[k++]=0x5e; h[k++]=0x5f;   /* pop r8,rcx,rdx,rsi,rdi */
            memcpy(h+k,entry,6); k+=6;
            h[k++]=0xff; h[k++]=0x25; memset(h+k,0,4); k+=4; memcpy(h+k,&back,8);   /* jmp [rip+0] */
            protect(s,page_size,1|4);
            unsigned char *bpage=(unsigned char *)((uintptr_t)(image+SUBMIT_DMG) & ~(uintptr_t)0xfff);
            protect(bpage,0x2000,1|2|4);
            const int bok=install_jump(SUBMIT_DMG,6,h);
            protect(bpage,0x2000,1|4);
            if (!bok) fail("damage submit log stub out of jump range");
        }
    }
    eoh_rush_stub=s;
    eoh_rush_until=0;
    printf("Runtime: rush log on (SPARTAN_EOH_RUSH_LOG=1)\n");
}

/* The engine's frames-per-second byte ([0x22391d8]+0x902, 30, set at boot by FUN_009e1f10 from
 * the boot config; ASBR's 30/60 option calls the same setter with 60) is read by 726 instructions
 * that turn seconds into game frames (eoh_fps_sites.h). Where such a count runs once per frame at
 * 60 FPS it lasts half as long, so those reads are where to look for 60 FPS timing bugs.
 *  - SPARTAN_EOH_FPS_SITES=1 (test): every read marks a byte; once per game frame (pad read) the
 *    marks are counted, and at each scene start and end one "FpsSites:" line lists, for the time
 *    since the last scene event, the game frames and how many of them each read ran on
 *    (tools/eoh-drive/fps_sites_report.py).
 *  - At 60 FPS the reads in eoh_fps60_sites (counts of an update that runs on every frame) see 60:
 *    their stub doubles the loaded byte (lea, flags untouched). SPARTAN_EOH_FPS60_SITES=0 turns
 *    this off for one launch. */
#include "eoh_fps_sites.h"
enum { EOH_FPS_SITES=sizeof(eoh_fps_site_list)/sizeof(*eoh_fps_site_list), EOH_FPS_SLOT=64 };
static const struct { uint32_t at; const char *what; } eoh_fps60_sites[]={
    /* ccSceneAutoSaveCaution (FUN_00863d20): holds the warning until its counter +0x138 (one per
     * scene update, every frame) reaches fps*5: 5567 ms at 30 FPS, 3033 ms at 60 FPS. */
    {0x863d57,"auto-save warning"},
    /* The network sign-in notice (FUN_008658c0, "netsys_first_signin", in ccSceneOnlineDataCheck):
     * the same fps*5 hold with its counter +0x14c; measured 151 updates at 60 FPS (2.5 s). */
    {0x8658eb,"network sign-in notice"},
    /* The 40 s time limit of online character and stage select (+0xe0 bit 1): a ccUiNet timer
     * (FUN_007a0a60 adds one per update, FUN_007a0d30 "time up" compares with the limit) gets
     * fps*40 from FUN_0082d3xx / FUN_00839xxx; its digits show (limit-count)/fps. The select
     * screens update on every frame at 60 FPS, so the limit ran out after 20 s. */
    {0x82d62d,"online select time limit"},{0x839887,"online select time limit"},{0x7a0ab0,"online select time limit"},
    /* Character draw effects (ccPlayerDrawDirector, updated from the per-character update
     * 0x4fc1c8 on every frame): 30 kinds of colour flash / pulse last 10/(60/fps) counts (5 at 30
     * FPS, 167 ms) and three more fps counts (1 s); +1 per update (FUN_01122c10, FUN_01122d30). */
    {0x7ec741,"character flash and pulse effects"},{0x7ec831,"character flash and pulse effects"},
    {0x7ec921,"character flash and pulse effects"},{0x7eca11,"character flash and pulse effects"},
    {0x7ecb01,"character flash and pulse effects"},{0x7ecc01,"character flash and pulse effects"},
    {0x7eccf1,"character flash and pulse effects"},{0x7ecde1,"character flash and pulse effects"},
    {0x7eced1,"character flash and pulse effects"},{0x7ecfcc,"character flash and pulse effects"},
    {0x7ed0c1,"character flash and pulse effects"},{0x7ed1b1,"character flash and pulse effects"},
    {0x7ed2a1,"character flash and pulse effects"},{0x7ed391,"character flash and pulse effects"},
    {0x7ed481,"character flash and pulse effects"},{0x7ed571,"character flash and pulse effects"},
    {0x7ed661,"character flash and pulse effects"},{0x7ed761,"character flash and pulse effects"},
    {0x7ed851,"character flash and pulse effects"},{0x7ed951,"character flash and pulse effects"},
    {0x7eda4c,"character flash and pulse effects"},{0x7edb59,"character flash and pulse effects"},
    {0x7edc69,"character flash and pulse effects"},{0x7edd79,"character flash and pulse effects"},
    {0x7ede89,"character flash and pulse effects"},{0x7edf99,"character flash and pulse effects"},
    {0x7ee0a9,"character flash and pulse effects"},{0x7ee1b9,"character flash and pulse effects"},
    {0x7ee2c9,"character flash and pulse effects"},{0x7ee3e7,"character flash and pulse effects"},
    {0x11230b8,"character flash and pulse effects"},{0x1123187,"character flash and pulse effects"},
    {0x1123254,"character flash and pulse effects"},
    /* A fight HUD element next to ccUiBattleOtherPlayerInfo (FUN_005aa990, every frame while it has
     * entries) steps to its next of 49 states when +0x370 (minus 1/fps per update) runs out: once
     * a second at 30 FPS, twice a second at 60. */
    {0x5aaa97,"fight HUD state cycle"},
};
/* SPARTAN_EOH_DEMO_SMOOTH=1 (test, see eoh_demo_smooth_install): reads that see 60 only while a
 * story cutscene runs (EOH_DEMO_NOW). An effect's speed +0x1a8 is +0x1a4 / fps when it is made
 * (FUN_00ae04xx); its update FUN_00ae2290 runs on every frame and moves its time +0x60 and its
 * animation by +0x1a8 * +0x1ac (+0x1ac = the scene's effect speed, [FUN_00a3f190()]+0xf0, 30.0 in
 * cutscenes from 0x5cda8b). In fights that product is 0.5 at 60 FPS; in cutscenes it stayed 1, so
 * effects played at double speed (measured 2026-12-02, same 104 s cutscene: 4014 effect updates at
 * 60 FPS against 3787 at 30, each effect living the same number of updates). */
static const struct { uint32_t at; const char *what; } eoh_fps60_demo_sites[]={
    {0xae0574,"cutscene effect speed"},
};
/* Reads that see 60 only while story exploration runs (EOH_FX_NOW: ccSceneAdvFreeWalk, no fight and
 * no cutscene in it). Measured 2026-12-16 (owner runs 20261216-050743-60fps / -054756-30fps): in
 * exploration the effect code runs on EVERY frame (0xae0574 and 0xae2541 on 94 of 94 frames at 60
 * FPS, 3827 of 3827 at 30), while in fights it runs on about every second frame (1276 and 979 of
 * 2402 frames), which is why fight effects already have the right speed. The scene effect speed
 * [FUN_00a3f190()]+0xf0 (0x2279a40) is 1.0 in both (explore-test base60, stage-test fxfight). So in
 * exploration the purple circles, sparkles and light pillars ran twice as fast. 0xae0574: an effect's
 * speed +0x1a8 = +0x1a4 / fps when it is made; the update moves the effect's time by +0x1a8 * +0x1ac
 * and sets it as the rate (+0x48) of a model effect's animation player, whose Advance (FUN_009e9690)
 * moves by steps * rate. So this one read halves both: checked in explore-test fix60b (exploration,
 * caller=ae2551 steps=100 rate=0.5, as in cutscenes; it was rate=1 before). The animation step itself
 * (3000 / fps at 0xae2541) must stay at 30: doubling it too gave steps=50 rate=0.5, half speed. */
static const struct { uint32_t at; const char *what; } eoh_fps60_explore_sites[]={
    {0xae0574,"exploration effect speed"},
    /* Particle emitters (FUN_00a39d20) emit rate / fps particles per update (fps read 0xa3a09f) and run on
     * every frame in exploration: owner runs 20261216-054756-30fps 3908 updates in 131 s (30/s), -062902-60fps
     * 3829 in 64 s (60/s). With the effect speed above fixed, each particle lives its full time, so twice
     * as many glowed on top of each other: purple circles and light rifts too bright (owner screenshots
     * 063006 / 063046). The same cause as the cutscene Stand aura (eoh_smooth_emit). Cutscenes keep that
     * fix; this read is for exploration only. */
    {0xa3a09f,"exploration particle emission"},
};
/* Smooth story cutscenes: on at 60 FPS. SPARTAN_EOH_DEMO_SMOOTH=0 turns them off, "pose" keeps only
 * the in-between poses, "effects" only the effect speed. Returns a mask: 1 poses, 2 effects. */
static int eoh_demo_smooth_wanted(void) {
    static int wanted=-1;
    if (wanted<0) {
        const char *e=getenv("SPARTAN_EOH_DEMO_SMOOTH");
        wanted=!eoh_60fps_active || !eoh_ui_gate_on ? 0 : !e || !strcmp(e,"1") ? 3 : !strcmp(e,"pose") ? 1 :
               !strcmp(e,"effects") ? 2 : 0;
    }
    return wanted;
}
static int eoh_fps_profile;                  /* SPARTAN_EOH_FPS_SITES=1 */
static volatile unsigned char *eoh_fps_hit;  /* one byte per site, set by its stub */
/* With the profiler, these sites also count every call ("FpsCalls:" next to each FpsSites line): FpsSites only
 * says on how many frames a read ran, not how often, so it cannot show particles made twice as often per
 * frame. All four are in functions that call others (no red zone), so the counter's pushfq is safe there. */
static const uint32_t eoh_fps_count_sites[]={0xae0574 /* particle made */,0xa3a09f /* nud emitter update */,
                                             0xa1abd5 /* effect manager */,0xae2541 /* model effect animation */};
#define EOH_FPS_COUNTS (sizeof(eoh_fps_count_sites)/sizeof(*eoh_fps_count_sites))
static volatile uint32_t *eoh_fps_calls;
static uint32_t eoh_fps_frames[EOH_FPS_SITES];
static uint32_t eoh_fps_interval_frames;
static long long eoh_fps_interval_us;
static char eoh_fps_label[72]="start";
static long long eoh_scene_us(void);
static void eoh_pad_frame(uint32_t buttons);
/* Reads still under suspicion (C:\eoh-pc\work\dha-re\fps_candidates.txt): with the profiler on,
 * each stretch of frames in which one of them runs gets a "FpsRun:" line when it ends (no read for
 * 8 frames): its real length, its length in frames and how many of those frames had a read. A
 * read on every frame means its update runs at 60 Hz; on every second frame, at 30 Hz. factor=
 * is the fight value the Kakyoin and Bites the Dust timers multiply by
 * (*(*(*(0x2094a60)+0x28)+0x20)+0x810), 0 outside fights. */
static const struct { uint32_t at; const char *what; } eoh_fps_runs[]={
    {0x143c5d,"Kakyoin special (Tear Off)"},{0x17ba1d,"Bites the Dust"},
    {0x23595b,"Mariah magnet"},{0x236bc1,"Mariah magnet"},
    {0x8a90b,"pit fall camera"},{0x8aa7b,"pit fall camera"},
    {0x20046b,"snipe"},{0x2015d2,"snipe"},{0x376c1d,"fight timer 376c1d"},
    {0xa3a09f,"particle emission"},{0xae0574,"particle update"},{0xae2541,"particle animation"},
};
#define EOH_FPS_RUNS (sizeof(eoh_fps_runs)/sizeof(*eoh_fps_runs))
static struct { int site; uint32_t first, last, hits; long long us; } eoh_fps_run[EOH_FPS_RUNS];
static uint32_t eoh_fps_frame_no;
static long long eoh_scene_us(void);
static float eoh_fps_run_factor(void) {
    const uint64_t *a=(const uint64_t *)(image+0x2094a60);
    if (!*a) return 0;
    const uint64_t b=*(const uint64_t *)(uintptr_t)(*a+0x28);
    if (!b) return 0;
    const uint64_t c=*(const uint64_t *)(uintptr_t)(b+0x20);
    if (!c) return 0;
    float f;
    memcpy(&f,(const void *)(uintptr_t)(c+0x810),4);
    return f;
}
static void eoh_fps_run_end(unsigned r) {
    printf("FpsRun: %x %s at=%lld ms=%.0f frames=%u hits=%u factor=%.3f\n",eoh_fps_runs[r].at,eoh_fps_runs[r].what,
           eoh_fps_run[r].us/1000,(eoh_scene_us()-eoh_fps_run[r].us)/1000.0,eoh_fps_run[r].last-eoh_fps_run[r].first+1,
           eoh_fps_run[r].hits,(double)eoh_fps_run_factor());
    fflush(stdout);
    eoh_fps_run[r].hits=0;
}
static void eoh_fps_sites_frame(void) {
    if (!eoh_fps_profile) return;
    ++eoh_fps_interval_frames;
    ++eoh_fps_frame_no;
    for (unsigned r=0;r<EOH_FPS_RUNS;++r) {
        const int i=eoh_fps_run[r].site;
        if (i<0) continue;
        if (eoh_fps_hit[i]) {
            if (eoh_fps_run[r].hits && eoh_fps_frame_no-eoh_fps_run[r].last>8) eoh_fps_run_end(r);
            if (!eoh_fps_run[r].hits) { eoh_fps_run[r].first=eoh_fps_frame_no; eoh_fps_run[r].us=eoh_scene_us(); }
            eoh_fps_run[r].last=eoh_fps_frame_no;
            ++eoh_fps_run[r].hits;
        } else if (eoh_fps_run[r].hits && eoh_fps_frame_no-eoh_fps_run[r].last>8) eoh_fps_run_end(r);
    }
    for (unsigned i=0;i<EOH_FPS_SITES;++i)
        if (eoh_fps_hit[i]) { eoh_fps_hit[i]=0; ++eoh_fps_frames[i]; }
}
static void eoh_fps_sites_dump(char sign, const char *next) {
    if (!eoh_fps_profile) return;
    const long long us=eoh_scene_us();
    printf("FpsSites: %lld ms=%.0f frames=%u in=%s",us/1000,(us-eoh_fps_interval_us)/1000.0,eoh_fps_interval_frames,eoh_fps_label);
    for (unsigned i=0;i<EOH_FPS_SITES;++i)
        if (eoh_fps_frames[i]) { printf(" %x=%u",eoh_fps_site_list[i],eoh_fps_frames[i]); eoh_fps_frames[i]=0; }
    putchar('\n');
    if (eoh_fps_calls) {
        printf("FpsCalls: %lld ms=%.0f in=%s",us/1000,(us-eoh_fps_interval_us)/1000.0,eoh_fps_label);
        for (unsigned c=0;c<EOH_FPS_COUNTS;++c) { printf(" %x=%u",eoh_fps_count_sites[c],eoh_fps_calls[c]); eoh_fps_calls[c]=0; }
        putchar('\n');
    }
    fflush(stdout);
    eoh_fps_interval_frames=0;
    eoh_fps_interval_us=us;
    snprintf(eoh_fps_label,sizeof(eoh_fps_label),"%c%s",sign,next && *next ? next : "?");
}
/* Story exploration at 60 FPS: one caller moves the clocks of 7 animated objects (FUN_002a0110 -> FUN_007ba920 at
 * 0x2a01c0; FUN_009e9690: frame += steps * rate) by a fixed 3000 / 30.0 = 100, one 30 FPS frame, on every frame, without
 * reading the frame rate. The particle emitters of the purple circles use such a clock as their timeline, so at 60 FPS
 * they made their bursts twice as often and the glow was too bright (measured 2026-12-16, explore-test n30 / n60: 187
 * against 376 bursts, 42.8 against 57.7 particles alive; D:/EoH recomp/exploration-60fps-2026-12-16-fix.md). During
 * exploration (as EOH_FX_NOW: no fight, no cutscene) these clocks take half a step at 60 FPS (test h2a: 192 bursts, 42.3
 * particles alive). The other fixed-step callers are left alone: 0x344548 already runs on every second frame, and
 * halving all of them removed effects (test h60). */
static int eoh_explore_now(void) { return eoh_explore_scene && !eoh_battle_now && !image[EOH_DEMO_NOW]; }
static ABI uint64_t eoh_explore_step(uint64_t object, int32_t step) {
    if (step==100 && eoh_explore_now()) step=50;
    return ((ABI uint64_t (*)(uint64_t,int32_t))(uintptr_t)(image+0x7ba920))(object,step);
}
static void eoh_explore_step_install(uint64_t size) {
    static const unsigned char call[5]={0xe8,0x5b,0xa7,0x51,0x00};   /* call FUN_007ba920 */
    enum { SITE=0x2a01c0 };
    if (SITE+5>size || memcmp(image+SITE,call,5)) {
        puts("Runtime: 60 FPS exploration animation steps unavailable (unexpected code at 0x2a01c0)");
        return;
    }
    unsigned char *s=allocate(page_size);
    eoh_host_thunk(s,(const void *)eoh_explore_step);
    protect(s,page_size,1|4);
    const int64_t delta=(int64_t)(uintptr_t)s-(int64_t)(uintptr_t)(image+SITE+5);
    if (delta<INT32_MIN || delta>INT32_MAX) fail("exploration animation step out of call range");
    const int32_t relative=(int32_t)delta;
    unsigned char *page=(unsigned char *)((uintptr_t)(image+SITE) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    memcpy(image+SITE+1,&relative,4);
    protect(page,0x2000,1|4);
    puts("Runtime: 60 FPS effects: animation clocks at 2a01c0 take half steps during story exploration");
}
/* Story exploration camera at 60 FPS (Ghidra 2026-12-16, D:/EoH recomp/exploration-60fps-2026-12-16-fix.md): the free
 * camera's stick handler (ccCameraOperatorDuelFree, vtable 0x1ea7400 slot 0x80, FUN_007e0910) turns the camera by
 * stick * 3.0 degrees up and down (float 0x15e2498, read at 0x7e099c and 0x7e0a6d; +0x208, kept in -17..60) and stick *
 * 5.0 sideways (float 0x15e249c, read at 0x7e09f1 and 0x7e0ae0; +0x20c, wraps at 180) on every update, without reading the frame rate, so at 60 FPS it turned twice as fast
 * (measured: explore-test c30 / c60). Those four multiplies read two floats of ours instead, set on every call of the
 * handler: the game's 3.0 and 5.0, or half of them during exploration at 60 FPS (as eoh_explore_now: no fight, no
 * cutscene). Only this handler reads those floats (Ghidra xrefs).
 * At any frame rate the hook also tells the mouse camera (runtime_pad.c) that this player's own free camera is running
 * and how far it turns; +0x274 is the player the camera belongs to. That changes nothing in the fight. Test:
 * SPARTAN_EOH_CAM_LOG=1 prints every update of the angles. */
typedef ABI void (*EohCamStick)(uint64_t self, uint64_t pad);
static EohCamStick eoh_cam_stick_original;
static volatile float *eoh_cam_turn;   /* [0] up and down, [1] sideways */
static int eoh_cam_half;               /* 60 FPS: half the turn per update during exploration */
/* The player this PC controls: the network object's own number (+0x40) in an online fight (+0x68), else the first. */
static int eoh_own_player(void) {
    const uint64_t sync=*(const uint64_t *)(image+0x20b0c88);   /* NET_SYNC */
    if (!sync || !*(const int32_t *)(uintptr_t)(sync+0x68)) return 0;
    return *(const int8_t *)(uintptr_t)(sync+0x40);
}
static ABI void eoh_cam_stick(uint64_t self, uint64_t pad) {
    static int log=-1;
    const float k=eoh_cam_half && eoh_explore_now() ? 0.5f : 1.0f;
    eoh_cam_turn[0]=3.0f*k; eoh_cam_turn[1]=5.0f*k;
    const int player=*(const int32_t *)(uintptr_t)(self+0x274), own=eoh_own_player();
    /* Not in a replayed frame: the fight may have been in the free camera then and be locked on now. */
    if (player==own && !runtime_r2_hidden()) runtime_pad_camera(5.0f*k,3.0f*k);
    eoh_cam_stick_original(self,pad);
    if (log<0) { const char *e=getenv("SPARTAN_EOH_CAM_LOG"); log=e && !strcmp(e,"1"); }
    if (log) printf("CamStick: player %d own %d side %.3f up %.3f\n",player,own,
                    *(const float *)(uintptr_t)(self+0x20c),*(const float *)(uintptr_t)(self+0x208));
}
static void eoh_explore_camera_install(uint64_t size) {
    enum { HANDLER=0x7e0910, PITCH_K=0x15e2498, YAW_K=0x15e249c };
    static const unsigned char head[6]={0x55,0x48,0x89,0xe5,0x41,0x57};   /* push rbp; mov rbp,rsp; push r15 */
    static const unsigned char mul[4]={0xc5,0xfa,0x59,0x05};              /* vmulss xmm0,xmm0,[rip+disp32] */
    static const struct { uint32_t at, k; } sites[4]={{0x7e099c,PITCH_K},{0x7e09f1,YAW_K},{0x7e0a6d,PITCH_K},{0x7e0ae0,YAW_K}};
    float yaw, pitch;
    if (YAW_K+4>size || memcmp(image+HANDLER,head,6)) { puts("Runtime: 60 FPS exploration camera turn unavailable (unexpected code)"); return; }
    memcpy(&yaw,image+YAW_K,4); memcpy(&pitch,image+PITCH_K,4);
    if (pitch!=3.0f || yaw!=5.0f) { puts("Runtime: 60 FPS exploration camera turn unavailable (unexpected turn speeds)"); return; }
    for (unsigned i=0;i<4;++i) {
        int32_t disp; memcpy(&disp,image+sites[i].at+4,4);
        if (memcmp(image+sites[i].at,mul,4) || (int64_t)sites[i].at+8+disp!=(int64_t)sites[i].k) {
            printf("Runtime: 60 FPS exploration camera turn unavailable (unexpected code at %x)\n",sites[i].at);
            return;
        }
    }
    eoh_cam_turn=(volatile float *)allocate(page_size);   /* low memory, read and write: the multiplies reach it */
    eoh_cam_turn[0]=3.0f; eoh_cam_turn[1]=5.0f;
    unsigned char *s=allocate(page_size);
    const uint64_t back=(uint64_t)(uintptr_t)(image+HANDLER+6);
    unsigned k=0;
    memcpy(s+k,head,6); k+=6;                                                     /* trampoline: the moved prologue */
    s[k++]=0xff; s[k++]=0x25; memset(s+k,0,4); k+=4; memcpy(s+k,&back,8); k+=8;  /* jmp [rip+0] */
    eoh_cam_stick_original=(EohCamStick)(uintptr_t)s;
    unsigned char *entry=s+64;
    eoh_host_thunk(entry,(const void *)eoh_cam_stick);
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+0x7e0000) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    for (unsigned i=0;i<4;++i) {
        const int64_t d=(int64_t)(uintptr_t)(eoh_cam_turn+(sites[i].k==YAW_K))-(int64_t)(uintptr_t)(image+sites[i].at+8);
        if (d<INT32_MIN || d>INT32_MAX) fail("exploration camera turn out of reach");
        const int32_t disp=(int32_t)d;
        memcpy(image+sites[i].at+4,&disp,4);
    }
    const int ok=install_jump(HANDLER,6,entry);
    protect(page,0x2000,1|4);
    if (!ok) fail("exploration camera stub out of jump range");
    if (eoh_cam_half) puts("Runtime: 60 FPS exploration camera: right-stick turn at half speed per frame during story exploration");
}
static void eoh_fps_sites_install(uint64_t size) {
    const char *e=getenv("SPARTAN_EOH_FPS_SITES");
    eoh_fps_profile=e && !strcmp(e,"1");
    const char *d=getenv("SPARTAN_EOH_FPS60_SITES");
    const int doubles=eoh_60fps_active && !(d && !strcmp(d,"0"));
    eoh_cam_half=doubles;
    eoh_explore_camera_install(size);   /* at 30 FPS too: the mouse camera needs it */
    if (!eoh_fps_profile && !doubles) {
        if (eoh_60fps_active) puts("Runtime: 60 FPS seconds-to-frames reads left at 30 (SPARTAN_EOH_FPS60_SITES=0)");
        return;
    }
    if (doubles) eoh_explore_step_install(size);
    const size_t code=round_page((size_t)EOH_FPS_SITES*EOH_FPS_SLOT);
    unsigned char *s=allocate(code+page_size);
    eoh_fps_hit=s+code;
    eoh_fps_calls=(volatile uint32_t *)(s+code+2048);   /* after the hit bytes, same page */
    unsigned watched=0, doubled=0, skipped=0;
    for (unsigned i=0;i<EOH_FPS_SITES;++i) {
        const uint64_t at=eoh_fps_site_list[i];
        /* 1: always doubled, 2: doubled while a story cutscene runs (EOH_DEMO_NOW), 3: while exploration
         * runs (EOH_FX_NOW), 4: while either runs */
        int twice=0;
        for (size_t j=0;doubles && j<sizeof(eoh_fps60_sites)/sizeof(*eoh_fps60_sites);++j)
            if (eoh_fps60_sites[j].at==at) twice=1;
        for (size_t j=0;doubles && (eoh_demo_smooth_wanted()&2) && j<sizeof(eoh_fps60_demo_sites)/sizeof(*eoh_fps60_demo_sites);++j)
            if (eoh_fps60_demo_sites[j].at==at) twice=2;
        for (size_t j=0;doubles && twice!=1 && j<sizeof(eoh_fps60_explore_sites)/sizeof(*eoh_fps60_explore_sites);++j)
            if (eoh_fps60_explore_sites[j].at==at) twice=twice==2 ? 4 : 3;
        if (!eoh_fps_profile && !twice) continue;
        /* movzx r32,byte [reg+0x902]: 0f b6 modrm 02 09 00 00, or with a REX prefix (r8-r15) */
        const unsigned char *b=image+at;
        const unsigned rex=(at+8<=size && b[0]>=0x40 && b[0]<=0x4f) ? b[0] : 0, len=rex ? 8 : 7;
        const unsigned char *op=b+(rex ? 1 : 0);
        if (at+len>size || op[0]!=0x0f || op[1]!=0xb6 || (op[2]>>6)!=2 || (op[2]&7)==4 ||
            op[3]!=0x02 || op[4]!=0x09 || op[5] || op[6]) { ++skipped; continue; }
        const unsigned reg=((op[2]>>3)&7) | ((rex&4) ? 8 : 0);
        unsigned char *t=s+(size_t)i*EOH_FPS_SLOT;
        unsigned k=0;
        if (eoh_fps_profile) {
            const int64_t rel=(int64_t)(uintptr_t)(eoh_fps_hit+i)-(int64_t)(uintptr_t)(t+7);
            if (rel<INT32_MIN || rel>INT32_MAX) fail("frame-rate read marks out of range");
            const int32_t r32=(int32_t)rel;
            t[k++]=0xc6; t[k++]=0x05; memcpy(t+k,&r32,4); k+=4; t[k++]=1;  /* mov byte [rip+mark],1 */
            for (unsigned c=0;c<EOH_FPS_COUNTS;++c) if (eoh_fps_count_sites[c]==at) {
                t[k++]=0x9c;                                                   /* pushfq */
                const int64_t crel=(int64_t)(uintptr_t)(eoh_fps_calls+c)-(int64_t)(uintptr_t)(t+k+6);
                if (crel<INT32_MIN || crel>INT32_MAX) fail("frame-rate call counter out of range");
                const int32_t c32=(int32_t)crel;
                t[k++]=0xff; t[k++]=0x05; memcpy(t+k,&c32,4); k+=4;            /* inc dword [rip+count] */
                t[k++]=0x9d;                                                   /* popfq */
            }
        }
        memcpy(t+k,b,len); k+=len;                                         /* the read, unchanged */
        unsigned skip_at=0;
        if (twice>=2 && reg!=4) {
            /* pushfq; cmp byte [rip+EOH_DEMO_NOW],0; (4: jne to the lea; cmp byte [rip+EOH_FX_NOW],0;)
             * je over the lea; lea; popfq. 3 tests EOH_FX_NOW only. */
            unsigned either_at=0;
            t[k++]=0x9c;
            for (int flag=0;flag<2;++flag) {
                if (flag==0 ? twice==3 : twice==2) continue;
                const int64_t rel=(int64_t)(uintptr_t)(image+(flag ? EOH_FX_NOW : EOH_DEMO_NOW))-(int64_t)(uintptr_t)(t+k+7);
                if (rel<INT32_MIN || rel>INT32_MAX) fail("cutscene frame-rate read out of range");
                const int32_t r32=(int32_t)rel;
                t[k++]=0x80; t[k++]=0x3d; memcpy(t+k,&r32,4); k+=4; t[k++]=0;
                if (flag==0 && twice==4) { t[k++]=0x75; either_at=k++; }
            }
            t[k++]=0x74; skip_at=k++;
            if (either_at) t[either_at]=(unsigned char)(k-either_at-1);   /* jne lands on the lea */
            if (twice>=3 && !eoh_fx_used) {   /* the scene hooks write EOH_FX_NOW: keep its code cave page writable */
                protect((unsigned char *)((uintptr_t)(image+EOH_FX_NOW) & ~(uintptr_t)0xfff),0x1000,1|2|4);
                eoh_fx_used=1;
            }
        }
        if (twice && reg!=4) {                                             /* lea reg32,[reg+reg] */
            if (reg>=8) t[k++]=0x47;
            t[k++]=0x8d; t[k++]=(unsigned char)(0x44|((reg&7)<<3)); t[k++]=(unsigned char)(((reg&7)<<3)|(reg&7)); t[k++]=0;
            if (twice==1) ++doubled;
        }
        if (skip_at) {
            t[skip_at]=(unsigned char)(k-skip_at-1);                       /* je lands on the popfq */
            t[k++]=0x9d;
            printf("Runtime: 60 FPS %s: %x counts 60 frames a second during %s\n",twice==2 ? "cutscenes" : "effects",(unsigned)at,
                   twice==2 ? "story cutscenes" : twice==3 ? "story exploration" : "story cutscenes and exploration");
        }
        if (k+14>EOH_FPS_SLOT) fail("frame-rate read stub too long");    /* + the jmp back (6 + 8 bytes) */
        const uint64_t back=(uint64_t)(uintptr_t)(image+at+len);
        t[k++]=0xff; t[k++]=0x25; memset(t+k,0,4); k+=4; memcpy(t+k,&back,8);   /* jmp [rip+0] */
        unsigned char *page=(unsigned char *)((uintptr_t)(image+at) & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        const int ok=install_jump(at,len,t);
        protect(page,0x2000,1|4);
        if (!ok) fail("frame-rate read stub out of jump range");
        ++watched;
    }
    protect(s,code,1|4);
    if (eoh_fps_profile) {
        runtime_pad_trace_hook=eoh_pad_frame;
        eoh_fps_interval_us=eoh_scene_us();
        for (unsigned r=0;r<EOH_FPS_RUNS;++r) {
            eoh_fps_run[r].site=-1;
            for (unsigned i=0;i<EOH_FPS_SITES;++i) if (eoh_fps_site_list[i]==eoh_fps_runs[r].at) eoh_fps_run[r].site=(int)i;
        }
        printf("Runtime: TEST: %u of %u frame-rate reads watched, %u skipped (SPARTAN_EOH_FPS_SITES)\n",watched,(unsigned)EOH_FPS_SITES,skipped);
    }
    for (size_t j=0;doubles && j<sizeof(eoh_fps60_sites)/sizeof(*eoh_fps60_sites);++j)
        if (!j || strcmp(eoh_fps60_sites[j].what,eoh_fps60_sites[j-1].what))
            printf("Runtime: 60 FPS: %s counts 60 frames a second\n",eoh_fps60_sites[j].what);
    if (doubles && doubled!=sizeof(eoh_fps60_sites)/sizeof(*eoh_fps60_sites))
        printf("Runtime: 60 FPS: only %u of %u seconds-to-frames reads adjusted (unexpected code)\n",doubled,(unsigned)(sizeof(eoh_fps60_sites)/sizeof(*eoh_fps60_sites)));
}

/* SPARTAN_EOH_DEMO_LOG=1 (test, phase 2 story cutscenes): who drives the animation players, and how
 * often. An animation player (vtable 0x1f92e20, made by FUN_009e5f60) moves its time +0x3c by
 * (int)(steps * rate +0x48) in Advance (slot 0x38, FUN_009e9690) and poses its models in Apply
 * (slot 0x40: 0x9e98c0 and 0x9e9ab0 jump into FUN_009e98d0). A story cutscene advances its
 * animation from its update (ccSceneDemo::Update, which runs on every second frame at 60 FPS) through
 * the holder FUN_008e7780, and the cutscene camera (ccDemoCamera, FUN_005c1830) reads a node of an
 * animation, so characters and camera move 30 times a second while effects run on every frame.
 * Both entries get a stub that notes the caller, the caller's caller and the frame's cutscene gate
 * (EOH_UI_GATE: 0 = the cutscene update was skipped this frame). At each scene start and end, for
 * the time since the last one, "DemoAnm:" lines list per caller the calls, the frames they came on,
 * how many of those frames the cutscene skipped, distinct players, mean steps and rate, and
 * "DemoCam:" lines count per camera the frames it moved, stood still or cut (from the motion blur's
 * camera history: Options > Graphics > Motion blur Full only). */
enum { EOH_DEMO_SLOTS=128, EOH_DEMO_CAMS=4 };
typedef struct {
    uint32_t kind, calls, frames, skipped, last_frame, players;   /* players: 5 means more than 4 */
    uint64_t caller, caller2, player[4];
    long long steps;
    float rate;
} EohDemoSlot;
static EohDemoSlot eoh_demo_slot[EOH_DEMO_SLOTS];
static unsigned eoh_demo_used, eoh_demo_dropped;
static struct { uint64_t camera; uint32_t moved, still, cut; } eoh_demo_cams[EOH_DEMO_CAMS];
static volatile long eoh_demo_busy;
static volatile uint32_t eoh_demo_frame;          /* game frames (pad reads) */
static uint32_t eoh_demo_frames, eoh_demo_skips;  /* this interval: frames, frames the cutscene gate skipped */
static long long eoh_demo_interval_us;
static char eoh_demo_label[72]="start";
static uint64_t eoh_demo_image_size;
static void eoh_demo_lock(void) { while (__sync_lock_test_and_set(&eoh_demo_busy,1)) {} }
static void eoh_demo_unlock(void) { __sync_lock_release(&eoh_demo_busy); }

/* Smooth story cutscenes (on at 60 FPS, SPARTAN_EOH_DEMO_SMOOTH=0 turns them off). The cutscene
 * update (ccSceneDemo::Update) keeps running on every second frame, so its clock, voice lines,
 * subtitles, effect starts and "X to advance" boxes keep the PS4's timing; until now characters
 * and camera moved only on those frames (measured 2026-12-02: the holder FUN_008e7780 advanced its
 * players on 3883 of 7821 frames, the camera stood still on every second frame).
 *  - Each animation player the update advances (Advance entry, with the gate at 1 and a half-rate
 *    task running) is noted with half of that advance, (int)(steps * rate +0x48) / 2.
 *  - On the next frame, where the update is skipped (gate 0), a stub in front of the update's
 *    half-rate stub moves those players' time (+0x3c, and +0x12c while a blend runs, as Advance
 *    does) half a step ahead and poses them (vtable slot 0x40, Apply), so characters and camera
 *    are drawn between the two 30 FPS poses. The camera's own every-frame Apply then sees the
 *    same time.
 *  - Before the next update runs (and at each player's next Advance) the half step is taken
 *    back, so the game's own state is as it was without this; a time the game changed meanwhile
 *    is left alone.
 * Players are only touched while their vtable still points to an animation player's Apply
 * (0x9e98c0 or 0x9e9ab0), and the list is dropped without writing when the cutscene ends.
 * Hair and cloth: half a step on every frame (eoh_cloth_step). Effects: eoh_fps60_demo_sites. At each
 * cutscene end one "DemoSmooth:" line counts the frames, poses and drops. */
enum { EOH_SMOOTH_MAX=64 };
typedef struct {
    uint64_t player, vtable;
    uint32_t frame;          /* game frame of its last advance on a cutscene update frame */
    uint32_t applied;        /* game frame the game last posed it (Apply) after that advance */
    uint32_t between;        /* game frame of its last in-between pose, 0: none */
    int32_t half;            /* half of that advance */
    int32_t body;            /* the main player of a talking character (see EohTalker) */
    int32_t posed, blend;    /* time moved ahead now; +0x12c moved too */
    int32_t before, before_blend, ahead, ahead_blend;  /* the old and the moved values, to take back only if unchanged */
} EohSmooth;
static EohSmooth eoh_smooth[EOH_SMOOTH_MAX];
static unsigned eoh_smooth_used;
static volatile int eoh_smooth_posed_any;
static volatile long eoh_smooth_busy;
static volatile uint32_t eoh_smooth_frame;   /* game frames (pad reads) */
static int eoh_demo_smooth;    /* the in-between poses are installed */
static uint64_t eoh_smooth_scene;
static struct { uint32_t frames, posed, applies, restored, changed, dropped, full, unsafe, emits, halved, slides, held, talkers, lenses, walks, cloth, added, twice, joined; } eoh_smooth_stats;
static void eoh_smooth_lock(void) { while (__sync_lock_test_and_set(&eoh_smooth_busy,1)) {} }
static void eoh_smooth_unlock(void) { __sync_lock_release(&eoh_smooth_busy); }
static int eoh_smooth_valid(const EohSmooth *e) {
    const uint64_t base=(uint64_t)(uintptr_t)image;
    const uint64_t vt=*(const uint64_t *)(uintptr_t)e->player;
    if (vt!=e->vtable || vt<base || vt-base>=eoh_demo_image_size) return 0;
    const uint64_t apply=*(const uint64_t *)(uintptr_t)(vt+0x40);
    return apply==base+0x9e98c0 || apply==base+0x9e9ab0;
}
static int eoh_smooth_blending(uint64_t player) {
    const uint64_t blend=*(const uint64_t *)(uintptr_t)(player+0x120);
    return blend && *(const int32_t *)(uintptr_t)(blend+0x20)!=0;
}
/* Takes the half step back (lock held). */
static void eoh_smooth_restore(EohSmooth *e) {
    if (!e->posed) return;
    e->posed=0;
    if (!eoh_smooth_valid(e)) { ++eoh_smooth_stats.dropped; return; }
    int32_t *time=(int32_t *)(uintptr_t)(e->player+0x3c), *blend=(int32_t *)(uintptr_t)(e->player+0x12c);
    int changed=0;
    if (*time==e->ahead) *time=e->before; else changed=1;
    if (e->blend) { if (*blend==e->ahead_blend) *blend=e->before_blend; else changed=1; }
    ++eoh_smooth_stats.restored;
    eoh_smooth_stats.changed+=changed;
}
static void eoh_smooth_restore_all(void) {
    for (unsigned i=0;i<eoh_smooth_used;++i) eoh_smooth_restore(&eoh_smooth[i]);
    eoh_smooth_posed_any=0;
}
/* Advance entry (any thread): take back a pending half step first, then note the advance. Only
 * the cutscene's own players are noted, by the return address of their Advance call: the holder
 * FUN_008e7780 (characters, camera, props; faces from the speaking lines) and the cutscene
 * characters' direct calls in FUN_007ba920 / FUN_007c0010. Effect players (FUN_00ae2290) are not:
 * an effect that ends frees its player, and the second test (2026-12-03 05:48) crashed when a
 * player freed during the in-between poses was posed next. */
static int eoh_smooth_caller(uint64_t caller) {
    const uint64_t at=caller-(uint64_t)(uintptr_t)image;
    return at==0x8e7879 || at==0x7ba94f || at==0x7c0098 || at==0x7c0049;
}
static void eoh_smooth_advance(uint64_t player, int32_t steps, uint64_t caller) {
    const int note=image[EOH_DEMO_NOW] && image[EOH_UI_GATE]==1 && image[EOH_INSIDE] && eoh_smooth_caller(caller);
    if (!note && !eoh_smooth_posed_any) return;
    eoh_smooth_lock();
    unsigned i=0;
    while (i<eoh_smooth_used && eoh_smooth[i].player!=player) ++i;
    if (i<eoh_smooth_used) eoh_smooth_restore(&eoh_smooth[i]);
    if (note) {
        float rate; memcpy(&rate,(const void *)(uintptr_t)(player+0x48),4);
        const int32_t delta=(int32_t)((float)steps*rate);
        if (delta>=2) {
            if (i==eoh_smooth_used) {
                /* Reuse a slot not advanced for a while. */
                for (i=0;i<eoh_smooth_used;++i)
                    if (!eoh_smooth[i].posed && eoh_smooth_frame-eoh_smooth[i].frame>4) break;
                if (i==eoh_smooth_used) {
                    if (i==EOH_SMOOTH_MAX) { ++eoh_smooth_stats.full; eoh_smooth_unlock(); return; }
                    ++eoh_smooth_used;
                }
                memset(&eoh_smooth[i],0,sizeof(eoh_smooth[i]));
                eoh_smooth[i].player=player;
            }
            eoh_smooth[i].vtable=*(const uint64_t *)(uintptr_t)player;
            eoh_smooth[i].frame=eoh_smooth_frame;
            eoh_smooth[i].half=delta/2;
            eoh_smooth[i].body=caller-(uint64_t)(uintptr_t)image==0x7ba94f;
        }
    }
    eoh_smooth_unlock();
}
/* Apply entry: the game posed a noted player on the update frame it advanced it. */
static void eoh_smooth_applied(uint64_t player) {
    if (!image[EOH_DEMO_NOW] || image[EOH_UI_GATE]!=1 || !image[EOH_INSIDE]) return;
    eoh_smooth_lock();
    for (unsigned i=0;i<eoh_smooth_used;++i)
        if (eoh_smooth[i].player==player && eoh_smooth[i].frame==eoh_smooth_frame) { eoh_smooth[i].applied=eoh_smooth_frame; break; }
    eoh_smooth_unlock();
}
/* Everything Apply would call through still has a vtable in the game's image: its track set (+0x30,
 * or the blend +0x120 while one runs): +0x20 entries of 24 bytes at +0x18 {track, target, ...},
 * and its models (+0x28: u16 count at +0x20, entries of 0x68 bytes at +0x18, model at +0, skip
 * flag at +0x60). A freed object's first word is the heap's, so a shot's leftovers are skipped
 * (2026-12-03: the first test crashed 85 s into a cutscene on a call through an empty slot). */
static int eoh_smooth_in_image(uint64_t object) {
    if (!object) return 0;
    const uint64_t base=(uint64_t)(uintptr_t)image, vt=*(const uint64_t *)(uintptr_t)object;
    return vt>base && vt-base<eoh_demo_image_size;
}
static int eoh_smooth_targets_alive(uint64_t player) {
    uint64_t set=*(const uint64_t *)(uintptr_t)(player+0x30);
    if (eoh_smooth_blending(player)) set=*(const uint64_t *)(uintptr_t)(player+0x120);
    if (!set) return 0;
    const int32_t count=*(const int32_t *)(uintptr_t)(set+0x20);
    const uint64_t entries=*(const uint64_t *)(uintptr_t)(set+0x18);
    if (count<0 || count>4096 || (count && !entries)) return 0;
    for (int32_t i=0;i<count;++i) {
        const uint64_t *entry=(const uint64_t *)(uintptr_t)(entries+(uint64_t)i*24);
        if (entry[0] && entry[1] && (!eoh_smooth_in_image(entry[0]) || !eoh_smooth_in_image(entry[1]))) return 0;
    }
    const uint64_t models=*(const uint64_t *)(uintptr_t)(player+0x28);
    if (models) {
        const unsigned n=*(const uint16_t *)(uintptr_t)(models+0x20);
        const uint64_t list=*(const uint64_t *)(uintptr_t)(models+0x18);
        if (n && !list) return 0;
        for (unsigned i=0;i<n;++i) {
            const uint64_t model=*(const uint64_t *)(uintptr_t)(list+(uint64_t)i*0x68);
            if (model && !*(const unsigned char *)(uintptr_t)(list+(uint64_t)i*0x68+0x60) && !eoh_smooth_in_image(model)) return 0;
        }
    }
    return 1;
}
/* Text-box scenes: their characters (ccDemoCharacter update 0x5d5380, model object at +0x6158) are
 * more than one animation player: the body (+0x30) and up to three layers on top (+0x400 face,
 * +0x668, +0x8d0), and after posing them the update also attaches the layers to the body's bones
 * (FUN_0085eaf0), turns neck and eyes to the other speaker (FUN_007c0880, eyes are a texture
 * offset) and holds up to three more bones (FUN_0029d890, at +0x6618/+0x66d8/+0x6798). Posing only
 * the players took all of that away on every second frame: heads and irises jumped up and down
 * (2026-12-03 17:16 test). So these characters are noted at the update's entry and posed here in
 * the update's own order, with the neck, eye and bone states half a step on and then put back.
 * Camera moves of text boxes (five functions, below) write a ccDemoCamera's eye, target, roll and
 * field of view (+0x1bc..+0x1db) from a frame count through the easing FUN_0060ef80 (count,
 * frames, type). The last one noted is run again with half a frame added to the count, and the
 * camera's values are put back before the next update. Shots are never blended: a move at its last
 * frame or with a state change waiting is left alone. */
enum { EOH_SMOOTH_TALKERS=32, EOH_LENS_FROM=0x1bc, EOH_LENS_BYTES=0x20, EOH_LENS_STATE=0xf8, EOH_EASE=0x60ef80 };
static const uint64_t eoh_smooth_sites[9]={0x5d5380 /* character update */, 0x5c2a60, 0x5c4490, 0x5c4670, 0x5c4970, 0x5c4b00 /* camera moves */,
                                           0x5d7230, 0x5d9740 /* a character moves from one point to another */, 0x5d7d30 /* it turns */};
/* Walking and turning (2026-12-04: the legs moved on every frame, the spot on the floor on every
 * second one; step sizes 16.6, 8.6, 16.5, 8.6). These state functions run before the character's
 * update and set its position (+0x80) and direction (+0x100) from a frame count through the same
 * easing; the update builds the placement matrix (+0x11c) from them (FUN_005d5660). */
enum { EOH_SMOOTH_STEPS=32, EOH_PLACE_FROM=0x80, EOH_PLACE_BYTES=0xf0, EOH_TURN=8 };
static struct { uint64_t state, object; uint32_t frame, site; int32_t count, index; } eoh_smooth_steps[EOH_SMOOTH_STEPS];
static struct { uint64_t object; uint32_t frame, cloth; /* game frame its hair and cloth last stepped */ } eoh_smooth_talkers[EOH_SMOOTH_TALKERS];
static unsigned eoh_smooth_talker_now;   /* 1 + the talker being updated */
static struct { uint64_t state, at; uint32_t frame; int32_t count, index; } eoh_smooth_move;
static struct { uint64_t camera, vtable; unsigned char before[EOH_LENS_BYTES], ahead[EOH_LENS_BYTES]; } eoh_smooth_lens[4];
static volatile float eoh_smooth_half;   /* added to the easing's count, 0 except during the in-between camera move */
typedef ABI void (*EohObjectCall)(uint64_t object);
typedef ABI void (*EohObjectPut)(uint64_t object, uint64_t from);
typedef ABI void (*EohAnmPose)(uint64_t player, int32_t pose, int32_t effects);
#define EOH_I32(at) (*(int32_t *)(uintptr_t)(at))
#define EOH_F32(at) (*(float *)(uintptr_t)(at))
#define EOH_U64(at) (*(uint64_t *)(uintptr_t)(at))

static uint64_t eoh_smooth_lens_find(unsigned i);
/* Entry of one of eoh_smooth_sites, on an update frame. */
static void eoh_smooth_note(unsigned site, uint64_t object) {
    if (!image[EOH_DEMO_NOW] || image[EOH_UI_GATE]!=1 || !image[EOH_INSIDE]) return;
    eoh_smooth_lock();
    if (site==0) {
        unsigned i=0, old=EOH_SMOOTH_TALKERS;
        while (i<EOH_SMOOTH_TALKERS && eoh_smooth_talkers[i].object!=object) {
            if (old==EOH_SMOOTH_TALKERS && eoh_smooth_frame-eoh_smooth_talkers[i].frame>4) old=i;
            ++i;
        }
        if (i==EOH_SMOOTH_TALKERS) i=old;
        eoh_smooth_talker_now=0;
        if (i<EOH_SMOOTH_TALKERS) {
            if (eoh_smooth_talkers[i].object!=object) eoh_smooth_talkers[i].cloth=0;
            eoh_smooth_talkers[i].object=object;
            eoh_smooth_talkers[i].frame=eoh_smooth_frame;
            eoh_smooth_talker_now=i+1;
        } else ++eoh_smooth_stats.full;
    } else if (site>=6) {
        unsigned i=0, old=EOH_SMOOTH_STEPS;
        while (i<EOH_SMOOTH_STEPS && (eoh_smooth_steps[i].state!=object || eoh_smooth_steps[i].site!=site)) {
            if (old==EOH_SMOOTH_STEPS && eoh_smooth_frame-eoh_smooth_steps[i].frame>4) old=i;
            ++i;
        }
        if (i==EOH_SMOOTH_STEPS) i=old;
        if (i<EOH_SMOOTH_STEPS) {
            eoh_smooth_steps[i].state=object;
            eoh_smooth_steps[i].site=site;
            eoh_smooth_steps[i].object=EOH_U64(object+0x48);
            eoh_smooth_steps[i].frame=eoh_smooth_frame;
            eoh_smooth_steps[i].count=EOH_I32(object+(site==6 ? 0x9a0 : 0x20));
            eoh_smooth_steps[i].index=EOH_I32(object+0x18);
        } else ++eoh_smooth_stats.full;
    } else {
        /* A move that replaces one still under way starts where the camera is, so its step 0 showed
         * the same picture again: a one-frame stop (airport pans, d01_040: 3.1 and 8.9 s). It starts
         * at step 1 instead. */
        const uint64_t lens=site<=2 && EOH_I32(object+0x20)==0 && EOH_I32(object+0xc8)>1 ? eoh_smooth_lens_find(0) : 0;
        if (lens && eoh_smooth_move.state==object && eoh_smooth_move.frame==eoh_smooth_frame-2 && eoh_smooth_move.count>0 &&
            !memcmp((const void *)(uintptr_t)(lens+0x1bc),(const void *)(uintptr_t)(object+0x88),12) &&
            !memcmp((const void *)(uintptr_t)(lens+0x1c8),(const void *)(uintptr_t)(object+0x70),12)) {
            EOH_I32(object+0x20)=1;
            ++eoh_smooth_stats.joined;
        }
        eoh_smooth_move.state=object;
        eoh_smooth_move.at=eoh_smooth_sites[site];
        eoh_smooth_move.frame=eoh_smooth_frame;
        eoh_smooth_move.count=EOH_I32(object+0x20);
        eoh_smooth_move.index=EOH_I32(object+0x18);
    }
    eoh_smooth_unlock();
}

/* The cameras the moves write: views 0 and 2-4 of the camera manager, component 0x1d (ccDemoCamera). */
static uint64_t eoh_smooth_lens_find(unsigned i) {
    static const unsigned char view[4]={0,2,3,4};
    const uint64_t root=EOH_U64(image+0x2237198), manager=root ? EOH_U64(root+0x2468) : 0;
    const uint64_t slot=manager ? EOH_U64(manager+0x10+view[i]*8ull) : 0, entity=slot ? EOH_U64(slot+0x10) : 0;
    const uint64_t parts=entity ? EOH_U64(entity+0x28) : 0, camera=parts ? EOH_U64(parts+0x1d*8) : 0;
    if (!eoh_smooth_in_image(camera)) return 0;
    return EOH_U64(EOH_U64(camera)+0x20)==(uint64_t)(uintptr_t)(image+0x1085200) ? camera : 0;
}
static void eoh_smooth_lens_restore(void) {
    for (unsigned i=0;i<4;++i) {
        const uint64_t camera=eoh_smooth_lens[i].camera;
        if (!camera) continue;
        eoh_smooth_lens[i].camera=0;
        void *values=(void *)(uintptr_t)(camera+EOH_LENS_FROM);
        if (EOH_U64(camera)==eoh_smooth_lens[i].vtable && !memcmp(values,eoh_smooth_lens[i].ahead,EOH_LENS_BYTES))
            memcpy(values,eoh_smooth_lens[i].before,EOH_LENS_BYTES);
    }
}
static void eoh_smooth_lens_move(void) {
    const uint64_t state=eoh_smooth_move.state, at=eoh_smooth_move.at;
    if (!state || eoh_smooth_move.frame!=eoh_smooth_frame-1 || !eoh_smooth_in_image(state)) return;
    if (EOH_I32(state+0x28) || EOH_I32(state+0x18)!=eoh_smooth_move.index) return;
    const int32_t count=at==0x5c4670 || at==0x5c4b00 ? EOH_I32(state+0xec)-EOH_I32(state+0xf0) : eoh_smooth_move.count;
    if (count<0 || count>=EOH_I32(state+0xc8)) return;
    for (unsigned i=0;i<4;++i) {
        const uint64_t camera=eoh_smooth_lens_find(i);
        if (!i && !camera) return;
        eoh_smooth_lens[i].camera=camera;
        if (!camera) continue;
        eoh_smooth_lens[i].vtable=EOH_U64(camera);
        memcpy(eoh_smooth_lens[i].before,(const void *)(uintptr_t)(camera+EOH_LENS_FROM),EOH_LENS_BYTES);
    }
    unsigned char saved[EOH_LENS_STATE];
    memcpy(saved,(const void *)(uintptr_t)state,sizeof saved);
    EOH_I32(state+0x20)=eoh_smooth_move.count;
    EOH_F32(state+0xe0)*=0.5f;              /* how far a following camera closes in per update */
    eoh_smooth_half=0.5f;
    ((EohObjectCall)(uintptr_t)(image+at))(state);
    eoh_smooth_half=0;
    memcpy((void *)(uintptr_t)state,saved,sizeof saved);
    for (unsigned i=0;i<4;++i) if (eoh_smooth_lens[i].camera)
        memcpy(eoh_smooth_lens[i].ahead,(const void *)(uintptr_t)(eoh_smooth_lens[i].camera+EOH_LENS_FROM),EOH_LENS_BYTES);
    ++eoh_smooth_stats.lenses;
}

/* Neck and eyes (FUN_007c0880) half a step on, and back. State c+0xba0..+0x1070: the eased neck and
 * eye angles at +0xfbc, +0xdac, +0xeb4, the eye and brow timers (frames) at +0xbcc, +0xbfc, +0xc2c, +0xc5c. */
static void eoh_smooth_look(uint64_t c) {
    enum { FROM=0xba0, BYTES=0x4d0 };
    static const uint16_t angles[3]={0xfbc,0xdac,0xeb4}, timers[4]={0xbcc,0xbfc,0xc2c,0xc5c};
    unsigned char saved[BYTES];
    memcpy(saved,(const void *)(uintptr_t)(c+FROM),BYTES);
    ((EohObjectCall)(uintptr_t)(image+0x7c08d0))(c);
    for (unsigned i=0;i<3;++i) for (unsigned k=0;k<3;++k) {
        float old; memcpy(&old,saved+angles[i]-FROM+k*4,4);
        EOH_F32(c+angles[i]+k*4)=(EOH_F32(c+angles[i]+k*4)+old)*0.5f;
    }
    if (EOH_U64(c+0x418) && EOH_I32(c+0x658)) {
        for (unsigned i=0;i<4;++i) EOH_F32(c+timers[i])-=0.5f;
        ((EohObjectCall)(uintptr_t)(image+0x7c1290))(c);
    }
    if (EOH_I32(c+0x1028)==1) ((EohObjectCall)(uintptr_t)(image+0x7b7390))(c+0xf20);
    memcpy((void *)(uintptr_t)(c+FROM),saved,BYTES);
}
/* Puts a walking or turning character half a step on: position and direction as at half a frame
 * later, and the placement matrix built from them. Returns 0 when it stands. The caller keeps and
 * puts back the character's EOH_PLACE bytes. */
typedef ABI float (*EohEase)(float count, float frames, int32_t type);
static int eoh_smooth_place(uint64_t object) {
    int placed=0;
    for (unsigned i=0;i<EOH_SMOOTH_STEPS;++i) {
        const uint64_t state=eoh_smooth_steps[i].state;
        const unsigned site=eoh_smooth_steps[i].site;
        if (!state || eoh_smooth_steps[i].object!=object || eoh_smooth_steps[i].frame!=eoh_smooth_frame-1) continue;
        if (!eoh_smooth_in_image(state) || EOH_U64(state+0x48)!=object) continue;
        if (site==6 ? EOH_I32(state+0x9ac) : EOH_I32(state+0x28) || EOH_I32(state+0x18)!=eoh_smooth_steps[i].index) continue;
        if (site==EOH_TURN) {
            if (eoh_smooth_steps[i].count>=EOH_I32(state+0xd0)) continue;
            unsigned char saved[0x30];
            memcpy(saved,(const void *)(uintptr_t)state,sizeof saved);
            EOH_I32(state+0x20)=eoh_smooth_steps[i].count;
            eoh_smooth_half=0.5f;
            ((EohObjectCall)(uintptr_t)(image+eoh_smooth_sites[EOH_TURN]))(state);
            eoh_smooth_half=0;
            memcpy((void *)(uintptr_t)state,saved,sizeof saved);
        } else {
            const int32_t count=eoh_smooth_steps[i].count-EOH_I32(state+(site==6 ? 0x9b8 : 0xd4));
            const int32_t frames=EOH_I32(state+(site==6 ? 0xa18 : 0xd0)), type=EOH_I32(state+(site==6 ? 0xa1c : 0xcc));
            if (count<0 || count>=frames) continue;
            const float part=((EohEase)(uintptr_t)(image+EOH_EASE))((float)count+0.5f,(float)frames,type);
            for (unsigned k=0;k<12;k+=4) EOH_F32(object+0x80+k)=EOH_F32(state+0x9c+k)+(EOH_F32(state+0xa8+k)-EOH_F32(state+0x9c+k))*part;
        }
        placed=1;
    }
    if (placed) {
        ((EohObjectCall)(uintptr_t)(image+0x5d5660))(object);
        ++eoh_smooth_stats.walks;
    }
    return placed;
}
/* Hair, chains and clothes: springs on a model's bones (model +0x298), one step per call of
 * FUN_00a0f650(model, 3000/fps). The solver FUN_00acd0e0 takes its step length (1 = a 30 FPS frame)
 * as 100 / that argument, but it always gets 100. In a cutscene at 60 FPS the game stepped
 * speech-bubble characters on update frames only (FUN_007ba580: 30 moves a second) and those posed
 * by Apply on every frame, each time by a whole step (2026-12-04, owner: "physics at 30 FPS in some
 * cutscenes, at 60 in others"). Now every model takes half a step on every frame: the game's own
 * steps are halved and the ones missing on an in-between frame are added. Spring strengths are
 * fractions per step, so they are halved to match: velocity kept (+0x8c), length (+0x90) and pull
 * to the rest pose (+0x94); +0x98 only shapes what is drawn. */
enum { EOH_CLOTH_MAX=192, EOH_CLOTH_STEP=0xa0f650, EOH_CLOTH_SOLVE=0xacd0e0, EOH_CLOTH_WORLD=0x2238c78 };
typedef ABI void (*EohClothSolve)(uint64_t sim, uint32_t ticks, uint64_t world);
static struct { uint64_t model, sim; uint32_t frame, between; } eoh_cloth[EOH_CLOTH_MAX];
static unsigned eoh_cloth_used;
/* Photo Mode's switches (eoh_photo_install, further down): the game stands still; its picture is the free camera's. */
enum { EOH_PHOTO_STILL, EOH_PHOTO_VIEWING };
static unsigned char eoh_photo_flags[2];
/* Hair and cloth step while the picture is drawn, so they would go on moving while Photo Mode holds the moment (and a
 * step of no length forgets their speed). Every still frame starts from the springs the first one started from: the
 * same step again, the same picture. What a step changes: a chain's end (+0x28 to +0x57), a spring's points and speed
 * (+0x40 to +0x7b), what it touched and its marks (+0xd8 to +0xe8), and the model's "start again" mark (+0x18). */
static struct { uint64_t at; uint32_t size; unsigned char was[0x40]; } eoh_photo_spring[12288];
static struct { uint64_t sim; unsigned first, count; } eoh_photo_model[192];
static unsigned eoh_photo_springs, eoh_photo_models;
static void eoh_photo_cloth(uint64_t sim) {
    enum { SPRINGS=sizeof eoh_photo_spring/sizeof *eoh_photo_spring, MODELS=sizeof eoh_photo_model/sizeof *eoh_photo_model };
    if (!eoh_photo_flags[EOH_PHOTO_STILL]) return;
    eoh_smooth_lock();
    unsigned i=0;
    while (i<eoh_photo_models && eoh_photo_model[i].sim!=sim) ++i;
    if (i<eoh_photo_models) {
        for (unsigned n=0;n<eoh_photo_model[i].count;++n) {
            const unsigned k=eoh_photo_model[i].first+n;
            memcpy((void *)(uintptr_t)eoh_photo_spring[k].at,eoh_photo_spring[k].was,eoh_photo_spring[k].size);
        }
    } else if (i<MODELS) {
        const unsigned first=eoh_photo_springs;
        unsigned n=first;
#define EOH_PHOTO_KEEP(where,bytes) do { if (n<SPRINGS) { eoh_photo_spring[n].at=(where); eoh_photo_spring[n].size=(bytes); \
            memcpy(eoh_photo_spring[n].was,(const void *)(uintptr_t)(where),(bytes)); } ++n; } while (0)
        EOH_PHOTO_KEEP(sim+0x18,4);
        for (uint64_t chain=EOH_U64(sim); chain && n<SPRINGS; chain=EOH_U64(chain+0x20)) {
            EOH_PHOTO_KEEP(chain+0x28,0x30);
            for (uint64_t s=EOH_U64(chain+0x18); s && n<SPRINGS; s=EOH_U64(s+0xa8)) {
                EOH_PHOTO_KEEP(s+0x40,0x3c);
                EOH_PHOTO_KEEP(s+0xd8,0x11);
            }
        }
#undef EOH_PHOTO_KEEP
        if (n<SPRINGS) {                               /* no room: this model's hair goes on moving */
            eoh_photo_model[i].sim=sim; eoh_photo_model[i].first=first; eoh_photo_model[i].count=n-first;
            eoh_photo_models=i+1; eoh_photo_springs=n;
        }
    }
    eoh_smooth_unlock();
}
/* Goes over a model's springs: chains (+0x20 next, first spring +0x18), springs (+0xa8 next). */
static void eoh_cloth_half(uint64_t sim, uint32_t ticks) {
    eoh_photo_cloth(sim);
    enum { SPRINGS=1024 };
    static float kept[SPRINGS][3];
    unsigned n=0;
    for (uint64_t chain=EOH_U64(sim); chain; chain=EOH_U64(chain+0x20))
        for (uint64_t s=EOH_U64(chain+0x18); s && n<SPRINGS; s=EOH_U64(s+0xa8), ++n) {
            for (unsigned k=0;k<3;++k) kept[n][k]=EOH_F32(s+0x8c+k*4);
            if (kept[n][0]>0 && kept[n][0]<1) EOH_F32(s+0x8c)=sqrtf(kept[n][0]);
            for (unsigned k=1;k<3;++k) if (kept[n][k]>0 && kept[n][k]<1) EOH_F32(s+0x8c+k*4)=1-sqrtf(1-kept[n][k]);
        }
    ((EohClothSolve)(uintptr_t)(image+EOH_CLOTH_SOLVE))(sim,ticks*2,(uint64_t)(uintptr_t)(image+EOH_CLOTH_WORLD));
    n=0;
    for (uint64_t chain=EOH_U64(sim); chain; chain=EOH_U64(chain+0x20))
        for (uint64_t s=EOH_U64(chain+0x18); s && n<SPRINGS; s=EOH_U64(s+0xa8), ++n)
            for (unsigned k=0;k<3;++k) EOH_F32(s+0x8c+k*4)=kept[n][k];
}
/* Outside cutscenes at 60 FPS (fights) the game steps every model on every frame by a whole 30 FPS
 * step: hair, coats and chains at double speed. Those steps are halved (SPARTAN_EOH_FIGHT_CLOTH=0: not). The
 * time between two steps of a model is counted in fights (FightCloth: at the fight's end), so the
 * log shows whether models really step every frame: under 8 ms, 8-25 ms, 25-45 ms, longer. */
static int eoh_fight_cloth, eoh_cloth_measured;
static struct { uint64_t model; long long us; } eoh_cloth_seen[64];
static uint32_t eoh_cloth_gaps[4], eoh_cloth_calls;
static long long eoh_scene_us(void);
static void eoh_cloth_measure(uint64_t model) {
    const long long now=eoh_scene_us();
    unsigned i=(unsigned)((model>>4)*0x9E3779B1u)%64;
    ++eoh_cloth_calls;
    if (eoh_cloth_seen[i].model==model) {
        const long long d=now-eoh_cloth_seen[i].us;
        ++eoh_cloth_gaps[d<8000 ? 0 : d<25000 ? 1 : d<45000 ? 2 : 3];
    }
    eoh_cloth_seen[i].model=model; eoh_cloth_seen[i].us=now;
    if (eoh_cloth_calls>=30000) { void eoh_cloth_fight_report(void); eoh_cloth_fight_report(); }
}
void eoh_cloth_fight_report(void) {
    if (!eoh_cloth_calls) return;
    printf("FightCloth: steps=%u gaps <8ms=%u 8-25ms=%u 25-45ms=%u longer=%u, %s, %s\n",eoh_cloth_calls,
           eoh_cloth_gaps[0],eoh_cloth_gaps[1],eoh_cloth_gaps[2],eoh_cloth_gaps[3],
           eoh_fight_cloth ? "half steps" : "whole steps",eoh_battle_now ? "fight" : eoh_explore_scene ? "exploration" : "fight or exploration");
    fflush(stdout);
    memset(eoh_cloth_gaps,0,sizeof eoh_cloth_gaps); eoh_cloth_calls=0;
}
/* In place of FUN_00a0f650. */
static ABI void eoh_cloth_step(uint64_t model, uint32_t ticks) {
    const uint64_t sim=EOH_U64(model+0x298);
    if (!sim) return;
    if (!image[EOH_DEMO_NOW]) {
        /* Fights and story exploration (2026-12-16: exploration steps every model on every frame too:
         * 9e99cc / 7bad24 / 96e196 on 6263 of 6263 frames at 60 FPS, so whole steps = double speed). */
        if (eoh_battle_now || eoh_explore_scene) {
            if (eoh_cloth_measured) eoh_cloth_measure(model);
            if (eoh_fight_cloth && (eoh_battle_now || image[EOH_FX_NOW])) { eoh_cloth_half(sim,ticks); return; }
        }
        eoh_photo_cloth(sim);
        ((EohClothSolve)(uintptr_t)(image+EOH_CLOTH_SOLVE))(sim,ticks,(uint64_t)(uintptr_t)(image+EOH_CLOTH_WORLD));
        return;
    }
    const int update=image[EOH_UI_GATE]==1 && image[EOH_INSIDE];
    const uint64_t caller=(uint64_t)(uintptr_t)__builtin_return_address(0)-(uint64_t)(uintptr_t)image;
    eoh_smooth_lock();
    unsigned i=0, old=EOH_CLOTH_MAX;
    while (i<eoh_cloth_used && eoh_cloth[i].model!=model) {
        if (old==EOH_CLOTH_MAX && eoh_smooth_frame-eoh_cloth[i].frame>4) old=i;
        ++i;
    }
    if (i==eoh_cloth_used && update) {
        if (old<EOH_CLOTH_MAX) i=old;
        else if (eoh_cloth_used<EOH_CLOTH_MAX) ++eoh_cloth_used;
        if (i<EOH_CLOTH_MAX) memset(&eoh_cloth[i],0,sizeof eoh_cloth[i]);
        else ++eoh_smooth_stats.full;
    }
    if (i<eoh_cloth_used) {
        if (update) {
            if (eoh_cloth[i].frame==eoh_smooth_frame) ++eoh_smooth_stats.twice;
            eoh_cloth[i].model=model; eoh_cloth[i].sim=sim; eoh_cloth[i].frame=eoh_smooth_frame;
        } else {
            if (eoh_cloth[i].between==eoh_smooth_frame) ++eoh_smooth_stats.twice;
            eoh_cloth[i].between=eoh_smooth_frame;
        }
    }
    if (update && caller==0x7bad39 && eoh_smooth_talker_now) eoh_smooth_talkers[eoh_smooth_talker_now-1].cloth=eoh_smooth_frame;
    ++eoh_smooth_stats.cloth;
    eoh_smooth_unlock();
    eoh_cloth_half(sim,ticks);
}
/* The end of an in-between frame's poses: models the update stepped and nothing has stepped since. */
static void eoh_cloth_rest(void) {
    for (unsigned i=0;i<eoh_cloth_used;++i) {
        const uint64_t model=eoh_cloth[i].model;
        if (!model || eoh_cloth[i].frame!=eoh_smooth_frame-1 || eoh_cloth[i].between==eoh_smooth_frame) continue;
        if (!eoh_smooth_in_image(model) || EOH_U64(model+0x298)!=eoh_cloth[i].sim) { ++eoh_smooth_stats.unsafe; continue; }
        eoh_cloth[i].between=eoh_smooth_frame;
        ++eoh_smooth_stats.added;
        eoh_cloth_half(eoh_cloth[i].sim,100);
    }
}
static int eoh_cloth_install(void) {
    static int installed;
    if (installed) return 1;
    installed=1;
    static const unsigned char want[17]={0x48,0x8b,0xbf,0x98,0x02,0,0, 0x48,0x85,0xff, 0x74,0x05, 0xe9,0x6f,0xda,0x0b,0};   /* mov rdi,[rdi+0x298]; test rdi,rdi; je +5; jmp 0xacd0d0 */
    if (memcmp(image+EOH_CLOTH_STEP,want,sizeof want)) return 0;
    const uint64_t host=(uint64_t)(uintptr_t)eoh_cloth_step;
    unsigned char *s=allocate(page_size);
    static const unsigned char jump[6]={0xff,0x25,0,0,0,0};              /* jmp [rip+0]: same arguments, returns to the caller */
    memcpy(s,jump,sizeof jump);
    memcpy(s+sizeof jump,&host,8);
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+EOH_CLOTH_STEP) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(EOH_CLOTH_STEP,7,s);
    protect(page,0x2000,1|4);
    if (!ok) fail("cutscene hair and cloth stub out of jump range");
    return 1;
}
/* Poses one text-box character whose players are in the list, and takes them off it. Hair and
 * clothes step like in the update (FUN_005d5380): between the pose and the neck, with the floor at
 * the character's height. */
static void eoh_smooth_talk(uint64_t object, int cloth, EohSmooth *list, unsigned n) {
    static const uint16_t part[4]={0x30,0x400,0x668,0x8d0};
    if (!eoh_smooth_in_image(object) || EOH_U64(EOH_U64(object)+0x1790)!=(uint64_t)(uintptr_t)(image+0x5d5380)) return;
    const uint64_t c=EOH_U64(object+0x6158);
    if (!eoh_smooth_in_image(c) || EOH_U64(EOH_U64(c)+0x68)!=(uint64_t)(uintptr_t)(image+0x7c00c0)) return;
    int moved=0, body=0;
    for (unsigned i=0;i<n;++i) for (unsigned k=0;k<4;++k) if (list[i].player==c+part[k]) {
        moved=1; body|=!k;
        list[i].player=0;
    }
    if (!EOH_U64(c+0x48)) return;
    unsigned char stand[EOH_PLACE_BYTES];
    memcpy(stand,(const void *)(uintptr_t)(object+EOH_PLACE_FROM),sizeof stand);
    const int placed=eoh_smooth_place(object);
    if (!moved && !placed && !cloth) return;
    const int layer[4]={1, EOH_U64(c+0x418) && EOH_I32(c+0x658) && EOH_I32(c+0x65c),
                        EOH_U64(c+0x680) && !EOH_I32(c+0x8c4) && EOH_I32(c+0x8c0),
                        EOH_U64(c+0x8e8) && !EOH_I32(c+0xb2c) && EOH_I32(c+0xb28)};
    for (unsigned k=0;k<4;++k) if (layer[k] && (!eoh_smooth_in_image(c+part[k]) || !eoh_smooth_targets_alive(c+part[k]))) {
        ++eoh_smooth_stats.unsafe;
        memcpy((void *)(uintptr_t)(object+EOH_PLACE_FROM),stand,sizeof stand);
        return;
    }
    if (placed) ((EohObjectPut)(uintptr_t)(image+0x7bade0))(c,object+0x11c);
    /* A held body is posed again (its neck was turned since), but without moving its effects on. */
    ((EohAnmPose)(uintptr_t)(image+0x9e98d0))(c+0x30,1,body);
    for (unsigned k=1;k<4;++k) if (layer[k]) {
        ((EohObjectCall)(uintptr_t)(image+0x85eaf0))(c+part[k]);
        ((EohObjectCall)(uintptr_t)EOH_U64(EOH_U64(c+part[k])+0x40))(c+part[k]);
    }
    if (cloth) {
        const uint64_t floor=(uint64_t)(uintptr_t)(image+EOH_CLOTH_WORLD+0xc);
        const float ground=EOH_F32(floor);
        const int32_t stepped=EOH_I32(c+0x3ac);
        EOH_F32(floor)=EOH_F32(object+0x88);
        EOH_I32(c+0x3ac)=0;                  /* the update's own step raised it */
        ((EohObjectCall)(uintptr_t)(image+0x7bac60))(c);
        EOH_I32(c+0x3ac)=stepped;
        EOH_F32(floor)=ground;
    }
    eoh_smooth_look(c);
    for (unsigned k=0;k<3;++k) {
        const uint64_t hold=object+0x6618+k*0xc0;
        unsigned char saved[0xc0];
        memcpy(saved,(const void *)(uintptr_t)hold,sizeof saved);
        if (EOH_I32(hold+0xac)<=EOH_I32(hold+0xa8)) { EOH_I32(hold+0xac)*=2; EOH_I32(hold+0xa8)*=2; }   /* +1 of twice as many: half a step */
        ((EohObjectCall)(uintptr_t)(image+0x29d890))(hold);
        memcpy((void *)(uintptr_t)hold,saved,sizeof saved);
    }
    ((EohObjectCall)(uintptr_t)(image+0x9e8ff0))(c+0x30);
    ((EohObjectCall)(uintptr_t)EOH_U64(EOH_U64(c)+0x78))(c);
    memcpy((void *)(uintptr_t)(object+EOH_PLACE_FROM),stand,sizeof stand);
    ++eoh_smooth_stats.talkers;
}

/* Moves a player half a step ahead, but never past where its next Advance stops: an animation that
 * has ended is held at its length (+0x40, FUN_009ed1d0), a looping one (+0x38 bit 0) goes round, a
 * talking character's body goes back at its loop's end (+0x1f8 of the character). Moving a held
 * animation's clock on and back kept its particle emitters going for good: Stand auras far too
 * bright, Kanji that stayed (2026-12-03 17:16 test). Returns 0 when there is nothing to move. */
static int eoh_smooth_ahead(EohSmooth *e) {
    int32_t *time=(int32_t *)(uintptr_t)(e->player+0x3c), *blend=(int32_t *)(uintptr_t)(e->player+0x12c);
    const int32_t now=*time, length=EOH_I32(e->player+0x40);
    const int blending=eoh_smooth_blending(e->player);
    int32_t ahead=now+e->half, mixed=*blend;
    if (!blending && ahead>length) {
        if (!(EOH_I32(e->player+0x38)&1)) ahead=length;
        else ahead=length>0 ? ahead%length : 0;
    }
    if (e->body) {
        const int32_t loop=EOH_I32(e->player-0x30+0x1f8);
        if (loop>0 && now<=loop && ahead>loop) ahead=loop;
    }
    if (blending) {
        const int32_t end=EOH_I32(e->player+0x128);
        mixed+=e->half;
        if (mixed>end) mixed=*blend>end ? *blend : end;
    }
    if (ahead==now && mixed==*blend) return 0;
    e->before=now; e->ahead=ahead; *time=ahead;
    e->blend=blending;
    if (blending) { e->before_blend=*blend; e->ahead_blend=mixed; *blend=mixed; }
    return 1;
}

/* In front of ccSceneDemo::Update's half-rate stub, on the game thread, every frame of a cutscene. */
typedef ABI void (*EohAnmApply)(uint64_t player);
static ABI void eoh_smooth_slot(void) {
    EohSmooth apply[EOH_SMOOTH_MAX];
    uint64_t talkers[EOH_SMOOTH_TALKERS];
    int cloth[EOH_SMOOTH_TALKERS];
    unsigned n=0, talking=0;
    const int between=image[EOH_DEMO_NOW] && image[EOH_UI_GATE]==0;
    eoh_smooth_lock();
    if (between) {
        ++eoh_smooth_stats.frames;
        for (unsigned i=0;i<eoh_smooth_used;++i) {
            EohSmooth *e=&eoh_smooth[i];
            if (e->posed || e->frame!=eoh_smooth_frame-1 || e->applied!=e->frame || e->half<=0 || !eoh_smooth_valid(e)) continue;
            if (!eoh_smooth_targets_alive(e->player)) { ++eoh_smooth_stats.unsafe; continue; }
            if (!eoh_smooth_ahead(e)) { ++eoh_smooth_stats.held; continue; }
            e->posed=1;
            e->between=eoh_smooth_frame;
            eoh_smooth_posed_any=1;
            ++eoh_smooth_stats.posed;
            apply[n++]=*e;
        }
        for (unsigned i=0;i<EOH_SMOOTH_TALKERS;++i)
            if (eoh_smooth_talkers[i].object && eoh_smooth_talkers[i].frame==eoh_smooth_frame-1) {
                cloth[talking]=eoh_smooth_talkers[i].cloth==eoh_smooth_frame-1;
                talkers[talking++]=eoh_smooth_talkers[i].object;
            }
    } else {
        eoh_smooth_restore_all();
        eoh_smooth_lens_restore();
    }
    eoh_smooth_unlock();
    if (!between) return;
    /* Outside the lock: Apply moves attached effects, which may advance their own players. An Apply
     * can end an effect and free things, so each player is checked again just before its Apply. */
    for (unsigned i=0;i<talking;++i) eoh_smooth_talk(talkers[i],cloth[i],apply,n);
    for (unsigned i=0;i<n;++i) {
        if (!apply[i].player) continue;
        if (!eoh_smooth_valid(&apply[i])) { ++eoh_smooth_stats.unsafe; continue; }
        ((EohAnmApply)(uintptr_t)*(const uint64_t *)(uintptr_t)(apply[i].vtable+0x40))(apply[i].player);
        ++eoh_smooth_stats.applies;
    }
    eoh_cloth_rest();
    eoh_smooth_lens_move();
}
/* The easing (FUN_0060ef80: xmm0 = count, xmm1 = frames, edi = type) adds eoh_smooth_half to its count. */
static int eoh_smooth_ease_install(void) {
    static const unsigned char want[5]={0x83,0xff,0x02, 0x77,0x0d};      /* cmp edi,2; ja +0xd */
    if (memcmp(image+EOH_EASE,want,sizeof want)) return 0;
    const uint64_t half=(uint64_t)(uintptr_t)&eoh_smooth_half;
    const uint64_t next=(uint64_t)(uintptr_t)(image+EOH_EASE+5), other=(uint64_t)(uintptr_t)(image+EOH_EASE+0x12);
    unsigned char *s=allocate(page_size);
    unsigned k=0;
    s[k++]=0x48; s[k++]=0xb8; memcpy(s+k,&half,8); k+=8;                 /* mov rax,&half (rax is free here) */
    static const unsigned char add[]={0xc5,0xfa,0x58,0x00, 0x83,0xff,0x02, 0x77,0x0e};   /* vaddss xmm0,xmm0,[rax]; cmp edi,2; ja over the jump */
    memcpy(s+k,add,sizeof add); k+=sizeof add;
    static const unsigned char jump[6]={0xff,0x25,0,0,0,0};              /* jmp [rip+0] */
    memcpy(s+k,jump,sizeof jump); k+=sizeof jump; memcpy(s+k,&next,8); k+=8;
    memcpy(s+k,jump,sizeof jump); k+=sizeof jump; memcpy(s+k,&other,8);
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+EOH_EASE) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(EOH_EASE,sizeof want,s);
    protect(page,0x2000,1|4);
    if (!ok) fail("cutscene camera easing stub out of jump range");
    return 1;
}
/* A particle emitter (FUN_00a39d20) emits rate / fps particles per update, but only when its
 * animation player's time moved since its last update (+0x3f8: the player's clock, inside the
 * player at +0xd0: {vtable 0x1f930d0, player}, time = player +0x3c). The in-between poses move it on every
 * frame, so emitters on those players emitted the 30 FPS amount 60 times a second (2026-12-03,
 * same cutscene: 279 particle models at 30 FPS, 537 with the poses). For them the fps the emission
 * divides by is doubled: the same total, spread over every frame. Effects' own players are
 * already at half speed. Returns the shift for the fps. */
static ABI int eoh_smooth_emit(uint64_t clock) {
    if (!image[EOH_DEMO_NOW] || !clock || *(const uint64_t *)(uintptr_t)clock!=(uint64_t)(uintptr_t)(image+0x1f930d0)) return 0;
    const uint64_t player=*(const uint64_t *)(uintptr_t)(clock+8);
    int half=0;
    eoh_smooth_lock();
    for (unsigned i=0;i<eoh_smooth_used && !half;++i)
        half=eoh_smooth[i].player==player && eoh_smooth[i].between && eoh_smooth_frame-eoh_smooth[i].between<=2;
    ++eoh_smooth_stats.emits;
    eoh_smooth_stats.halved+=(unsigned)half;
    eoh_smooth_unlock();
    return half;
}
static int eoh_smooth_emit_install(void) {
    enum { EMIT=0xa3a0a6 };   /* eax = fps; xmm0 = rate, edx = particle count, r12 = emitter */
    static const unsigned char want[8]={0xc5,0xfa,0x2a,0xc8, 0xc5,0xfa,0x5e,0xc1}; /* vcvtsi2ss xmm1,xmm0,eax; vdivss xmm0,xmm0,xmm1 */
    if (memcmp(image+EMIT,want,sizeof want)) return 0;
    const uint64_t host=(uint64_t)(uintptr_t)eoh_smooth_emit, back=(uint64_t)(uintptr_t)(image+EMIT+sizeof want);
    unsigned char *s=allocate(page_size);
    unsigned k=0;
    /* rsp is 0 mod 16 here: nine pushes and 0x18 keep it so at the call. */
    static const unsigned char before[]={0x50,0x52,0x51,0x56,0x57,0x41,0x50,0x41,0x51,0x41,0x52,0x41,0x53, /* push rax,rdx,rcx,rsi,rdi,r8-r11 */
        0x48,0x83,0xec,0x18, 0xf3,0x0f,0x7f,0x04,0x24,                           /* sub rsp,0x18; movdqu [rsp],xmm0 */
        0x49,0x8b,0xbc,0x24,0xf8,0x03,0,0,                                       /* mov rdi,[r12+0x3f8] */
        0x48,0xb8};                                                              /* mov rax,host */
    memcpy(s+k,before,sizeof before); k+=sizeof before;
    memcpy(s+k,&host,8); k+=8;
    static const unsigned char after[]={0xff,0xd0, 0x89,0xc1,                    /* call rax; mov ecx,eax */
        0xd3,0x64,0x24,0x58,                                                     /* shl dword [rsp+0x58],cl: the saved eax */
        0xf3,0x0f,0x6f,0x04,0x24, 0x48,0x83,0xc4,0x18,                           /* movdqu xmm0,[rsp]; add rsp,0x18 */
        0x41,0x5b,0x41,0x5a,0x41,0x59,0x41,0x58,0x5f,0x5e,0x59,0x5a,0x58};       /* pop r11-r8,rdi,rsi,rcx,rdx,rax */
    memcpy(s+k,after,sizeof after); k+=sizeof after;
    memcpy(s+k,want,sizeof want); k+=sizeof want;
    static const unsigned char jump[6]={0xff,0x25,0,0,0,0};                      /* jmp [rip+0] */
    memcpy(s+k,jump,sizeof jump); k+=sizeof jump;
    memcpy(s+k,&back,8);
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+EMIT) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(EMIT,sizeof want,s);
    protect(page,0x2000,1|4);
    if (!ok) fail("cutscene emitter stub out of jump range");
    return 1;
}
/* Texture scrolling (DIO's aura, ecmn_stand_aura00): curve format 24 (one float per 30 FPS frame,
 * reader 0x1224050) returns the frame's value without blending, so the in-between poses left it at
 * 30 a second. While a story cutscene runs, a value that slides steadily (the same step before and
 * after, or a wrap by a whole texture; at most 0.1 per frame) goes on by that step. Flipbooks and
 * anything uneven keep the game's value. In 7 cutscene files 79 of 80 moving curves are steady. */
static ABI void eoh_smooth_slide(uint64_t key, float *out, uint32_t time) {
    const uint32_t *data=(const uint32_t *)(uintptr_t)*(const uint64_t *)(uintptr_t)(key+8);
    const float *v=(const float *)(const void *)(data+1);
    const uint32_t i=time/data[0], rest=time%data[0];
    float value=v[i];
    if (rest && i && image[EOH_DEMO_NOW]) {
        float before=v[i]-v[i-1], turn=v[i+1]-v[i]-before;
        if (before>-64 && before<64 && turn>-64 && turn<64) {
            before-=(float)(int)(before+(before<0 ? -0.5f : 0.5f));
            turn-=(float)(int)(turn+(turn<0 ? -0.5f : 0.5f));
            if (turn>-0.002f && turn<0.002f && before>-0.1f && before<0.1f && (before>0.00001f || before<-0.00001f)) {
                value+=before*(float)rest/(float)data[0];
                ++eoh_smooth_stats.slides;
            }
        }
    }
    *out=value;
}
static int eoh_smooth_slide_install(void) {
    enum { SLIDE=0x1224050 };
    static const unsigned char want[21]={0x89,0xd0, 0x48,0x8b,0x4f,0x08, 0x31,0xd2, 0xf7,0x31,   /* mov eax,edx; mov rcx,[rdi+8]; xor edx,edx; div [rcx] */
        0xc5,0xfa,0x10,0x44,0x81,0x04, 0xc5,0xfa,0x11,0x06, 0xc3};                               /* vmovss xmm0,[rcx+rax*4+4]; vmovss [rsi],xmm0; ret */
    if (memcmp(image+SLIDE,want,sizeof want)) return 0;
    const uint64_t host=(uint64_t)(uintptr_t)eoh_smooth_slide;
    unsigned char *s=allocate(page_size);
    static const unsigned char jump[6]={0xff,0x25,0,0,0,0};                      /* jmp [rip+0]: same arguments, returns to the caller */
    memcpy(s,jump,sizeof jump);
    memcpy(s+sizeof jump,&host,8);
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+SLIDE) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(SLIDE,6,s);
    protect(page,0x2000,1|4);
    if (!ok) fail("cutscene texture scrolling stub out of jump range");
    return 1;
}
/* Scene hooks: a story cutscene starts or ends. The players die with the scene: drop, never write. */
static void eoh_smooth_scene_change(uint64_t scene, const char *name, int begins) {
    if (!eoh_demo_smooth_wanted()) return;
    if (begins) {
        if (strcmp(name,"ccSceneDemo")) return;
        eoh_smooth_lock();
        eoh_smooth_used=0; eoh_smooth_posed_any=0;
        memset(eoh_smooth_talkers,0,sizeof(eoh_smooth_talkers)); memset(eoh_smooth_steps,0,sizeof(eoh_smooth_steps));
        memset(&eoh_smooth_move,0,sizeof(eoh_smooth_move));
        eoh_cloth_used=0; eoh_smooth_talker_now=0;
        memset(eoh_smooth_lens,0,sizeof(eoh_smooth_lens));
        memset(&eoh_smooth_stats,0,sizeof(eoh_smooth_stats));
        eoh_smooth_scene=scene;
        image[EOH_DEMO_NOW]=1;
        eoh_smooth_unlock();
        return;
    }
    if (scene!=eoh_smooth_scene) return;
    eoh_smooth_lock();
    image[EOH_DEMO_NOW]=0;
    eoh_smooth_scene=0;
    unsigned left=0;
    for (unsigned i=0;i<eoh_smooth_used;++i) left+=eoh_smooth[i].posed!=0;
    eoh_smooth_used=0; eoh_smooth_posed_any=0;
    memset(eoh_smooth_talkers,0,sizeof(eoh_smooth_talkers)); memset(eoh_smooth_steps,0,sizeof(eoh_smooth_steps));
    memset(&eoh_smooth_move,0,sizeof(eoh_smooth_move));
    eoh_cloth_used=0; eoh_smooth_talker_now=0;
    memset(eoh_smooth_lens,0,sizeof(eoh_smooth_lens));
    printf("DemoSmooth: %lld frames=%u posed=%u applies=%u restored=%u changed=%u dropped=%u left=%u full=%u unsafe=%u emits=%u halved=%u slides=%u held=%u talkers=%u lenses=%u walks=%u cloth=%u added=%u twice=%u joined=%u\n",
           eoh_scene_us()/1000,eoh_smooth_stats.frames,eoh_smooth_stats.posed,eoh_smooth_stats.applies,
           eoh_smooth_stats.restored,eoh_smooth_stats.changed,eoh_smooth_stats.dropped,left,eoh_smooth_stats.full,eoh_smooth_stats.unsafe,
           eoh_smooth_stats.emits,eoh_smooth_stats.halved,eoh_smooth_stats.slides,
           eoh_smooth_stats.held,eoh_smooth_stats.talkers,eoh_smooth_stats.lenses,eoh_smooth_stats.walks,
           eoh_smooth_stats.cloth,eoh_smooth_stats.added,eoh_smooth_stats.twice,eoh_smooth_stats.joined);
    fflush(stdout);
    eoh_smooth_unlock();
}
/* Puts a stub in front of ccSceneDemo::Update's half-rate stub (the jump at its entry). */
static void eoh_demo_smooth_install(void) {
    enum { DEMO_UPDATE=0x5fd010 };
    if (image[DEMO_UPDATE]!=0xe9) { puts("Runtime: cutscene smoothing unavailable (no cutscene gate)"); return; }
    int32_t rel; memcpy(&rel,image+DEMO_UPDATE+1,4);
    const uint64_t gated=(uint64_t)(uintptr_t)(image+DEMO_UPDATE+5+(int64_t)rel);
    const uint64_t host=(uint64_t)(uintptr_t)eoh_smooth_slot;
    unsigned char *s=allocate(page_size);
    unsigned k=0;
    /* Entered at the update's entry (rsp 8 mod 16): keep the argument registers and xmm0-xmm1. */
    static const unsigned char save[]={0x57,0x56,0x52,0x51,0x41,0x50,0x41,0x51,   /* push rdi,rsi,rdx,rcx,r8,r9 */
        0x48,0x83,0xec,0x28,                                                     /* sub rsp,0x28 */
        0xf3,0x0f,0x7f,0x04,0x24, 0xf3,0x0f,0x7f,0x4c,0x24,0x10,                 /* movdqu [rsp],xmm0; [rsp+0x10],xmm1 */
        0x48,0xb8};                                                              /* mov rax,host */
    memcpy(s+k,save,sizeof save); k+=sizeof save;
    memcpy(s+k,&host,8); k+=8;
    static const unsigned char restore[]={0xff,0xd0,                             /* call rax */
        0xf3,0x0f,0x6f,0x04,0x24, 0xf3,0x0f,0x6f,0x4c,0x24,0x10,                 /* movdqu xmm0,[rsp]; xmm1,[rsp+0x10] */
        0x48,0x83,0xc4,0x28,                                                     /* add rsp,0x28 */
        0x41,0x59,0x41,0x58,0x59,0x5a,0x5e,0x5f,                                 /* pop r9,r8,rcx,rdx,rsi,rdi */
        0xff,0x25,0,0,0,0};                                                      /* jmp [rip+0] */
    memcpy(s+k,restore,sizeof restore); k+=sizeof restore;
    memcpy(s+k,&gated,8); k+=8;
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+DEMO_UPDATE) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(DEMO_UPDATE,5,s);
    protect(page,0x2000,1|4);
    if (!ok) fail("cutscene smoothing stub out of jump range");
    eoh_demo_smooth=1;
    if (!eoh_smooth_emit_install()) puts("Runtime: cutscene particle emitters left alone (unexpected code)");
    if (!eoh_cloth_install()) puts("Runtime: cutscene hair and cloth left alone (unexpected code)");
    if (!eoh_smooth_slide_install()) puts("Runtime: cutscene texture scrolling left alone (unexpected code)");
    puts("Runtime: 60 FPS cutscenes: characters and camera posed between updates (SPARTAN_EOH_DEMO_SMOOTH=0 turns it off)");
}

static ABI void eoh_demo_anm_note(uint32_t kind, uint64_t player, int32_t steps, uint64_t caller,
                                  uint64_t frame, uint64_t entry_rsp) {
    if (kind>=2) { if (eoh_demo_smooth) eoh_smooth_note(kind-2,player); return; }
    if (eoh_demo_smooth) { if (kind==0) eoh_smooth_advance(player,steps,caller); else eoh_smooth_applied(player); }
    if (!eoh_demo_log) return;
    const uint64_t base=(uint64_t)(uintptr_t)image;
    uint64_t caller2=0;
    if (frame>=entry_rsp && frame-entry_rsp<0x100000) caller2=*(const uint64_t *)(uintptr_t)(frame+8);
    caller=caller>=base && caller-base<eoh_demo_image_size ? caller-base : 0;
    caller2=caller2>=base && caller2-base<eoh_demo_image_size ? caller2-base : 0;
    float rate; memcpy(&rate,(const void *)(uintptr_t)(player+0x48),4);
    const uint32_t now=eoh_demo_frame+1;
    const int skipped=image[EOH_UI_GATE]==0;
    eoh_demo_lock();
    unsigned i=0;
    while (i<eoh_demo_used && (eoh_demo_slot[i].kind!=kind || eoh_demo_slot[i].caller!=caller || eoh_demo_slot[i].caller2!=caller2)) ++i;
    if (i==eoh_demo_used) {
        if (i==EOH_DEMO_SLOTS) { ++eoh_demo_dropped; eoh_demo_unlock(); return; }
        memset(&eoh_demo_slot[i],0,sizeof(eoh_demo_slot[i]));
        eoh_demo_slot[i].kind=kind; eoh_demo_slot[i].caller=caller; eoh_demo_slot[i].caller2=caller2;
        ++eoh_demo_used;
    }
    EohDemoSlot *s=&eoh_demo_slot[i];
    ++s->calls;
    if (s->last_frame!=now) { s->last_frame=now; ++s->frames; if (skipped) ++s->skipped; }
    s->steps+=steps;
    s->rate=rate;
    const unsigned known=s->players<4 ? s->players : 4;
    unsigned p=0;
    while (p<known && s->player[p]!=player) ++p;
    if (p==known) {
        if (known<4) s->player[known]=player;
        if (s->players<5) ++s->players;
    }
    eoh_demo_unlock();
}
static void eoh_demo_cam_note(uint64_t camera, int cut, float move) {
    eoh_demo_lock();
    unsigned i=0;
    while (i<EOH_DEMO_CAMS && eoh_demo_cams[i].camera && eoh_demo_cams[i].camera!=camera) ++i;
    if (i<EOH_DEMO_CAMS) {
        eoh_demo_cams[i].camera=camera;
        if (cut) ++eoh_demo_cams[i].cut;
        else if (move>0.01f) ++eoh_demo_cams[i].moved;
        else ++eoh_demo_cams[i].still;
    }
    eoh_demo_unlock();
}
static void eoh_demo_frame_tick(void) {
    if (eoh_demo_smooth) ++eoh_smooth_frame;
    if (!eoh_demo_log) return;
    ++eoh_demo_frame;
    ++eoh_demo_frames;
    if (image[EOH_UI_GATE]==0) ++eoh_demo_skips;
}
static void eoh_demo_log_dump(char sign, const char *next) {
    if (!eoh_demo_log) return;
    const long long us=eoh_scene_us();
    eoh_demo_lock();
    if (eoh_demo_frames>=30) {
        const double ms=(us-eoh_demo_interval_us)/1000.0;
        for (unsigned c=0;c<EOH_DEMO_CAMS;++c) if (eoh_demo_cams[c].camera)
            printf("DemoCam: %lld in=%s ms=%.0f frames=%u skipped=%u cam=%llx moved=%u still=%u cut=%u\n",us/1000,eoh_demo_label,ms,
                   eoh_demo_frames,eoh_demo_skips,(unsigned long long)eoh_demo_cams[c].camera,eoh_demo_cams[c].moved,
                   eoh_demo_cams[c].still,eoh_demo_cams[c].cut);
        unsigned order[EOH_DEMO_SLOTS], n=0;
        for (unsigned i=0;i<eoh_demo_used;++i) {
            unsigned j=n++;
            while (j && eoh_demo_slot[order[j-1]].calls<eoh_demo_slot[i].calls) { order[j]=order[j-1]; --j; }
            order[j]=i;
        }
        for (unsigned k=0;k<n && k<32;++k) {
            const EohDemoSlot *s=&eoh_demo_slot[order[k]];
            printf("DemoAnm: %lld in=%s %s caller=%llx from=%llx calls=%u frames=%u/%u skipped=%u players=%u%s steps=%.1f rate=%g\n",
                   us/1000,eoh_demo_label,s->kind ? "apply" : "advance",(unsigned long long)s->caller,(unsigned long long)s->caller2,
                   s->calls,s->frames,eoh_demo_frames,s->skipped,s->players>4 ? 4 : s->players,s->players>4 ? "+" : "",
                   s->kind ? 0.0 : (double)s->steps/s->calls,(double)s->rate);
        }
        if (eoh_demo_dropped) printf("DemoAnm: %lld in=%s %u calls not listed (table full)\n",us/1000,eoh_demo_label,eoh_demo_dropped);
        fflush(stdout);
    }
    eoh_demo_used=0; eoh_demo_dropped=0;
    memset(eoh_demo_cams,0,sizeof(eoh_demo_cams));
    eoh_demo_frames=0; eoh_demo_skips=0;
    eoh_demo_interval_us=us;
    snprintf(eoh_demo_label,sizeof(eoh_demo_label),"%c%s",sign,next && *next ? next : "?");
    eoh_demo_unlock();
}
/* At exit, also write the summaries of the scene that is still running (FpsSites, DemoCam, DemoAnm),
 * so a run closed in the middle of a scene (exploration, a cutscene) still logs it. The cutscene lock
 * is a spin lock: wait for it only briefly so closing the game can never hang on it. */
static void eoh_scene_logs_at_exit(void) {
    eoh_fps_sites_dump('=',"exit");
    { void eoh_cloth_fight_report(void); eoh_cloth_fight_report(); }
    if (eoh_fps_profile)
        for (unsigned r=0;r<EOH_FPS_RUNS;++r) if (eoh_fps_run[r].hits) eoh_fps_run_end(r);
    for (int i=0;i<1000000;++i)
        if (!eoh_demo_busy) { eoh_demo_log_dump('=',"exit"); return; }
    puts("DemoAnm: not written at exit (cutscene log busy)");
}
static void eoh_demo_log_install(uint64_t size) {
    const char *e=getenv("SPARTAN_EOH_DEMO_LOG");
    const int log=e && !strcmp(e,"1"), smooth=eoh_demo_smooth_wanted()&1;
    if (!log && !smooth) return;
    static const unsigned char entry[6]={0x55,0x48,0x89,0xe5,0x41,0x57};   /* push rbp; mov rbp,rsp; push r15 */
    enum { TALK=sizeof(eoh_smooth_sites)/sizeof(*eoh_smooth_sites) };
    uint64_t sites[2+TALK]={0x9e9690 /* Advance */,0x9e98d0 /* Apply */};
    for (int i=0;i<2;++i) if (sites[i]+6>size || memcmp(image+sites[i],entry,6)) {
        puts("Runtime: cutscene animation log unavailable (unexpected code)");
        return;
    }
    uint32_t hooks=2;
    if (smooth) {
        int same=1;
        for (unsigned i=0;i<TALK;++i) same=same && eoh_smooth_sites[i]+6<=size && !memcmp(image+eoh_smooth_sites[i],entry,6);
        if (same && eoh_smooth_ease_install()) for (unsigned i=0;i<TALK;++i) sites[hooks++]=eoh_smooth_sites[i];
        else puts("Runtime: TEST: text-box characters and cameras not smoothed (unexpected code)");
    }
    unsigned char *stubs=allocate(page_size);
    const uint64_t host=(uint64_t)(uintptr_t)eoh_demo_anm_note;
    unsigned used=0, at[2+TALK];
    for (uint32_t kind=0;kind<hooks;++kind) {
        unsigned char *s=stubs+used; unsigned n=0;
        at[kind]=used;
        /* Entered like a call (rsp at 8 mod 16): keep the arguments rdi, esi, edx. */
        static const unsigned char save[]={0x48,0x83,0xec,0x28,                 /* sub rsp,0x28 */
            0x48,0x89,0x7c,0x24,0x08, 0x48,0x89,0x74,0x24,0x10, 0x48,0x89,0x54,0x24,0x18, /* save rdi,rsi,rdx */
            0x48,0x8b,0x4c,0x24,0x28,                                            /* mov rcx,[rsp+0x28]: caller */
            0x89,0xf2,                                                           /* mov edx,esi: steps */
            0x48,0x89,0xfe,                                                      /* mov rsi,rdi: player */
            0x49,0x89,0xe8,                                                      /* mov r8,rbp: caller's frame */
            0x4c,0x8d,0x4c,0x24,0x28,                                            /* lea r9,[rsp+0x28] */
            0xbf};                                                               /* mov edi,kind */
        memcpy(s+n,save,sizeof save); n+=sizeof save;
        memcpy(s+n,&kind,4); n+=4;
        s[n++]=0x48; s[n++]=0xb8; memcpy(s+n,&host,8); n+=8;                    /* mov rax,host */
        static const unsigned char restore[]={0xff,0xd0,                         /* call rax */
            0x48,0x8b,0x7c,0x24,0x08, 0x48,0x8b,0x74,0x24,0x10, 0x48,0x8b,0x54,0x24,0x18,
            0x48,0x83,0xc4,0x28};                                                /* add rsp,0x28 */
        memcpy(s+n,restore,sizeof restore); n+=sizeof restore;
        memcpy(s+n,entry,6); n+=6;                                               /* the moved instructions */
        const uint64_t back=(uint64_t)(uintptr_t)(image+sites[kind]+6);
        s[n++]=0xff; s[n++]=0x25; memset(s+n,0,4); n+=4; memcpy(s+n,&back,8); n+=8; /* jmp [rip+0] */
        used=(used+n+15)&~15u;
    }
    protect(stubs,page_size,1|4);
    for (uint32_t i=0;i<hooks;++i) {
        unsigned char *page=(unsigned char *)((uintptr_t)(image+sites[i]) & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        const int ok=install_jump(sites[i],6,stubs+at[i]);
        protect(page,0x2000,1|4);
        if (!ok) fail("cutscene animation log stub out of jump range");
    }
    eoh_demo_image_size=size;
    eoh_demo_interval_us=eoh_scene_us();
    runtime_pad_trace_hook=eoh_pad_frame;
    if (smooth) eoh_demo_smooth_install();
    if (!log) return;
    eoh_demo_log=1;
    puts("Runtime: TEST: cutscene animation and camera log on (SPARTAN_EOH_DEMO_LOG=1)");
}

/* SPARTAN_AUTOPILOT=<file>: the in-game test autopilot. Instead of a script outside sleeping and writing button names
 * into SPARTAN_PAD_FILE, the game itself runs the steps of <file> once per game frame (eoh_frame_top), so each press
 * lands the frame its scene is up, and a step that does not happen in time stops the run at once with the reason.
 * One step per line ('#' starts a comment; [secs] is the time limit, default 90):
 *   abort SCENE                fail at once whenever SCENE starts (e.g. ccSceneNetworkDisconnectDetection)
 *   scene SCENE [secs]         wait until SCENE starts (since the last press / mash / fight step began, so a scene that
 *                              starts while its button is still held counts)
 *   ended SCENE [secs]         wait until SCENE ends (same)
 *   press BUTTONS [ms]         hold BUTTONS (names as in SPARTAN_PAD_FILE, joined by '+', sticks lx=0 ...; also the
 *                              actions, skill_1 ..., and mx= my=, the mouse moved that many pixels once) for ms
 *                              (default 130), then let go for 220 ms
 *   mash BUTTONS SCENE [secs] [gap ms]  press BUTTONS again and again (gap default 250 ms) until SCENE starts
 *                              ("ended:SCENE": until it ends); "cross,right" takes turns
 *   fight a|b SCENE [secs]     play fight pattern a or b (sticks and attacks, 0.5 s each) until SCENE starts / ends
 *   wait MS                    do nothing for MS milliseconds
 *   photo on|next|reset|picture|off    Photo Mode (offline)
 *   signal NAME / waitfor NAME [secs]   a file NAME in SPARTAN_AUTOPILOT_DIR, shared by the copies of one test
 *   peer [secs]                wait until the other copy's hello is heard (both are in one room, p2p_transport.cpp)
 *   mark TEXT                  a log line
 *   done                       the end: status DONE
 * It writes SPARTAN_AUTOPILOT_DIR/status-<SPARTAN_AUTOPILOT_NAME>.txt ("step N: ...", then "DONE ..." or "FAILED ...")
 * for the test runner, which closes the copies; on a failure it also asks for one screenshot
 * (SPARTAN_FRAME_DUMP_TRIGGER). Replayed rollback frames (runtime_r2_hidden) do not advance it. */
enum { PILOT_STEPS=512, PILOT_EVENTS=256 };
static char *pilot_line[PILOT_STEPS];
static int pilot_count=-1, pilot_at, pilot_phase, pilot_over, pilot_press_seq_set;
static double pilot_step_t, pilot_phase_t, pilot_start_t;
static unsigned pilot_seq, pilot_step_seq, pilot_press_seq;
static struct { unsigned seq; int begin; char name[64]; } pilot_events[PILOT_EVENTS];
static char pilot_abort[8][64];
static int pilot_aborts;
static const char *pilot_dir, *pilot_name;
static double pilot_now(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t);
    return t.tv_sec+t.tv_nsec/1e9;
}
static void pilot_status(const char *text) {
    if (!pilot_dir) return;
    char path[1024];
    snprintf(path,sizeof path,"%s/status-%s.txt",pilot_dir,pilot_name);
    FILE *f=fopen(path,"w");
    if (f) { fprintf(f,"%s\n",text); fclose(f); }
}
static void pilot_hold(const char *spec) {   /* "cross+l1 lx=0" style: '+' or ' ' between names */
    uint64_t buttons=0; int stick[4]={-1,-1,-1,-1};
    static const char *sticks[]={"lx=","ly=","rx=","ry="};
    char copy[128]; snprintf(copy,sizeof copy,"%s",spec ? spec : "");
    for (char *tok=strtok(copy,"+ ");tok;tok=strtok(NULL,"+ ")) {
        int stick_token=0;
        for (int i=0;i<4;++i) if (!strncmp(tok,sticks[i],3)) { int v=atoi(tok+3); stick[i]=v<0 ? 0 : v>255 ? 255 : v; stick_token=1; }
        if (!strncmp(tok,"mx=",3)) { runtime_pad_mouse(atoi(tok+3),0); stick_token=1; }
        if (!strncmp(tok,"my=",3)) { runtime_pad_mouse(0,atoi(tok+3)); stick_token=1; }
        if (!stick_token) buttons|=runtime_pad_button(tok);
    }
    runtime_pad_autopilot(buttons,stick);
}
static void pilot_fail(const char *why) {
    char text[1024];
    snprintf(text,sizeof text,"FAILED step %d \"%s\": %s after %.1f s (run %.1f s)",pilot_at+1,
             pilot_at<pilot_count ? pilot_line[pilot_at] : "",why,pilot_now()-pilot_step_t,pilot_now()-pilot_start_t);
    printf("Autopilot: %s\n",text);
    fflush(stdout);
    pilot_status(text);
    runtime_pad_autopilot(0,NULL);
    const char *shot=getenv("SPARTAN_FRAME_DUMP_TRIGGER");
    if (shot && *shot) { FILE *f=fopen(shot,"w"); if (f) fclose(f); }
    pilot_over=1;
}
/* Scene starts and ends (eoh_scene_begin / eoh_scene_end). */
static void pilot_scene(const char *name, int begin) {
    if (pilot_count<=0 || pilot_over) return;
    const unsigned seq=++pilot_seq;
    pilot_events[seq%PILOT_EVENTS].seq=seq;
    pilot_events[seq%PILOT_EVENTS].begin=begin;
    snprintf(pilot_events[seq%PILOT_EVENTS].name,64,"%s",name);
    if (begin) for (int i=0;i<pilot_aborts;++i) if (!strcmp(pilot_abort[i],name)) {
        char why[128]; snprintf(why,sizeof why,"scene %s started",name);
        pilot_fail(why);
        return;
    }
}
/* Did SCENE start ("ended:SCENE": end) after event number since? */
static int pilot_seen(const char *what, unsigned since) {
    const int begin=strncmp(what,"ended:",6)!=0;
    const char *name=begin ? what : what+6;
    for (unsigned s=pilot_seq;s>since && pilot_seq-s<PILOT_EVENTS;--s) {
        const int i=s%PILOT_EVENTS;
        if (pilot_events[i].seq==s && pilot_events[i].begin==begin && !strcmp(pilot_events[i].name,name)) return 1;
    }
    return 0;
}
static void pilot_load(void) {
    pilot_count=0;
    const char *path=getenv("SPARTAN_AUTOPILOT");
    if (!path || !*path) return;
    pilot_dir=getenv("SPARTAN_AUTOPILOT_DIR");
    pilot_name=getenv("SPARTAN_AUTOPILOT_NAME");
    if (!pilot_name || !*pilot_name) pilot_name="copy";
    FILE *f=fopen(path,"r");
    if (!f) { printf("Autopilot: cannot open %s\n",path); return; }
    char line[256];
    while (pilot_count<PILOT_STEPS && fgets(line,sizeof line,f)) {
        char *hash=strchr(line,'#'); if (hash) *hash=0;
        char *s=line; while (*s==' ' || *s=='\t') ++s;
        char *e=s+strlen(s); while (e>s && (e[-1]=='\n' || e[-1]=='\r' || e[-1]==' ' || e[-1]=='\t')) *--e=0;
        if (!*s) continue;
        if (!strncmp(s,"abort ",6)) { if (pilot_aborts<8) snprintf(pilot_abort[pilot_aborts++],64,"%s",s+6); continue; }
        pilot_line[pilot_count++]=strdup(s);
    }
    fclose(f);
    pilot_start_t=pilot_step_t=pilot_phase_t=pilot_now();
    pilot_step_seq=pilot_seq;
    printf("Autopilot: %d steps from %s (copy %s)\n",pilot_count,path,pilot_name);
    fflush(stdout);
    if (pilot_count) { char text[300]; snprintf(text,sizeof text,"step 1/%d: %s",pilot_count,pilot_line[0]); pilot_status(text); }
}
static void pilot_next(void) {
    pilot_press_seq_set=0;
    ++pilot_at; pilot_phase=0;
    pilot_step_t=pilot_phase_t=pilot_now();
    pilot_step_seq=pilot_seq;
    runtime_pad_autopilot(0,NULL);
    if (pilot_at<pilot_count) {
        char text[300]; snprintf(text,sizeof text,"step %d/%d: %s",pilot_at+1,pilot_count,pilot_line[pilot_at]);
        pilot_status(text);
    }
}
/* Once per game frame (eoh_frame_top online; offline, where that hook is not installed, from eoh_pad_frame). */
static int eoh_frame_top_on;
static void pilot_frame(void) {
    if (pilot_count<0) pilot_load();
    if (pilot_count<=0 || pilot_over || runtime_r2_hidden()) return;
    if (pilot_at>=pilot_count) { pilot_fail("the script ended without 'done'"); return; }
    static const char *const pattern[2][12]={
        {"ly=0","square","l1+r1","lx=255","triangle","lx=0+square","l1+r1","cross","square","circle","l1+r1","ly=255"},
        {"ly=0","triangle","square","l1+r1","ly=0+square","cross","square","l1+r1","lx=255","square","ly=0","l1+r1"}};
    char cmd[16]={0}, a[96]={0}, b[96]={0};
    double limit=90, gap_ms=250;
    const char *line=pilot_line[pilot_at];
    const int n=sscanf(line,"%15s %95s %95s %lf %lf",cmd,a,b,&limit,&gap_ms);
    /* "ended SCENE SECS MS": no end yet after MS ms, then cross every MS ms - a box in the way, such as "Your opponent
     * left the room." when both copies leave at once and the other gets out first (rb-run78 B, match 2). */
    const double nudge_ms=!strcmp(cmd,"ended") && n>=4 ? limit : 0;
    if (!strcmp(cmd,"press") || !strcmp(cmd,"mash") || !strcmp(cmd,"fight")) {
        if (pilot_phase==0 && !pilot_press_seq_set) { pilot_press_seq=pilot_step_seq; pilot_press_seq_set=1; }
    }
    const double now=pilot_now(), in_step=now-pilot_step_t, in_phase=now-pilot_phase_t;
    /* the time limit: the last number of the step ("mash"/"fight": 4th word, "peer": 2nd, else 3rd), default 90 s */
    if (!strcmp(cmd,"peer")) limit=n>=2 ? atof(a) : 90;
    else if (!strcmp(cmd,"refused")) limit=n>=2 ? atof(a) : 90;
    else if (!strcmp(cmd,"scene") || !strcmp(cmd,"ended") || !strcmp(cmd,"waitfor")) limit=n>=3 ? atof(b) : 90;
    else if (n<4) limit=90;
    if (limit<=0) limit=90;
    int ok=0;
    if (!strcmp(cmd,"scene")) ok=pilot_seen(a,pilot_press_seq);
    else if (!strcmp(cmd,"ended")) {
        char what[100]; snprintf(what,sizeof what,"ended:%s",a); ok=pilot_seen(what,pilot_press_seq);
        if (!ok && nudge_ms>0) {
            if (pilot_phase==0 && in_phase*1000>=nudge_ms) {
                pilot_hold("cross"); pilot_phase=1; pilot_phase_t=now;
                printf("Autopilot: %s has not ended after %.0f ms: cross (a box in the way?)\n",a,nudge_ms); fflush(stdout);
            } else if (pilot_phase==1 && in_phase>=0.13) { runtime_pad_autopilot(0,NULL); pilot_phase=0; pilot_phase_t=now; }
        }
    }
    else if (!strcmp(cmd,"peer")) {
        unsigned char heard[4][8]; int peers=0;
        ok=spartanportgpu_net_hello_heard(3000,&heard[0][0],8,4,&peers)>0;
    } else if (!strcmp(cmd,"waitfor") || !strcmp(cmd,"signal")) {
        char path[1024]; snprintf(path,sizeof path,"%s/%s",pilot_dir ? pilot_dir : ".",a);
        if (!strcmp(cmd,"signal")) { FILE *f=fopen(path,"w"); if (f) fclose(f); ok=1; }
        else { FILE *f=fopen(path,"r"); if (f) { fclose(f); ok=1; } }
    } else if (!strcmp(cmd,"refused")) ok=eoh_mode_refused;   /* "refused SECS": this copy refused the room */
    else if (!strcmp(cmd,"screen")) {   /* "screen": asks run.sh for a capture of the screen (notices included) */
        char path[1024]; snprintf(path,sizeof path,"%s/screen-%s",pilot_dir ? pilot_dir : ".",pilot_name);
        FILE *f=fopen(path,"w"); if (f) fclose(f);
        ok=1;
    } else if (!strcmp(cmd,"photo")) {   /* Photo Mode's own buttons; "press ly=0 800" flies it */
        if (gpu_enabled) spartanportgpu_photo_ask(!strcmp(a,"picture") ? spartanportgpu_photo_wanted()!=0 : strcmp(a,"off")!=0,!strcmp(a,"next") ? SPARTAN_PHOTO_NEXT :
                                                  !strcmp(a,"reset") ? SPARTAN_PHOTO_RESET : !strcmp(a,"picture") ? SPARTAN_PHOTO_PICTURE : 0);
        printf("Autopilot: photo %s\n",a);
        ok=1;
    } else if (!strcmp(cmd,"wait")) ok=in_step*1000>=atof(a);
    else if (!strcmp(cmd,"mark")) { printf("Autopilot: mark %s\n",line+5); ok=1; }
    else if (!strcmp(cmd,"done")) {
        char text[128]; snprintf(text,sizeof text,"DONE after %.1f s",now-pilot_start_t);
        printf("Autopilot: %s\n",text); fflush(stdout);
        pilot_status(text);
        runtime_pad_autopilot(0,NULL);
        pilot_over=1;
        return;
    } else if (!strcmp(cmd,"press")) {
        const double hold=(n>=3 ? atof(b) : 130)/1000;
        if (pilot_phase==0) { pilot_hold(a); pilot_phase=1; pilot_phase_t=now; }
        else if (pilot_phase==1 && in_phase>=hold) { runtime_pad_autopilot(0,NULL); pilot_phase=2; pilot_phase_t=now; }
        else if (pilot_phase==2 && in_phase>=0.22) ok=1;
    } else if (!strcmp(cmd,"mash") || !strcmp(cmd,"fight")) {
        const int fight=!strcmp(cmd,"fight");
        if (pilot_seen(b,pilot_step_seq)) ok=1;
        else {
            const double hold=fight ? 0.5 : 0.13, gap=fight ? 0.2 : (n>=5 && gap_ms>0 ? gap_ms/1000 : 0.25);
            if (pilot_phase==0 || (pilot_phase==2 && in_phase>=gap)) {
                static int k;
                char turn[96]=""; int parts=1;   /* "cross,right": the k-th of the comma-separated presses */
                for (const char *c=a;*c;++c) parts+=*c==',';
                if (!fight) {
                    int want=k%parts, at=0; const char *c=a;
                    while (at<want && (c=strchr(c,','))) { ++c; ++at; }
                    snprintf(turn,sizeof turn,"%.*s",(int)(strchr(c,',') ? strchr(c,',')-c : (long)strlen(c)),c);
                    ++k;
                }
                pilot_hold(fight ? pattern[a[0]=='b'][k++%12] : turn);
                pilot_phase=1; pilot_phase_t=now;
            } else if (pilot_phase==1 && in_phase>=hold) { runtime_pad_autopilot(0,NULL); pilot_phase=2; pilot_phase_t=now; }
        }
    } else { pilot_fail("unknown step"); return; }
    if (ok) {
        printf("Autopilot: step %d \"%s\" ok after %.1f s\n",pilot_at+1,line,in_step);
        fflush(stdout);
        pilot_next();
        return;
    }
    if (in_step>limit) pilot_fail("time limit");
}
/* SPARTAN_EOH_SCENE_LOG=1: one "Scene+:" line when a scene starts and one "Scene-:" line with its
 * real length when it ends, to compare cutscenes, intros, results and menus at 30 and 60 FPS
 * (tools/eoh-drive/scene_compare.py). Scenes are the 194 entries of the scene table at 0x2045760
 * (0x90 bytes: id, create function, name); every create function calls FUN_0096b6b0(scene, name)
 * after construction, and every scene's destructor ends in the base destructor FUN_0096b580. */
static struct { uint64_t scene; long long us; char name[64]; } eoh_scenes[64];
static int eoh_scene_print;      /* SPARTAN_EOH_SCENE_LOG=1 */
static uint64_t eoh_battle_scene[2]; /* the running ccSceneBattleBegin / ccSceneBattleMain, for eoh_battle_now */
static long long eoh_scene_us(void) {
    static struct timespec start;
    struct timespec now; clock_gettime(CLOCK_MONOTONIC,&now);
    if (!start.tv_sec && !start.tv_nsec) start=now;
    return (long long)(now.tv_sec-start.tv_sec)*1000000+(now.tv_nsec-start.tv_nsec)/1000;
}
static void eoh_presence_refresh(void);
static int eoh_scene_running(const char *prefix);
/* At every scene change: from the online menu to the end of the last match the settings menu may not stop the game. The
 * other players would wait, and their games give up after 10 s. (The room itself has no scene: it is the online menu's.) */
static void eoh_online_flag(void) {
    if (gpu_enabled) spartanportgpu_online(eoh_scene_running("ccSceneNetwork"));
}
static int net_rollback;                 /* online rollback on (set in eoh_net_install, further down) */
static char eoh_presence_fighters[128]; /* "Jotaro Kujo & Noriaki Kakyoin vs DIO", set ~2 s into a fight (eoh_presence_fighters_frame) */
static char eoh_presence_stage[96];     /* the fight's stage in the game's language, set with the fighters */
/* EOH_FX_NOW (see eoh_fps60_explore_sites): on while story exploration (ccSceneAdvFreeWalk) runs with
 * no fight (eoh_battle_now) and no cutscene (EOH_DEMO_NOW) inside it. Updated at every scene change. */
static void eoh_fx_flag(void) {
    if (eoh_fx_used) image[EOH_FX_NOW]=eoh_explore_scene && !eoh_battle_now && !image[EOH_DEMO_NOW];
}
static ABI void eoh_scene_begin(uint64_t scene, uint64_t name) {
    const long long us=eoh_scene_us();
    int slot=0;
    for (int i=0;i<64;++i) {
        if (!eoh_scenes[i].scene || eoh_scenes[i].scene==scene) { slot=i; break; }
        if (eoh_scenes[i].us<eoh_scenes[slot].us) slot=i;
    }
    eoh_scenes[slot].scene=scene;
    eoh_scenes[slot].us=us;
    eoh_scenes[slot].name[0]=0;
    if (name) {
        char buf[64]={0};
        if (eoh_audit_copy(name,buf,sizeof(buf)-1)) memcpy(eoh_scenes[slot].name,buf,sizeof(buf));
    }
    for (char *c=eoh_scenes[slot].name;*c;++c) if (*c<' ' || *c>'~') { *c=0; break; }
    runtime_r0_scene_begin(eoh_scenes[slot].name); /* SPARTAN_R0 (src/runtime_r0.c), no-op when off */
    /* The fight intro keeps running every frame as before (its steps are halved in eoh_frame_interval). */
    if (!strcmp(eoh_scenes[slot].name,"ccSceneBattleMain") || !strcmp(eoh_scenes[slot].name,"ccSceneBattleBegin")) {
        eoh_battle_scene[!eoh_battle_scene[0] ? 0 : 1]=scene; eoh_battle_now=1;
    }
    eoh_fps_sites_dump('+',eoh_scenes[slot].name);
    eoh_demo_log_dump('+',eoh_scenes[slot].name);
    eoh_smooth_scene_change(scene,eoh_scenes[slot].name,1);
    eoh_mode_scene(eoh_scenes[slot].name);
    pilot_scene(eoh_scenes[slot].name,1);
    if (!strcmp(eoh_scenes[slot].name,"ccSceneAdvFreeWalk")) eoh_explore_scene=scene;
    eoh_fx_flag();
    eoh_online_flag();
    eoh_presence_refresh();
    /* Online rollback: the big first memory copy is made while both PCs wait for each other after loading. */
    if (net_rollback && !strcmp(eoh_scenes[slot].name,"ccSceneNetworkPlayerBattleSync")) runtime_r2_prime();
    if (!eoh_scene_print) return;
    printf("Scene+: %lld %s obj=%llx\n",us/1000,eoh_scenes[slot].name[0] ? eoh_scenes[slot].name : "?",(unsigned long long)scene);
    fflush(stdout);
}
static ABI void eoh_scene_end(uint64_t scene) {
    const long long us=eoh_scene_us();
    for (int i=0;i<64;++i) {
        if (eoh_scenes[i].scene!=scene) continue;
        for (int b=0;b<2;++b) if (scene==eoh_battle_scene[b]) eoh_battle_scene[b]=0;
        eoh_battle_now=eoh_battle_scene[0] || eoh_battle_scene[1];
        runtime_r0_scene_end(eoh_scenes[i].name);
        if (!eoh_battle_now) eoh_cloth_fight_report();
        eoh_fps_sites_dump('-',eoh_scenes[i].name);
        eoh_demo_log_dump('-',eoh_scenes[i].name);
        eoh_smooth_scene_change(scene,eoh_scenes[i].name,0);
        eoh_mode_scene_end(eoh_scenes[i].name);
        pilot_scene(eoh_scenes[i].name,0);
        if (scene==eoh_explore_scene) eoh_explore_scene=0;
        eoh_fx_flag();
        if (!eoh_scene_print) { eoh_scenes[i].scene=0; eoh_online_flag(); eoh_presence_refresh(); return; }
        printf("Scene-: %lld %s ms=%.1f obj=%llx\n",us/1000,eoh_scenes[i].name[0] ? eoh_scenes[i].name : "?",
               (us-eoh_scenes[i].us)/1000.0,(unsigned long long)scene);
        fflush(stdout);
        eoh_scenes[i].scene=0;
        eoh_online_flag();
        eoh_presence_refresh();
        return;
    }
}
/* What the 60 FPS code keeps outside the game's memory goes back with the fight (runtime_r2, online rollback and the
 * SPARTAN_R2 tests): the cave page (EOH_PARITY, the half-rate switches, UI counts), the COM's last two commands, the
 * quakes' held offsets (they decide whether a random number is taken), the animation beat table and the reservation
 * waits, which then count main-loop frames (eoh_frame_top) instead of the clock. */
static void eoh_rewind_keeps(void) {
    static int done;
    if (done) return;
    done=1;
    runtime_r2_keep("60 FPS switches",image+(EOH_PARITY&~0xfff),0x1000);
    runtime_r2_keep("COM commands",eoh_com_seen,sizeof(eoh_com_seen));
    runtime_r2_keep("COM next slot",&eoh_com_next,sizeof(eoh_com_next));
    runtime_r2_keep("quake offsets",eoh_quake_hold,sizeof(eoh_quake_hold));
    runtime_r2_keep("quake next slot",&eoh_quake_next,sizeof(eoh_quake_next));
    runtime_r2_keep("animation beat",&eoh_beat_seen,sizeof(eoh_beat_seen));
    runtime_r2_keep("reservation waits",eoh_reserve_waited,sizeof(eoh_reserve_waited));
    runtime_r2_keep("main loop frames",&eoh_main_frames,sizeof(eoh_main_frames));
    eoh_main_frames_on=1;
}
#ifdef SPARTAN_ONLINE_BUILD
static void eoh_invite_frame(void);
#endif
/* SPARTAN_R2 (src/runtime_r2.c): the main loop's first call, FUN_009def10 (system events) at 0x9258a3. */
static ABI void eoh_frame_top(uint64_t self) {
    enum { SYSTEM_EVENTS=0x9def10 };
    pilot_frame();                                      /* SPARTAN_AUTOPILOT: the test steps, one look per frame */
    eoh_mode_frame();                                   /* a 60 <-> 30 FPS switch waits for this moment */
#ifdef SPARTAN_ONLINE_BUILD
    if (gpu_enabled && spartanportnet_enabled()) eoh_invite_frame();   /* received invitations: the Join/Decline box */
#endif
    runtime_r2_frame();
    ++eoh_main_frames;                                  /* after a rewind put it back */
    ((ABI void (*)(uint64_t))(uintptr_t)(image+SYSTEM_EVENTS))(self);
}
static ABI void eoh_frame_draw(uint64_t self) {
    enum { DRAW=0x9e2fc0 };
    runtime_r2_draw();
    ((ABI void (*)(uint64_t))(uintptr_t)(image+DRAW))(self);
}
/* What a replayed frame between the first and the last (runtime_r2_undrawn) still does of its picture. The drawing
 * tasks (priority 0x55 on, eoh_draw_tasks) also place the characters' bones, and the fight reads them: FUN_01135110
 * (each frame, from the main loop at 0x9258d9, before the fight's tasks) takes a bone's height and, below a limit, a
 * random number from the fight's generator. Replays that skipped those tasks left the bones where an earlier frame put
 * them (r2-60c, 2026-12-08: 500-1000 more values different in each fighter's memory after 3 to 8 frames back, none after
 * 1 or 2, which draw every frame), so after a replay one copy could take a random number the other did not: the
 * 2-frame random wobble of rb-run42 and the round-2 split of rb-run41 both came right after such replays. So the
 * drawing tasks run in every replayed frame (r2-60d: fighters' memory as after a 1-2 frame replay, +0.25 ms per frame);
 * the layers' lists are still not filled and nothing is drawn. SPARTAN_R2_DRAW_HIDDEN (tests): 0 skips the tasks as
 * before, 1 the default, 2 prepares the whole picture as a shown frame (only the GPU work and the screen are skipped). */
static int eoh_undrawn(int tasks) {
    static int mode=-1;
    if (mode<0) {
        const char *e=getenv("SPARTAN_R2_DRAW_HIDDEN");
        mode=e && *e ? atoi(e) : 1;
        if (mode!=1) printf("R2: replayed frames prepare %s of their pictures (SPARTAN_R2_DRAW_HIDDEN=%d)\n",mode>=2 ? "all" : "nothing",mode);
    }
    if (mode>=2 || (mode==1 && tasks)) return 0;
    return runtime_r2_undrawn();
}
/* The main loop's second group of tasks (priority 0x55 on) only draws: FUN_0096ef00 at 0x925912. */
static ABI void eoh_draw_tasks(uint64_t self, uint32_t from, uint32_t to, int32_t scaled) {
    enum { TASKS=0x96ef00 };
    if (!eoh_undrawn(1)) ((ABI void (*)(uint64_t,uint32_t,uint32_t,int32_t))(uintptr_t)(image+TASKS))(self,from,to,scaled);
}
static void eoh_frame_top_install(uint64_t size) {
    static const struct { uint32_t site; unsigned char call[5]; const void *to; } calls[]={
        {0x925912,{0xe8,0xe9,0x95,0x04,0x00},(const void *)eoh_draw_tasks},   /* call FUN_0096ef00 */
        {0x9258a3,{0xe8,0x68,0x96,0x0b,0x00},(const void *)eoh_frame_top},    /* call FUN_009def10 */
        {0x92591f,{0xe8,0x9c,0xd6,0x0b,0x00},(const void *)eoh_frame_draw},   /* call FUN_009e2fc0 */
    };
    enum { CALLS=sizeof(calls)/sizeof(*calls) };
    for (int i=0;i<CALLS;++i) if (calls[i].site+5>size || memcmp(image+calls[i].site,calls[i].call,5)) {
        puts("R2: unavailable (unexpected code in the main loop)");
        return;
    }
    unsigned char *s=allocate(page_size);
    for (int i=0;i<CALLS;++i) eoh_host_thunk(s+64*i,calls[i].to);
    protect(s,page_size,1|4);
    for (int i=0;i<CALLS;++i) {
        unsigned char *site=image+calls[i].site;
        const int64_t delta=(int64_t)(uintptr_t)(s+64*i)-(int64_t)(uintptr_t)(site+5);
        if (delta<INT32_MIN || delta>INT32_MAX) fail("R2 stub out of call range");
        const int32_t relative=(int32_t)delta;
        unsigned char *page=(unsigned char *)((uintptr_t)site & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        memcpy(site+1,&relative,4);
        protect(page,0x2000,1|4);
    }
    eoh_frame_top_on=1;
}

/* Walking routes of the computer's fighters. They ask for one while they think (FUN_01013400, task priority 0x0c on);
 * the last task of the fight's logic (0x4f, FUN_010152c0) tells the thread "NavigationPathFind" (FUN_01015510) to
 * search; the next frame's ccDuelManager::Update (0x45) waits for it and hands the routes out. The thread looks for work
 * once a millisecond: if the next frame comes sooner than that (a replay), its requests are searched along and arrive
 * a frame early, and a save can catch the thread half-way. So the game thread searches here, at once, as the
 * thread does, which never gets work: the same routes at the same frame on every PC. */
static ABI void eoh_routes(uint64_t manager) {
    enum { SEARCH=0x94a0b0, LOCK=0xa6ed80, UNLOCK=0xa6edb0, MOST=16 };
    unsigned char *n=*(unsigned char **)(uintptr_t)(manager+0x1450);
    if (!n) return;
    uint64_t *asked=(uint64_t *)(void *)(n+0x60), *asked_count=(uint64_t *)(void *)(n+0x860);
    uint64_t *found=(uint64_t *)(void *)(n+0x868), *found_count=(uint64_t *)(void *)(n+0x8e8);
    ((ABI void (*)(void *))(uintptr_t)(image+LOCK))(n+0x8f8);
    if (!*found_count && *asked_count) {
        struct timespec t0; clock_gettime(CLOCK_MONOTONIC,&t0);
        uint64_t done=0;
        for (;done<*asked_count && done<MOST;++done) {
            unsigned char *job=(unsigned char *)(uintptr_t)asked[done];
            const int32_t ok=((ABI int32_t (*)(uint64_t,void *,void *,void *,uint64_t))(uintptr_t)(image+SEARCH))(
                *(uint64_t *)(void *)(job+0x10),job+0x20,job+0x2c,job+0x38,*(uint64_t *)(void *)(job+0x18));
            *(int32_t *)(void *)(job+0x44)=ok ? 2 : 3;
            found[done]=asked[done];
        }
        const uint64_t left=*asked_count-done;
        memmove(asked,asked+done,left*8); memset(asked+left,0,done*8);
        *asked_count=left; *found_count=done;
        static struct { int n; double all, worst; } cost;
        struct timespec t1; clock_gettime(CLOCK_MONOTONIC,&t1);
        const double ms=(double)(t1.tv_sec-t0.tv_sec)*1e3+(double)(t1.tv_nsec-t0.tv_nsec)/1e6;
        cost.n+=(int)done; cost.all+=ms; if (ms>cost.worst) cost.worst=ms;
        if (cost.n>=200) {
            printf("R2: %d walking routes searched in %.1f ms, longest wait %.2f ms\n",cost.n,cost.all,cost.worst);
            memset(&cost,0,sizeof(cost));
        }
    }
    ((ABI void (*)(void *))(uintptr_t)(image+UNLOCK))(n+0x8f8);
}
static void eoh_routes_install(uint64_t size) {
    enum { START=0x10152c0 };
    static const unsigned char start[6]={0x55,0x48,0x89,0xe5,0x41,0x56};      /* push rbp; mov rbp,rsp; push r14 */
    if (START+6>size || memcmp(image+START,start,6)) { puts("R2: walking routes stay on their thread (unexpected code)"); return; }
    unsigned char *s=allocate(page_size);
    eoh_host_thunk(s,(const void *)eoh_routes);
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+START) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(START,6,s);
    protect(page,0x2000,1|4);
    if (!ok) fail("walking routes stub out of jump range");
    puts("R2: the game thread searches the walking routes");
}

/* With SPARTAN_R2 the CRI sound library keeps its memory outside the game's malloc heap, so a rewind never
 * touches it: its threads play on while the fight goes back (a rewound half of its voice lists was a crash).
 * All its memory comes through FUN_00d4c3b0 (allocator, size) and FUN_00d4c3f0 (allocator, block); an
 * allocator holds the game's two functions with their argument (+0, +8, +0x10, +0x18) and a count (+0x20).
 * The movie player's allocator (0x2297888) is left as it is: it never runs in a fight. */
typedef struct { uint64_t take, take_arg, give, give_arg; int32_t blocks; } EohCriAllocator;
static int eoh_cri_movie(const EohCriAllocator *a) { return (const unsigned char *)a==image+0x2297888; }
static ABI void *eoh_cri_take(EohCriAllocator *a, int32_t size) {
    if (size<0 || !a->take) { printf("R2: sound library allocation of %d bytes failed\n",size); return NULL; }
    __atomic_add_fetch(&a->blocks,1,__ATOMIC_RELAXED);
    if (eoh_cri_movie(a)) return ((ABI void *(*)(uint64_t,int32_t))(uintptr_t)a->take)(a->take_arg,size);
    void *p=runtime_sound_alloc((size_t)size);
    if (!p) fail("out of memory (sound library)");
    return p;
}
static ABI void eoh_cri_give(EohCriAllocator *a, void *block) {
    if (!a->give) return;
    if (eoh_cri_movie(a)) ((ABI void (*)(uint64_t,void *))(uintptr_t)a->give)(a->give_arg,block);
    else runtime_sound_free(block);
    __atomic_sub_fetch(&a->blocks,1,__ATOMIC_RELAXED);
}
static void eoh_cri_memory_install(uint64_t size) {
    enum { TAKE=0xd4c3b0, GIVE=0xd4c3f0 };
    static const unsigned char take[8]={0x55,0x48,0x89,0xe5,0x85,0xf6,0x78,0x12};   /* push rbp; mov rbp,rsp; test esi,esi; js */
    static const unsigned char give[9]={0x55,0x48,0x89,0xe5,0x53,0x50,0x48,0x89,0xfb}; /* push rbp; mov rbp,rsp; push rbx; push rax; mov rbx,rdi */
    if (GIVE+9>size || memcmp(image+TAKE,take,8) || memcmp(image+GIVE,give,9)) { puts("R2: sound memory not moved (unexpected code)"); return; }
    unsigned char *s=allocate(page_size);
    eoh_host_thunk(s,(const void *)eoh_cri_take);
    eoh_host_thunk(s+64,(const void *)eoh_cri_give);
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+TAKE) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(TAKE,8,s) && install_jump(GIVE,9,s+64);
    protect(page,0x2000,1|4);
    if (!ok) fail("sound memory stub out of jump range");
    puts("R2: the sound library has its own memory");
}

/* With SPARTAN_R2=2 replayed frames start no sounds a second time (src/runtime_r2.c, "sounds"). All fight sounds
 * go through the game's own sound code (sndsys.cpp, sndevent.cpp, ...). It and the sound libraries stay where they
 * are in a rewind, so:
 *  - the sound code's update and the libraries' (volume fades, commit) do not run in a replayed frame;
 *  - what the fight asks of the sound code is noted and, replayed, answered from the notes. Only the outermost
 *    of these functions counts: they call each other. `key`: the integer arguments that say which sound.
 * None of them draws from the fight's random generator. The stage sounds draw from the other one (FUN_00a6f190),
 * which goes back with the fight: the update leaves it as it was.
 * The last group is the sound libraries' own play functions: they catch what the list above them misses.
 *
 * A replayed frame's picture is never shown, so most of it is not prepared either (but the last one's is, runtime_r2_undrawn):
 * the drawing tasks still run (they place the bones the fight reads, eoh_undrawn), but the layers' lists of
 * things to draw are neither filled with models (FUN_00a0d8c0) and particles (FUN_00a3df10) nor drawn (FUN_00a23160;
 * the lists are emptied elsewhere, FUN_00a23260). Moving models and particles is separate and still happens. */
#define EOH_R15 "\x55\x48\x89\xe5\x41\x57"      /* push rbp; mov rbp,rsp; push r15 */
#define EOH_R14 "\x55\x48\x89\xe5\x41\x56"      /* ...; push r14 */
#define EOH_RBX "\x55\x48\x89\xe5\x53"          /* ...; push rbx */
enum { EOH_SOUND_UPDATE=0x100, EOH_DRAW=0x200, EOH_SOUND_RANDOM=0x22881b0, EOH_LAYER_DRAW=0xa23160 };
static const struct { uint32_t at; const char *head; unsigned key; } eoh_sounds[]={
    {0x8d7050,EOH_RBX,EOH_SOUND_UPDATE}, {0xa6a5a0,EOH_R14,EOH_SOUND_UPDATE}, {0xc6d840,"\xb8\x02\x00\x00\x80",EOH_SOUND_UPDATE},
    {0x8d2020,EOH_R15,2}, {0x8d21c0,EOH_R15,2}, {0x8d23b0,EOH_R15,2}, {0x8d2870,EOH_R15,2|4|8}, {0x8d2c50,EOH_R15,2|4|8},  /* play: effects */
    {0x8d3250,EOH_R15,2}, {0x8db180,EOH_R15,1|2|4}, {0x8db330,EOH_R15,1|2|4}, {0x8db950,EOH_RBX,0}, {0x8dba60,EOH_RBX,0},
    {0x8d37a0,EOH_R15,2|4}, {0x8d3980,EOH_R15,2|4|8}, {0x8d3a60,EOH_R15,2|8}, {0x8d3af0,EOH_R15,4},                       /* music, voices */
    {0x8da520,EOH_R15,1},                                                                        /* a fighter's animation starts its sounds */
    {0x8d3470,EOH_R15,2}, {0x8d3140,EOH_R15,0}, {0x8d35b0,EOH_RBX,0}, {0x8d3930,EOH_R15,2|4|8},                          /* move, stop, fade */
    {0x8d38b0,EOH_R14,2}, {0x8d38f0,EOH_R14,2}, {0x8d3e20,EOH_R14,2}, {0x8da350,EOH_R14,0}, {0x8da3d0,EOH_RBX,0},
    {0x8da450,EOH_RBX,0}, {0x8da480,EOH_RBX,0}, {0x8daab0,EOH_R14,0}, {0xa6de80,EOH_R14,2}, {0xa6b030,EOH_RBX,2|4},
    {0xbd3180,EOH_RBX,1}, {0x8d4480,EOH_RBX,2},                                                  /* stop a voice; is it still playing? */
    {EOH_LAYER_DRAW,EOH_R15,EOH_DRAW}, {0xa3df10,EOH_R14,EOH_DRAW}, {0xa0d8c0,EOH_R15,EOH_DRAW},
    {0xa6ddf0,EOH_R15,0}, {0xa6df20,EOH_R15,0}, {0xa6a8a0,EOH_R15,2}, {0xa6ab80,EOH_R15,2},      /* the libraries */
};
enum { EOH_SOUNDS=sizeof(eoh_sounds)/sizeof(*eoh_sounds), EOH_SOUND_SLOT=192, EOH_SOUND_TRAMPOLINE=160 };
typedef struct { __m128 x[8]; uint64_t r[6]; } EohSoundArgs;        /* as the stub saves them */
typedef ABI RuntimeSoundResult (*EohSoundCall)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,
                                               __m128,__m128,__m128,__m128,__m128,__m128,__m128,__m128);
static unsigned char *eoh_sound_stubs;
static _Thread_local int eoh_sound_depth;
static ABI RuntimeSoundResult eoh_sound(uint32_t n, const EohSoundArgs *a) {
    const int update=eoh_sounds[n].key==EOH_SOUND_UPDATE, draw=eoh_sounds[n].key==EOH_DRAW, outer=!eoh_sound_depth;
    RuntimeSoundResult result={0,0};
    if (draw && eoh_undrawn(0)) {
        if (eoh_sounds[n].at==EOH_LAYER_DRAW) *(unsigned char *)(uintptr_t)(a->r[0]+0x1c)|=4;        /* drawn */
        result.value=1;
        return result;
    }
    uint64_t key=0, random=0;
    if (update && runtime_r2_hidden()) return result;
    if (!update && !draw && outer) {
        for (int i=0;i<6;++i) if (eoh_sounds[n].key>>i&1) key=key*0x100000001b3+(uint32_t)a->r[i]+1;
        if (runtime_sound_again(eoh_sounds[n].at,key,&result)) return result;
    }
    if (update) memcpy(&random,image+EOH_SOUND_RANDOM,8);
    if (!draw) ++eoh_sound_depth;
    const EohSoundCall call=(EohSoundCall)(uintptr_t)(eoh_sound_stubs+n*EOH_SOUND_SLOT+EOH_SOUND_TRAMPOLINE);
    result=call(a->r[0],a->r[1],a->r[2],a->r[3],a->r[4],a->r[5],a->x[0],a->x[1],a->x[2],a->x[3],a->x[4],a->x[5],a->x[6],a->x[7]);
    if (!draw) --eoh_sound_depth;
    if (update) memcpy(image+EOH_SOUND_RANDOM,&random,8);
    else if (!draw && outer) runtime_sound_called(eoh_sounds[n].at,key,&result);
    return result;
}
/* eoh_sound(n, the argument registers); rax and xmm0 come back as it returns them. */
static unsigned eoh_sound_stub(unsigned char *s, uint32_t n) {
    static const unsigned char head[]={0x55,0x48,0x89,0xe5,0x48,0x81,0xec,0xb0,0,0,0};       /* push rbp; mov rbp,rsp; sub rsp,0xb0 */
    static const unsigned char save[6][3]={{0x48,0x89,0xbc},{0x48,0x89,0xb4},{0x48,0x89,0x94},{0x48,0x89,0x8c},{0x4c,0x89,0x84},{0x4c,0x89,0x8c}};
    unsigned at=sizeof(head);
    memcpy(s,head,sizeof(head));
    for (uint32_t i=0;i<8;++i) {                                                             /* movaps [rsp+16*i],xmm<i> */
        const uint32_t to=16*i;
        s[at++]=0x0f; s[at++]=0x29; s[at++]=(unsigned char)(0x84|i<<3); s[at++]=0x24; memcpy(s+at,&to,4); at+=4;
    }
    for (uint32_t i=0;i<6;++i) {                                                             /* mov [rsp+0x80+8*i],rdi, rsi, rdx, rcx, r8, r9 */
        const uint32_t to=0x80+8*i;
        memcpy(s+at,save[i],3); at+=3; s[at++]=0x24; memcpy(s+at,&to,4); at+=4;
    }
    s[at++]=0xbf; memcpy(s+at,&n,4); at+=4;                                                  /* mov edi,n */
    s[at++]=0x48; s[at++]=0x89; s[at++]=0xe6;                                                /* mov rsi,rsp */
    eoh_host_thunk(s+at,(const void *)eoh_sound); s[at+11]=0xd0; at+=12;                     /* movabs rax,eoh_sound; call rax */
    s[at++]=0xc9; s[at++]=0xc3;                                                              /* leave; ret */
    return at;
}
static void eoh_sounds_install(uint64_t size) {
    _Static_assert(sizeof(EohSoundArgs)==0xb0,"as the stub lays it out");
    for (int i=0;i<EOH_SOUNDS;++i) if (eoh_sounds[i].at+8>size || memcmp(image+eoh_sounds[i].at,eoh_sounds[i].head,eoh_sounds[i].head[4]==0x41 ? 6 : 5)) {
        printf("R2: replays will repeat sounds (unexpected code at 0x%x)\n",eoh_sounds[i].at);
        return;
    }
    const size_t bytes=(EOH_SOUNDS*EOH_SOUND_SLOT+page_size-1)/page_size*page_size;
    unsigned char *s=eoh_sound_stubs=allocate(bytes);
    for (int i=0;i<EOH_SOUNDS;++i,s+=EOH_SOUND_SLOT) {
        if (eoh_sound_stub(s,(uint32_t)i)>EOH_SOUND_TRAMPOLINE) fail("internal: sound stub layout");
        const unsigned length=eoh_sounds[i].head[4]==0x41 ? 6 : 5;
        unsigned char *t=s+EOH_SOUND_TRAMPOLINE;                                             /* the function's first instructions, then the rest */
        const uint64_t rest=(uint64_t)(uintptr_t)(image+eoh_sounds[i].at+length);
        memcpy(t,eoh_sounds[i].head,length);
        t[length]=0xff; t[length+1]=0x25; memset(t+length+2,0,4); memcpy(t+length+6,&rest,8);   /* jmp [rip+0] */
    }
    protect(eoh_sound_stubs,bytes,1|4);
    for (int i=0;i<EOH_SOUNDS;++i) {
        unsigned char *page=(unsigned char *)((uintptr_t)(image+eoh_sounds[i].at) & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        const int ok=install_jump(eoh_sounds[i].at,eoh_sounds[i].head[4]==0x41 ? 6 : 5,eoh_sound_stubs+i*EOH_SOUND_SLOT);
        protect(page,0x2000,1|4);
        if (!ok) fail("sound stub out of jump range");
    }
    printf("R2: replays do not repeat sounds (%d sound functions watched)\n",(int)EOH_SOUNDS);
}

/* SPARTAN_R0_DRAWS=1 (with SPARTAN_R0): <folder>/draws.txt, one line for each random number the game takes: the fight's
 * frame (-1 outside), the generator, the thread, the value's callers (innermost first, image offsets). Shows what makes two
 * runs of one fight different. "m": the fight's generator (MT, FUN_00af1780); "c": the one for things that may differ between
 * two PCs (FUN_00a6f190, state 0x22881b0, set from the clock when the game starts). */
static FILE *eoh_draws;
static long long (*eoh_draw_frame)(void)=runtime_r0_frame;   /* online (SPARTAN_NET_DRAWS): the fight frame */
static void eoh_draw(char which, const uint64_t *frame) {
    static int threads;
    static _Thread_local int thread;
    if (!thread) thread=__atomic_add_fetch(&threads,1,__ATOMIC_RELAXED);
    char line[256];
    int n=snprintf(line,sizeof(line),"%lld%s %c %d",eoh_draw_frame(),runtime_r2_hidden() ? "h" : "",which,thread);
    for (int depth=0;depth<12;++depth) {
        const uint64_t at=frame[1]-(uint64_t)(uintptr_t)image, up=frame[0];
        if (at>=0x1600000) break;
        n+=snprintf(line+n,sizeof(line)-(size_t)n," %llx",(unsigned long long)at);
        if (up<=(uint64_t)(uintptr_t)frame || up-(uint64_t)(uintptr_t)frame>0x100000 || up&7) break;
        frame=(const uint64_t *)(uintptr_t)up;
    }
    fprintf(eoh_draws,"%s\n",line);
}
static ABI void eoh_draw_fight(const uint64_t *frame) { eoh_draw('m',frame); }
static ABI uint64_t eoh_draw_other(const uint64_t *frame) {
    uint64_t state;
    memcpy(&state,image+EOH_SOUND_RANDOM,8);
    state=state*0x343fd+0x269ec3;
    memcpy(image+EOH_SOUND_RANDOM,&state,8);
    eoh_draw('c',frame);
    return state>>16;
}
static void eoh_draws_install(uint64_t size, const char *path) {
    enum { FIGHT=0xaf1780, OTHER=0xa6f190 };
    static const unsigned char fight[6]={0x41,0xb9,0,0,0,0x80}, other[3]={0x48,0x69,0x05}; /* mov r9d,0x80000000; imul rax,[rip+..],0x343fd */
    if (!path || !*path || eoh_draws) return;
    if (FIGHT+6>size || memcmp(image+FIGHT,fight,6) || memcmp(image+OTHER,other,3)) { puts("R0: random numbers not logged (unexpected code)"); return; }
    eoh_draws=fopen(path,"w");
    if (!eoh_draws) return;
    unsigned char *s=allocate(page_size);
    for (int i=0;i<2;++i) {                                     /* push rbp; mov rbp,rsp; mov rdi,rbp; call the logger; pop rbp */
        unsigned char *t=s+i*64;
        static const unsigned char head[7]={0x55,0x48,0x89,0xe5,0x48,0x89,0xef};
        memcpy(t,head,7);
        eoh_host_thunk(t+7,i ? (const void *)eoh_draw_other : (const void *)eoh_draw_fight);
        t[18]=0xd0; t[19]=0x5d;                                 /* call rax, not jmp */
        if (i) t[20]=0xc3;
        else {
            const uint64_t rest=(uint64_t)(uintptr_t)(image+FIGHT+6);
            memcpy(t+20,fight,6);
            t[26]=0xff; t[27]=0x25; memset(t+28,0,4); memcpy(t+32,&rest,8); /* jmp [rip+0] */
        }
    }
    protect(s,page_size,1|4);
    for (int i=0;i<2;++i) {
        const uint64_t at=i ? OTHER : FIGHT;
        unsigned char *page=(unsigned char *)((uintptr_t)(image+at) & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        const int ok=install_jump(at,i ? 11 : 6,s+i*64);
        protect(page,0x2000,1|4);
        if (!ok) fail("random number log out of jump range");
    }
    printf("R0: random numbers are logged to %s\n",path);
}

#ifdef SPARTAN_ONLINE_BUILD
/* Online fights: wait for the next frame's buttons only.
 * Every player's buttons for a frame are sent `delay` frames ahead (ccNetFreeBattleSync +0x3c, 2 to 18, from the ping), so
 * they have that long to arrive. But the game runs a frame only while ALL of the next `delay` frames are there
 * (FUN_00950450, FUN_00951320: newest complete frame - frame running < delay: wait). That is never so for longer than one
 * frame after a frame ran: the delay covers no distance, and with packets more than a frame under way the fight crawls at
 * 1 / (frames under way) of its speed. The fight only reads the frame running and the one before (FUN_00954b70), so
 * one complete frame ahead is enough. Spectators (FUN_00951570) keep the game's rule.
 * SPARTAN_NET_FULL_WAIT=1: the game's rule. "Online fight:" lines count the frames that had to wait. */
/* SPARTAN_NET_PRINTS=<file>: a fingerprint of every fight frame that runs (again after a replay), to compare the two
 * players' files: the last line of each frame counts. */
static void eoh_net_print(const int32_t *ring) {
    static FILE *prints; static int prints_checked, printed=-1;
    if (!prints_checked) {
        prints_checked=1;
        const char *path=getenv("SPARTAN_NET_PRINTS");
        if (path && *path && (prints=fopen(path,"w"))) printf("Online: fight fingerprints to %s\n",path);
    }
    if (prints && ring[1]!=printed) { printed=ring[1]; runtime_r0_net_print(image,prints,ring[1]); fflush(prints); }
}

/* ---- Online rollback, R4 (SPARTAN_NET_ROLLBACK=1; D:\EoH recomp\rollback-r4-plan.md) ----
 * Frame records (ring, sync+0xf8): [0] newest frame complete for everyone, [1] frame running, [2..5] players not needed,
 * 450 records of 0xc4 bytes from +0x18 (window base +0x158a0, slot +0x158a4). A record: +0 frame, then per player
 * (0x30 each) +4 "have it" (the game writes 1 and only tests != 0), +8 the input (0x15 bytes), +0x1d the stamp (20).
 * When the next frame lacks a player, the input and stamp of the frame before are copied in with "have it" = 2. Real
 * buttons overwrite a record (FUN_00954720) and set 1: if they differ from the guess, runtime_r2 replays from that
 * frame. While a replay runs the game's network step is skipped: only "frame running" moves on. */
enum { NET_SYNC=0x20b0c88, NET_SYNC_SIZE=0x270, NET_RING_SIZE=0x158a8, NET_SEND_SIZE=0x5460, NET_LAST_MOST=20*0x30,
       NET_AHEAD=8, NET_GUESSES=64, NET_INPUT=0x15, NET_INPUT_STAMP=0x29 };
static int net_rollback;
static struct { int32_t frame, asked; int player; unsigned char input[NET_INPUT]; } net_guess[NET_GUESSES];
static int net_guess_count;
static struct { long players, frames, right, wrong, held, asked, lost; } net_rb;
static struct { uint64_t sync, ring, last, send; size_t last_size; unsigned char *copy; } net_kept;

static unsigned char *net_record(const int32_t *ring, int32_t f) {
    const int32_t base=ring[0x5628];
    if (f<base || f>base+0x1c1) return NULL;
    return (unsigned char *)ring+0x18+(size_t)(((f-base)+ring[0x5629])%0x1c2)*0xc4;
}
static int32_t *net_have(unsigned char *record, int p) { return (int32_t *)(record+4+p*0x30); }
/* SPARTAN_NET_INPUTS=<file> (test): for every frame about to run (and every replayed one, "h"), each player's "have it"
 * (1 real, 2 guessed, 0 none) and input bytes from the frame's record, as this PC runs it. The last line for a frame is
 * the one the fight finally ran with, so comparing two PCs names the first frame and player whose buttons differ. */
static FILE *net_inputs_file(void) {
    static FILE *out; static int checked;
    if (!checked) { checked=1; const char *p=getenv("SPARTAN_NET_INPUTS"); if (p && *p) out=fopen(p,"w"); }
    return out;
}
/* Guess bookkeeping in the same file: "G f p" made, "R f p" right, "W f p run=r" wrong (replay asked when f <= run),
 * "X f p" dropped because the record no longer holds frame f, "Q f p" the other PC asked to send frame f again. */
static void net_guess_note(char what, int32_t f, int p, int32_t run, const unsigned char *input) {
    FILE *out=net_inputs_file();
    if (!out) return;
    fprintf(out,"%c %d %d run=%d",what,f,p,run);
    if (input) { fputc(' ',out); for (int i=0;i<NET_INPUT;++i) fprintf(out,"%02x",input[i]); }
    fputc('\n',out); fflush(out);
}
static void eoh_net_inputs(const int32_t *ring, int replayed) {
    static int32_t last=-1;
    FILE *out=net_inputs_file();
    if (!out || (!replayed && ring[1]==last)) return;
    last=ring[1];
    unsigned char *r=net_record(ring,ring[1]);
    fprintf(out,"%d%s",ring[1],replayed ? "h" : "");
    if (!r || *(const int32_t *)r!=ring[1]) { fputs(" none\n",out); fflush(out); return; }
    for (int p=0;p<4;++p) {
        if (ring[2+p]) continue;
        fprintf(out," %d:%d:",p,*net_have(r,p));
        for (int i=0;i<NET_INPUT;++i) fprintf(out,"%02x",r[8+p*0x30+i]);
    }
    fputc('\n',out); fflush(out);
}
/* Lost buttons. The game sends its own buttons for the last "input delay" frames in every step (FUN_00950b30), so at
 * a 1-2 frame delay one lost packet can lose a frame for good. Its own repair is a request: after 6 frames of waiting
 * for the first incomplete frame (FUN_00951320), it puts "frame | 0x80000000" (a 0x18-byte entry) in the send buffer
 * (sync+0x110, length at +0x118) after the step has sent it, so it goes out with the next step; the other PC queues it
 * (FUN_009505d0) and sends its buttons for that frame again (FUN_00950b30, at most 2 per step). With rollback this PC
 * never waits (a guess fills the frame), so the game never asks: the guess stayed until the record was reused 450
 * frames later and the copies differed (rb-run35: every lasting button difference was such a frame, e.g. 4637 on copy
 * A; the fight split one frame later). Now: a guess still waiting while the same player's real buttons for a LATER
 * frame are here means its packet was lost (one link keeps the order), so this PC asks the same way, again every
 * NET_ASK_AGAIN fight frames until the buttons come, at most 2 frames per step. */
enum { NET_LOOK_AHEAD=24, NET_ASK_AGAIN=6, NET_ASK_PER_STEP=2 };
static int eoh_net_ask_again(uint64_t sync, int32_t f) {
    unsigned char *buf=*(unsigned char *const *)(uintptr_t)(sync+0x110);
    int32_t *len=(int32_t *)(uintptr_t)(sync+0x118);
    if (!buf || *len<0 || *len+0x18>NET_SEND_SIZE) return 0;
    const uint32_t word=0x80000000u|(uint32_t)f;
    memset(buf+*len,0,0x18);
    memcpy(buf+*len,&word,4);
    *len+=0x18;
    return 1;
}
static void eoh_net_ask_lost(uint64_t sync, int32_t *ring) {
    int asked=0;
    for (int i=0;i<net_guess_count && asked<NET_ASK_PER_STEP;++i) {
        const int32_t f=net_guess[i].frame; const int p=net_guess[i].player;
        unsigned char *r=net_record(ring,f);
        if (!r || *(const int32_t *)r!=f || *net_have(r,p)!=2) continue;
        if (net_guess[i].asked>=0 && ring[1]-net_guess[i].asked<NET_ASK_AGAIN) continue;
        int later=0;
        for (int32_t g=f+1;g<=f+NET_LOOK_AHEAD && !later;++g) {
            unsigned char *q=net_record(ring,g);
            if (!q || *(const int32_t *)q!=g) break;
            later=*net_have(q,p)==1;
        }
        if (!later || !eoh_net_ask_again(sync,f)) continue;
        net_guess[i].asked=ring[1]; ++asked; ++net_rb.asked;
        net_guess_note('Q',f,p,ring[1],NULL);
    }
}
/* For runtime_r2: the fight frame that last ran, -1 with no online fight running. */
static long long eoh_net_fight_frame(void) {
    const uint64_t sync=*(const uint64_t *)(image+NET_SYNC);
    if (!sync) return -1;
    const int32_t *ring=*(const int32_t *const *)(uintptr_t)(sync+0xf8);
    if (!*(const int32_t *)(uintptr_t)(sync+0x68) || *(const int32_t *)(uintptr_t)(sync+0x11c) || !ring || ring[1]<0) return -1;
    return ring[1];
}
/* The forced-rewind tests (SPARTAN_NET_TEST_REWIND, SPARTAN_NET_TEST_REWIND_THREAD) go back to frames whose buttons were
 * all real, which a real correction never does: there the newest frames they may go back over never count as final. */
static int eoh_net_test_lag(void) {
    static int lag=-1;
    if (lag<0) {
        lag=0;
        const char *e=getenv("SPARTAN_NET_TEST_REWIND");
        if (e && atoi(e)>0) { const char *d=getenv("SPARTAN_NET_TEST_DEPTH"); lag=(d && atoi(d)>0 ? atoi(d) : 3)+2; }
        e=getenv("SPARTAN_NET_TEST_REWIND_THREAD");
        if (e && atoi(e)>0 && lag<3) lag=3;
    }
    return lag;
}
/* For runtime_r2 (threads the game starts wait until their frame is final, runtime_threads_hold): the newest fight frame
 * that ran with every player's real buttons; no correction goes back to it or before. -1 with no online fight. */
static long long eoh_net_final_frame(void) {
    const long long now=eoh_net_fight_frame();
    if (now<0) return -1;
    long long final=now;
    for (int i=0;i<net_guess_count;++i) if (net_guess[i].frame-1<final) final=net_guess[i].frame-1;
    const int lag=eoh_net_test_lag();
    if (lag && now-lag<final) final=now-lag;
    return final;
}
/* For runtime_r2: the network objects do not go back with the fight (received buttons, own frames made and sent). */
static void eoh_net_keep(int after, uint32_t frame) {
    if (!net_kept.copy && !(net_kept.copy=malloc(NET_SYNC_SIZE+NET_RING_SIZE+NET_SEND_SIZE+NET_LAST_MOST))) fail("out of memory");
    unsigned char *c=net_kept.copy;
    if (!after) {
        const uint64_t sync=*(const uint64_t *)(image+NET_SYNC);
        net_kept.sync=sync;
        net_kept.ring=*(const uint64_t *)(uintptr_t)(sync+0xf8);
        net_kept.last=*(const uint64_t *)(uintptr_t)(sync+0x108);
        net_kept.send=*(const uint64_t *)(uintptr_t)(sync+0x110);
        net_kept.last_size=(size_t)(*(const int32_t *)(uintptr_t)(sync+0x3c)+2)*0x30;
        if (net_kept.last_size>NET_LAST_MOST) net_kept.last_size=NET_LAST_MOST;
    }
    struct { uint64_t at; size_t size; } part[4]={{net_kept.sync,NET_SYNC_SIZE},{net_kept.ring,NET_RING_SIZE},
                                                {net_kept.send,NET_SEND_SIZE},{net_kept.last,net_kept.last_size}};
    for (int i=0;i<4;++i) {
        if (part[i].at) {
            if (after) memcpy((void *)(uintptr_t)part[i].at,c,part[i].size);
            else memcpy(c,(const void *)(uintptr_t)part[i].at,part[i].size);
        }
        c+=part[i].size;
    }
    if (after && net_kept.ring) ((int32_t *)(uintptr_t)net_kept.ring)[1]=(int32_t)frame;
}
/* Before the game's network step: take in what arrived, check earlier guesses, guess the next frame if needed. */
static void eoh_net_guess(uint64_t sync, int32_t *ring) {
    enum { RECEIVE=0x9505d0 };
    ((ABI void (*)(uint64_t))(uintptr_t)(image+RECEIVE))(sync);
    int kept=0;
    for (int i=0;i<net_guess_count;++i) {
        unsigned char *r=net_record(ring,net_guess[i].frame);
        const int p=net_guess[i].player;
        if (!r || *(const int32_t *)r!=net_guess[i].frame) {                 /* gone from the window */
            net_guess_note('X',net_guess[i].frame,p,ring[1],r ? r+8+p*0x30 : NULL);
            ++net_rb.lost;
            continue;
        }
        if (*net_have(r,p)==2) { net_guess[kept++]=net_guess[i]; continue; }  /* still a guess */
        if (!memcmp(r+8+p*0x30,net_guess[i].input,NET_INPUT)) { ++net_rb.right; net_guess_note('R',net_guess[i].frame,p,ring[1],NULL); continue; }
        ++net_rb.wrong;
        net_guess_note('W',net_guess[i].frame,p,ring[1],r+8+p*0x30);
        if (net_guess[i].frame<=ring[1]) runtime_r2_play_again((uint32_t)net_guess[i].frame);
    }
    net_guess_count=kept;
    const int32_t f=ring[1]+1;
    if (ring[0]>=f || !runtime_r2_ready()) return;
    if (net_guess_count && f-net_guess[0].frame>=NET_AHEAD) { ++net_rb.held; return; }   /* too far ahead: the game waits */
    unsigned char *r=net_record(ring,f), *before=net_record(ring,f-1);
    if (!r || !before) return;
    int missing=0;
    for (int p=0;p<4;++p) {
        if (ring[2+p] || *net_have(r,p)) continue;
        if (!*net_have(before,p)) return;
        ++missing;
    }
    if (!missing || net_guess_count+missing>NET_GUESSES) return;
    for (int p=0;p<4;++p) {
        if (ring[2+p] || *net_have(r,p)) continue;
        memcpy(r+8+p*0x30,before+8+p*0x30,NET_INPUT_STAMP);
        *net_have(r,p)=2;
        net_guess[net_guess_count].frame=f; net_guess[net_guess_count].player=p; net_guess[net_guess_count].asked=-1;
        memcpy(net_guess[net_guess_count].input,r+8+p*0x30,NET_INPUT);
        net_guess_note('G',f,p,ring[1],r+8+p*0x30);
        ++net_guess_count;
    }
    *(int32_t *)r=f;
    ring[0]=f;
    ++net_rb.frames; net_rb.players+=missing;
}

/* The network step takes random numbers from the fight's generator: the stamp made with this player's own buttons
 * (FUN_007937a0) takes one. A replay skips the step, so it takes them itself. net_taken counts what the steps took and
 * goes back with the fight (runtime_r2_keep), so after a rewind it is the count the save already holds; net_taken_at[f]
 * is the count right after the step that first ran frame f. A replayed frame takes up to that count; the first real
 * step after a replay takes up to the count before the rewind (net_taken_real: steps that waited after the last frame
 * that ran). Counting per frame took a waiting step's numbers twice when the save came after that step (rb-run20:
 * copy B stood still at frame 1461, replayed 1462 from the save made after that and took one number too many). */
enum { NET_MT_INDEX=0x2028f30, NET_MT_N=624, NET_RANDOM=0xa6f180 };
static uint64_t net_taken, net_taken_real, net_taken_at[512]; static int net_replayed;
static unsigned net_mt_index(void) { return *(const uint32_t *)(image+NET_MT_INDEX); }
static void net_take_random(unsigned n) { while (n--) ((ABI uint32_t (*)(void))(uintptr_t)(image+NET_RANDOM))(); }
static void net_take_to(uint64_t total, int32_t frame) {
    if (total<net_taken || total-net_taken>NET_MT_N) {
        static int said;
        if (said++<20) {
            printf("Online: frame %d: the network step's random numbers are out of step (%llu taken, %llu wanted)\n",frame,
                   (unsigned long long)net_taken,(unsigned long long)total);
            fflush(stdout);
        }
        return;
    }
    net_take_random((unsigned)(total-net_taken));
    net_taken=total;
}

/* Keeping both players level (time sync, as GGPO does). Each side measures how early the other's real buttons arrive:
 * newest frame with all real buttons minus the frame about to run (smoothed). If A runs d frames ahead of B, A's is
 * d frames lower and B's d frames higher, so each side sends its own (in the last 4 bytes of its stamp, which nothing
 * reads now that the out-of-sync check is off: magic 0x5a, then the value in 1/16 frames) and the one ahead by more
 * than a frame lets one frame stand still: it undoes the step's advance and sets the wait flag, the game's own
 * waiting. Then it waits COOL frames for the measurements to follow. */
enum { NET_LEVEL_MAGIC=0x5a, NET_LEVEL_COOL=20 };
static struct { double mine, theirs; int started, seen, cool, waits; double lead_sum; int lead_n; } net_level;
static void eoh_net_level(uint64_t sync, int32_t *ring, int32_t frame_before) {
    const int me=*(const int8_t *)(uintptr_t)(sync+0x40);
    int32_t real=ring[1];                         /* newest frame up to which every player's real buttons are here */
    if (net_guess_count) real=net_guess[0].frame-1;
    else for (unsigned char *r;(r=net_record(ring,real+1)) && *(const int32_t *)r==real+1;++real) {
        int all=1;
        for (int p=0;p<4 && all;++p) all=ring[2+p] || *net_have(r,p)==1;
        if (!all || real+1-ring[1]>30) break;
    }
    const double early=(double)(real-ring[1]);
    net_level.mine=net_level.started ? 0.9*net_level.mine+0.1*early : early;
    net_level.started=1;
    unsigned char *own=net_record(ring,*(const int32_t *)(uintptr_t)(sync+0x54));
    if (own && me>=0 && me<4) {
        const int16_t v=(int16_t)(net_level.mine*16);
        const uint32_t word=(uint32_t)NET_LEVEL_MAGIC<<24 | (uint32_t)(eoh_mode_now&0xff)<<16 | (uint16_t)v;
        memcpy(own+me*0x30+0x2d,&word,4);
        if (!eoh_level_on || v!=eoh_level_value || eoh_level_rate!=(unsigned char)eoh_mode_now) {
            eoh_level_on=1; eoh_level_value=v; eoh_level_rate=(unsigned char)eoh_mode_now;
            eoh_mode_hello_send();   /* the same value in the hello, for when the stamp's does not arrive */
        }
    }
    int got_any=0;
    for (int32_t f=real;f>real-8;--f) {           /* the other's newest value: from a record with real buttons */
        unsigned char *r=net_record(ring,f);
        if (!r || *(const int32_t *)r!=f) break;
        int got=0;
        for (int p=0;p<4;++p) {
            if (p==me || ring[2+p] || *net_have(r,p)!=1) continue;
            uint32_t word; memcpy(&word,r+p*0x30+0x2d,4);
            if (word>>24!=NET_LEVEL_MAGIC) continue;
            net_level.theirs=(double)(int16_t)(word&0xffff)/16; net_level.seen=1; got=1;
            const int rate=(int)(word>>16&0xff);   /* their frame rate now (0 from builds before the mixed-FPS rule) */
            static int32_t told=-1;
            if (rate && rate!=eoh_mode_now && told!=ring[1]/600) {
                told=ring[1]/600;
                printf("Online FPS: the other player runs this fight at %d FPS, this copy at %d: the match will not stay in step\n",
                       rate,eoh_mode_now);
            }
        }
        if (got) { got_any=1; break; }
    }
    /* At a 1-frame input delay the game sends a frame's buttons before the value above is written into their stamp,
     * so none arrives (check-desync, 2026-12-14: "0.00 there" all match): then the other's value from its hello. */
    static int told_hello;
    if (!got_any) {
        unsigned char heard[4][24]; int peers=0;
        const int n=spartanportgpu_net_hello_heard(1000,&heard[0][0],24,4,&peers);
        for (int i=0;i<n;++i) {
            if (heard[i][0]!=EOH_HELLO_FORMAT || heard[i][18]!=NET_LEVEL_MAGIC) continue;
            int16_t v; memcpy(&v,heard[i]+20,2);
            net_level.theirs=(double)v/16; net_level.seen=1;
            if (!told_hello) { told_hello=1; printf("Online level: the other player's value comes from its hello (not in its buttons' stamp)\n"); }
            break;
        }
    }
    if (!net_level.seen) return;
    const double lead=(net_level.theirs-net_level.mine)/2;
    net_level.lead_sum+=lead; ++net_level.lead_n;
    /* SPARTAN_NET_TEST_STILL=N (test): this PC also stands still at every N-th fight frame. */
    static int test_still=-1; static int32_t still_done=-1;
    if (test_still<0) { const char *e=getenv("SPARTAN_NET_TEST_STILL"); test_still=e && atoi(e)>0 ? atoi(e) : 0; }
    const int forced=test_still && ring[1]!=frame_before && ring[1]%test_still==0 && ring[1]!=still_done;
    if (forced) still_done=ring[1];
    else {
        if (net_level.cool) { --net_level.cool; return; }
        if (lead<=1.0 || ring[1]==frame_before) return;
    }
    --ring[1];                                    /* this frame stands still: undo the step's advance */
    printf("Online level: frame %d stands still\n",ring[1]);
    --*(int32_t *)(uintptr_t)(sync+0x50);
    *(int32_t *)(uintptr_t)(sync+0x60)=1;
    net_level.cool=NET_LEVEL_COOL; ++net_level.waits;
}

/* SPARTAN_NET_TEST_TROUBLE=desync:S (test): at fight frame S seconds in, this copy's first fighter loses 1% health and
 * the other copy's does not. Called for every frame that runs, replays too, so a replay over that frame does it again. */
static void eoh_net_test_desync(int32_t frame) {
    static int32_t at=-2;
    if (at==-2) { int s=0; const char *e=getenv("SPARTAN_NET_TEST_TROUBLE"); at=e && sscanf(e,"desync:%d",&s)==1 && s>0 ? s : -1; }
    if (at<0 || frame!=at*(eoh_mode_now==60 ? 60 : 30)) return;
    uint64_t root=0, battle=0, manager=0, first=0, unit=0, health=0, word=0;
    memcpy(&root,image+0x2094a60,8);
    if (!root || !eoh_health_read(root+0x28,&battle) || !battle || !eoh_health_read(battle+0xa08,&manager) || !manager ||
        !eoh_health_read(manager+0x50,&first) || !first || !eoh_health_read(first,&unit) || !unit ||
        !eoh_health_read(unit+0x358,&health) || !health || !eoh_health_read(health+0x18,&word)) return;
    float now; const uint32_t bits=(uint32_t)word; memcpy(&now,&bits,4);
    now*=0.99f;
    memcpy((void *)(uintptr_t)(health+0x18),&now,4);
}

/* Live fight check (release checklist item 7, 2026-12-14). Both players compare a fingerprint of the fight
 * (runtime_r0_net_hash: the random generator and the fighters, as roundcmp.py compares SPARTAN_NET_PRINTS) at every
 * NET_CHECK_EVERY-th fight frame, so two games that went apart are stopped, with a notice and a log line, instead of
 * fighting on in two different fights. The fingerprint is taken before frame F runs (where eoh_net_print writes), again
 * by every replay. It is sent once F can no longer change: every player's real buttons up to F are here
 * (eoh_net_final_frame) and NET_CHECK_SETTLE shown frames passed, so a replay asked for by the last correction (it runs
 * at the next main-loop top) has run. It goes in the port's own hello (bytes 5-17, sent every 250 ms beside the game's
 * traffic), not in the game's button stamp: at a 1-frame input delay the game sends a frame's buttons before this code
 * could write into them (check-desync, 2026-12-14: nothing arrived; eoh_net_level's value in the stamp has the same
 * gap). Each copy compares the other's newest final fingerprint once its own is final there too. Only with rollback. */
enum { NET_CHECK_EVERY=30, NET_CHECK_KEEP=16, NET_CHECK_SETTLE=3, NET_CHECK_HEARD=24 };
static struct {
    uint64_t sync;
    struct { int32_t frame; uint64_t hash; } mine[NET_CHECK_KEEP];
    int32_t final_seen, final_seen_at, sent, newest_taken, last_theirs[4];
    long compared;
    int stopped, told_first, most_players;
} net_check;
static void eoh_net_check_reset(uint64_t sync) {
    memset(&net_check,0,sizeof(net_check));
    net_check.sync=sync;
    for (int p=0;p<4;++p) net_check.last_theirs[p]=-1;
    if (eoh_check_frame) { eoh_check_frame=0; eoh_check_hash=0; eoh_mode_hello_send(); }
}
static void eoh_net_check_take(uint64_t sync, const int32_t *ring, int replayed) {
    const int32_t f=ring[1];
    /* a new fight, or a new round (fight frames start again; replays go back at most a few frames) */
    if (sync!=net_check.sync || f+200<net_check.newest_taken) eoh_net_check_reset(sync);
    if (f>net_check.newest_taken) net_check.newest_taken=f;
    if (f<=0 || f%NET_CHECK_EVERY) return;
    const int slot=(f/NET_CHECK_EVERY)%NET_CHECK_KEEP;
    if (!replayed && net_check.mine[slot].frame==f) return;   /* already taken; frames that wait do not change it */
    net_check.mine[slot].frame=f;
    net_check.mine[slot].hash=runtime_r0_net_hash(image);
}
static const uint64_t *eoh_net_check_mine(int32_t f) {
    const int slot=(f/NET_CHECK_EVERY)%NET_CHECK_KEEP;
    return f>0 && net_check.mine[slot].frame==f ? &net_check.mine[slot].hash : NULL;
}
static void eoh_net_check(uint64_t sync, int32_t *ring) {
    if (sync!=net_check.sync) eoh_net_check_reset(sync);
    if (net_check.stopped) return;
    /* A player left a fight of three or more people (quit4c, 2026-12-15). The game marks the slot empty (ring[2+p]) at
     * the same frame on every copy and fights on, but the host's game then took one more random number than the others
     * two frames later, so the fight split and this check stopped it ~7 s later with "a fault in the PC port". Until
     * that is understood the match ends where the player left, with a notice that says so (a two-player fight ends at
     * once by the game itself: "Your opponent left the room."). */
    int present=0;
    for (int p=0;p<4;++p) if (!ring[2+p]) ++present;
    if (present>net_check.most_players) net_check.most_players=present;
    if (net_check.most_players>=3 && present<net_check.most_players) {
        net_check.stopped=1;
        printf("Online check: fight frame %d: a player left this %d-player fight (%d still here); the match is stopped\n",
               ring[1],net_check.most_players,present);
        fflush(stdout);
        eoh_mode_refuse_wait("a player left the fight","A player left","A player left this match, so it ends here.",
                             "The game goes back to the menu in about 10 seconds.");
        return;
    }
    const long long final=eoh_net_final_frame();
    if (final>0) {
        const int32_t cp=(int32_t)(final/NET_CHECK_EVERY)*NET_CHECK_EVERY;
        if (cp>net_check.final_seen) { net_check.final_seen=cp; net_check.final_seen_at=ring[1]; }
    }
    const uint64_t *ready=eoh_net_check_mine(net_check.final_seen);
    if (net_check.final_seen>net_check.sent && ring[1]-net_check.final_seen_at>=NET_CHECK_SETTLE && ready) {
        net_check.sent=net_check.final_seen;
        eoh_check_frame=net_check.sent; eoh_check_hash=*ready;
        eoh_mode_hello_send();
    }
    unsigned char heard[4][NET_CHECK_HEARD];
    int peers=0;
    const int n=spartanportgpu_net_hello_heard(2000,&heard[0][0],NET_CHECK_HEARD,4,&peers);
    for (int p=0;p<n;++p) {
        const unsigned char *w=heard[p];
        if (w[0]!=EOH_HELLO_FORMAT || w[5]!=0xc5) continue;
        int32_t cf; uint64_t theirs; memcpy(&cf,w+6,4); memcpy(&theirs,w+10,8);
        if (cf<=net_check.last_theirs[p] || cf>net_check.sent || cf%NET_CHECK_EVERY) continue;  /* old, or not final here yet */
        const uint64_t *mine=eoh_net_check_mine(cf);
        if (!mine) continue;
        net_check.last_theirs[p]=cf; ++net_check.compared;
        if (*mine==theirs) {
            if (!net_check.told_first) {
                net_check.told_first=1;
                printf("Online check: fight frame %d: the fight's fingerprint matches the other player's (checked every %d frames)\n",
                       cf,NET_CHECK_EVERY);
            }
            continue;
        }
        net_check.stopped=1;
        printf("Online check: fight frame %d differs: this copy %016llx, the other player %016llx: the two games no longer show "
               "the same fight; the match is stopped\n",cf,(unsigned long long)*mine,(unsigned long long)theirs);
        fflush(stdout);
        char why[96]; snprintf(why,sizeof why,"the fight differs from the other player's from fight frame %d on",cf);
        eoh_mode_refuse_wait(why,"Match stopped","The two games no longer show the same fight (a fault in the PC port), so "
                             "this match ends here. Please send the bug report.",
                             "The game goes back to the menu in about 10 seconds.");
        return;
    }
}

/* At 60 FPS, fight work that keeps its 30 FPS pace (computer partners thinking, stage hazards, counters: every
 * user of EOH_PARITY) runs on every second frame by EOH_PARITY, which the LocalCountUp task flips once per main-loop
 * frame. Online, a frame that waits for the other player's buttons (or stands still to stay level) still flips it
 * without running the fight, so the two players' half-rate work drifted onto different fight frames (rb-run13:
 * a random number taken one frame apart at frame 100, fighters different from frame 615, no rollback involved).
 * In an online fight the switch now follows the fight frame number, set at every network step and every replayed
 * frame, so both players and every replay agree. */
static void eoh_net_parity(const int32_t *live) {
    if (!eoh_60fps_active) return;
    const int odd=live[1]&1;
    image[EOH_PARITY]=(unsigned char)odd;
    /* The half-rate tasks with their own switch (eoh_tasks: stage hazards and stage objects, speaking lines,
     * subtitles) flip it on every call, so each PC ran them on the frames its own history since start-up gave:
     * stage hazards one PC's half-frame apart (rb-run14: 8 random numbers 2 frames apart at frame 3667). The stub
     * runs its task when the switch is 1: set it from the fight frame too. */
    for (int i=0;i<eoh_half_counter_count;++i) image[eoh_half_counter[i]]=(unsigned char)!odd;
}
/* SPARTAN_NET_TEST_GAUGE=N (test): at every N-th fight frame both teams' Heart Heat gauges are filled (as the
 * "Full HH gauge" cheat does for team 0), so scripted players can start Dual Heat Attacks. It runs right after the
 * network step (or a replayed frame's stand-in) has moved to the frame, so both PCs and every replay fill it on the
 * same frame. With SPARTAN_NET_TEST_FIGHT=S it stops at fight second S, when health is cut: once a fighter falls, its
 * partner gets Soul Succession and can no longer start a Dual Heat Attack, and with the gauge kept full the
 * scripted player hardly lands anything else (rb-run58: each team's last fighter sat on 1 health for 4 minutes). */
static void eoh_net_test_gauge(int32_t frame) {
    static int every=-1, until=-1;
    if (every<0) { const char *e=getenv("SPARTAN_NET_TEST_GAUGE"); every=e && atoi(e)>0 ? atoi(e) : 0; }
    if (until<0) { const char *e=getenv("SPARTAN_NET_TEST_FIGHT"); until=e && atoi(e)>0 ? atoi(e) : 0; }
    if (!every || frame<=0 || frame%every) return;
    if (until && frame>=until*(eoh_mode_now==60 ? 60 : 30)) return;
    typedef ABI uint64_t (*TeamGet)(uint32_t team);
    uint64_t manager=0, battle=0;
    memcpy(&manager,image+0x2094a60,8);
    if (!manager) return;
    memcpy(&battle,(const void *)(uintptr_t)(manager+0x28),8);
    if (!battle) return;
    for (uint32_t team=0;team<2;++team) {
        const uint64_t t=((TeamGet)(uintptr_t)(image+0x496380))(team);
        uint64_t gauge=0;
        if (!t) continue;
        memcpy(&gauge,(const void *)(uintptr_t)(t+0x68),8);
        if (!gauge) continue;
        float *const value=(float *)(uintptr_t)(gauge+0x18);
        const float max=((const float *)(uintptr_t)(gauge+0x1c))[0];
        if (max>0.0f && max<1e6f && *value>=0.0f && *value<max) *value=max;
    }
}
/* SPARTAN_NET_TEST_FIGHT=S (tests): at fight second S (fight frame S times the frame rate: the same frame on both copies
 * and in replays, like SPARTAN_NET_TEST_GAUGE) every fighter keeps 1% of its health, so the fight ends soon after and a
 * test match takes about a minute instead of six. Health grows back 2 a frame by itself (rb-run57: the cut 720 was back
 * near 24000 after 7 minutes), so from then on it is held at or under the cut value every frame. That value is worked
 * out again from the health at frame S, so a rewind to before S and its replay give the same numbers on both copies.
 * Fighters as in eoh_fighter_cheats (health object +0x358, value +0x18). */
/* SPARTAN_NET_TEST_TROUBLE (tests, on one copy): a bad connection at fight second S of the first fight (roadmap 1c:
 * dropped connections and lagging players must end cleanly or carry on in step, with no hangs or crashes).
 *   drop:S          a pulled cable: from S on nothing goes in or out (spartanportgpu_net_test_cut), for good
 *   stall:S:MS      a lag spike: what this copy sends from S waits MS ms, then goes out in order
 *   slow:S:SECS:MS  a slow PC: for SECS seconds each fight frame of this copy takes MS ms longer
 *   quit:S          a player quits: this copy closes its own window (like the X button), its autopilot says DONE
 *   loss:S:SECS:BAD:GOOD  loss bursts for SECS seconds: nothing in or out for BAD ms, then GOOD ms normal, again and
 *                   again (GOOD 0: one outage of SECS seconds); the packets are lost, not late
 *   unplug:S        only this line: tools/online-test/run.sh then cuts the whole connection, the server link too,
 *                   with clumsy (unplug.ps1)
 *   desync:S        this copy's first fighter loses 1% health at fight second S, on this copy only (eoh_net_test_desync),
 *                   so the two games differ: the live check (eoh_net_check) must notice and end the match
 * Each prints one "Online test: fight frame F at T ms: ..." line (T on the Scene+ clock), for tools/online-test/run.sh
 * --trouble. */
static BOOL CALLBACK eoh_close_own_window(HWND w, LPARAM unused) {
    (void)unused;
    DWORD pid=0; GetWindowThreadProcessId(w,&pid);
    if (pid==GetCurrentProcessId() && w!=GetConsoleWindow() && IsWindowVisible(w) && !GetWindow(w,GW_OWNER))
        PostMessageW(w,WM_CLOSE,0,0);
    return TRUE;
}
static void eoh_net_test_trouble(int32_t frame) {
    static int parsed, kind, at, a, b, c, fired;
    static struct timespec slow_until;
    if (!parsed) {
        parsed=1;
        const char *e=getenv("SPARTAN_NET_TEST_TROUBLE");
        if (e && *e) {
            if (sscanf(e,"drop:%d",&at)==1) kind=1;
            else if (sscanf(e,"stall:%d:%d",&at,&a)==2) kind=2;
            else if (sscanf(e,"slow:%d:%d:%d",&at,&a,&b)==3) kind=3;
            else if (sscanf(e,"quit:%d",&at)==1) kind=4;
            else if (sscanf(e,"loss:%d:%d:%d:%d",&at,&a,&b,&c)==4) kind=5;
            else if (sscanf(e,"unplug:%d",&at)==1) kind=6;
            else if (sscanf(e,"desync:%d",&at)==1) kind=7;
            else printf("Online test: SPARTAN_NET_TEST_TROUBLE=%s not understood (drop:S, stall:S:MS, slow:S:SECS:MS, quit:S, loss:S:SECS:BAD:GOOD, desync:S)\n",e);
        }
    }
    if (!kind) return;
    struct timespec now; clock_gettime(CLOCK_MONOTONIC,&now);
    if (!fired && frame>=at*(eoh_mode_now==60 ? 60 : 30)) {
        fired=1;
        const long long ms=eoh_scene_us()/1000;
        if (kind==1) { spartanportgpu_net_test_cut(1); printf("Online test: fight frame %d at %lld ms: the cable is pulled (nothing in or out from now on)\n",frame,ms); }
        else if (kind==2) { spartanportgpu_net_test_hold(a); printf("Online test: fight frame %d at %lld ms: a %d ms lag spike (what this copy sends waits)\n",frame,ms,a); }
        else if (kind==3) { slow_until=now; slow_until.tv_sec+=a; printf("Online test: fight frame %d at %lld ms: this copy runs %d ms slower per frame for %d s\n",frame,ms,b,a); }
        else if (kind==5) {
            spartanportgpu_net_test_loss(a*1000,b,c);
            printf("Online test: fight frame %d at %lld ms: loss bursts for %d s (nothing in or out for %d ms, then %d ms normal)\n",frame,ms,a,b,c);
        }
        else if (kind==6) printf("Online test: fight frame %d at %lld ms: the internet goes away (run.sh cuts this copy with clumsy)\n",frame,ms);
        else if (kind==7) printf("Online test: fight frame %d at %lld ms: this copy's first fighter lost 1%% health that the other copy's did not (eoh_net_test_desync)\n",frame,ms);
        else {
            printf("Online test: fight frame %d at %lld ms: this player quits (the window closes)\n",frame,ms);
            char text[96]; snprintf(text,sizeof text,"DONE quit: the window closed at fight frame %d",frame);
            pilot_status(text); pilot_over=1; runtime_pad_autopilot(0,NULL);
            EnumWindows(eoh_close_own_window,0);
        }
        fflush(stdout);
    }
    if (kind==3 && fired && (now.tv_sec<slow_until.tv_sec || (now.tv_sec==slow_until.tv_sec && now.tv_nsec<slow_until.tv_nsec))) {
        const struct timespec pause={b/1000,(long)(b%1000)*1000000L};
        nanosleep(&pause,NULL);
    }
}
static void eoh_net_test_fight(int32_t frame) {
    static int at=-1;
    static float cap[16];
    if (at<0) { const char *e=getenv("SPARTAN_NET_TEST_FIGHT"); at=e && atoi(e)>0 ? atoi(e) : 0; }
    const int32_t start=at*(eoh_mode_now==60 ? 60 : 30);
    if (!at || frame<start) return;
    if (frame>start) {          /* held: no growing back */
        uint64_t root=0, battle=0, manager=0, first=0, last=0;
        memcpy(&root,image+0x2094a60,8);
        if (!root || !eoh_health_read(root+0x28,&battle) || !battle || !eoh_health_read(battle+0xa08,&manager) || !manager ||
            !eoh_health_read(manager+0x50,&first) || !eoh_health_read(manager+0x58,&last) || last<first || last-first>8*16)
            return;
        int i=0;
        for (uint64_t u=first; u<last; u+=8, ++i) {
            uint64_t unit=0, health=0, word=0;
            if (!eoh_health_read(u,&unit) || !unit || !eoh_health_read(unit+0x358,&health) || !health ||
                !eoh_health_read(health+0x18,&word)) continue;
            float now; const uint32_t bits=(uint32_t)word; memcpy(&now,&bits,4);
            if (cap[i]>0.0f && now>cap[i]) memcpy((void *)(uintptr_t)(health+0x18),&cap[i],4);
        }
        return;
    }
    uint64_t root=0, battle=0, manager=0, first=0, last=0;
    memcpy(&root,image+0x2094a60,8);
    if (!root || !eoh_health_read(root+0x28,&battle) || !battle || !eoh_health_read(battle+0xa08,&manager) || !manager ||
        !eoh_health_read(manager+0x50,&first) || !eoh_health_read(manager+0x58,&last) || last<first || last-first>8*16)
        return;
    int cut=0, i=0;
    for (uint64_t u=first; u<last; u+=8, ++i) {
        uint64_t unit=0, health=0, word=0;
        cap[i]=0.0f;
        if (!eoh_health_read(u,&unit) || !unit || !eoh_health_read(unit+0x358,&health) || !health ||
            !eoh_health_read(health+0x18,&word)) continue;
        float now; const uint32_t bits=(uint32_t)word; memcpy(&now,&bits,4);
        if (!(now>0.0f && now<1e7f)) continue;
        now*=0.01f;
        cap[i]=now;
        memcpy((void *)(uintptr_t)(health+0x18),&now,4);
        ++cut;
    }
    for (; i<16; ++i) cap[i]=0.0f;
    if (!runtime_r2_hidden()) printf("Online test: fight frame %d: %d fighters cut to 1%% health and held there (SPARTAN_NET_TEST_FIGHT)\n",frame,cut);
}
static ABI void eoh_net_frame(uint64_t sync) {
    enum { FRAME=0x950450, REPORT=300 };
    int32_t *live=*(int32_t *const *)(uintptr_t)(sync+0xf8);
    const int running=*(const int32_t *)(uintptr_t)(sync+0x68) && !*(const int32_t *)(uintptr_t)(sync+0x11c) && live;
    if (net_rollback && running && runtime_r2_hidden()) {     /* a replayed frame: its buttons are all in the records */
        ++live[1];
        eoh_net_parity(live);
        eoh_net_test_gauge(live[1]);
        eoh_net_test_fight(live[1]);
        eoh_net_test_desync(live[1]);
        *(int32_t *)(uintptr_t)(sync+0x60)=0;
        net_take_to(net_taken_at[(uint32_t)live[1]%512],live[1]);
        net_replayed=1;
        eoh_net_print(live);
        eoh_net_check_take(sync,live,1);
        eoh_net_inputs(live,1);
        return;
    }
    if (net_rollback && running && net_replayed) { net_take_to(net_taken_real,live[1]); net_replayed=0; }
    const unsigned index_before=net_mt_index(); const int32_t frame_before=running ? live[1] : 0;
    if (net_rollback && running) eoh_net_guess(sync,live);
    ((ABI void (*)(uint64_t))(uintptr_t)(image+FRAME))(sync);
    if (net_rollback && running) {
        eoh_net_ask_lost(sync,live);
        eoh_net_level(sync,live,frame_before);
        eoh_net_check(sync,live);
        const unsigned index_after=net_mt_index();
        net_taken+=index_after>=index_before ? index_after-index_before : NET_MT_N-index_before+index_after;
        net_taken_real=net_taken;
        if (live[1]!=frame_before) { net_taken_at[(uint32_t)live[1]%512]=net_taken; eoh_net_test_gauge(live[1]); eoh_net_test_fight(live[1]); eoh_net_test_desync(live[1]); eoh_net_test_trouble(live[1]); }
        /* SPARTAN_NET_TEST_REWIND=N (test): every N-th fight frame, go back 1, 2, then 3 frames and replay them. */
        static int test_rewind=-1, test_back;
        if (test_rewind<0) { const char *e=getenv("SPARTAN_NET_TEST_REWIND"); test_rewind=e && atoi(e)>0 ? atoi(e) : 0; }
        if (test_rewind && runtime_r2_ready() && live[1]!=frame_before && live[1]%test_rewind==0) {
            static int depth=-1;   /* SPARTAN_NET_TEST_DEPTH=D: cycle 1..D frames back (default 3) */
            if (depth<0) { const char *e=getenv("SPARTAN_NET_TEST_DEPTH"); depth=e && atoi(e)>0 ? atoi(e) : 3; }
            const int back=1+test_back++%depth;
            printf("Online test: frame %d goes back %d frames%s",live[1],back,"\n");
            runtime_r2_play_again((uint32_t)(live[1]-back+1));
        }
        /* SPARTAN_NET_TEST_REWIND_THREAD=1 (test): the first shown frame after the game started a thread goes back 2
         * frames, to before that thread was born, while it most likely still runs (with SPARTAN_TEST_TROPHY_DELAY the
         * trophy threads surely do): the case of the rb-run68 heap error, on purpose. */
        static int test_thread=-1; static uint64_t threads_seen; static int32_t test_quiet_until=-1;
        if (test_thread<0) { const char *e=getenv("SPARTAN_NET_TEST_REWIND_THREAD"); test_thread=e && atoi(e)>0; threads_seen=runtime_threads_born(); }
        if (test_thread && runtime_r2_ready() && live[1]!=frame_before) {
            const uint64_t born=runtime_threads_born();
            /* After a forced rewind the replay starts the thread again: let that one reach its final frame and run (frames
             * newer than eoh_net_test_lag() never count as final here), else every replay throws it away again. */
            if (born!=threads_seen && live[1]<=test_quiet_until) threads_seen=born;
            if (born!=threads_seen) {
                threads_seen=born;
                test_quiet_until=live[1]+eoh_net_test_lag()+2;
                printf("Online test: frame %d goes back 2 frames: a thread was started (SPARTAN_NET_TEST_REWIND_THREAD)\n",live[1]);
                runtime_r2_play_again((uint32_t)(live[1]-1));
            }
        }
    }
    if (running) eoh_net_parity(live);              /* after eoh_net_level, which may undo the step's advance */
    static struct { uint64_t sync; int ticks, waited, longest, run, least; } s;
    const int32_t *ring=*(const int32_t *const *)(uintptr_t)(sync+0xf8);
    if (!*(const int32_t *)(uintptr_t)(sync+0x68) || *(const int32_t *)(uintptr_t)(sync+0x11c) || !ring) return;   /* not running */
    if (s.sync!=sync) { memset(&s,0,sizeof(s)); s.sync=sync; s.least=1000; }
    eoh_net_print(ring);
    if (net_rollback) eoh_net_check_take(sync,ring,0);
    eoh_net_inputs(ring,0);
    const int waits=*(const int32_t *)(uintptr_t)(sync+0x60)!=0, ahead=ring[0]-ring[1];
    ++s.ticks; s.waited+=waits;
    /* A wait of 30 frames or more in a row (the Connecting box shows after 51 at 30 FPS, 102 at 60) is logged. */
    if (!waits && s.run>=30) { printf("Online fight: frame %d: waited %d frames in a row before it\n",ring[1],s.run); fflush(stdout); }
    s.run=waits ? s.run+1 : 0;
    if (s.run>s.longest) s.longest=s.run;
    if (ahead<s.least) s.least=ahead;
    if (s.ticks<REPORT) return;
    printf("Online fight: frame %d: waited in %d of %d frames (longest %d in a row); delay %d frames, buttons at least %d frames ahead\n",
           ring[1],s.waited,s.ticks,s.longest,*(const int32_t *)(uintptr_t)(sync+0x3c),s.least);
    if (net_rollback) {
        printf("Online rollback: %ld frames guessed (%ld players), %ld guesses right, %ld wrong, %ld frames held back (8 guessed already); "
               "%ld lost frames asked for again, %ld guesses never answered\n",
               net_rb.frames,net_rb.players,net_rb.right,net_rb.wrong,net_rb.held,net_rb.asked,net_rb.lost);
        printf("Online level: buttons arrive %.2f frames early here, %.2f there: %.2f frames ahead on average; %d frames stood still\n",
               net_level.mine,net_level.theirs,net_level.lead_n ? net_level.lead_sum/net_level.lead_n : 0.0,net_level.waits);
        printf("Online check: %ld fingerprints compared so far, newest final here frame %d%s\n",net_check.compared,
               net_check.sent,net_check.stopped ? "; STOPPED: the games differ" :
               net_check.compared ? ", all the same" : " (none heard from the other player yet: an older port?)");
        memset(&net_rb,0,sizeof(net_rb));
        net_level.lead_sum=0; net_level.lead_n=net_level.waits=0;
    }
    fflush(stdout);
    s.ticks=s.waited=s.longest=0; s.least=1000;
}
/* The game's "connection lost" time-outs (roadmap 1c; found with the Ghidra MCP, 2026-12-09): five small checks,
 * each "frames waited >= FPS (FUN_00cb8660: 59.94 / refreshes per frame) * 40.0", so 40 s at 30 and 60 FPS. When it is
 * reached, FUN_00773fc0 and FUN_00773d30 open the lost-connection screen (scene 174 ccSceneNetworkDisconnectDetection,
 * error 14: "Your connection has timed out."); FUN_00772b00, FUN_00773da0 and FUN_00774040 only report it to their
 * callers. Each reads its own 40.0f, read by nothing else (Ghidra cross-references), so the seconds are set by changing
 * those five floats. SPARTAN_NET_TIMEOUTS="a,b,c,d,e" (seconds, in the order below; tests) sets them one by one. */
static void eoh_net_timeouts(uint64_t size) {
    static const struct { uint32_t check, value; } at[5]={
        {0x772b00,0x15d70c0},{0x773d30,0x15d70c8},{0x773da0,0x15d70cc},{0x773fc0,0x15d70d0},{0x774040,0x15d70d4}};
    const char *e=getenv("SPARTAN_NET_TIMEOUTS");
    if (!e || !*e) return;
    float secs[5]; int n=sscanf(e,"%f,%f,%f,%f,%f",&secs[0],&secs[1],&secs[2],&secs[3],&secs[4]);
    for (int i=n<1 ? 0 : n;i<5;++i) secs[i]=40.0f;
    char line[160]=""; size_t used=0;
    for (int i=0;i<5;++i) {
        float was; memcpy(&was,image+at[i].value,4);
        if (at[i].value+4>size || was!=40.0f || secs[i]<1.0f || secs[i]>600.0f) {
            printf("Online: time-out %d not changed (found %g)\n",i,(double)was); continue;
        }
        unsigned char *page=(unsigned char *)((uintptr_t)(image+at[i].value) & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        memcpy(image+at[i].value,&secs[i],4);
        protect(page,0x2000,1|4);
        used+=(size_t)snprintf(line+used,sizeof line-used,"%s%x %.0f s",i ? ", " : "",at[i].check,(double)secs[i]);
    }
    printf("Online: lost-connection time-outs (game default 40 s): %s\n",line);
}
/* The fight's own lost-connection wait: 10 s instead of the game's 40 (roadmap 1c). FUN_00784190, the fight's network
 * monitor, counts the frames it waits for the other player's buttons (DAT_020b0c80; "Connecting..." after 51 frames,
 * 102 at 60 FPS) and asks FUN_00773fc0 (at 0x7842fd) whether to give up: frames >= FPS * 40.0 -> error 14, "Your
 * connection has timed out." (rb-run93: B's cable pulled, the box 16.2 s later with that check set to 16 s, so it is
 * this one). That 40.0 is shared with two other waits (FUN_0066c120, FUN_0066fad0: waits for one message from the other
 * player, which start from a negative grace), so only this call changes: it passes frames * 40 / limit, and the
 * check's other rules (no network, not in a room, the other player gone) stay the game's. GGPO drops a silent player
 * after 5 s; 10 s keeps short Wi-Fi drop-outs alive (rb-run89: a 2 s outage, rb-run88: a 12 s freeze, both carried on
 * identically with the old limit). SPARTAN_NET_FIGHT_TIMEOUT=S (seconds; 40 = the game's own). */
static int eoh_fight_timeout_secs=10;
static ABI int32_t eoh_fight_timeout_check(int32_t frames) {
    enum { CHECK=0x773fc0 };
    int64_t scaled=(int64_t)frames*40/eoh_fight_timeout_secs;
    if (scaled>INT32_MAX) scaled=INT32_MAX;
    return ((ABI int32_t (*)(int32_t))(uintptr_t)(image+CHECK))((int32_t)scaled);
}
static void eoh_net_fight_timeout(uint64_t size) {
    enum { SITE=0x7842fd, CHECK=0x773fc0 };
    const char *e=getenv("SPARTAN_NET_FIGHT_TIMEOUT");
    if (e && *e) eoh_fight_timeout_secs=atoi(e);
    if (eoh_fight_timeout_secs<1 || eoh_fight_timeout_secs>=40) {
        printf("Online: the fight's lost-connection wait is the game's own (40 s)\n");
        return;
    }
    int32_t rel=0;
    if (SITE+5>size || image[SITE]!=0xe8 || (memcpy(&rel,image+SITE+1,4),SITE+5+rel!=CHECK)) {
        puts("Online: the fight's lost-connection wait is the game's own (unexpected code)");
        return;
    }
    unsigned char *s=allocate(page_size);
    eoh_host_thunk(s,(const void *)eoh_fight_timeout_check);
    protect(s,page_size,1|4);
    const int64_t delta=(int64_t)(uintptr_t)s-(int64_t)(uintptr_t)(image+SITE+5);
    if (delta<INT32_MIN || delta>INT32_MAX) fail("fight time-out stub out of call range");
    const int32_t to=(int32_t)delta;
    unsigned char *page=(unsigned char *)((uintptr_t)(image+SITE) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    memcpy(image+SITE+1,&to,4);
    protect(page,0x2000,1|4);
    printf("Online: the fight's lost-connection wait is %d s (the game's own 40 s)\n",eoh_fight_timeout_secs);
}
static void eoh_net_install(uint64_t size) {
    static const struct { uint32_t at; unsigned length; unsigned char was[5], now[5]; } rule[]={
        {0x9504ce,3,{0x3b,0x4b,0x3c},{0x83,0xf9,0x01}},                  /* cmp ecx,[rbx+0x3c]  ->  cmp ecx,1 */
        {0x951343,4,{0x41,0x3b,0x4e,0x3c},{0x83,0xf9,0x01,0x90}},        /* cmp ecx,[r14+0x3c]  ->  cmp ecx,1; nop */
    };
    enum { SITE=0x783ea3 };
    static const unsigned char call[5]={0xe8,0xa8,0xc5,0x1c,0x00};       /* call FUN_00950450 */
    int known=SITE+5<=size && !memcmp(image+SITE,call,5);
    for (int i=0;i<2;++i) known=known && rule[i].at+5<=size && !memcmp(image+rule[i].at,rule[i].was,rule[i].length);
    if (!known) { puts("Online: the fight's waiting rule is the game's own (unexpected code)"); return; }
    const char *full=getenv("SPARTAN_NET_FULL_WAIT");
    const int own=full && !strcmp(full,"1");
    for (int i=0;i<2 && !own;++i) {
        unsigned char *page=(unsigned char *)((uintptr_t)(image+rule[i].at) & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        memcpy(image+rule[i].at,rule[i].now,rule[i].length);
        protect(page,0x2000,1|4);
    }
    unsigned char *s=allocate(page_size);
    eoh_host_thunk(s,(const void *)eoh_net_frame);
    protect(s,page_size,1|4);
    const int64_t delta=(int64_t)(uintptr_t)s-(int64_t)(uintptr_t)(image+SITE+5);
    if (delta<INT32_MIN || delta>INT32_MAX) fail("online stub out of call range");
    const int32_t relative=(int32_t)delta;
    unsigned char *page=(unsigned char *)((uintptr_t)(image+SITE) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    memcpy(image+SITE+1,&relative,4);
    protect(page,0x2000,1|4);
    puts(own ? "Online: fights wait for the whole delay, as the game does (SPARTAN_NET_FULL_WAIT=1)"
             : "Online: fights wait for the next frame's buttons only");
    /* SPARTAN_NET_DRAWS=<file>: every random number the game takes, with the fight frame ("h": a replayed frame),
     * the generator, the thread and the callers, to find what makes the two players' fights differ. */
    const char *draws=getenv("SPARTAN_NET_DRAWS");
    if (draws && *draws) { eoh_draw_frame=eoh_net_fight_frame; eoh_draws_install(size,draws); }
    eoh_reserve_fight_frame=eoh_net_fight_frame;
    /* 60 FPS: the "Connecting..." box (FUN_00784190) shows after 51 frames in a row of waiting for the other player
     * (cmpl $0x33 at 0x7843ad): 1.7 s at 30 FPS but 0.85 s at 60, so waits that never showed it at 30 FPS did at 60
     * (owner, 2026-12-07: in every 60 FPS run). 102 frames keeps the 1.7 s. The disconnect after 40 s of waiting
     * (FUN_00773fc0: 40 x the frame rate from the frame object 0x22af8a0) already counts real seconds. */
    if (eoh_60fps_active) {
        enum { BOX=0x7843ad };
        static const unsigned char box_was[3]={0x83,0x3b,0x33};
        if (BOX+3<=size && !memcmp(image+BOX,box_was,3)) {
            unsigned char *pg=(unsigned char *)((uintptr_t)(image+BOX) & ~(uintptr_t)0xfff);
            protect(pg,0x2000,1|2|4);
            image[BOX+2]=0x66;
            protect(pg,0x2000,1|4);
            static const unsigned char box_30=0x33, box_60=0x66;
            eoh_mode_add(BOX+2,1,&box_30,&box_60);
            puts("Online: at 60 FPS the Connecting box waits 102 frames (1.7 s, as at 30 FPS)");
        } else puts("Online: 60 FPS Connecting box not adjusted (unexpected code)");
    }
    const char *rb=getenv("SPARTAN_NET_ROLLBACK");
    if (own || !rb || strcmp(rb,"1")) return;
    /* Rollback: a shorter delay, and the game's out-of-sync check off (its stamps are made from guessed states;
     * SPARTAN_NET_PRINTS checks instead).
     * The game picks the delay from the room's ping (round trip, ms) in two places (constructor and update):
     * delay = clamp(1.5 * ping / frame_ms, 2..18), so buttons arrive about a round trip early and rollback has
     * nothing to do. Ours: the one-way time plus a 10 ms margin, rounded up to whole frames:
     * delay = clamp((ping/2 + 42) / frame_ms, 1..18); 42 = 10 ms margin + 32 to round up at 30 FPS (33 ms frames;
     * at 60 FPS the margin is 26 ms). Only the "1.5 * ping" part and the lower limit (2 -> 1: with a ping under
     * ~48 ms the buttons arrive in time with one frame, rb-run9) are replaced; division and the upper limit stay
     * the game's, and both sides use the same ping, as in the game's own rule.
     * SPARTAN_NET_DELAY=N fixes the delay instead: both branches (under the lower limit and above it) set N.
     * At 60 FPS the game's frame-rate byte stays 30 (eoh_frame_interval), so frame_ms stays 33 while a fight frame
     * lasts 16.7 ms: the numerator is doubled instead, ping + 50 = 2 * (ping/2 + 25), 25 = 10 ms margin + 15 to
     * round up to whole 16.7 ms frames. */
    const char *d=getenv("SPARTAN_NET_DELAY");
    const int fixed=d && atoi(d)>=1 && atoi(d)<=18 ? atoi(d) : 0;
    enum { MARGIN=42, MARGIN_60=50 };
    static const uint32_t delay_at[2]={0x94f796,0x94f851};
    static const unsigned char delay_was[8]={0xb9,0x12,0,0,0,0x0f,0x4e,0xc8};
    const unsigned char delay_now[8]={0xb9,(unsigned char)fixed,0,0,0,0x0f,0x1f,0x00};    /* mov ecx,N; nop */
    static const uint32_t floor_at[2]={0x94f789,0x94f844};
    static const unsigned char floor_was[8]={0xb9,0x02,0,0,0,0x83,0xf8,0x02};             /* mov ecx,2; cmp eax,2 */
    const unsigned char floor_now[8]={0xb9,(unsigned char)(fixed ? fixed : 1),0,0,0,0x83,0xf8,0x01};
    static const uint32_t ping_at[2]={0x94f756,0x94f810};
    static const unsigned ping_length[2]={11,12};
    static const unsigned char ping_was[2][12]={
        {0x89,0xc8,0xc1,0xe8,0x1f,0x01,0xc8,0xd1,0xf8,0x01,0xc8},          /* eax = ecx + ecx/2 */
        {0x89,0xf0,0xc1,0xe8,0x1f,0x01,0xf0,0xd1,0xf8,0x8d,0x04,0x30}};    /* eax = esi + esi/2 */
    static const unsigned char ping_30[2][12]={
        {0x89,0xc8,0xd1,0xf8,0x05,MARGIN,0,0,0,0x66,0x90},                 /* eax = (ecx >> 1) + 42; nop */
        {0x89,0xf0,0xd1,0xf8,0x05,MARGIN,0,0,0,0x0f,0x1f,0x00}};           /* eax = (esi >> 1) + 42; nop */
    static const unsigned char ping_60[2][12]={
        {0x89,0xc8,0x05,MARGIN_60,0,0,0,0x0f,0x1f,0x40,0x00},              /* eax = ecx + 50; nop */
        {0x89,0xf0,0x05,MARGIN_60,0,0,0,0x0f,0x1f,0x44,0x00,0x00}};        /* eax = esi + 50; nop */
    const unsigned char (*ping_now)[12]=eoh_60fps_active ? ping_60 : ping_30;
    enum { CHECK=0x950abd };
    static const unsigned char check_was[2]={0x75,0x34}, check_now[2]={0x66,0x90};       /* jne -> 2-byte nop */
    int fits=CHECK+2<=size && !memcmp(image+CHECK,check_was,2);
    for (int i=0;i<2;++i) fits=fits && delay_at[i]+8<=size && !memcmp(image+delay_at[i],delay_was,8)
                                     && ping_at[i]+12<=size && !memcmp(image+ping_at[i],ping_was[i],ping_length[i])
                                     && floor_at[i]+8<=size && !memcmp(image+floor_at[i],floor_was,8);
    if (!fits) { puts("Online: rollback off (unexpected code)"); return; }
    for (int i=0;i<3;++i) {
        const uint32_t at=i<2 ? (fixed ? delay_at[i] : ping_at[i]) : CHECK;
        unsigned char *pg=(unsigned char *)((uintptr_t)(image+at) & ~(uintptr_t)0xfff);
        protect(pg,0x2000,1|2|4);
        if (i==2) memcpy(image+at,check_now,2);
        else if (fixed) memcpy(image+at,delay_now,8);
        else memcpy(image+at,ping_now[i],ping_length[i]);
        if (i<2) memcpy(image+floor_at[i],floor_now,8);                                  /* same page range */
        protect(pg,0x2000,1|4);
        if (i<2 && !fixed && eoh_60fps_active) eoh_mode_add(ping_at[i],ping_length[i],ping_30[i],ping_60[i]);
    }
    eoh_frame_top_install(size); eoh_cri_memory_install(size); eoh_sounds_install(size); eoh_routes_install(size);
    eoh_net_timeouts(size); eoh_net_fight_timeout(size);
    if (gpu_enabled) { runtime_r2_rings=spartanportgpu_rewind_rings; runtime_r2_hide=spartanportgpu_hide_frames; }
    runtime_r2_online_init(image,eoh_net_fight_frame,eoh_net_keep);
    runtime_r2_online_final(eoh_net_final_frame);
    eoh_rewind_keeps();
    runtime_r2_keep("network step random numbers",&net_taken,sizeof(net_taken));
    net_rollback=1;
    if (fixed) printf("Online: rollback on, input delay %d frames (fixed), up to %d frames guessed\n",fixed,NET_AHEAD);
    else printf("Online: rollback on, input delay from the ping (one way + 10 ms, 1 to 18 frames of %s ms), up to %d frames guessed\n",
                eoh_60fps_active ? "16.7" : "33",NET_AHEAD);
}
#endif


/* Discord status (Options > General "Discord status", ini eoh_discord, on by default; src/eoh_discord.c).
 * What the player is doing comes from the game's running scenes (the scene table at 0x2045760 names all
 * 194; ccSceneAdv* / ccSceneAdventure* = Story Mode, ccSceneNetwork* = online, ccSceneBattle* outside the
 * story = Free Battle). Scenes nest (roots stay alive), so the most specific match wins. Needs the
 * application ID of a Discord application with a "logo" picture: EOH_DISCORD_APP_ID, or
 * SPARTAN_DISCORD_APP_ID for tests; without one nothing runs. */
#define EOH_DISCORD_APP_ID "1579326368896917738"
static int eoh_presence_on;
static int eoh_scene_running(const char *prefix) {
    const size_t n=strlen(prefix);
    for (int i=0;i<64;++i) if (eoh_scenes[i].scene && !strncmp(eoh_scenes[i].name,prefix,n)) return 1;
    return 0;
}
#ifdef SPARTAN_ONLINE_BUILD
/* Received invitations (release checklist item 10), once a frame from eoh_frame_top, just before the game reads its
 * system events. The Accept/Decline box comes up only at the online menu (ccSceneNetworkMenu, also a room's lobby)
 * with no match, fighter select or check running: there accepting is proven (the game leaves its menu through
 * ccSceneNetworkDisconnectDetection, reason 4 "networkmode_Menu_Accept_Invitation", then joins the inviter's room by
 * itself; inv6, 2026-12-15). Never in a fight, a cutscene or a load: elsewhere a notice says who invited the player
 * and where to answer, and the invitation waits (15 minutes at most, spartanport_net_invite.cpp). Circle / Esc
 * declines. SPARTAN_NET_TEST_ACCEPT_INVITES=1 (or =decline): the box answers itself 6 s after it opens (tests; long
 * enough for run.sh's screen picture, which comes 1-2 s after it is asked for). */
/* Where the player is, for an invitation: 1 at the online menu (the box can come up), 0 about to be there or the
 * port's own menu is open (wait quietly), 2 in an online match or fighter select, 3 anywhere else. */
/* 1 when every running scene is one of the given ones (and at least one runs). */
static int eoh_scenes_only(const char *const *names, size_t count) {
    int any=0;
    for (int i=0;i<64;++i) {
        if (!eoh_scenes[i].scene) continue;
        int listed=0;
        for (size_t k=0;k<count && !listed;++k) listed=!strcmp(eoh_scenes[i].name,names[k]);
        if (!listed) return 0;
        any=1;
    }
    return any;
}
static int eoh_invite_where(void) {
    /* The main menu alone (no mode open over it): the game's own invitation task (FUN_00775eb0, made once at start-up
     * by FUN_008dc2f0) is meant to take the player from there into network mode and the room (test: inv9). */
    /* ccSceneBootRoot stays open from start-up (inv9: left out here, the box never opened on the main menu) */
    static const char *const main_menu[]={"SceneRoot","ccSceneGameRoot","ccSceneBootRoot","ccSceneModeSelect"};
    if (eoh_scenes_only(main_menu,sizeof main_menu/sizeof *main_menu))
        return spartanportgpu_overlay_captures_input() ? 0 : 1;
    static const char *const fight[]={"ccSceneNetworkPlayerBattle","ccSceneNetworkBattleSelect",
        "ccSceneNetworkBattleBase","ccSceneNetworkRank","ccSceneBattle","ccSceneMassBattle","ccSceneDemo"};
    static const char *const passing[]={"ccSceneNetworkDisconnect","ccSceneNetworkBattleRecordSync","ccSceneNetCheck",
        "ccSceneNetOnline","ccSceneNetTss","ccSceneOnlineDataCheck"};
    const int online=eoh_scene_running("ccSceneNetwork");
    for (size_t i=0;i<sizeof fight/sizeof *fight;++i) if (eoh_scene_running(fight[i])) return online ? 2 : 3;
    if (!online) return 3;
    if (!eoh_scene_running("ccSceneNetworkMenu") || spartanportgpu_overlay_captures_input()) return 0;
    for (size_t i=0;i<sizeof passing/sizeof *passing;++i) if (eoh_scene_running(passing[i])) return 0;
    return 1;
}
static void eoh_invite_frame(void) {
    static long long next_look, answer_at;
    static int open, test=-1;
    static char from[24], id[96], noticed[96];
    if (test<0) {
        const char *e=getenv("SPARTAN_NET_TEST_ACCEPT_INVITES");
        test=!e ? 0 : !strcmp(e,"1") ? 1 : !strcmp(e,"decline") ? 2 : 0;
    }
    const long long now=eoh_scene_us()/1000;
    /* SPARTAN_NET_TEST_FRIEND=NAME (tests): sends NAME a friend request once signed in, as Game > Friends would; two
     * copies that ask each other become friends (the server then reports "friend new" to both). */
    static long long friend_at;
    static const char *friend_to;
    static int friend_read;
    if (!friend_read) { friend_read=1; friend_to=getenv("SPARTAN_NET_TEST_FRIEND"); friend_at=now+5000; }
    if (friend_to && *friend_to && now>=friend_at) {
        if (spartanportnet_friend_request(friend_to)) {
            printf("Online: test friend request to %s (SPARTAN_NET_TEST_FRIEND)\n",friend_to);
            fflush(stdout);
            friend_to=0;
        } else friend_at=now+2000;   /* not signed in yet: again in 2 s */
    }
    if (open) {
        if (test && answer_at && now>=answer_at) {
            answer_at=0;
            printf("Online: the test answers the invitation box: %s (SPARTAN_NET_TEST_ACCEPT_INVITES)\n",test==1 ? "Join" : "Decline");
            spartanportgpu_choice_answer(test==1 ? 0 : 1);
        }
        const int c=spartanportgpu_choice_poll();
        if (c==-1) return;
        open=0;
        printf("Online: %s's invitation answered in the box: %s\n",from,c==0 ? "Join" : "Decline");
        fflush(stdout);
        spartanportnet_invite_answer(id,c==0);
        if (c==0) {
            char title[64];
            snprintf(title,sizeof title,"Joining %s's room",from);
            spartanportgpu_notice_for("ONLINE",title,"The game leaves this menu and takes you there.",6);
        }
        return;
    }
    if (now<next_look) return;
    next_look=now+250;
    if (!spartanportnet_invite_arrived(from,sizeof from,id,sizeof id)) return;
    const int where=eoh_invite_where();
    if (where==1) {
        char title[96], join[128], decline[64];
        snprintf(title,sizeof title,"%s invites you to their room",from);
        snprintf(join,sizeof join,"Join\nYou leave this menu and go to %s's room.",from);
        snprintf(decline,sizeof decline,"%s","Decline\nYou stay where you are.");
        const char *items[2]={join,decline};
        if (spartanportgpu_choice_begin(title,items,0,2,0)) {
            open=1;
            answer_at=test ? now+6000 : 0;
            snprintf(noticed,sizeof noticed,"%s",id);
            printf("Online: invitation from %s shown (Join / Decline box)\n",from);
            fflush(stdout);
        }
        return;
    }
    if (where>=2 && strcmp(noticed,id)) {   /* once per invitation: who, and where to answer */
        snprintf(noticed,sizeof noticed,"%s",id);
        char title[64];
        snprintf(title,sizeof title,"%s invited you",from);
        spartanportgpu_notice_for("ONLINE",title,where==2 ?
                                  "You can answer once you leave this room. The invitation stays open for 15 minutes." :
                                  "To answer, go back to the main menu or open Network. The invitation stays open for 15 minutes.",15);
        printf("Online: invitation from %s waits for the online menu (notice shown)\n",from);
        fflush(stdout);
    }
}
#endif
static void eoh_presence_refresh(void) {
    if (!eoh_presence_on) return;
    const char *details="Starting up", *state="";
    const int fight=eoh_scene_running("ccSceneBattleMain") || eoh_scene_running("ccSceneBattleRound") ||
                    eoh_scene_running("ccSceneBattlePause") || eoh_scene_running("ccSceneMassBattleMain") ||
                    eoh_scene_running("ccSceneMassBattleRound");
    const int cutscene=eoh_scene_running("ccSceneDemo") || eoh_scene_running("ccSceneGalleryDemoViewer") ||
                       eoh_scene_running("ccSceneAdvDemoRoot") || eoh_scene_running("ccSceneOpeningMovie");
    if (eoh_scene_running("ccSceneNetworkPlayerBattle") || eoh_scene_running("ccSceneNetworkMenu") ||
        eoh_scene_running("ccSceneNetworkRankBattle") || eoh_scene_running("ccSceneNetworkBattleSelect")) {
        details="Online";
        state=eoh_scene_running("ccSceneNetworkPlayerBattleMain") || eoh_scene_running("ccSceneNetworkPlayerBattleRound") ?
              "In a match" : eoh_scene_running("ccSceneNetworkBattleSelect") ? "Choosing fighters" : "In the lobby";
    } else if (eoh_scene_running("ccSceneAdv") || eoh_scene_running("ccSceneAdventure") || eoh_scene_running("ccScenePoker")) {
        details="Story Mode";
        state=cutscene ? "Watching a cutscene" :
              eoh_scene_running("ccScenePoker") ? "Playing poker" :
              fight || eoh_scene_running("ccSceneAdvStandPhmMain") ? "Fighting" :
              eoh_scene_running("ccSceneAdvFreeWalk") ? "Exploring" :
              eoh_scene_running("ccSceneAdvSkillTree") ? "Skill tree" :
              eoh_scene_running("ccSceneAdventureMission") || eoh_scene_running("ccSceneAdvBattlePrepare") ? "Getting ready for a fight" :
              "Choosing a chapter";
    } else if (eoh_scene_running("ccSceneGallery") || eoh_scene_running("ccSceneStaffRoll")) {
        details="Gallery";
        state=cutscene ? "Watching a cutscene" : eoh_scene_running("ccSceneStaffRoll") ? "Watching the credits" :
              eoh_scene_running("ccSceneGalleryModelViewer") ? "Model viewer" :
              eoh_scene_running("ccSceneGalleryArtViewer") ? "Looking at art" :
              eoh_scene_running("ccSceneGallerySoundTest") || eoh_scene_running("ccSceneGalleryBgmList") ||
              eoh_scene_running("ccSceneGalleryVoiceList") ? "Sound test" : "";
    } else if (eoh_scene_running("ccSceneDLCMission")) {
        details="Missions"; state=fight ? "Fighting" : "";
    } else if (eoh_scene_running("ccSceneFreeBattle") || eoh_scene_running("ccSceneBattle") || eoh_scene_running("ccSceneMassBattle")) {
        static char with_stage[128];
        if (fight && eoh_presence_stage[0]) {
            snprintf(with_stage,sizeof with_stage,"Free Battle: %s",eoh_presence_stage);
            details=with_stage;
        } else details="Free Battle";
        state=fight ? (eoh_presence_fighters[0] ? eoh_presence_fighters : "Fighting") : eoh_scene_running("ccSceneBattleSelect") || eoh_scene_running("ccSceneBattleCharaPreview") ?
              "Choosing fighters" : eoh_scene_running("ccSceneBattleLoading") ? "Loading" : "";
    } else if (eoh_scene_running("ccSceneShop")) details="Shop";
    else if (eoh_scene_running("ccSceneCustomize")) details="Customizing";
    else if (eoh_scene_running("ccSceneDictionary")) details="Reading the dictionary";
    else if (eoh_scene_running("ccSceneOption")) details="Options";
    else if (eoh_scene_running("ccSceneModeTutorial") || eoh_scene_running("ccSceneForceModeTutorial")) details="Tutorial";
    else if (eoh_scene_running("ccSceneModeSelect")) details="Main menu";
    else if (eoh_scene_running("ccSceneTitle")) details="Title screen";
    eoh_discord_set(1,details,state);
}
static void eoh_presence_start(void) {
    const char *id=getenv("SPARTAN_DISCORD_APP_ID");
    if (!id || !*id) id=EOH_DISCORD_APP_ID;
    const char *off=getenv("SPARTAN_EOH_DISCORD");
    if (!*id || (off && !strcmp(off,"0") && !gpu_enabled)) {
        puts("Runtime: Discord status off (no application ID)");
        return;
    }
    static const volatile unsigned char always_on=1;
    eoh_discord_switch(gpu_enabled ? spartanportgpu_eoh_discord_flag() : &always_on);
    eoh_discord_start(id,getenv("SPARTAN_DISCORD_PIPE"));
    eoh_presence_on=1;
    printf("Runtime: Discord status ready (Options > General; now %s)\n",
           !gpu_enabled || *spartanportgpu_eoh_discord_flag() ? "on" : "off");
    eoh_presence_refresh();
}
static void eoh_scene_log_install(uint64_t size) {
    const char *e=getenv("SPARTAN_EOH_SCENE_LOG");
    eoh_scene_print=e && !strcmp(e,"1");
    const int r0=runtime_r0_init(image); /* SPARTAN_R0: needs the scene hook for round starts */
    runtime_r1_init(image,size);
    if (r0) {
        const char *on=getenv("SPARTAN_R0_DRAWS"), *dir=getenv("SPARTAN_R0");
        char path[600];
        if (on && !strcmp(on,"1") && dir) { snprintf(path,sizeof(path),"%s/draws.txt",dir); eoh_draws_install(size,path); }
    }
    const char *r2=getenv("SPARTAN_R2");
    if (r0 && r2 && (!strcmp(r2,"1") || !strcmp(r2,"2"))) {
        eoh_frame_top_install(size); eoh_cri_memory_install(size); eoh_rewind_keeps();
        if (r2[0]=='2') { eoh_sounds_install(size); eoh_routes_install(size); }
        if (gpu_enabled) { runtime_r2_rings=spartanportgpu_rewind_rings; runtime_r2_hide=spartanportgpu_hide_frames; }
    }
    /* With the menu (gpu_enabled) always: the cheats need to know when a fight runs (eoh_battle_now). */
    if (!eoh_scene_print && !eoh_ui_gate_on && !eoh_fps_profile && !eoh_demo_log && !eoh_presence_on && !gpu_enabled && !r0) return;
    enum { BEGIN=0x96b6b0, END=0x96b580 };
    static const unsigned char begin_entry[7]={0x55,0x48,0x89,0xe5,0x41,0x56,0x53};   /* push rbp; mov rbp,rsp; push r14; push rbx */
    static const unsigned char end_entry[6]={0x55,0x48,0x89,0xe5,0x41,0x57};          /* push rbp; mov rbp,rsp; push r15 */
    if (BEGIN+7>size || END+6>size || memcmp(image+BEGIN,begin_entry,7) || memcmp(image+END,end_entry,6)) {
        puts("Runtime: scene log unavailable (unexpected code)");
        eoh_battle_now=1; /* no fight detection: the pad gate keeps everything on every frame */
        return;
    }
    eoh_scene_us();
    unsigned char *s=allocate(page_size);
    unsigned k=0;
    /* begin: rdi the scene, rsi the name; rsp is 16-byte aligned after two pushes and sub 8. */
    {
        const uint64_t host=(uint64_t)(uintptr_t)eoh_scene_begin, back=(uint64_t)(uintptr_t)(image+BEGIN+7);
        s[k++]=0x57; s[k++]=0x56;                                      /* push rdi; push rsi */
        s[k++]=0x48; s[k++]=0x83; s[k++]=0xec; s[k++]=0x08;            /* sub rsp,8 */
        s[k++]=0x48; s[k++]=0xb8; memcpy(s+k,&host,8); k+=8;           /* mov rax,host */
        s[k++]=0xff; s[k++]=0xd0;                                      /* call rax */
        s[k++]=0x48; s[k++]=0x83; s[k++]=0xc4; s[k++]=0x08;            /* add rsp,8 */
        s[k++]=0x5e; s[k++]=0x5f;                                      /* pop rsi; pop rdi */
        memcpy(s+k,begin_entry,7); k+=7;
        s[k++]=0xff; s[k++]=0x25; memset(s+k,0,4); k+=4; memcpy(s+k,&back,8); k+=8;   /* jmp [rip+0] */
    }
    unsigned char *e2=s+128;
    k=0;
    {
        const uint64_t host=(uint64_t)(uintptr_t)eoh_scene_end, back=(uint64_t)(uintptr_t)(image+END+6);
        e2[k++]=0x57;                                                  /* push rdi (16-byte aligned) */
        e2[k++]=0x48; e2[k++]=0xb8; memcpy(e2+k,&host,8); k+=8;        /* mov rax,host */
        e2[k++]=0xff; e2[k++]=0xd0;                                    /* call rax */
        e2[k++]=0x5f;                                                  /* pop rdi */
        memcpy(e2+k,end_entry,6); k+=6;
        e2[k++]=0xff; e2[k++]=0x25; memset(e2+k,0,4); k+=4; memcpy(e2+k,&back,8); k+=8;   /* jmp [rip+0] */
    }
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+BEGIN) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    int ok=install_jump(BEGIN,7,s);
    protect(page,0x2000,1|4);
    page=(unsigned char *)((uintptr_t)(image+END) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    ok=ok && install_jump(END,6,e2);
    protect(page,0x2000,1|4);
    if (!ok) fail("scene log stub out of jump range");
    if (eoh_scene_print) puts("Runtime: scene log on (SPARTAN_EOH_SCENE_LOG=1)");
    if (eoh_ui_gate_on) puts("Runtime: menus and cutscenes follow the pad frame gate (every frame in fights)");
}

/* SPARTAN_EOH_TRACE=1: a timeline to compare a 30 FPS and a 60 FPS run event by event
 * (tools/eoh-drive/trace_compare.py), so menu and story timings are checked against the original
 * pace by measurement instead of by eye. One "T:" line per event, with ms on the scene log's clock
 * (eoh_scene_us) and the game frame (pad reads, one per frame):
 *   T: <ms> <frame> pad <buttons>                 the buttons the game reads, when they change
 *   T: <ms> <frame> sm <object> <owner vt> <old> <new>
 *        every state change of the shared state machine FUN_00e61120 (253 users: menu windows,
 *        story scenes, fight intros...). The change is hooked at 0xe61186 (current state <- the
 *        requested one); the owner's vtable is read 0x70 before the machine, where windows keep it
 *        (0 when that does not look like one).
 *   T: <ms> <frame> w<i> <value>                  SPARTAN_EOH_TRACE_WATCH values (SPARTAN_WATCH syntax,
 *        "a>b>c" follows pointers) when they change, read once per game frame. Default: the menu
 *        button reader's repeat and pressed masks ([0x2237a40]+0x1f8: +0x1c, +0x24) and the menu
 *        guide's voice handle, busy flag, state and frame count ([[0x2237198]+0x25c0]+0x50: +0x88,
 *        +0x19c, +0x190, +0x15c). */
static unsigned long long eoh_trace_frame;
static int eoh_trace_on;
static void eoh_pad_frame(uint32_t buttons); /* runtime_pad_trace_hook: the trace and the cheats */
static uint64_t eoh_trace_watch[12][6];
static int eoh_trace_depth[12], eoh_trace_count;
static int64_t eoh_trace_last[12];
static int eoh_trace_value(int i, uint32_t *v) {
    uint64_t at=(uint64_t)(uintptr_t)image+eoh_trace_watch[i][0];
    for (int level=1;level<eoh_trace_depth[i];++level) {
        uint64_t p=0;
        if (!eoh_audit_copy(at,&p,8) || !p) return 0;
        at=p+eoh_trace_watch[i][level];
    }
    return eoh_audit_copy(at,v,4);
}
static void eoh_trace_pad(uint32_t buttons) {
    static uint32_t last=0xffffffffu;
    ++eoh_trace_frame;
    const long long ms=eoh_scene_us()/1000;
    if (buttons!=last) {
        last=buttons;
        printf("T: %lld %llu pad %x\n",ms,eoh_trace_frame,buttons);
    }
    for (int i=0;i<eoh_trace_count;++i) {
        uint32_t v=0;
        const int64_t now=eoh_trace_value(i,&v) ? (int64_t)v : -1;
        if (now==eoh_trace_last[i]) continue;
        eoh_trace_last[i]=now;
        printf("T: %lld %llu w%d %lld\n",ms,eoh_trace_frame,i,(long long)now);
    }
    fflush(stdout);
}
static ABI void eoh_trace_state(uint64_t machine, uint32_t old_state, uint32_t new_state) {
    uint64_t q=0, vt=0;
    const uint64_t base=(uint64_t)(uintptr_t)image;
    /* windows: the object starts 0x70 before its machine, with its vtable (an image address) first */
    if (machine>0x70 && eoh_audit_copy(machine-0x70,&q,8) && q>base+0x1e00000 && q<base+0x2400000) vt=q-base;
    printf("T: %lld %llu sm %llx %llx %d %d\n",eoh_scene_us()/1000,eoh_trace_frame,(unsigned long long)machine,
           (unsigned long long)vt,(int)old_state,(int)new_state);
    fflush(stdout);
}
static void eoh_trace_install(uint64_t size) {
    const char *e=getenv("SPARTAN_EOH_TRACE");
    if (!e || strcmp(e,"1")) return;
    enum { CHANGE=0xe61186, BACK=0xe6118c };
    static const unsigned char change[6]={0x8b,0x43,0x58,0x89,0x43,0x50};   /* mov eax,[rbx+0x58]; mov [rbx+0x50],eax */
    if (CHANGE+6>size || memcmp(image+CHANGE,change,6)) { puts("Runtime: trace unavailable (unexpected code)"); return; }
    const char *spec=getenv("SPARTAN_EOH_TRACE_WATCH");
    if (!spec || !*spec)
        spec="2237a40>1f8>1c,2237a40>1f8>24,2237198>25c0>50>88,2237198>25c0>50>19c,2237198>25c0>50>190,2237198>25c0>50>15c";
    for (const char *s=spec; *s && eoh_trace_count<12;) {
        char *end; int depth=0; uint64_t offsets[6]={0};
        for (;;) {
            const uint64_t offset=strtoull(s,&end,16);
            if (end==s) break;
            if (depth<6) offsets[depth++]=offset;
            if (*end!='>') break;
            s=end+1;
        }
        if (!depth) break;
        if (offsets[0]+8<=size) {
            memcpy(eoh_trace_watch[eoh_trace_count],offsets,sizeof(offsets));
            eoh_trace_last[eoh_trace_count]=-2;
            eoh_trace_depth[eoh_trace_count++]=depth;
        }
        s=*end ? end+1 : end;
    }
    eoh_scene_us();
    /* At 0xe61186 rsp is 16-byte aligned (three pushes after the call) and only eax, rbx and r14
     * are live: the stub calls the logger, then replays the two moves and jumps back. */
    unsigned char *s=allocate(page_size);
    const uint64_t host=(uint64_t)(uintptr_t)eoh_trace_state, back=(uint64_t)(uintptr_t)(image+BACK);
    unsigned k=0;
    s[k++]=0x48; s[k++]=0x89; s[k++]=0xdf;                             /* mov rdi,rbx */
    s[k++]=0x8b; s[k++]=0x73; s[k++]=0x50;                             /* mov esi,[rbx+0x50] */
    s[k++]=0x8b; s[k++]=0x53; s[k++]=0x58;                             /* mov edx,[rbx+0x58] */
    s[k++]=0x48; s[k++]=0xb8; memcpy(s+k,&host,8); k+=8;               /* mov rax,eoh_trace_state */
    s[k++]=0xff; s[k++]=0xd0;                                          /* call rax */
    memcpy(s+k,change,6); k+=6;                                        /* the replaced moves */
    s[k++]=0xff; s[k++]=0x25; memset(s+k,0,4); k+=4; memcpy(s+k,&back,8); k+=8;   /* jmp [rip+0] */
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+CHANGE) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(CHANGE,6,s);
    protect(page,0x2000,1|4);
    if (!ok) fail("trace stub out of jump range");
    eoh_trace_on=1;
    runtime_pad_trace_hook=eoh_pad_frame;
    printf("Runtime: TEST: timeline trace on, %d watched values (SPARTAN_EOH_TRACE)\n",eoh_trace_count);
}

/* Options > Cheats (Eyes of Heaven), for testing: "Full HH gauge (your team)" keeps team 0's Heart
 * Heat gauge full, so Dual Heat Attacks, Great Heat Attacks and HHAs can be used at any time. The
 * gauge belongs to the team (ccPlayerTeam): FUN_00496380(team) returns the team (0 outside a fight,
 * team < 4; it assumes [0x2094a60] is set, which it is not before the battle manager exists), and
 * its gauge object is at +0x68 (ccPlayerGaugeBase: value +0x18, maximum +0x1c, minimum +0x20, the
 * highest value reached +0x24, as plain floats; FUN_00518c80 "full" is maximum <= value). Once per
 * game frame, from the pad read on the game thread, the value is set to the maximum.
 * Not FUN_00495c30: it flips the sign of its amount (XOR 0x80000000) before the gauge's virtual add,
 * so it is the game's spend; calling it drained the gauge (owner, 2026-11-24: no DHA or Dual Combo
 * at all), which also showed that team 0 is the player's side. The setting is a live byte
 * (spartanportgpu_eoh_full_gauge_flag). */
enum { EOH_TEAM_GET=0x496380, EOH_BATTLE_MANAGER=0x2094a60 /* pointer */ };
static const volatile unsigned char *eoh_full_gauge;
/* Options > Cheats, "Infinite health (your team / other team)" and "Abilities always ready (your team)".
 * The fighters (from the online work, runtime_r0.c on online-multiplayer): DAT_02094a60 -> +0x28 ->
 * +0xa08 is ccPlayerUnitManager; its units (ccPlayerUnit) are the pointers between +0x50 and +0x58. A
 * unit's team is +0x100 (team 0 is the player's side, as for the HH gauge), its health object +0x358
 * (current health at +0x18) and its 32 gauges, which empty and refill like cooldowns, are the pointers
 * in the array at +0x6e8 (current +0x18, maximum +0x1c). Health is held at the highest value seen for
 * that health object in this fight (full at the start), so no maximum has to be known; the record is
 * cleared when no fight runs. Every pointer is read through a checked read (units come and go). */
static const volatile unsigned char *eoh_health_team, *eoh_health_other, *eoh_abilities_ready;
static struct { uint64_t health; float best; } eoh_health_best[16];
/* Practice, "Opponents" and "Partner": eoh_cpu_still.h. For tests: SPARTAN_EOH_CPU_STILL_ALL=1, the player's computer
 * partner does what the opponents do; SPARTAN_EOH_CPU_STILL_LOG=N, N times a second a line per fighter (also with the cheat off): its
 * controller, the character's id (+0xd0), position (+0x80), action id (+0xaa8 +0x4c90) and its health. */
#include "eoh_cpu_still.h"
static const volatile unsigned char *eoh_cpu_still, *eoh_partner_still;     /* EOH_DUMMY_* */
static int eoh_still_all, eoh_still_log;
static unsigned eoh_since_jump;
static EohComUpdate eoh_com_update_game;
static ABI void eoh_com_update(uint64_t controller) {
    const int here=eoh_battle_now && !eoh_mode_room_state;
    const int other=here && eoh_cpu_still ? *eoh_cpu_still : EOH_DUMMY_OFF;
    const int partner=here && eoh_still_all ? other : here && eoh_partner_still ? *eoh_partner_still : EOH_DUMMY_OFF;
    eoh_dummy_update(eoh_com_update_game,controller,other,partner,eoh_since_jump);
}
static void eoh_dummy_install(void) {
    unsigned char *const slot=image+EOH_COM_VTABLE+EOH_COM_UPDATE_SLOT;
    const uint64_t game=(uint64_t)(uintptr_t)(image+EOH_COM_UPDATE), mine=(uint64_t)(uintptr_t)eoh_com_update;
    if (memcmp(slot,&game,8)) { puts("Runtime: opponents cannot be held still (unexpected code)"); return; }
    memcpy(&eoh_com_update_game,&game,8);
    unsigned char *const page=(unsigned char *)((uintptr_t)slot & ~(uintptr_t)0xfff);
    protect(page,0x1000,2|4);
    memcpy(slot,&mine,8);
    protect(page,0x1000,4);
}
static void eoh_still_line(uint64_t unit, unsigned team) {
    uint64_t controller=0, vtable=0, active=0, word=0, character=0, xy=0, health=0;
    eoh_health_read(unit+EOH_UNIT_CONTROLLER,&controller);
    if (controller) { eoh_health_read(controller,&vtable); eoh_health_read(controller+EOH_CONTROLLER_ACTIVE-4,&active); }
    if (eoh_health_read(unit+0xb0,&word) && (uint32_t)word<12) eoh_health_read(unit+EOH_UNIT_CHARACTERS+8ull*(uint32_t)word,&character);
    if (character) eoh_health_read(character+0x80,&xy);
    if (eoh_health_read(unit+0x358,&health) && health) eoh_health_read(health+0x18,&word); else word=0;
    float at[2], h, z=character ? eoh_rush_float(character+0x88) : 0.0f; memcpy(at,&xy,8); memcpy(&h,&word,4);
    printf("Fighter: %.1f s team %u unit %llx character 0x%x controller type 0x%llx active %u at %.0f %.0f %.0f action 0x%x health %.1f\n",pilot_now(),team,
           (unsigned long long)unit,character ? eoh_rush_read(character+0xd0) : 0u,(unsigned long long)(vtable ? vtable-(uint64_t)(uintptr_t)image : 0),(unsigned)(active>>32),
           (double)at[0],(double)at[1],(double)z,character ? eoh_rush_read(character+0xaa8+0x4c90) : 0u,(double)h);
}
/* Options > Cheats, "Damage display": eoh_damage.h. Attacks take health through FUN_00887930 (character, amount in
 * xmm0); this wrapper measures what the fighter really lost and changes nothing. SPARTAN_EOH_DAMAGE_LOG=1 (tests):
 * a line per hit. Offline only. */
#include "eoh_damage.h"
static const volatile unsigned char *eoh_damage_display;
static EohDamage eoh_damage;
static int eoh_damage_log;
typedef ABI uint64_t (*EohDamageApply)(float amount, uint64_t character, uint32_t flag, uint64_t hit);
static EohDamageApply eoh_damage_game;
enum { EOH_PERSON_VTABLE=0x1f81e80 };
static int eoh_damage_person;        /* a person plays in this fight (eoh_damage_tick) */
static int eoh_damage_on(void) { return eoh_damage_display && *eoh_damage_display && eoh_battle_now && !eoh_mode_room_state; }
/* A fighter's health with its shield, or -1. */
static float eoh_damage_health(uint64_t unit) {
    uint64_t health=0, word=0, shield=0;
    float now, extra=0.0f;
    uint32_t bits;
    if (!eoh_health_read(unit+EOH_UNIT_HEALTH,&health) || !health || !eoh_health_read(health+EOH_HEALTH_NOW,&word)) return -1.0f;
    bits=(uint32_t)word; memcpy(&now,&bits,4);
    if (eoh_health_read(health+EOH_HEALTH_SHIELD,&shield) && shield && eoh_health_read(shield+0x18,&word)) {
        bits=(uint32_t)word; memcpy(&extra,&bits,4);
    }
    return now+(extra>0.0f ? extra : 0.0f);
}
/* What the unit's present character is doing (0: unknown). */
static uint32_t eoh_damage_action(uint64_t unit) {
    uint64_t word=0, character=0;
    if (!eoh_health_read(unit+0xb0,&word) || (uint32_t)word>=12 ||
        !eoh_health_read(unit+EOH_UNIT_CHARACTERS+8ull*(uint32_t)word,&character) || !character ||
        !eoh_health_read(character+0xaa8+0x4c90,&word)) return 0;
    return (uint32_t)word;
}
/* Whose hit it is: 1 the player's, 0 his computer partner's, -1 not known (counts as the player's). The hit names its
 * character by number; the game finds it in the tree of characters at [[DAT_02094a60+0x18]+0x50] (FUN_00513230). With
 * no person in the fight (computer against computer) every hit counts. */
static int eoh_damage_own(uint64_t hit) {
    uint64_t root=0, word=0, tree=0, node=0, character=0, unit=0, controller=0, vtable=0;
    if (!hit || !eoh_health_read(hit+EOH_HIT_ATTACKER,&word)) return -1;
    const uint32_t id=(uint32_t)word;
    memcpy(&root,image+EOH_BATTLE_MANAGER,8);
    if (!root || !eoh_health_read(root+0x18,&tree) || !tree || !eoh_health_read(tree+0x50,&tree) || !tree ||
        !eoh_health_read(tree+8,&node)) return -1;
    for (int depth=0; depth<64 && node && node!=tree; ++depth) {
        uint64_t flags=0, key=0;
        if (!eoh_health_read(node+0x18,&flags) || (flags>>8 & 0xff) || !eoh_health_read(node+0x20,&key)) return -1;
        if ((uint32_t)key==id) {
            if (!eoh_health_read(node+0x28,&character) || !character || !eoh_health_read(character+EOH_CHARACTER_UNIT,&unit) || !unit ||
                !eoh_health_read(unit+EOH_UNIT_TEAM,&word) || !eoh_health_read(unit+EOH_UNIT_CONTROLLER,&controller) || !controller ||
                !eoh_health_read(controller,&vtable)) return -1;
            if ((uint32_t)word) return 0;                  /* the other team's own trap or partner */
            return vtable==(uint64_t)(uintptr_t)image+EOH_PERSON_VTABLE || !eoh_damage_person;
        }
        if (!eoh_health_read(node+((uint32_t)key<id ? 0x10 : 0),&node)) return -1;
    }
    return -1;
}
static ABI uint64_t eoh_damage_apply(float amount, uint64_t character, uint32_t flag, uint64_t hit) {
    uint64_t unit=0, word=0;
    if (!eoh_damage_on() || !eoh_health_read(character+EOH_CHARACTER_UNIT,&unit) || !unit ||
        !eoh_health_read(unit+EOH_UNIT_TEAM,&word) || !(uint32_t)word || (uint32_t)word>3)
        return eoh_damage_game(amount,character,flag,hit);
    const uint32_t action=eoh_damage_action(unit);
    uint32_t kind=0;
    if (hit && eoh_health_read(hit+EOH_HIT_KIND,&word)) kind=(uint32_t)word;
    const float before=eoh_damage_health(unit);
    const uint64_t result=eoh_damage_game(amount,character,flag,hit);
    const float after=eoh_damage_health(unit);
    if (before>=0.0f && after>=0.0f) {
        const int own=eoh_damage_own(hit);
        eoh_damage_hit(&eoh_damage,unit,before-after,kind,action,own!=0);
        if (eoh_damage_log) printf("Damage: %.2f s unit %llx by %d action 0x%x kind %u asked %.1f lost %.1f; shown last %.1f combo %.1f hits %d best %.1f\n",
                                   pilot_now(),(unsigned long long)unit,own,action,kind,(double)amount,(double)(before-after),
                                   (double)eoh_damage.last,(double)eoh_damage.total,eoh_damage.hits,(double)eoh_damage.best);
    }
    return result;
}
static void eoh_damage_install(uint64_t size) {
    static const unsigned char start[14]={0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x50};   /* six pushes and mov rbp,rsp */
    if (EOH_DAMAGE_APPLY+64>size || memcmp(image+EOH_DAMAGE_APPLY,start,sizeof start)) {
        puts("Runtime: no damage display (unexpected code)");
        return;
    }
    const char *log=getenv("SPARTAN_EOH_DAMAGE_LOG");
    eoh_damage_log=log && !strcmp(log,"1");
    /* The game's function: its first 6 bytes, then on behind the jump. Our wrapper: a far jump. */
    unsigned char *s=allocate(page_size);
    const uint64_t back=(uint64_t)(uintptr_t)(image+EOH_DAMAGE_APPLY+6), mine=(uint64_t)(uintptr_t)eoh_damage_apply, game=(uint64_t)(uintptr_t)s;
    memcpy(s,start,6);
    s[6]=0xff; s[7]=0x25; memset(s+8,0,4); memcpy(s+12,&back,8);          /* jmp [rip+0] */
    s[32]=0xff; s[33]=0x25; memset(s+34,0,4); memcpy(s+38,&mine,8);
    protect(s,page_size,1|4);
    memcpy(&eoh_damage_game,&game,8);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+EOH_DAMAGE_APPLY) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(EOH_DAMAGE_APPLY,6,s+32);
    protect(page,0x2000,1|4);
    if (!ok) fail("damage display stub out of jump range");
    eoh_damage_display=spartanportgpu_eoh_damage_display_flag();
}
/* Once a game frame: ends combos and hands the numbers to the overlay. */
static void eoh_damage_tick(void) {
    static int shown;
    if (!eoh_damage_on()) {
        if (shown) { shown=0; spartanportgpu_eoh_damage_shown(-1,0,0,0,0); }
        if (eoh_damage.any) memset(&eoh_damage,0,sizeof eoh_damage);
        return;
    }
    eoh_damage_person=0;
    uint64_t root=0, battle=0, manager=0, at=0, last=0;
    memcpy(&root,image+EOH_BATTLE_MANAGER,8);
    if (root && eoh_health_read(root+0x28,&battle) && battle && eoh_health_read(battle+0xa08,&manager) && manager &&
        eoh_health_read(manager+0x50,&at) && eoh_health_read(manager+0x58,&last))
        for (int i=0; i<8 && at<last; ++i, at+=8) {
            uint64_t unit=0, controller=0, vtable=0;
            if (eoh_health_read(at,&unit) && unit && eoh_health_read(unit+EOH_UNIT_CONTROLLER,&controller) && controller &&
                eoh_health_read(controller,&vtable) && vtable==(uint64_t)(uintptr_t)image+EOH_PERSON_VTABLE) eoh_damage_person=1;
        }
    for (int i=0;i<EOH_COMBO_FIGHTERS;++i) {
        const uint64_t unit=eoh_damage.fighter[i].unit;
        if (unit && eoh_damage.fighter[i].open) eoh_damage_frame(&eoh_damage,unit,eoh_damage_action(unit),eoh_60fps_active ? 20u : 10u);
    }
    shown=1;
    spartanportgpu_eoh_damage_shown((int)(eoh_damage.last+0.5f),(int)(eoh_damage.total+0.5f),eoh_damage.hits,(int)(eoh_damage.best+0.5f),
                                    eoh_damage_running(&eoh_damage));
}
/* Practice, "Button display": eoh_buttons.h. Once a game frame, in offline fights only; it only looks at the pad. */
static const volatile unsigned char *eoh_button_display;
static void eoh_buttons_tick(void) {
    static EohButtons list;
    static int shown;
    if (!eoh_button_display) eoh_button_display=spartanportgpu_eoh_button_display_flag();
    if (!*eoh_button_display || !eoh_battle_now || eoh_mode_room_state) {
        if (shown) { shown=0; memset(&list,0,sizeof list); spartanportgpu_eoh_buttons_shown(NULL,0,0); }
        return;
    }
    EohHeld held;
    struct timespec ts;
    runtime_pad_held(&held);
    clock_gettime(CLOCK_MONOTONIC,&ts);
    const int down=eoh_buttons_frame(&list,&held,(uint64_t)ts.tv_sec*1000000u+(uint64_t)ts.tv_nsec/1000u);
    shown=1;
    spartanportgpu_eoh_buttons_shown(list.row,list.count,down);
}
static void eoh_fighter_cheats(void) {
    const int mine=eoh_health_team && *eoh_health_team, theirs=eoh_health_other && *eoh_health_other;
    const int ready=eoh_abilities_ready && *eoh_abilities_ready;
    if (!eoh_battle_now) { memset(eoh_health_best,0,sizeof eoh_health_best); return; }
    if (++eoh_since_jump>=(eoh_60fps_active ? 90u : 45u)) eoh_since_jump=0;     /* "Jump": one every 1.5 s */
    static int asked;
    if (!asked) {
        const char *all=getenv("SPARTAN_EOH_CPU_STILL_ALL"), *log=getenv("SPARTAN_EOH_CPU_STILL_LOG");
        asked=1; eoh_still_all=all && !strcmp(all,"1"); eoh_still_log=log ? atoi(log) : 0;
    }
    static double logged;
    int log_now=0;
    if (eoh_still_log>0 && pilot_now()-logged>=1.0/eoh_still_log) { logged=pilot_now(); log_now=1; }
    if (!mine && !theirs && !ready && !log_now) return;
    uint64_t root=0, battle=0, manager=0, first=0, last=0;
    memcpy(&root,image+EOH_BATTLE_MANAGER,8);
    if (!root || !eoh_health_read(root+0x28,&battle) || !battle || !eoh_health_read(battle+0xa08,&manager) || !manager ||
        !eoh_health_read(manager+0x50,&first) || !eoh_health_read(manager+0x58,&last) || last<first || last-first>8*16)
        return;
    for (uint64_t at=first; at<last; at+=8) {
        uint64_t unit=0, word=0;
        if (!eoh_health_read(at,&unit) || !unit || !eoh_health_read(unit+0x100,&word)) continue;
        const uint32_t team=(uint32_t)word;
        if (team>3) continue;
        if (log_now) eoh_still_line(unit,team);
        uint64_t health=0;
        if ((team==0 ? mine : theirs) && eoh_health_read(unit+0x358,&health) && health && eoh_health_read(health+0x18,&word)) {
            float now; const uint32_t bits=(uint32_t)word; memcpy(&now,&bits,4);
            int slot=-1;
            for (int i=0;i<16;++i) if (eoh_health_best[i].health==health) { slot=i; break; }
            if (slot<0) for (int i=0;i<16;++i) if (!eoh_health_best[i].health) { slot=i; eoh_health_best[i].health=health; eoh_health_best[i].best=now; break; }
            if (slot>=0 && now>=0.0f && now<1e7f) {
                if (now>eoh_health_best[slot].best) eoh_health_best[slot].best=now;
                else if (now<eoh_health_best[slot].best) memcpy((void *)(uintptr_t)(health+0x18),&eoh_health_best[slot].best,4);
            }
        }
        uint64_t array=0;
        if (team==0 && ready && eoh_health_read(unit+0x6e8,&array) && array) {
            for (int g=0; g<32; ++g) {
                uint64_t gauge=0, pair=0;
                if (!eoh_health_read(array+8ull*g,&gauge) || !gauge || !eoh_health_read(gauge+0x18,&pair)) continue;
                float cur, max; const uint32_t lo=(uint32_t)pair, hi=(uint32_t)(pair>>32);
                memcpy(&cur,&lo,4); memcpy(&max,&hi,4);
                if (max>0.0f && max<1e7f && cur>=0.0f && cur<max) memcpy((void *)(uintptr_t)(gauge+0x18),&max,4);
            }
        }
    }
}
/* Options > Cheats, "Gold: Add 1,000,000" and "Unlock everything" (2026-12-14). The save lives in memory at
 * DAT_020b43f8, returned by FUN_008c8f50 (0 until the game's data is loaded), laid out like the file
 * user/savedata/1/CUSA04909/JOJOEOH.S/JOJOEOH.S: gold is the dword at +0x107c (the owner's 5450 found there,
 * the only match in the file), followed by 64 character slots of 0x4e44 bytes (FUN_00854f20); a slot's first
 * word is "owned" when (w & 0x60) && !(w & 0x300) && w >= 0x2000 (FUN_00851b90). FUN_008c8dc0(save), never
 * called by the game, is the developers' unlock-all: FUN_00855d10(save+0x107c, save) sets gold to 99,999,999
 * and marks characters and the unlock lists ("& 0xfc9c | 0x20", other bits kept); then FUN_00853310 and
 * FUN_007b56f0 set counters to 9,999,999 / 99,999 / 50,000 / 99, which look like records, so only the first
 * is used here, and the gold is put back after it. Presses are counted in the menu and acted on here, on the
 * game thread; the gold shown in the menu is refreshed twice a second. */
enum { EOH_SAVE_GET=0x8c8f50, EOH_UNLOCK_ALL=0x855d10, EOH_SAVE_GOLD=0x107c, EOH_GOLD_MAX=99999999, EOH_GOLD_STEP=1000000 };
static int eoh_save_cheats_ok=-1;   /* both game functions found as expected (checked once) */
static void eoh_save_cheats_frame(void) {
    static unsigned gold_seen, unlock_seen, tick;
    if (eoh_save_cheats_ok<0) {
        /* push rbp; mov rbp,rsp; push rbx; push rax; call FUN_008dc830; xor ebx,ebx; cmp qword [rax+0x25a0],0 */
        static const unsigned char get[21]={0x55,0x48,0x89,0xe5,0x53,0x50,0xe8,0xd5,0x38,0x01,0x00,0x31,0xdb,0x48,0x83,0xb8,0xa0,0x25,0x00,0x00,0x00};
        /* the prologue, then mov rdi/rsi into r15/r14 and mov dword [r15],99999999 */
        static const unsigned char unlock[27]={0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x50,0x49,0x89,0xf6,
                                               0x49,0x89,0xff,0x41,0xc7,0x07,0xff,0xe0,0xf5,0x05};
        eoh_save_cheats_ok=!memcmp(image+EOH_SAVE_GET,get,sizeof get) && !memcmp(image+EOH_UNLOCK_ALL,unlock,sizeof unlock);
        if (!eoh_save_cheats_ok) puts("Runtime: gold and unlock cheats unavailable (unexpected code)");
    }
    if (!eoh_save_cheats_ok) return;
    const unsigned gold_presses=spartanportgpu_eoh_gold_presses(), unlock_presses=spartanportgpu_eoh_unlock_presses();
    const int pressed=gold_presses!=gold_seen || unlock_presses!=unlock_seen;
    if (!pressed && ++tick%30) return;
    typedef ABI uint64_t (*SaveGet)(void);
    const uint64_t save=((SaveGet)(uintptr_t)(image+EOH_SAVE_GET))();
    if (!save) { spartanportgpu_eoh_gold_shown(-1); return; }   /* presses wait until a save is loaded */
    /* SPARTAN_TEST_SAVE_CHEATS=1 (tests, with a copy of the save: EOH_USER_DIR=out/eoh-user-test): one press of
     * each button ~2 s after the save is read (screen ccSceneAutoLoad, after the title; before it the save in memory
 * is a blank one: gold 0). */
    static int test=-1; static unsigned test_wait;
    if (test<0) { const char *e=getenv("SPARTAN_TEST_SAVE_CHEATS"); test=e && !strcmp(e,"1"); }
    static uint32_t gold_logged=0xffffffffu;
    if (test && *(volatile uint32_t *)(uintptr_t)(save+EOH_SAVE_GOLD)!=gold_logged) {
        gold_logged=*(volatile uint32_t *)(uintptr_t)(save+EOH_SAVE_GOLD);
        printf("Runtime: TEST: save gold reads %u\n",(unsigned)gold_logged);
    }
    static int loaded;
    if (eoh_scene_running("ccSceneAutoLoad")) loaded=1;   /* the player's save is read from disk on this screen */
    if (test==1 && loaded && ++test_wait>=4) {
        --gold_seen; --unlock_seen; test=2;
        printf("Runtime: TEST: one gold press and one unlock press, gold now %u (SPARTAN_TEST_SAVE_CHEATS=1)\n",
               (unsigned)*(volatile uint32_t *)(uintptr_t)(save+EOH_SAVE_GOLD));
    }
    volatile uint32_t *const gold=(volatile uint32_t *)(uintptr_t)(save+EOH_SAVE_GOLD);
    if (gold_presses!=gold_seen) {
        const uint64_t before=*gold, add=(uint64_t)(gold_presses-gold_seen)*EOH_GOLD_STEP;
        *gold=(uint32_t)(before+add>EOH_GOLD_MAX ? EOH_GOLD_MAX : before+add);
        gold_seen=gold_presses;
        printf("Runtime: cheat: gold %llu -> %u\n",(unsigned long long)before,(unsigned)*gold);
    }
    if (unlock_presses!=unlock_seen) {
        typedef ABI void (*UnlockAll)(uint64_t block, uint64_t save);
        const uint32_t keep=*gold;
        unsigned owned_before=0, owned_after=0;
        for (int i=0;i<64;++i) { const uint16_t w=*(volatile uint16_t *)(uintptr_t)(save+EOH_SAVE_GOLD+4+0x4e44ull*i);
                                 owned_before+=(w&0x60) && !(w&0x300) && w>=0x2000; }
        ((UnlockAll)(uintptr_t)(image+EOH_UNLOCK_ALL))(save+EOH_SAVE_GOLD,save);
        *gold=keep;
        for (int i=0;i<64;++i) { const uint16_t w=*(volatile uint16_t *)(uintptr_t)(save+EOH_SAVE_GOLD+4+0x4e44ull*i);
                                 owned_after+=(w&0x60) && !(w&0x300) && w>=0x2000; }
        unlock_seen=unlock_presses;
        printf("Runtime: cheat: unlock everything (character slots owned %u -> %u, gold kept at %u)\n",
               owned_before,owned_after,(unsigned)keep);
    }
    spartanportgpu_eoh_gold_shown((int)*gold);
    fflush(stdout);
}
static const volatile unsigned char *eoh_full_gauge_other;
static void eoh_fill_gauge(uint32_t which);
static void eoh_cheats_frame(void) {
    eoh_save_cheats_frame();
    /* Online rooms: the fight cheats wait (only this PC would change its fight, so the players' games would
     * no longer match); gold and unlocks change only the save. */
    eoh_damage_tick();
    eoh_buttons_tick();
    if (eoh_mode_room_state) return;
    eoh_fighter_cheats();
    if (eoh_full_gauge && *eoh_full_gauge) eoh_fill_gauge(0);
    if (eoh_full_gauge_other && *eoh_full_gauge_other) for (uint32_t t=1;t<4;++t) eoh_fill_gauge(t);
}
/* The other team is team 1 in a two-team fight; 2 and 3 are filled too when such teams exist. */
static void eoh_fill_gauge(uint32_t which) {
    typedef ABI uint64_t (*TeamGet)(uint32_t team);
    uint64_t manager=0, battle=0;
    memcpy(&manager,image+EOH_BATTLE_MANAGER,8);
    if (!manager) return;
    memcpy(&battle,(const void *)(uintptr_t)(manager+0x28),8);
    if (!battle) return;
    const uint64_t team=((TeamGet)(uintptr_t)(image+EOH_TEAM_GET))(which);
    if (!team) return;
    uint64_t gauge=0;
    memcpy(&gauge,(const void *)(uintptr_t)(team+0x68),8);
    if (!gauge) return;
    float *const value=(float *)(uintptr_t)(gauge+0x18);
    const float max=((const float *)(uintptr_t)(gauge+0x1c))[0];
    if (!(max>0.0f && max<1e6f && *value>=0.0f && *value<max)) return;   /* full, or not a gauge we know */
    *value=max;
}
/* SPARTAN_EOH_MENU_PAD_LOG=1 (diagnostic): one "MenuPad:" line per frame in which the menu button
 * reader ([0x2237a40]+0x1f8, filled by FUN_00936bf0 from the engine pad) holds any bit: time (ms,
 * scene clock), EOH_PARITY and its nine masks +0x1c..+0x3c (pressed, held, released, repeat...). */
static int eoh_menu_pad_log=-1;
static volatile uint64_t eoh_menu_select_ui;
static long long eoh_scene_us(void);
static void eoh_menu_pad_frame(void) {
    if (eoh_menu_pad_log<0) { const char *e=getenv("SPARTAN_EOH_MENU_PAD_LOG"); eoh_menu_pad_log=e && !strcmp(e,"1"); }
    if (!eoh_menu_pad_log) return;
    uint64_t mgr=0, reader=0;
    memcpy(&mgr,image+0x2237a40,8);
    if (!mgr || !eoh_health_read(mgr+0x1f8,&reader) || !reader) return;
    uint32_t m[9];
    for (int i=0;i<9;i+=2) { uint64_t w=0; if (!eoh_health_read(reader+0x1c+4*(uint64_t)i,&w)) return; m[i]=(uint32_t)w; if (i+1<9) m[i+1]=(uint32_t)(w>>32); }
    int any=0; for (int i=0;i<9;++i) any|=m[i]!=0;
    if (!any) return;
    /* The character select UI (FUN_008323a0's rdi, kept by its entry stub): its input object +0x68
     * (vtable, as an image offset) and player 1's cursor cell +0x4e98. */
    /* Taken only when the update ran since the last frame (the screen is deleted when it closes;
     * 2026-11-25 this log read the freed screen and faulted), and read through guarded reads. */
    uint64_t sel=eoh_menu_select_ui, in=0, invt=0, cellword=0xffffffff; uint32_t cell;
    eoh_menu_select_ui=0;
    if (sel && eoh_health_read(sel+0x68,&in) && in) eoh_health_read(in,&invt);
    if (sel) eoh_health_read(sel+0x4e98,&cellword);
    cell=(uint32_t)cellword;
    printf("MenuPad: %lld p=%u %x %x %x %x %x %x %x %x %x sel=%llx in=%llx cell=%d reader=%llx insel=%llx calls=%ld held=%ld\n",
           eoh_scene_us()/1000,(unsigned)image[EOH_PARITY],m[0],m[1],m[2],m[3],m[4],m[5],m[6],m[7],m[8],(unsigned long long)sel,
           (unsigned long long)(invt ? invt-(uint64_t)(uintptr_t)image : 0),(int)cell,(unsigned long long)reader,
           (unsigned long long)in,eoh_reader_calls,eoh_reader_held);
}
/* Entry stub of the character select update FUN_008323a0: keeps rdi (the UI object). */
static void eoh_menu_select_hook(uint64_t size) {
    enum { ENTRY=0x8323a0 };
    static const unsigned char head[6]={0x55,0x48,0x89,0xe5,0x41,0x57};   /* push rbp; mov rbp,rsp; push r15 */
    if (ENTRY+6>size || memcmp(image+ENTRY,head,6)) { puts("Runtime: menu pad log: character select hook skipped (unexpected code)"); return; }
    unsigned char *s=allocate(page_size);
    unsigned k=0;
    const uint64_t slot=(uint64_t)(uintptr_t)&eoh_menu_select_ui, back=(uint64_t)(uintptr_t)(image+ENTRY+6);
    s[k++]=0x50;                                                        /* push rax */
    s[k++]=0x48; s[k++]=0xb8; memcpy(s+k,&slot,8); k+=8;                /* mov rax,&slot */
    s[k++]=0x48; s[k++]=0x89; s[k++]=0x38;                              /* mov [rax],rdi */
    s[k++]=0x58;                                                        /* pop rax */
    memcpy(s+k,head,6); k+=6;                                           /* the moved instructions */
    s[k++]=0xff; s[k++]=0x25; memset(s+k,0,4); k+=4; memcpy(s+k,&back,8);   /* jmp [rip+0] */
    protect(s,page_size,1|4);
    unsigned char *page=(unsigned char *)((uintptr_t)(image+ENTRY) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    const int ok=install_jump(ENTRY,6,s);
    protect(page,0x2000,1|4);
    if (!ok) fail("menu pad log stub out of jump range");
    puts("Runtime: TEST: menu pad log on (SPARTAN_EOH_MENU_PAD_LOG=1)");
}
/* SPARTAN_EOH_PRESENCE_SCAN=1 (tests, 2026-12-10): finds where a fight keeps its fighters' characters and its
 * stage, for the Discord status. Static facts (eboot): 0x1fa22d8 lists the 56 playable character codes
 * ("1jnt01" .. "7dio02", 8-byte pointers); FUN_00882b10(code) gives the 32-bit id the game uses for one
 * (FUN_0069bb10 calls it for every code); 0x20016c0 is the stage table, 19 entries of {id (low 32 bits),
 * name ("STAGE_3_CAIRO")}, ids like 0x5f827c41. Once per fight, ~4 s in (240 game frames), this prints
 * every place holding one of those ids: the battle object (DAT_02094a60 -> +0x28, 0x4000 bytes, and
 * 0x1000 bytes behind each pointer in it), each fighter unit (0x8b0) and its characters (unit+0x50.., 0x6400),
 * and the game's globals. "PresenceScan:" lines. */
enum { EOH_CHARA_CODES=0x1fa22d8, EOH_CHARA_COUNT=56, EOH_CHARA_ID=0x882b10, EOH_STAGE_TABLE=0x20016c0, EOH_STAGE_COUNT=19 };
static int eoh_presence_scan_on=-1;
static uint32_t eoh_scan_chara[EOH_CHARA_COUNT], eoh_scan_stage[EOH_STAGE_COUNT];
static const char *eoh_scan_chara_code[EOH_CHARA_COUNT], *eoh_scan_stage_name[EOH_STAGE_COUNT];
static size_t eoh_scan_block(uint64_t at, unsigned char *buf, size_t n) {
#ifdef _WIN32
    SIZE_T got=0;
    if (at && ReadProcessMemory(GetCurrentProcess(),(const void *)(uintptr_t)at,buf,n,&got) && got==n) return n;
    size_t done=0;   /* partly unreadable: page by page */
    while (done<n) {
        const size_t piece=(size_t)(0x1000-((at+done)&0xfff)) < n-done ? (size_t)(0x1000-((at+done)&0xfff)) : n-done;
        if (!ReadProcessMemory(GetCurrentProcess(),(const void *)(uintptr_t)(at+done),buf+done,piece,&got) || got!=piece) break;
        done+=piece;
    }
    return done;
#else
    memcpy(buf,(const void *)(uintptr_t)at,n); return n;
#endif
}
static void eoh_scan_region(const char *what, uint64_t at, size_t n) {
    static unsigned char buf[0x70000];
    if (!at || n>sizeof buf) return;
    const size_t got=eoh_scan_block(at,buf,n);
    for (size_t o=0; o+4<=got; o+=4) {
        uint32_t v; memcpy(&v,buf+o,4);
        if (!v) continue;
        for (int i=0;i<EOH_CHARA_COUNT;++i) if (v==eoh_scan_chara[i])
            printf("PresenceScan: %s+0x%zx = character %d (%s)\n",what,o,i,eoh_scan_chara_code[i]);
        for (int i=0;i<EOH_STAGE_COUNT;++i) if (v==eoh_scan_stage[i])
            printf("PresenceScan: %s+0x%zx = stage %d (%s) at 0x%llx\n",what,o,i,eoh_scan_stage_name[i],(unsigned long long)(at+o));
    }
    /* The character codes as text ("3jtr01", e.g. in a short std::string) or as a pointer to such text. */
    for (size_t o=0; o+6<=got; ++o) {
        const unsigned char *b=buf+o;
        if (b[0]<'0' || b[0]>'9' || b[4]<'0' || b[4]>'9' || b[5]<'0' || b[5]>'9') continue;
        for (int i=0;i<EOH_CHARA_COUNT;++i)
            if (eoh_scan_chara_code[i] && !memcmp(b,eoh_scan_chara_code[i],6))
                printf("PresenceScan: %s+0x%zx = text \"%s\"\n",what,o,eoh_scan_chara_code[i]);
    }
    for (size_t o=0; o+8<=got; o+=8) {
        uint64_t p; memcpy(&p,buf+o,8);
        unsigned char t[8];
        if (p<0x10000 || p>>48 || eoh_scan_block(p,t,7)!=7 || t[6]) continue;
        for (int i=0;i<EOH_CHARA_COUNT;++i)
            if (eoh_scan_chara_code[i] && !memcmp(t,eoh_scan_chara_code[i],6))
                printf("PresenceScan: %s+0x%zx = pointer to \"%s\"\n",what,o,eoh_scan_chara_code[i]);
    }
}
static void eoh_presence_scan_frame(void) {
    static unsigned frames; static int done, ids;
    if (eoh_presence_scan_on<0) { const char *e=getenv("SPARTAN_EOH_PRESENCE_SCAN"); eoh_presence_scan_on=e && !strcmp(e,"1"); }
    if (!eoh_presence_scan_on) return;
    if (!eoh_battle_now) { frames=0; done=0; return; }
    if (done || ++frames<240) return;
    done=1;
    if (!ids) {
        typedef ABI uint64_t (*CharaId)(uint64_t code);
        for (int i=0;i<EOH_CHARA_COUNT;++i) {
            uint64_t code=0; memcpy(&code,image+EOH_CHARA_CODES+8*i,8);
            eoh_scan_chara_code[i]=(const char *)(uintptr_t)code;
            eoh_scan_chara[i]=code ? (uint32_t)((CharaId)(uintptr_t)(image+EOH_CHARA_ID))(code) : 0;
        }
        for (int i=0;i<EOH_STAGE_COUNT;++i) {
            uint64_t id=0, name=0;
            memcpy(&id,image+EOH_STAGE_TABLE+16*i,8); memcpy(&name,image+EOH_STAGE_TABLE+16*i+8,8);
            eoh_scan_stage[i]=(uint32_t)id; eoh_scan_stage_name[i]=(const char *)(uintptr_t)name;
        }
        ids=1;
        printf("PresenceScan: ids");
        for (int i=0;i<EOH_CHARA_COUNT;++i) printf(" %s=0x%x",eoh_scan_chara_code[i] ? eoh_scan_chara_code[i] : "?",eoh_scan_chara[i]);
        printf("\n");
    }
    printf("PresenceScan: start (fight frame %u)\n",frames);
    uint64_t root=0, battle=0, manager=0, first=0, last=0;
    memcpy(&root,image+EOH_BATTLE_MANAGER,8);
    if (root && eoh_health_read(root+0x28,&battle) && battle) {
        eoh_scan_region("battle",battle,0x4000);
        for (uint64_t o=0; o<0x4000; o+=8) {
            uint64_t p=0; char what[48];
            if (!eoh_health_read(battle+o,&p) || p<0x10000 || (p&7) || p>>48) continue;   /* unreadable ones read as nothing */
            snprintf(what,sizeof what,"battle[+0x%llx]=0x%llx",(unsigned long long)o,(unsigned long long)p);
            eoh_scan_region(what,p,0x1000);
        }
        if (eoh_health_read(battle+0xa08,&manager) && manager && eoh_health_read(manager+0x50,&first) &&
            eoh_health_read(manager+0x58,&last) && last>=first && last-first<=8*16)
            for (uint64_t at=first; at<last; at+=8) {
                uint64_t unit=0; char what[48];
                if (!eoh_health_read(at,&unit) || !unit) continue;
                snprintf(what,sizeof what,"unit%u",(unsigned)((at-first)/8));
                uint64_t w90=0, wb4=0, team=0;
                eoh_health_read(unit+0x90,&w90); eoh_health_read(unit+0xb4,&wb4); eoh_health_read(unit+0x100,&team);
                printf("PresenceScan: %s at 0x%llx team %u, +0x90=%u +0xb4=%u\n",what,(unsigned long long)unit,
                       (unsigned)team,(unsigned)w90,(unsigned)wb4);
                eoh_scan_region(what,unit,0x8b0);
                for (int c=0;c<8;++c) {
                    uint64_t ch=0;
                    if (!eoh_health_read(unit+0x50+8ull*c,&ch) || !ch) continue;
                    snprintf(what,sizeof what,"unit%u.char%d",(unsigned)((at-first)/8),c);
                    eoh_scan_region(what,ch,0x6400);
                }
            }
    }
    eoh_scan_region("globals",(uint64_t)(uintptr_t)(image+0x2040000),0x70000);
    printf("PresenceScan: end\n");
    fflush(stdout);
}
/* Discord status, the fighters of a Free Battle (2026-12-14; found with SPARTAN_EOH_PRESENCE_SCAN, runs
 * C:\eoh-pc\work\runs\presence1-3.txt, 12 random fighters, all right): a fighter unit's first character
 * (unit+0x50) holds the game's character id at +0xd0, the id FUN_00882b10 gives for the character's code
 * (codes table 0x1fa22d8). The names are the game's own text: FUN_008824b0(code) returns the
 * "n_name_<code>" message, so they match the menus and the game's language. Read once, 120 game frames
 * into a fight (the units exist by then), on the game thread. Team 0 is the player's side. The stage is
 * read at the same time (eoh_presence_stage_read). */
enum { EOH_CHARA_NAME=0x8824b0 };
static int eoh_chara_ids_ready;
static void eoh_chara_ids_load(void) {
    if (eoh_chara_ids_ready) return;
    typedef ABI uint64_t (*CharaId)(uint64_t code);
    for (int i=0;i<EOH_CHARA_COUNT;++i) {
        uint64_t code=0; memcpy(&code,image+EOH_CHARA_CODES+8*i,8);
        eoh_scan_chara_code[i]=(const char *)(uintptr_t)code;
        eoh_scan_chara[i]=code ? (uint32_t)((CharaId)(uintptr_t)(image+EOH_CHARA_ID))(code) : 0;
    }
    eoh_chara_ids_ready=1;
}
/* The game's name for character index i, cleaned to plain printable text; the code when it has none. */
static void eoh_chara_name(int i, char *out, size_t n) {
    static char names[EOH_CHARA_COUNT][48];
    if (!names[i][0]) {
        typedef ABI uint64_t (*NameOf)(uint64_t code);
        const uint64_t text=((NameOf)(uintptr_t)(image+EOH_CHARA_NAME))((uint64_t)(uintptr_t)eoh_scan_chara_code[i]);
        unsigned char raw[48]={0};
        size_t k=0;
        if (text && eoh_scan_block(text,raw,sizeof raw-1)) {
            for (size_t j=0; raw[j] && k+1<sizeof names[i]; ++j)
                if (raw[j]>=0x20 && raw[j]!=0x7f) names[i][k++]=(char)raw[j];   /* UTF-8 bytes kept */
                else if (raw[j]=='\n') names[i][k++]=' ';
                else break;
        }
        names[i][k]=0;
        if (!k) snprintf(names[i],sizeof names[i],"%s",eoh_scan_chara_code[i] ? eoh_scan_chara_code[i] : "?");
        printf("Runtime: Discord: character %s is \"%s\"\n",eoh_scan_chara_code[i] ? eoh_scan_chara_code[i] : "?",names[i]);
    }
    snprintf(out,n,"%s",names[i]);
}
/* The fight's stage (2026-12-14, Ghidra): the Free Battle stage menu's confirm (FUN_0083b640) stores the stage id
 * with FUN_003241e0 at offset 0 of the battle setup, FUN_003262b0()+0x2b28, where FUN_003262b0() is
 * *(DAT_02237198+0x25b0). FUN_007de3f0(id) looks the id up in the stage table (0x20016c0) and returns the game's
 * own text for it ("STAGE_3_CAIRO" message), so it matches the menus and the game's language. An id the table
 * does not hold (Random not yet resolved, other modes) gives no stage. */
enum { EOH_GAME_ROOT=0x2237198, EOH_STAGE_NAME=0x7de3f0 };
static void eoh_presence_stage_read(void) {
    eoh_presence_stage[0]=0;
    uint64_t root=0, setup=0, word=0;
    memcpy(&root,image+EOH_GAME_ROOT,8);
    if (!root || !eoh_health_read(root+0x25b0,&setup) || !setup || !eoh_health_read(setup+0x2b28,&word)) return;
    const uint32_t id=(uint32_t)word;
    int known=0;
    for (int i=0;i<EOH_STAGE_COUNT && !known;++i) {
        uint64_t entry=0; memcpy(&entry,image+EOH_STAGE_TABLE+16*i,8);
        known=(uint32_t)entry==id;
    }
    if (!known) { printf("Runtime: Discord: stage 0x%x not in the table\n",(unsigned)id); return; }
    typedef ABI uint64_t (*StageName)(uint32_t id);
    const uint64_t text=((StageName)(uintptr_t)(image+EOH_STAGE_NAME))(id);
    unsigned char raw[96]={0};
    size_t k=0;
    if (text && eoh_scan_block(text,raw,sizeof raw-1)) {
        for (size_t j=0; raw[j] && k+1<sizeof eoh_presence_stage; ++j) {
            if (raw[j]>=0x20 && raw[j]!=0x7f) eoh_presence_stage[k++]=(char)raw[j];   /* UTF-8 bytes kept */
            else if (raw[j]=='\n') eoh_presence_stage[k++]=' ';
            else break;
        }
    }
    eoh_presence_stage[k]=0;
    printf("Runtime: Discord: stage 0x%x is \"%s\"\n",(unsigned)id,eoh_presence_stage);
}
static void eoh_presence_fighters_frame(void) {
    static unsigned frames;
    if (!eoh_presence_on) return;
    if (!eoh_battle_now) {
        frames=0;
        if (eoh_presence_fighters[0] || eoh_presence_stage[0]) {
            eoh_presence_fighters[0]=0; eoh_presence_stage[0]=0; eoh_presence_refresh();
        }
        return;
    }
    if (++frames!=120) return;
    eoh_presence_stage_read();
    eoh_chara_ids_load();
    uint64_t root=0, battle=0, manager=0, first=0, last=0;
    memcpy(&root,image+EOH_BATTLE_MANAGER,8);
    if (!root || !eoh_health_read(root+0x28,&battle) || !battle || !eoh_health_read(battle+0xa08,&manager) || !manager ||
        !eoh_health_read(manager+0x50,&first) || !eoh_health_read(manager+0x58,&last) || last<first || last-first>8*16)
        return;
    char side[2][96]={{0},{0}};
    for (uint64_t at=first; at<last; at+=8) {
        uint64_t unit=0, word=0, character=0, id=0;
        if (!eoh_health_read(at,&unit) || !unit || !eoh_health_read(unit+0x100,&word)) continue;
        const uint32_t team=(uint32_t)word;
        if (team>1 || !eoh_health_read(unit+0x50,&character) || !character || !eoh_health_read(character+0xd0,&id)) continue;
        int found=-1;
        for (int i=0;i<EOH_CHARA_COUNT;++i) if (eoh_scan_chara[i]==(uint32_t)id) { found=i; break; }
        if (found<0) continue;
        char name[48]; eoh_chara_name(found,name,sizeof name);
        const size_t used=strlen(side[team]);
        snprintf(side[team]+used,sizeof side[team]-used,"%s%s",used ? " & " : "",name);
    }
    if (!side[0][0] || !side[1][0]) { if (eoh_presence_stage[0]) eoh_presence_refresh(); return; }
    snprintf(eoh_presence_fighters,sizeof eoh_presence_fighters,"%s vs %s",side[0],side[1]);
    printf("Runtime: Discord: Free Battle %s\n",eoh_presence_fighters);
    eoh_presence_refresh();
}
/* Photo Mode (Game > Photo Mode, F10; 2026-12-22): the moment stands still and the player flies the camera around it.
 * The main loop (FUN_00925880) already keeps apart what a frame changes and what it draws: the events (FUN_00923de0),
 * the running scene (FUN_0096cab0) and the tasks 0x02 to 0x4f change the fight, exploration or cutscene; the tasks from
 * 0x55 on only draw it (the rollback's replays rest on the same line). So while Photo Mode is on the first three calls
 * are left out, and the drawing tasks show the same moment again, from anywhere:
 *  - FUN_00a5f4f0 builds a screen's view and projection out of its camera object. In the drawing part it gets a copy of
 *    that object with the free camera in it (src/eoh_photo.h). The game's own object is never written, so leaving gives
 *    the player's view back, and the fight goes on as if nothing had happened.
 *  - The game's gauges, text, menus and fades are the drawing tasks 0x70, 0x72 and 0x73 and ccUiManager::Draw_Game
 *    (0x987110, among the 0x5f ones): left out too.
 *  - Hair and cloth take their step while drawing: each still frame repeats the same one (eoh_photo_cloth).
 *  - The game's sound waits (spartanportgpu_photo_hold_sound), so a cutscene's voices stay with its picture.
 * "Next moment" runs one thirtieth of a second. Offline only: never while a network scene runs. */
static struct {
    int on, drawing, seen, steps;
    uint64_t screen;                     /* the render camera of this frame that is flown */
    long long us;
    EohPhotoPose pose, start;
    EohPhotoSpeed speed;
    uint64_t draw_tasks;                 /* what the main loop called for the drawing tasks before */
    _Alignas(16) unsigned char camera[EOH_PHOTO_CAMERA_BYTES];
} eoh_photo;
static int eoh_photo_pilot_ran;            /* the game read its pad since the last look (eoh_pad_frame) */
static int eoh_photo_possible(void) {
    if (eoh_scene_running("ccSceneNetwork")) return SPARTAN_PHOTO_ONLINE;
    static const char *const scenes[]={"ccSceneDemo","ccSceneAdvFreeWalk","ccSceneAdvStandPhmMain","ccSceneMassBattleMain",
        "ccSceneMassBattleBegin","ccSceneMassBattleRound","ccSceneGalleryModelViewer"};
    if (eoh_battle_scene[0] || eoh_battle_scene[1]) return SPARTAN_PHOTO_READY;
    for (size_t i=0;i<sizeof scenes/sizeof *scenes;++i) if (eoh_scene_running(scenes[i])) return SPARTAN_PHOTO_READY;
    return SPARTAN_PHOTO_NO_SCENE;
}
static void eoh_photo_still(int still) {
    if (!still) eoh_photo_models=eoh_photo_springs=0;      /* the springs go on from here */
    eoh_photo_flags[EOH_PHOTO_STILL]=(unsigned char)still;
    spartanportgpu_photo_hold_sound(still);
}
/* Once a main-loop frame, before anything of it runs (in place of the empty FUN_009275b0). */
static ABI void eoh_photo_frame(void) {
    const int possible=eoh_photo_possible();
    spartanportgpu_photo_report(possible);           /* ends a running one when it is not READY */
    const int want=spartanportgpu_photo_wanted();     /* 2: and its controls are not under the menu */
    if (!want) {
        if (!eoh_photo.on) return;
        eoh_photo.on=0;
        eoh_photo_flags[EOH_PHOTO_VIEWING]=0;
        eoh_photo_still(0);
        puts("Photo Mode: off");
        fflush(stdout);
        return;
    }
    const long long now=eoh_scene_us();
    EohPhotoInput in;
    if (!eoh_photo.on) {
        eoh_photo.on=1; eoh_photo.seen=0; eoh_photo.steps=0; eoh_photo.us=now;
        memset(&eoh_photo.speed,0,sizeof eoh_photo.speed);
        runtime_pad_photo(&in,1);
        eoh_photo_flags[EOH_PHOTO_VIEWING]=1;
        eoh_photo_still(1);
        return;
    }
    if (!eoh_frame_top_on && !eoh_photo_pilot_ran) pilot_frame();   /* tests: the game may not read its pad meanwhile */
    eoh_photo_pilot_ran=0;
    const unsigned pressed=spartanportgpu_photo_presses();
    if ((pressed & SPARTAN_PHOTO_NEXT) && !eoh_photo.steps) eoh_photo.steps=eoh_60fps_active ? 2 : 1;
    eoh_photo_still(eoh_photo.steps==0);
    if (eoh_photo.steps) --eoh_photo.steps;
    runtime_pad_photo(&in,0);
    const float dt=(float)(now-eoh_photo.us)/1e6f;
    eoh_photo.us=now;
    if (!eoh_photo.seen || want<2) return;
    if (pressed & SPARTAN_PHOTO_RESET) { eoh_photo.pose=eoh_photo.start; memset(&eoh_photo.speed,0,sizeof eoh_photo.speed); }
    eoh_photo_move(&eoh_photo.pose,&eoh_photo.speed,&in,dt);
}
/* In front of FUN_00a5f4f0(render camera, camera object): the camera object it goes on with. */
static ABI uint64_t eoh_photo_camera(uint64_t render, uint64_t camera) {
    /* The first screen with depth is the picture's own; effects choose it again later in the frame (FUN_008dd910). */
    if (!eoh_photo.on || !eoh_photo.drawing || (eoh_photo.screen && eoh_photo.screen!=render)) return camera;
    const unsigned char *from=(const unsigned char *)(uintptr_t)camera;
    if (from[EOH_PHOTO_FLAT] & 1) return camera;
    memcpy(eoh_photo.camera,from,sizeof eoh_photo.camera);
    if (!eoh_photo.seen) {
        float view[16], fov, eye[3];
        memcpy(view,from+EOH_PHOTO_VIEW,sizeof view); memcpy(&fov,from+EOH_PHOTO_FOV,4); memcpy(eye,from+EOH_PHOTO_EYE,12);
        if (!eoh_photo_from_view(view,fov,&eoh_photo.pose)) {
            static int told;
            if (!told++) {
                printf("Photo Mode: this camera is not understood (fov %g, view",(double)fov);
                for (int i=0;i<16;++i) printf(" %g",(double)view[i]);
                puts(")"); fflush(stdout);
            }
            return camera;
        }
        eoh_photo.start=eoh_photo.pose; eoh_photo.seen=1;
        const EohPhotoPose *p=&eoh_photo.pose;
        printf("Photo Mode: on, camera at %.1f %.1f %.1f (its own eye %.1f %.1f %.1f), yaw %.3f pitch %.3f roll %.3f, fov %.1f, side %g%s\n",
               (double)p->at[0],(double)p->at[1],(double)p->at[2],(double)eye[0],(double)eye[1],(double)eye[2],
               (double)p->yaw,(double)p->pitch,(double)p->roll,(double)p->fov,(double)p->side,p->turned ? ", turned" : "");
        fflush(stdout);
    }
    eoh_photo.screen=render;
    return eoh_photo_apply(eoh_photo.camera,&eoh_photo.pose) ? (uint64_t)(uintptr_t)eoh_photo.camera : camera;
}
/* The main loop's drawing tasks, while Photo Mode is on. 0x71 and 0x75 begin and end the flat screen: they stay. */
static ABI void eoh_photo_draw(uint64_t self, uint32_t from, uint32_t to, int32_t scaled) {
    typedef ABI void (*Tasks)(uint64_t,uint32_t,uint32_t,int32_t);
    const Tasks run=(Tasks)(uintptr_t)eoh_photo.draw_tasks;
    eoh_photo.drawing=1; eoh_photo.screen=0;
    run(self,from,0x6f,scaled);
    run(self,0x71,0x71,scaled);
    run(self,0x74,to,scaled);
    eoh_photo.drawing=0;
}
/* s: goes to `on` while the flag is set, else to `off` with everything as the caller left it (rax is free at a call). */
static unsigned eoh_photo_fork(unsigned char *s, int flag, uint64_t on, uint64_t off) {
    const uint64_t at=(uint64_t)(uintptr_t)(eoh_photo_flags+flag);
    unsigned n=0;
    s[n++]=0x48; s[n++]=0xb8; memcpy(s+n,&at,8); n+=8;                          /* mov rax,&flag */
    s[n++]=0x80; s[n++]=0x38; s[n++]=0;                                         /* cmp byte [rax],0 */
    s[n++]=0x75; s[n++]=14;                                                     /* jne on */
    s[n++]=0xff; s[n++]=0x25; memset(s+n,0,4); n+=4; memcpy(s+n,&off,8); n+=8;  /* jmp off */
    if (!on) { s[n++]=0xc3; return n; }                                         /* ret: left out */
    s[n++]=0xff; s[n++]=0x25; memset(s+n,0,4); n+=4; memcpy(s+n,&on,8); n+=8;   /* jmp on */
    return n;
}
static void eoh_photo_install(uint64_t size) {
    if (!gpu_enabled) return;
    const char *off=getenv("SPARTAN_EOH_PHOTO");
    if (off && !strcmp(off,"0")) return;
    enum { TOP=0x9258a8, DRAW=0x925912, CAMERA=0xa5f4f0, UI=0x987110 };
    static const struct { uint32_t site; unsigned char call[5]; } calls[4]={
        {TOP,{0xe8,0x03,0x1d,0,0}},                  /* call FUN_009275b0 (empty) */
        {0x9258d9,{0xe8,0x02,0xe5,0xff,0xff}},       /* call FUN_00923de0: events */
        {0x9258e2,{0xe8,0xc9,0x71,0x04,0}},          /* call FUN_0096cab0: the scene */
        {0x9258fa,{0xe8,0x01,0x96,0x04,0}}};         /* call FUN_0096ef00: tasks 0x02 to 0x4f */
    static const unsigned char camera[6]={0x55,0x48,0x89,0xe5,0x41,0x57}, ui[6]={0x55,0x48,0x89,0xe5,0x41,0x56};
    int same=CAMERA+6<=size && !memcmp(image+CAMERA,camera,6) && !memcmp(image+UI,ui,6) && image[DRAW]==0xe8 && image[0x9275b0]==0xc3;
    for (int i=0;i<4 && same;++i) same=!memcmp(image+calls[i].site,calls[i].call,5);
    if (!same) { puts("Photo Mode: unavailable (unexpected code)"); return; }
    int32_t rel;
    memcpy(&rel,image+DRAW+1,4);
    eoh_photo.draw_tasks=(uint64_t)(uintptr_t)(image+DRAW+5)+(uint64_t)(int64_t)rel;   /* the game's, or online eoh_draw_tasks */
    unsigned char *s=allocate(page_size), *stub[6];
    unsigned n=0;
    stub[0]=eoh_host_thunk(s,(const void *)eoh_photo_frame); n=64;
    for (int i=1;i<4;++i) {
        memcpy(&rel,calls[i].call+1,4);
        stub[i]=s+n;
        eoh_photo_fork(s+n,EOH_PHOTO_STILL,0,(uint64_t)(uintptr_t)(image+calls[i].site+5)+(uint64_t)(int64_t)rel);
        n+=64;
    }
    stub[4]=s+n;
    eoh_photo_fork(s+n,EOH_PHOTO_VIEWING,(uint64_t)(uintptr_t)eoh_photo_draw,eoh_photo.draw_tasks);
    n+=64;
    /* ccUiManager::Draw_Game: returns at once, else its moved first instructions. */
    unsigned char *const ui_stub=s+n, *const ui_body=s+n+64;
    eoh_photo_fork(ui_stub,EOH_PHOTO_VIEWING,0,(uint64_t)(uintptr_t)ui_body);
    const uint64_t ui_back=(uint64_t)(uintptr_t)(image+UI+6), camera_back=(uint64_t)(uintptr_t)(image+CAMERA+6), host=(uint64_t)(uintptr_t)eoh_photo_camera;
    memcpy(ui_body,ui,6); memcpy(ui_body+6,"\xff\x25\0\0\0\0",6); memcpy(ui_body+12,&ui_back,8);
    n+=128;
    /* FUN_00a5f4f0: rdi stays, rsi becomes what eoh_photo_camera returns. */
    unsigned char *const cam=s+n;
    unsigned k=0;
    static const unsigned char keep[]={0x57,0x56,0x48,0x83,0xec,0x08,0x48,0xb8}; /* push rdi; push rsi; sub rsp,8; mov rax,host */
    static const unsigned char back[]={0xff,0xd0,0x48,0x83,0xc4,0x08,0x5e,0x5f,0x48,0x89,0xc6}; /* call rax; add rsp,8; pop rsi; pop rdi; mov rsi,rax */
    memcpy(cam,keep,sizeof keep); k=sizeof keep; memcpy(cam+k,&host,8); k+=8;
    memcpy(cam+k,back,sizeof back); k+=sizeof back;
    memcpy(cam+k,camera,6); k+=6; memcpy(cam+k,"\xff\x25\0\0\0\0",6); k+=6; memcpy(cam+k,&camera_back,8);
    protect(s,page_size,1|4);
    const uint32_t sites[5]={calls[0].site,calls[1].site,calls[2].site,calls[3].site,DRAW};
    unsigned char *page=(unsigned char *)((uintptr_t)(image+TOP) & ~(uintptr_t)0xfff);
    protect(page,0x2000,1|2|4);
    for (int i=0;i<5;++i) {
        const int64_t d=(int64_t)(uintptr_t)stub[i]-(int64_t)(uintptr_t)(image+sites[i]+5);
        if (d<INT32_MIN || d>INT32_MAX) fail("Photo Mode stub out of call range");
        rel=(int32_t)d; memcpy(image+sites[i]+1,&rel,4);
    }
    protect(page,0x2000,1|4);
    const struct { uint32_t at; unsigned char *to; } entries[2]={{UI,ui_stub},{CAMERA,cam}};
    for (int i=0;i<2;++i) {
        page=(unsigned char *)((uintptr_t)(image+entries[i].at) & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        const int ok=install_jump(entries[i].at,6,entries[i].to);
        protect(page,0x2000,1|4);
        if (!ok) fail("Photo Mode stub out of jump range");
    }
    /* 60 FPS installed it already; at 30 FPS the game's own step, only repeatable. */
    if (!eoh_cloth_install()) puts("Photo Mode: hair and cloth go on moving (unexpected code)");
    puts("Photo Mode: ready (Game > Photo Mode, F10)");
}
static void eoh_pad_frame(uint32_t buttons) {
    eoh_photo_pilot_ran=1;
    if (!eoh_frame_top_on) pilot_frame();   /* offline tests: the autopilot (online it runs at the main loop's top) */
    eoh_menu_pad_frame();
    if (eoh_trace_on) eoh_trace_pad(buttons);
    eoh_cheats_frame();
    eoh_presence_scan_frame();
    eoh_presence_fighters_frame();
    eoh_fps_sites_frame();
    eoh_demo_frame_tick();
}
static void eoh_cheats_install(uint64_t size) {
    static const unsigned char team_get[9]={0x55,0x48,0x89,0xe5,0x89,0xf8,0x83,0xf8,0x03};       /* push rbp; mov rbp,rsp; mov eax,edi; cmp eax,3 */
    if (!gpu_enabled || EOH_TEAM_GET+9>size || memcmp(image+EOH_TEAM_GET,team_get,9)) {
        puts("Runtime: test cheats unavailable (unexpected code)");
        return;
    }
    eoh_full_gauge=spartanportgpu_eoh_full_gauge_flag();
    eoh_health_team=spartanportgpu_eoh_health_team_flag();
    eoh_health_other=spartanportgpu_eoh_health_other_flag();
    eoh_abilities_ready=spartanportgpu_eoh_abilities_ready_flag();
    eoh_full_gauge_other=spartanportgpu_eoh_full_gauge_other_flag();
    eoh_cpu_still=spartanportgpu_eoh_cpu_still_flag();
    eoh_partner_still=spartanportgpu_eoh_partner_still_flag();
    eoh_dummy_install();
    eoh_damage_install(size);
    spartanportgpu_eoh_cheats_status(1);
    runtime_pad_trace_hook=eoh_pad_frame;
    printf("Runtime: cheats ready (Options > Cheats); full HH gauge %s, health %s/%s, abilities %s\n",
           *eoh_full_gauge ? "on" : "off",*eoh_health_team ? "on" : "off",*eoh_health_other ? "on" : "off",
           *eoh_abilities_ready ? "on" : "off");
}

/* SPARTAN_EOH_VIEW_LOG=1 (diagnostic for SPARTAN_EOH_RENDER_SIZE): one "View:" line per distinct
 * call of the game's viewport setter (FUN_00ca5860), scissor setter (FUN_00ca5a10), orthographic
 * projection (FUN_00ca9850) and off-centre perspective projection (FUN_00ca96a0), with their float
 * arguments and the caller's image offset. The stubs keep xmm0-xmm5, rdi and rsi. */
static uint64_t eoh_view_image_size;
static ABI void eoh_view_log(uint32_t kind, uint64_t caller, float a, float b, float c, float d, float e, float f) {
    static struct { uint32_t kind; uint64_t at; float v[6]; } seen[600];
    static unsigned count;
    static volatile long busy;
    static const char *const names[4]={"viewport","scissor","ortho","frustum"};
    const uint64_t at=caller-(uint64_t)(uintptr_t)image;
    const float v[6]={a,b,c,d,kind==1 ? 0 : e,kind==1 ? 0 : f};
    if (__sync_lock_test_and_set(&busy,1)) return;
    unsigned i=0;
    for (;i<count;++i) if (seen[i].kind==kind && seen[i].at==at && !memcmp(seen[i].v,v,sizeof v)) break;
    if (i==count && count<sizeof seen/sizeof *seen) {
        seen[count].kind=kind; seen[count].at=at; memcpy(seen[count].v,v,sizeof v); ++count;
        printf("View: %s %g %g %g %g %g %g caller=0x%llx\n",names[kind&3],v[0],v[1],v[2],v[3],v[4],v[5],
               at<eoh_view_image_size ? (unsigned long long)at : 0ull);
        fflush(stdout);
    }
    __sync_lock_release(&busy);
}
static void eoh_view_log_install(uint64_t size) {
    const char *e=getenv("SPARTAN_EOH_VIEW_LOG");
    if (!e || strcmp(e,"1")) return;
    /* length: bytes replaced; lea: the first instruction is "lea rax,[rip+disp]" (7 bytes), replayed
     * as "mov rax,imm64"; else the bytes are replayed as they are. */
    static const struct { uint64_t at; uint32_t kind; unsigned char length, lea, code[7]; } hooks[]={
        {0xca5860,0,7,1,{0x48,0x8d,0x05,0x39,0xa0,0x60,0x01}},
        {0xca5a10,1,7,1,{0x48,0x8d,0x05,0x89,0x9e,0x60,0x01}},
        {0xca9850,2,6,0,{0x55,0x48,0x89,0xe5,0x53,0x50}},
        {0xca96a0,3,6,0,{0x55,0x48,0x89,0xe5,0x53,0x50}}};
    const size_t count=sizeof(hooks)/sizeof(*hooks);
    for (size_t i=0;i<count;++i)
        if (hooks[i].at+hooks[i].length>size || memcmp(image+hooks[i].at,hooks[i].code,hooks[i].length)) {
            printf("Runtime: view log unavailable: unexpected code at 0x%" PRIx64 "\n",hooks[i].at);
            return;
        }
    static const unsigned char save[]={0x48,0x83,0xec,0x78,                       /* sub rsp,0x78 */
        0x0f,0x11,0x04,0x24, 0x0f,0x11,0x4c,0x24,0x10, 0x0f,0x11,0x54,0x24,0x20,   /* movups [rsp+..],xmm0-2 */
        0x0f,0x11,0x5c,0x24,0x30, 0x0f,0x11,0x64,0x24,0x40, 0x0f,0x11,0x6c,0x24,0x50, /* xmm3-5 */
        0x48,0x89,0x7c,0x24,0x60, 0x48,0x89,0x74,0x24,0x68,                        /* mov [rsp+0x60],rdi / +0x68,rsi */
        0xbf};                                                                     /* mov edi,kind */
    static const unsigned char call[]={0x48,0x8b,0x74,0x24,0x78,                  /* mov rsi,[rsp+0x78]: caller */
        0x48,0xb8};                                                                /* mov rax,host */
    static const unsigned char restore[]={0xff,0xd0,                              /* call rax */
        0x0f,0x10,0x04,0x24, 0x0f,0x10,0x4c,0x24,0x10, 0x0f,0x10,0x54,0x24,0x20,
        0x0f,0x10,0x5c,0x24,0x30, 0x0f,0x10,0x64,0x24,0x40, 0x0f,0x10,0x6c,0x24,0x50,
        0x48,0x8b,0x7c,0x24,0x60, 0x48,0x8b,0x74,0x24,0x68,
        0x48,0x83,0xc4,0x78};                                                      /* add rsp,0x78 */
    unsigned char *stubs=allocate(page_size);
    unsigned used=0;
    uint64_t entry[sizeof(hooks)/sizeof(*hooks)];
    for (size_t i=0;i<count;++i) {
        unsigned char *s=stubs+used;
        unsigned n=0;
        entry[i]=used;
        memcpy(s+n,save,sizeof save); n+=sizeof save;
        memcpy(s+n,&hooks[i].kind,4); n+=4;
        memcpy(s+n,call,sizeof call); n+=sizeof call;
        const uint64_t host=(uint64_t)(uintptr_t)eoh_view_log; memcpy(s+n,&host,8); n+=8;
        memcpy(s+n,restore,sizeof restore); n+=sizeof restore;
        if (hooks[i].lea) {
            int32_t disp; memcpy(&disp,hooks[i].code+3,4);
            const uint64_t target=(uint64_t)(uintptr_t)(image+hooks[i].at+7+(int64_t)disp);
            s[n++]=0x48; s[n++]=0xb8; memcpy(s+n,&target,8); n+=8;                 /* mov rax,target */
        } else {
            memcpy(s+n,hooks[i].code,hooks[i].length); n+=hooks[i].length;
        }
        const uint64_t resume=(uint64_t)(uintptr_t)(image+hooks[i].at+hooks[i].length);
        s[n++]=0xff; s[n++]=0x25; memset(s+n,0,4); n+=4; memcpy(s+n,&resume,8); n+=8; /* jmp [rip+0] */
        used=(used+n+15)&~15u;
    }
    protect(stubs,page_size,1|4);
    for (size_t i=0;i<count;++i) {
        unsigned char *page=(unsigned char *)((uintptr_t)(image+hooks[i].at) & ~(uintptr_t)0xfff);
        protect(page,0x2000,1|2|4);
        const int ok=install_jump(hooks[i].at,hooks[i].length,stubs+entry[i]);
        protect(page,0x2000,1|4);
        if (!ok) fail("view log stub out of jump range");
    }
    eoh_view_image_size=size;
    printf("Runtime: view log on (SPARTAN_EOH_VIEW_LOG=1)\n");
}

/* Damage dealt/taken and green/blue/gold orb multipliers (src/damage_hook.h, src/orb_hook.h):
 * the stubs read the menu's floats directly, so changes apply on the next hit or pickup. */
static void install_stat_multipliers(Segment *segments, uint64_t count, uint64_t size) {
    const uint64_t damage_at = spartanport_signature_find(image, size, &spartanport_damage_site);
    const uint64_t pickup_at = spartanport_signature_find(image, size, &spartanport_orb_pickup_site);
    int damage = damage_at != UINT64_MAX && mapped(segments, count, damage_at, SPARTAN_DAMAGE_HOOK_LENGTH) &&
                 spartanport_damage_signature_match(image + damage_at, size - damage_at);
    int pickup = pickup_at != UINT64_MAX && mapped(segments, count, pickup_at, SPARTAN_ORB_PICKUP_LENGTH) &&
                 spartanport_orb_pickup_signature_match(image + pickup_at, size - pickup_at);
    unsigned char *stubs = damage || pickup ? allocate(page_size) : NULL;
    if (damage) {
        spartanport_damage_build_stub(stubs, spartanport_damage_multiplier(1), spartanport_damage_multiplier(0),
                               (uintptr_t)(image + damage_at + SPARTAN_DAMAGE_HOOK_LENGTH));
    }
    if (pickup) {
        spartanport_orb_pickup_build_stub(stubs + 256, spartanport_orb_pickup_multiplier(0), spartanport_orb_pickup_multiplier(1),
                                   spartanport_orb_pickup_multiplier(2),
                                   (uintptr_t)(image + pickup_at + SPARTAN_ORB_PICKUP_LENGTH));
    }
    if (stubs) protect(stubs, page_size, 5);
    damage = damage && install_jump(damage_at, SPARTAN_DAMAGE_HOOK_LENGTH, stubs);
    pickup = pickup && install_jump(pickup_at, SPARTAN_ORB_PICKUP_LENGTH, stubs + 256);
    spartanport_stat_multipliers_status(damage, pickup);
    printf("Multipliers: damage %s, green/blue/gold orbs %s\n", damage ? "ready" : "unavailable",
           pickup ? "ready" : "unavailable");
}
/* Options > Graphics (src/graphics_hook.h): bloom and motion blur, toggled live through bytes the
 * settings own. A site whose code does not match leaves its row "Unavailable". */
extern uintptr_t spartanport_graphics_flag(unsigned id);
extern void spartanport_graphics_status(unsigned id);
static void install_graphics(Segment *segments, uint64_t count, uint64_t size) {
    const uint64_t blur_at = spartanport_signature_find(image, size, &spartanport_motion_blur_site);
    const uint64_t bloom_at = spartanport_signature_find(image, size, &spartanport_bloom_site);
    const uint64_t shadows_at = spartanport_signature_find(image, size, &spartanport_shadows_site);
    int shadows = shadows_at != UINT64_MAX && mapped(segments, count, shadows_at, SPARTAN_SHADOWS_HOOK_LENGTH) &&
                  spartanport_motion_blur_signature_match(image + shadows_at, size - shadows_at);
    int blur = blur_at != UINT64_MAX && mapped(segments, count, blur_at, SPARTAN_MOTION_BLUR_HOOK_LENGTH) &&
               spartanport_motion_blur_branch_match(image + blur_at, size - blur_at);
    int bloom = bloom_at != UINT64_MAX && mapped(segments, count, bloom_at, SPARTAN_BLOOM_HOOK_LENGTH) &&
                spartanport_bloom_signature_match(image + bloom_at, size - bloom_at);
    uint64_t epilogue = 0;
    if (blur) {
        epilogue = spartanport_motion_blur_epilogue(image, blur_at);
        blur = mapped(segments, count, blur_at + SPARTAN_MOTION_BLUR_HOOK_LENGTH, 1) &&
               mapped(segments, count, epilogue, 1);
    }
    if (!blur && !bloom && !shadows) {
        puts("Graphics: bloom, motion blur and shadows toggles unavailable (code not found in this eboot.bin)");
        return;
    }
    unsigned char *stubs = allocate(page_size);
    if (blur)
        spartanport_motion_blur_build_stub(stubs, spartanport_graphics_flag(SPARTAN_GRAPHICS_MOTION_BLUR),
                                           (uintptr_t)(image + blur_at + SPARTAN_MOTION_BLUR_HOOK_LENGTH),
                                           (uintptr_t)(image + epilogue));
    if (bloom) {
        uintptr_t menus[3] = {0};
        for (unsigned m = 0; m < 3; ++m)
            if (menu_flags_at[m]) menus[m] = (uintptr_t)(image + menu_flags_at[m]);
        if (!menus[0] && !menus[1] && !menus[2])
            puts("Graphics: bloom stays off in menus too (menu flags not found in this eboot.bin)");
        spartanport_bloom_build_stub(stubs + 256, spartanport_graphics_flag(SPARTAN_GRAPHICS_BLOOM), menus,
                                     (uintptr_t)(image + bloom_at + SPARTAN_BLOOM_HOOK_LENGTH));
    }
    if (shadows)
        spartanport_shadows_build_stub(stubs + 768, spartanport_graphics_flag(SPARTAN_GRAPHICS_SHADOWS),
                                       (uintptr_t)(image + shadows_at + SPARTAN_SHADOWS_HOOK_LENGTH));
    protect(stubs, page_size, 5);
    blur = blur && install_jump(blur_at, SPARTAN_MOTION_BLUR_HOOK_LENGTH, stubs);
    bloom = bloom && install_jump(bloom_at, SPARTAN_BLOOM_HOOK_LENGTH, stubs + 256);
    shadows = shadows && install_jump(shadows_at, SPARTAN_SHADOWS_HOOK_LENGTH, stubs + 768);
    if (blur) spartanport_graphics_status(SPARTAN_GRAPHICS_MOTION_BLUR);
    if (bloom) spartanport_graphics_status(SPARTAN_GRAPHICS_BLOOM);
    if (shadows) spartanport_graphics_status(SPARTAN_GRAPHICS_SHADOWS);
    printf("Graphics: bloom toggle %s, motion blur toggle %s, shadows toggle %s\n", bloom ? "ready" : "unavailable",
           blur ? "ready" : "unavailable", shadows ? "ready" : "unavailable");
}
/* The pause menu's "Exit to Desktop" row (src/menu_hook.h). Ends the process as the restart
 * does: GPU, audio and guest threads are still running, so no destructors. */
static void menu_quit(void) {
    puts("Pause menu: Exit to Desktop");
    spartanportgpu_flush_cache();
    fflush(NULL);
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(),0);
#endif
    _exit(0);
}
/* Same provider ABI as the interpreter's original vtable call. No VM arguments are consumed. */
static void ABI menu_setting(void *self, uint16_t function, uint64_t *result, void *args) {
    (void)self;
    (void)args;
    *result = function >= 0xffd ? (uint64_t)spartanportgpu_enemy_health_bar(function == 0xffd)
                              : spartanportgpu_native_setting(function);
    if (function == 0xfcb && *result) runtime_restart();
}
static const uintptr_t menu_vtable[4] = {0, 0, 0, (uintptr_t)menu_setting};
static const uintptr_t *menu_provider = menu_vtable;
/* The row comes with the hook: its copy of R_UI.WAD (scripts/pause_menu.py) is mounted over the
 * game's, and over the glyphs' copy it was made from, only once the hook is in. */
static void install_menu_exit(Segment *segments, uint64_t count, uint64_t size, const char *wad) {
    const uint64_t at = spartanport_signature_find(image, size, &spartanport_menu_site);
    if (at == UINT64_MAX || !mapped(segments, count, at, SPARTAN_MENU_HOOK_LENGTH) ||
        !spartanport_menu_signature_match(image + at, size - at)) {
        printf("Pause menu: Exit to Desktop unavailable (code not found in this eboot.bin)\n");
        return;
    }
    unsigned char *stub = allocate(page_size);
    spartanport_menu_build_stub(stub, (uintptr_t)menu_quit, (uintptr_t)(image + at + SPARTAN_MENU_HOOK_LENGTH),
                               (uintptr_t)&menu_provider);
    protect(stub, page_size, 5);
    if (!install_jump(at, SPARTAN_MENU_HOOK_LENGTH, stub)) {
        puts("Pause menu: Exit to Desktop unavailable (hook outside relative-jump range)");
        return;
    }
    runtime_file_mount("/app0/EXEC/WAD/PS4_LE/R_UI.WAD", wad);
    puts("Pause menu: Exit to Desktop ready");
}
/* G3PATCH2 (patches.py): the patches' image base, then byte writes at image offsets, applied
 * after relocation. A write may replace a whole base-relative pointer slot (60/90 FPS++ swap
 * function pointers): the patch holds the address at the patches' base, rebased here. */
static void apply_patches(const char *path, Segment *segments, uint64_t ns, const Reloc *relocs, uint64_t nr) {
    FILE *f=fopen(path,"rb");
    char magic[8];
    if (!f || fread(magic,1,8,f)!=8 || memcmp(magic,"G3PATCH2",8)) fail("invalid patch file");
    uint64_t base=read64(f), count=read64(f), bytes=0, rebased=0;
    unsigned char data[4096];
    for (uint64_t i=0;i<count;++i) {
        uint64_t offset=read64(f), length=read64(f);
        if (!length || length>sizeof(data) || !mapped(segments,ns,offset,length) || fread(data,1,length,f)!=length)
            fail("bad patch entry");
        uint64_t slots[sizeof(data)/8]; size_t nslots=0;
        for (uint64_t r=0;r<nr;++r) {
            if (!(relocs[r].target<offset+length && offset<relocs[r].target+8)) continue;
            uint64_t target=relocs[r].target, value;
            if (relocs[r].kind || target<offset || target+8>offset+length) fail("patch overlaps a relocation");
            memcpy(&value,data+(target-offset),8);
            if (value<base || !mapped(segments,ns,value-base,1)) fail("patch writes a pointer outside the image");
            slots[nslots++]=target;
        }
        memcpy(image+offset,data,length);
        for (size_t s=0;s<nslots;++s) {
            uint64_t value;
            memcpy(&value,image+slots[s],8);
            value=(uint64_t)(uintptr_t)image+(value-base);
            memcpy(image+slots[s],&value,8);
        }
        rebased+=nslots;
        bytes+=length;
    }
    if (fgetc(f)!=EOF) fail("trailing data in patch file");
    fclose(f);
    printf("Patches: %" PRIu64 " writes, %" PRIu64 " bytes applied, %" PRIu64 " pointers rebased\n",count,bytes,rebased);
}
/* Restarts the game through run.sh (the settings menu: a new render resolution is a patch
 * applied at start). Descriptors are closed first so the old GPU device and its memory are
 * released before the new process opens its own. */
void runtime_restart(void) {
    spartanportgpu_flush_cache();
    fflush(NULL);
#ifdef _WIN32
    /* run.py sets SPARTAN_RESTART_COMMAND: the launch command line, started again (new patches). */
    const char *command=getenv("SPARTAN_RESTART_COMMAND");
    puts("Runtime: restarting through run.py");
    if (!command || !*command) { fputs("runtime_restart: SPARTAN_RESTART_COMMAND is not set\n",stderr); _exit(1); }
    char *line=_strdup(command);
    /* Same output handles: a launcher reading the game's log keeps reading the new launch. */
    STARTUPINFOA startup={.cb=sizeof(startup),.dwFlags=STARTF_USESTDHANDLES,
                          .hStdInput=GetStdHandle(STD_INPUT_HANDLE),.hStdOutput=GetStdHandle(STD_OUTPUT_HANDLE),
                          .hStdError=GetStdHandle(STD_ERROR_HANDLE)};
    PROCESS_INFORMATION process;
    if (!line || !CreateProcessA(NULL,line,NULL,NULL,TRUE,0,NULL,NULL,&startup,&process)) {
        fprintf(stderr,"runtime_restart: CreateProcess failed (%lu)\n",GetLastError()); _exit(1);
    }
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
    /* The new launch waits for this process's GPU device to go away (run.py --after). */
    TerminateProcess(GetCurrentProcess(),0);
#else
    const char *command = getenv("SPARTAN_RESTART_COMMAND");
    syscall(SYS_close_range, 3u, ~0u, 0u);
    if (command && *command) {
        puts("Runtime: restarting through SPARTAN_RESTART_COMMAND");
        execl("/bin/sh", "sh", "-c", command, (char *)NULL);
    } else {
        puts("Runtime: restarting through run.sh");
        execlp("bash", "bash", "run.sh", (char *)NULL);
    }
    perror("runtime_restart: exec");
    _exit(1);
#endif
}

/* The guest code needs the PS4's instruction sets (#33, #66); SPARTAN_CPU_CHECK=0 skips this. A
 * missing fatal set prints STOP and returns 0; the rewritable ones go to cpu_missing_sets, named
 * in missing. */
static int cpu_supported(char *missing, size_t size) {
    missing[0] = 0;
    const char *check = getenv("SPARTAN_CPU_CHECK");
    if (check && !strcmp(check, "0")) return 1;
    const CpuFeatureWords words = cpu_feature_words();
    if (cpu_missing_fatal(words, missing, size)) {
        printf("STOP: this CPU lacks instruction sets the game's code uses: %s "
               "(Intel Sandy Bridge 2011 or newer, or AMD FX or newer, is needed)\n", missing);
        return 0;
    }
    cpu_missing_sets = cpu_missing_rewritable(words, missing, size);
    return 1;
}

/* --displays: the monitors a launcher can offer, one TSV line each on stdout so a machine can parse
 * them: index, name, primary, x, y, width, height. The index is the position in SDL_GetDisplays(),
 * the same value SPARTAN_MONITOR carries; SDL_DisplayID is per process and never printed. TAB, CR and
 * LF in a name would break the columns or the lines, so they are printed as spaces. Diagnostics go
 * to stderr and stdout stays empty when the enumeration fails. */
static int describe_displays(void) {
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        fprintf(stderr, "Displays: cannot initialize SDL video: %s\n", SDL_GetError());
        return 1;
    }
    int count = 0;
    SDL_DisplayID *displays = SDL_GetDisplays(&count);
    if (!displays) {
        fprintf(stderr, "Displays: cannot enumerate displays: %s\n", SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return 1;
    }
    if (count == 0) {
        /* A valid enumeration with no monitors is not a failure: no line, no error code. */
        fprintf(stderr, "Displays: none\n");
        SDL_free(displays);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return 0;
    }
    /* 0 when SDL cannot tell: no display matches, so no line claims to be the primary. */
    const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
    if (!primary) fprintf(stderr, "Displays: no primary display reported: %s\n", SDL_GetError());
    for (int i = 0; i < count; ++i) {
        SDL_Rect bounds;
        if (!SDL_GetDisplayBounds(displays[i], &bounds)) {
            /* Reported and left out: a line with invented geometry would lie to the launcher. */
            fprintf(stderr, "Displays: display %d has no bounds: %s\n", i, SDL_GetError());
            continue;
        }
        const char *name = SDL_GetDisplayName(displays[i]);
        char fallback[32];
        if (!name || !name[0]) {
            snprintf(fallback, sizeof(fallback), "Display %d", i);
            name = fallback;
        }
        printf("%d\t", i);
        for (const char *at = name; *at; ++at)
            putchar(*at == '\t' || *at == '\r' || *at == '\n' ? ' ' : *at);
        printf("\t%d\t%d\t%d\t%d\t%d\n", displays[i] == primary, bounds.x, bounds.y, bounds.w, bounds.h);
    }
    SDL_free(displays);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
#ifndef _WIN32
    /* Keep host heap objects handed to the guest (thread handles, TLS) in the
       non-PIE brk heap, i.e. below 1 TiB: the guest packs pointers into 40 bits. */
    mallopt(M_ARENA_MAX,1);
    mallopt(M_MMAP_THRESHOLD,32*1024*1024);
#endif
    /* The launcher's first step: link the player's game files (no Python). */
    if (argc == 4 && !strcmp(argv[1], "--prepare")) return prepare_game(argv[2], argv[3], 0);
    if (argc == 3 && !strcmp(argv[1], "--check-game")) return check_game(argv[2]);
    if (argc == 2 && !strcmp(argv[1], "--vulkan-only")) return vulkan_smoke();
    char missing[128];
    if (argc == 2 && !strcmp(argv[1], "--cpu-features")) {
        if (!cpu_supported(missing, sizeof missing)) return 20;
        if (cpu_missing_sets) printf("CPU: missing %s\n", missing);
        else puts("CPU: complete");
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--gamepad")) {
        /* Before the memory reservation: this only asks SDL, nothing of the game is set up yet. */
        runtime_pad_describe();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--displays")) {
        /* Before the memory reservation: this only asks SDL, nothing of the game is set up yet. */
        return describe_displays();
    }
#ifdef _WIN32
    /* The PS4 user range must stay free of host allocations (GPU driver, heaps), and the guest
     * TCB needs one of the 64 TEB TLS slots before DLLs (Vulkan drivers) take them. */
    runtime_memory_reserve();
    runtime_thread_tcb_offset();
#endif
    int cpu_only = 0, strict_imports = 0, check_imports = 0;
    unsigned timeout_seconds = 10;
    const char *content_profile=NULL, *app0=NULL, *user_dir=NULL, *patch_file=NULL, *isa_file=NULL, *pause_menu=NULL;
    const char *mounts[24]; int mount_count=0;  /* glyphs (3) and the switch attack tutorials (16) */
    for (int i = 2; i < argc; ++i) {
        if (!strcmp(argv[i], "--cpu-only")) cpu_only = 1;
        else if (!strcmp(argv[i], "--strict-imports")) strict_imports = 1;
        else if (!strcmp(argv[i], "--check-imports")) check_imports = 1;
        else if (!strcmp(argv[i], "--content-profile") && i+1<argc) content_profile=argv[++i];
        else if (!strcmp(argv[i], "--app0") && i+1<argc) app0=argv[++i];
        else if (!strcmp(argv[i], "--user") && i+1<argc) user_dir=argv[++i];
        else if (!strcmp(argv[i], "--patches") && i+1<argc) patch_file=argv[++i];
        else if (!strcmp(argv[i], "--isa-rewrite") && i+1<argc) isa_file=argv[++i];
        else if (!strcmp(argv[i], "--pause-menu") && i+1<argc) pause_menu=argv[++i];
        else if (!strcmp(argv[i], "--mount") && i+1<argc) {
            /* guest=host; the guest part never has '=', so the first one splits */
            const char *spec=argv[++i], *eq=strchr(spec,'=');
            if (mount_count==24 || !eq || eq==spec || !eq[1]) { fprintf(stderr, "Bad --mount (guest=host, at most 24): %s\n", spec); return 1; }
            mounts[mount_count++]=spec;
        }
        else if (!strcmp(argv[i], "--timeout") && i+1<argc) timeout_seconds=(unsigned)strtoul(argv[++i],NULL,10);
        else { fprintf(stderr, "Unknown option: %s\n", argv[i]); return 1; }
    }
    if (argc < 2) {
        fprintf(stderr, "Usage: %s boot.bin [--cpu-only] [--strict-imports] [--check-imports] [--content-profile file] [--app0 dir] [--user dir] [--patches file] [--isa-rewrite file] [--pause-menu R_UI.WAD] [--mount guest=host]... [--timeout seconds] | --vulkan-only | --cpu-features | --gamepad | --displays\n", argv[0]);
        return 1;
    }
    if (!cpu_supported(missing, sizeof missing)) return 20;
    if (cpu_missing_sets) printf("CPU: missing %s\n", missing);
    /* SPARTAN_ISA_REWRITE=0 never rewrites, =1 rewrites every site; by default the sets the CPU lacks. */
    const char *policy = getenv("SPARTAN_ISA_REWRITE");
    unsigned isa_sets = policy && !strcmp(policy, "1") ? 0xffffffffu : policy && !strcmp(policy, "0") ? 0 : cpu_missing_sets;
    if (cpu_missing_sets && !isa_sets) {
        printf("STOP: this CPU lacks %s and the rewrite is disabled (SPARTAN_ISA_REWRITE=0)\n", missing);
        return 20;
    }
    if (cpu_missing_sets && !isa_file) {
        printf("STOP: this CPU lacks %s and no rewrite table matches the image\n", missing);
        return 20;
    }
    if (content_profile) {
        FILE *profile=fopen(content_profile,"rb");
        unsigned char data[28];
        if (!profile) fail("cannot open content profile");
        if (fread(data,1,sizeof(data),profile)!=sizeof(data) || fgetc(profile)!=EOF || memcmp(data,"G3CONT01",8)) fail("invalid content profile");
        fclose(profile);
        uint32_t values[5];
        for (unsigned i=0;i<5;++i) {
            unsigned char *p=data+8+i*4;
            values[i]=(uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
        }
        runtime_content_configure(values);
    }
    if (app0) {
        runtime_file_configure(app0, user_dir ? user_dir : "user");
        if (user_dir && user_dir[0]) {
#ifdef _WIN32
            _putenv_s("SPARTAN_USER_DIR", user_dir);
#else
            setenv("SPARTAN_USER_DIR", user_dir, 1);
#endif
        }
        for (int i = 0; i < mount_count; ++i) {
            const char *eq = strchr(mounts[i], '=');
            char guest[64];
            size_t glen = (size_t)(eq - mounts[i]);
            if (glen >= sizeof(guest)) { fprintf(stderr, "Cannot mount %s: guest path longer than 63 characters\n", mounts[i]); return 1; }
            memcpy(guest, mounts[i], glen); guest[glen] = 0;
            if (runtime_file_mount(guest, eq + 1)) { fprintf(stderr, "Cannot mount %s: too many mounts or host path longer than 511 characters\n", mounts[i]); return 1; }
            printf("Runtime: mount %s -> %s\n", guest, eq + 1);
        }
        // The window and taskbar show the game's own icon (sce_sys/icon0.png from the player's copy).
        char icon[4096];
        snprintf(icon,sizeof(icon),"%s/sce_sys/icon0.png",app0);
        if (!getenv("SPARTAN_WINDOW_ICON_PNG")) {
#ifdef _WIN32
            _putenv_s("SPARTAN_WINDOW_ICON_PNG", icon);
#else
            setenv("SPARTAN_WINDOW_ICON_PNG", icon, 1);
#endif
        }
        char sfo[4096], id[16]="";
        snprintf(sfo,sizeof(sfo),"%s/sce_sys/param.sfo",app0);
        if (sfo_value(sfo,"INSTALL_DIR_SAVEDATA",id,sizeof(id),NULL) || sfo_value(sfo,"TITLE_ID",id,sizeof(id),NULL))
            runtime_savedata_configure(id);
    }
    spartanportgpu_register_kernel();
#ifdef _WIN32
    SYSTEM_INFO system_info; GetSystemInfo(&system_info); page_size = system_info.dwPageSize;
    AddVectoredExceptionHandler(1, vectored_fault);
    SetUnhandledExceptionFilter(unhandled_fault);
    if (getenv("SPARTAN_STRICT_HANDLES")) {
        PROCESS_MITIGATION_STRICT_HANDLE_CHECK_POLICY strict={0};
        strict.RaiseExceptionOnInvalidHandleReference=1;
        strict.HandleExceptionsPermanentlyEnabled=1;
        if (!SetProcessMitigationPolicy(ProcessStrictHandleCheckPolicy,&strict,sizeof(strict)))
            fprintf(stderr,"SPARTAN_STRICT_HANDLES: policy not set (%lu)\n",GetLastError());
    }
    (void)timeout_seconds; /* no watchdog on Windows */
#else
    page_size = (size_t)sysconf(_SC_PAGESIZE);
    struct sigaction sa = {0}; sa.sa_sigaction = fault; sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGILL, &sa, NULL); sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGTRAP, &sa, NULL); /* int3 ISA sites */
    Dl_info self_info;
    if (dladdr((void *)main,&self_info)) exe_base=(uintptr_t)self_info.dli_fbase;
    struct sigaction dump = {0}; dump.sa_sigaction = thread_dump; dump.sa_flags = SA_SIGINFO|SA_RESTART;
    sigemptyset(&dump.sa_mask); sigaction(SIGUSR2, &dump, NULL);
    struct sigaction alarm_action = {0}; alarm_action.sa_sigaction = watchdog; alarm_action.sa_flags = SA_SIGINFO;
    sigemptyset(&alarm_action.sa_mask); sigaction(SIGALRM, &alarm_action, NULL);
    alarm(timeout_seconds); /* 0 disables the watchdog */
#endif
    FILE *f = fopen(argv[1], "rb");
    if (!f) fail("cannot open boot file; run prepare.py first");
    char magic[8];
    if (fread(magic, 1, 8, f) != 8 || (memcmp(magic, "G3PROBE1", 8) && memcmp(magic, "G3PROBE2", 8) && memcmp(magic,"G3PROBE3",8) && memcmp(magic,"G3PROBE4",8) && memcmp(magic,"G3PROBE5",8))) fail("bad boot file signature");
    uint64_t size = read64(f), entry = read64(f), ns = read64(f), nr = read64(f);
    import_count = read64(f);
    uint64_t capabilities = memcmp(magic, "G3PROBE1", 8) ? read64(f) : 0;
    if (capabilities & ~UINT64_C(1)) fail("unknown runtime capabilities");
    runtime_start(strict_imports ? 0 : capabilities);
    if (!size || size > 512*1024*1024 || entry >= size || !ns || ns > 64 || nr > 1000000 || import_count > 100000)
        fail("boot file limits exceeded");
    int multi=!memcmp(magic,"G3PROBE5",8);
    int linked=!memcmp(magic,"G3PROBE3",8) || !memcmp(magic,"G3PROBE4",8) || multi;
    int native_libc=linked && !strict_imports && (capabilities&1);
    uint64_t main_tls[4]={0};
    uint64_t nb=0,procparam=0;
    uint64_t *bindings=calloc(import_count ? import_count : 1,sizeof(*bindings));
    uint64_t *binding_kinds=calloc(import_count ? import_count : 1,sizeof(*binding_kinds));
    if (!bindings || !binding_kinds) fail("allocation failed");
    if (multi) {
        /* G3PROBE5: procparam, eboot TLS, module table, bindings (link_modules.py). */
        procparam=read64(f);
        for (int i=0;i<4;++i) main_tls[i]=read64(f);
        module_count=read64(f);
        if (!module_count || module_count>sizeof(modules)/sizeof(*modules)) fail("invalid module count");
        for (uint64_t m=0;m<module_count;++m) {
            LinkedModule *x=&modules[m];
            x->base=read64(f); x->size=read64(f); x->init=read64(f); x->tls_address=read64(f);
            x->tls_memsz=read64(f); x->tls_filesz=read64(f); x->tls_module=read64(f);
        }
        nb=read64(f);
    } else if (linked) {
        LinkedModule *x=&modules[0];
        module_count=1;
        x->base=read64(f); x->size=read64(f); x->init=read64(f);
        x->tls_address=read64(f); x->tls_memsz=read64(f); x->tls_filesz=read64(f); x->tls_module=2; nb=read64(f);
        procparam=read64(f);
        if (!memcmp(magic,"G3PROBE4",8)) for (int i=0;i<4;++i) main_tls[i]=read64(f);
    }
    if (linked) {
        if (main_tls[1]>main_tls[2] || main_tls[2]>1024*1024 || main_tls[0]>size ||
            main_tls[1]>size-main_tls[0] || (main_tls[3] & (main_tls[3]-1)) || main_tls[3]>4096)
            fail("invalid eboot TLS metadata");
        for (uint64_t m=0;m<module_count;++m) {
            LinkedModule *x=&modules[m];
            if (x->base>=size || !x->size || x->size>size-x->base || x->init<x->base || x->init-x->base>=x->size ||
                (x->tls_module && (x->tls_address>=size || x->tls_memsz>size-x->tls_address || x->tls_memsz>1024*1024 ||
                                   x->tls_filesz>x->tls_memsz || x->tls_module<2 || x->tls_module>7)))
                fail("invalid linked module metadata");
        }
        if (nb>import_count) fail("invalid binding count");
        for (uint64_t i=0;i<nb;++i) {
            uint64_t index=read64(f),address=read64(f),kind=read64(f);
            int inside=0;
            for (uint64_t m=0;m<module_count;++m)
                if (address>=modules[m].base && address-modules[m].base<modules[m].size) inside=1;
            if (index>=import_count || !inside || (kind!=1 && kind!=2) || bindings[index]) fail("invalid native binding");
            bindings[index]=address; binding_kinds[index]=kind;
        }
    }
    Segment *segments = calloc(ns, sizeof(*segments));
    Reloc *relocs = calloc(nr ? nr : 1, sizeof(*relocs));
    names = calloc(import_count ? import_count : 1, sizeof(*names));
    if (!segments || !relocs || !names) fail("allocation failed");
    for (uint64_t i = 0; i < ns; ++i) {
        segments[i].address = read64(f);
        segments[i].size = read64(f);
        segments[i].flags = read64(f);
        if (segments[i].address > size || segments[i].size > size - segments[i].address ||
            segments[i].address % page_size || segments[i].flags > 7) fail("bad segment");
    }
    if (fread(names, 128, import_count, f) != import_count) fail("truncated import names");
    for (uint64_t i = 0; i < import_count; ++i)
        if (!memchr(names[i], 0, 128)) fail("unterminated import name");
    for (uint64_t i = 0; i < nr; ++i) {
        relocs[i].target = read64(f);
        relocs[i].kind = read64(f);
        relocs[i].value = read64(f);
        relocs[i].addend = read64(f);
        if (!mapped(segments, ns, relocs[i].target, 8) || relocs[i].kind > 2 ||
            (relocs[i].kind && relocs[i].value >= import_count) ||
            (relocs[i].kind != 2 && relocs[i].addend) || relocs[i].addend >= page_size) fail("bad relocation");
    }
    for (uint64_t m=0;m<module_count;++m)
        if (!mapped(segments,ns,modules[m].init,1) || (modules[m].tls_module && !mapped(segments,ns,modules[m].tls_address,modules[m].tls_memsz)))
            fail("unmapped module metadata");
    if (module_count && !mapped(segments,ns,procparam,64)) fail("unmapped procparam");
    for (uint64_t i=0;i<import_count;++i) {
        if (!bindings[i]) continue;
        if (!mapped(segments,ns,bindings[i],1)) fail("unmapped native export");
        if (binding_kinds[i]==1) {
            int executable=0;
            for (uint64_t s=0;s<ns;++s)
                if ((segments[s].flags&1) && bindings[i]>=segments[s].address &&
                    bindings[i]-segments[s].address<segments[s].size) executable=1;
            if (!executable) fail("native function is not executable");
        }
    }
    isa_table = isa_sets && isa_file ? isa_table_load(isa_file) : NULL;
    if (!isa_table && cpu_missing_sets) { printf("STOP: this CPU lacks %s and no rewrite table matches the image\n", missing); return 20; }
    /* The stubs follow the image in the same low mapping (rel32 jmps reach them). */
    size_t stub_area = isa_table ? round_page(isa_stub_area_size(isa_table)) : 0;
    image = allocate(round_page(size) + stub_area);
    unsigned char *stubs = image + round_page(size);
    if (fread(image, 1, size, f) != size || fgetc(f) != EOF) fail("incorrect memory image size");
    fclose(f);
    find_save_preview(segments,ns,size);
    if (isa_table && isa_table_matches(isa_table, image, size)) {
        printf("STOP: this CPU lacks %s and no rewrite table matches the image\n", missing);
        return 20;
    }
    if (!cpu_only) {
        char title[128]="Eyes of Heaven", serial[16]="UNKNOWN", sfo[4096];
        uint32_t attributes=0;
        snprintf(sfo,sizeof(sfo),"%s/sce_sys/param.sfo",app0 ? app0 : ".");
        sfo_value(sfo,"TITLE",title,sizeof(title),NULL);
        sfo_value(sfo,"TITLE_ID",serial,sizeof(serial),NULL);
        sfo_value(sfo,"ATTRIBUTE",NULL,0,&attributes);
        uint64_t sdk=0;
        if (procparam) memcpy(&sdk,image+procparam+16,8); /* procparam: size, magic, count, sdk_version */
        SpartanGpuConfig gpu={title,serial,user_dir ? user_dir : "user",(uint32_t)sdk,attributes,1920,1080,app0};
        gpu_enabled=1; /* page tracking starts while the rasterizer registers guest memory */
        if (spartanportgpu_init(&gpu)) fail("GPU initialization failed");
        printf("GPU: window and Vulkan presenter ready; SDK 0x%08x, %u HLE symbols\n",(unsigned)sdk,spartanportgpu_symbol_count());
    }
#ifdef SPARTAN_ONLINE_BUILD
    /* Online mode signs in before the imports are bound, so the network imports go to the online
     * libraries. It needs the game's serial (filled by the GPU start, or here with --cpu-only). If
     * it is off or cannot start, the game runs offline as before. */
    if (spartanportnet_enabled()) {
        char title[128]="Eyes of Heaven", serial[16]="UNKNOWN", sfo[4096];
        snprintf(sfo,sizeof(sfo),"%s/sce_sys/param.sfo",app0 ? app0 : ".");
        sfo_value(sfo,"TITLE",title,sizeof(title),NULL);
        sfo_value(sfo,"TITLE_ID",serial,sizeof(serial),NULL);
        SpartanGpuConfig game={title,serial,user_dir ? user_dir : "user",0,0,1920,1080,app0};
        spartanportgpu_set_game_info(&game);
        spartanportnet_set_game_dir(app0 ? app0 : ".");   /* NP communication IDs: rankings, online storage */
        /* Same-version matching (release checklist item 8): the server keeps rooms apart by the ID a copy signs in
         * with, so the ID carries the game files' version and the port's online version, e.g. CUSA04909-0100-N1.
         * Copies that could not play a fight in step never see each other's rooms; the hello check
         * (eoh_mode_decide) stays as the second guard. */
        {
            char app_ver[16]="", digits[16]="", match_id[48];
            sfo_value(sfo,"APP_VER",app_ver,sizeof(app_ver),NULL);
            size_t k=0;
            for (const char *p=app_ver;*p && k+1<sizeof(digits);++p) if (*p>='0' && *p<='9') digits[k++]=*p;
            digits[k]=0;
            /* SPARTAN_NET_TEST_SAME_POOL=1 keeps the real online version in the ID while the hello says
             * SPARTAN_NET_TEST_VERSION: the two copies meet, so the hello refusal can be tested (run.sh --refuse) */
            const char *same_pool=getenv("SPARTAN_NET_TEST_SAME_POOL");
            const int id_version=same_pool && *same_pool=='1' ? EOH_NET_VERSION : eoh_net_version();
            snprintf(match_id,sizeof(match_id),"%s-%s-N%d",serial,k ? digits : "0000",id_version);
            spartanportnet_set_match_id(match_id);
            if (gpu_enabled) spartanportnet_set_notice_hook(eoh_net_notice);
        }
        if (!spartanportnet_start(user_dir ? user_dir : "user")) printf("Online: could not start; playing offline\n");
        else {
            spartanportgpu_set_exit_hook(spartanportnet_stop);
            /* Game > Friends in the menu (release checklist item 10) */
            if (gpu_enabled) spartanportgpu_set_friends(spartanportnet_friends_list,spartanportnet_friend_request,spartanportnet_friend_remove);
        }
    }
#endif
    unsigned char *traps = allocate(round_page((import_count + 1) * 32));
    unsigned char *data_traps = allocate((import_count + 1) * page_size);
    protect(data_traps, (import_count + 1) * page_size, 0);
    for (uint64_t i = 0; i < import_count; ++i) {
        unsigned char *t = traps + i * 32;
        /* SysV: mov edi, index; movabs rax, handler; jmp rax. No fake return values. */
        uint32_t index = (uint32_t)i;
        uintptr_t handler = (uintptr_t)unresolved;
        t[0] = 0x48; t[1] = 0x89; t[2] = 0xfe; /* mov rsi,rdi: preserve arg0 */
        t[3] = 0xbf; memcpy(t + 4, &index, 4);
        t[8] = 0x48; t[9] = 0xb8; memcpy(t + 10, &handler, 8);
        t[18] = 0xff; t[19] = 0xe0;
    }
    for (uint64_t i = 0; i < nr; ++i) {
        uintptr_t value = relocs[i].kind == 2 ? (uintptr_t)(data_traps + page_size * relocs[i].value + relocs[i].addend)
                        : relocs[i].kind == 1 ? (uintptr_t)(traps + 32 * relocs[i].value)
                        : (uintptr_t)image + relocs[i].value;
        if (relocs[i].kind) {
            uintptr_t resolved = runtime_resolve(names[relocs[i].value], relocs[i].kind == 2);
            if (resolved) value = resolved + relocs[i].addend;
            else if (native_libc && bindings[relocs[i].value]) {
                uint64_t address=bindings[relocs[i].value];
                if (binding_kinds[relocs[i].value]!=relocs[i].kind || !mapped(segments,ns,address,relocs[i].addend+1)) fail("native export kind/range mismatch");
                value=(uintptr_t)image+address+relocs[i].addend;
            }
        }
        memcpy(image + relocs[i].target, &value, 8);
    }
#ifdef SPARTAN_ONLINE_BUILD
    if (spartanportnet_enabled()) printf("Online: %u import bindings use the online libraries\n", spartanportnet_routed_count());
#endif
    if (check_imports) {
        /* Lists every import the game would stop at, without running it (needs the GPU
         * library: without --cpu-only its symbols are registered above). */
        unsigned char *checked=calloc(import_count ? import_count : 1,1);
        if (!checked) fail("allocation failed");
        uint64_t missing=0;
        for (uint64_t i=0;i<nr;++i) {
            uint64_t index=relocs[i].value;
            if (!relocs[i].kind || checked[index]) continue;
            checked[index]=1;
#ifdef SPARTAN_ONLINE_BUILD
            if (relocs[i].kind==1 && spartanportnet_resolve(names[index]))
                printf("ONLINE: %s (%s)\n",names[index],runtime_import_name(names[index]));
            else if (spartanportnet_enabled() && (strstr(names[index],"#libSceNp") || strstr(names[index],"#libSceNet") ||
                     strstr(names[index],"#libSceHttp") || strstr(names[index],"#libSceSsl")))
                printf("OFFLINE: %s (%s)\n",names[index],runtime_import_name(names[index])); /* network import keeping its offline answer */
#endif
            if (runtime_resolve(names[index],relocs[i].kind==2) || (native_libc && bindings[index])) continue;
            printf("MISSING: %s (%s)\n",names[index],runtime_import_name(names[index]));
            ++missing;
        }
        printf("Imports: %" PRIu64 " missing\n",missing);
        fflush(NULL);
        _exit(missing ? 1 : 0); /* no destructors: GPU threads are running */
    }
    if (patch_file) apply_patches(patch_file, segments, ns, relocs, nr);
    if (gpu_enabled) install_orb_multiplier(segments, ns, size);
    if (gpu_enabled) install_cheats(segments, ns, size);
    if (gpu_enabled) find_engine_fps(segments, ns, size);
    if (gpu_enabled) find_power_up_menu(segments, ns, size);
    if (gpu_enabled) install_actor_watch(segments, ns, size);
    if (gpu_enabled) install_player_hook(segments, ns, size);
    if (gpu_enabled) install_wall_seam_fix(segments, ns, size);
    if (gpu_enabled) install_stat_multipliers(segments, ns, size);
    if (gpu_enabled) install_graphics(segments, ns, size);
    if (gpu_enabled) install_auto_qte_hooks(segments, ns, size, install_qte_hooks(segments, ns, size));
    if (gpu_enabled) install_switch_hooks(segments, ns, size);
    if (gpu_enabled && pause_menu && app0) install_menu_exit(segments, ns, size, pause_menu);
#ifdef _WIN32
    printf("Guest TCB loads redirected to the TEB TLS slot: %" PRIu64 "\n", patch_tcb_loads(segments, ns));
#endif
    if (isa_table) {
        IsaReport r = isa_rewrite_apply(isa_table, image, stubs, isa_sets);
        if (r.unsupported_needed) {
            printf("STOP: this CPU lacks %s and %u sites use encodings the rewrite cannot emulate\n", missing, r.unsupported_needed);
            fflush(NULL);
            _exit(20); /* no destructors: GPU threads are running */
        }
        if (isa_sets == 0xffffffffu) printf("ISA: forced rewrite of all %u sites (SPARTAN_ISA_REWRITE=1), %u skipped\n", r.rewritten, r.skipped);
        else printf("ISA: CPU lacks %s: %u sites rewritten (%u jmp, %u relocated, %u int3), %u skipped\n",
                    missing, r.rewritten, r.jmp, r.relocated, r.int3, r.skipped);
        protect(stubs, stub_area, 5);
    }
    runtime_set_report_hook(loader_report_hook);
    protect(traps, round_page((import_count + 1) * 32), 5);
    protect(image, round_page(size), 0);
    int executable_entry = 0;
    for (uint64_t i = 0; i < ns; ++i) {
        protect(image + segments[i].address, round_page(segments[i].size), (unsigned)segments[i].flags);
        if (segments[i].flags & 1) runtime_set_guest_code(image, segments[i].address, segments[i].size);
        if ((segments[i].flags & 1) && entry >= segments[i].address && entry - segments[i].address < segments[i].size)
            executable_entry = 1;
    }
    if (!executable_entry) fail("entry is not executable");
    printf("Mapped %" PRIu64 " bytes, %" PRIu64 " segments; applied %" PRIu64 " relocations\n", size, ns, nr);
    publish_engine_fps();
    publish_power_up_menu();
    if (native_libc) {
        for (uint64_t m=0;m<module_count;++m) {
            int init_executable=0;
            for (uint64_t i=0;i<ns;++i)
                if ((segments[i].flags&1) && modules[m].init>=segments[i].address && modules[m].init-segments[i].address<segments[i].size) init_executable=1;
            if (!init_executable) fail("module init is not executable");
            if (modules[m].tls_module)
                runtime_set_module_tls(modules[m].tls_module,image+modules[m].tls_address,modules[m].tls_filesz,modules[m].tls_memsz);
        }
        runtime_set_main_tls(image+main_tls[0],main_tls[1],main_tls[2],main_tls[3]);
        runtime_thread_attach_main();
        runtime_orbis_fpu(); /* the PS4's floating-point state from the first guest code on */
        runtime_set_procparam(image+procparam);
        /* Dependencies start in link order (libc first), as the PS4 dynamic linker does. */
        for (uint64_t m=0;m<module_count;++m) {
            printf("Starting linked module %" PRIu64 " at image offset 0x%" PRIx64 "; native bindings=%" PRIu64 "\n",m,modules[m].init,nb);
            typedef int (ABI *ModuleInit)(uint64_t,void *,void *);
            int result=((ModuleInit)(image+modules[m].init))(0,NULL,NULL);
            printf("Module %" PRIu64 " initializer returned %d\n",m,result);
            if (result) fail("module initializer failed");
        }
    }
    eoh_frame_interval(image, size);
    eoh_situation_test(image, size);
    eoh_skip_logos(image, size);
    eoh_game_language(image, size);
    eoh_render_size(image, size);
    eoh_np_start_handshake(image, size);
    eoh_xfbin_end_wait(image, size);
    eoh_dlc_check_order(image, size);
    eoh_movie_close_wait(image, size);
    eoh_mods_install(image, size);
    {   /* the 60 FPS parts of these installers are recorded for switching too (eoh_mode_watch); their logs are not */
        const char *fs=getenv("SPARTAN_EOH_FPS_SITES");
        const int watch=eoh_60fps_active && !(fs && !strcmp(fs,"1"));
        if (watch) eoh_mode_watch(size,1,NULL);
        eoh_fps_sites_install(size);
        if (watch) eoh_mode_watch(size,0,"seconds-to-frames reads");
    }
    { const char *mp=getenv("SPARTAN_EOH_MENU_PAD_LOG"); if (mp && !strcmp(mp,"1")) eoh_menu_select_hook(size); }
    eoh_voice_log_install(size);
    eoh_health_log_install(size);
    eoh_rush_log_install(size);
    eoh_view_log_install(size);
    {
        const char *dl=getenv("SPARTAN_EOH_DEMO_LOG");
        const int watch=eoh_60fps_active && !(dl && !strcmp(dl,"1"));
        if (watch) eoh_mode_watch(size,1,NULL);
        eoh_demo_log_install(size);
        if (watch) eoh_mode_watch(size,0,"smooth story cutscenes");
    }
    eoh_presence_start();
    eoh_scene_log_install(size);
#ifdef SPARTAN_ONLINE_BUILD
    if (spartanportnet_enabled()) eoh_net_install(size);
#endif
    if (eoh_60fps_active || getenv("SPARTAN_EOH_CLOTH_LOG")) {
        const char *fc=getenv("SPARTAN_EOH_FIGHT_CLOTH");
        const int watch=eoh_60fps_active && !getenv("SPARTAN_EOH_CLOTH_LOG");
        eoh_fight_cloth=eoh_60fps_active && !(fc && !strcmp(fc,"0"));
        eoh_cloth_measured=1;
        if (watch) eoh_mode_watch(size,1,NULL);
        if (!eoh_cloth_install()) puts("Runtime: fight hair and cloth left alone (unexpected code)");
        else if (eoh_fight_cloth) puts("Runtime: fight hair and cloth take half steps at 60 FPS (SPARTAN_EOH_FIGHT_CLOTH=0 turns it off)");
        if (watch) eoh_mode_watch(size,0,"fight hair and cloth");
    }
    eoh_trace_install(size);
    eoh_cheats_install(size);
    eoh_photo_install(size);
    eoh_mode_check();
    eoh_mode_hello();   /* this copy's frame rate for the other players (online) */
    /* SPARTAN_EOH_DUMP_PATCHES=<file>: write the 60 FPS code cave (0x1e1bac0-0x1e1c000), then 16
     * bytes at each patched site (UI animation step 0x9716a8, LocalCountUp 0x8de7c0, state counter
     * 0xe611d0, action frame counter 0x4f1e21, the 12 duel timer clock reads of eoh_half_clock, then
     * the other state machine's counter 0x881a4e, the menu guide's two limits 0x81cf68 and 0x81d7db, the flyover camera step 0x31f872, the
     * intro fade wait 0x877142, the fight intro task 0x877a50, the gimmick task caller 0xfe2740) to <file> and stop before the game starts, so the
     * generated stubs can be disassembled without opening a game window. */
    const char *patch_dump=getenv("SPARTAN_EOH_DUMP_PATCHES");
    if (patch_dump) {
        static const uint64_t sites[]={0x9716a8,0x8de7c0,0xe611d0,0x4f1e21,
                                       0x336e9e,0x336ea8,0x336ece,0x336ed8,0x336f23,0x336f2f,
                                       0x336f5a,0x336f64,0x336f7e,0x336f88,0x337015,0x33701f,
                                       0x881a4e,0x81cf68,0x81d7db,0x31f872,0x877142,0x877a50,0xfe2740};
        FILE *f=fopen(patch_dump,"wb");
        int ok=f && fwrite(image+0x1e1bac0,1,0x540,f)==0x540;
        for (size_t i=0;ok && i<sizeof(sites)/sizeof(*sites);++i) ok=fwrite(image+sites[i],1,16,f)==16;
        if (ok && eoh_voice_stubs) ok=fwrite(eoh_voice_stubs,1,512,f)==512;   /* then the voice log stubs */
        if (ok && eoh_hitstop_stub)   /* then the hit stop stubs (3 x 64 bytes) and 0x337300-0x3373b0 */
            ok=fwrite(eoh_hitstop_stub,1,192,f)==192 && fwrite(image+0x337300,1,0xb0,f)==0xb0;
        if (ok && eoh_loop_stub)   /* then the button-mash loop stub and its site */
            ok=fwrite(eoh_loop_stub,1,48,f)==48 && fwrite(image+0x4a5ba7,1,16,f)==16;
        if (ok && eoh_rush_stub)   /* then the rush log stub and its site */
            ok=fwrite(eoh_rush_stub,1,64,f)==64 && fwrite(image+0x4fbb00,1,16,f)==16 &&
               fwrite(eoh_rush_stub+128,1,64,f)==64 && fwrite(image+0x314d90,1,16,f)==16 &&   /* hit log stub, site */
               (!eoh_repeat_stub || (fwrite(eoh_repeat_stub,1,48,f)==48 && fwrite(image+0x11365a1,1,24,f)==24)) &&
               (!eoh_sequence_stub || (fwrite(eoh_sequence_stub,1,48,f)==48 && fwrite(image+0x522ea0,1,16,f)==16)) &&   /* team-attack sequencer stub, site */   /* repeating damage stub, site */
               fwrite(eoh_rush_stub+192,1,64,f)==64 && fwrite(image+0x1127aa0,1,16,f)==16 &&
               fwrite(eoh_rush_stub+256,1,64,f)==64 && fwrite(image+0x7f7120,1,16,f)==16;   /* raw hit log stub, site */
        if (ok && eoh_down_stub)   /* last: the knockdown time stub and its site */
            ok=fwrite(eoh_down_stub,1,32,f)==32 && fwrite(image+0x4b0e4d,1,16,f)==16;
        if (ok && eoh_com_stub)   /* then the computer opponent stub and its site */
            ok=fwrite(eoh_com_stub,1,128,f)==128 && fwrite(image+0x4ff4be,1,24,f)==24;
        if (ok && eoh_reserve_stub)   /* then the stage object reservation stub and its site */
            ok=fwrite(eoh_reserve_stub,1,80,f)==80 && fwrite(image+0x4a4916,1,16,f)==16;
        if (ok && eoh_ui_steps_page)   /* then the menu step stubs (guide, fades) and the first fade site */
            ok=fwrite(eoh_ui_steps_page,1,0x500,f)==0x500 && fwrite(image+0x76baf8,1,16,f)==16;
        if (ok && eoh_blur_stub)   /* then the motion blur stub and its site */
            ok=fwrite(eoh_blur_stub,1,32,f)==32 && fwrite(image+0xa5fcb0,1,16,f)==16;
        if (ok && eoh_cut_stub)   /* then the camera cut and beat stubs (EOH_CUT_STUB bytes) and their six sites */
            ok=fwrite(eoh_cut_stub,1,EOH_CUT_STUB,f)==EOH_CUT_STUB && fwrite(image+0x9edd50,1,16,f)==16 &&
               fwrite(image+0x9edaa0,1,16,f)==16 && fwrite(image+0xad6620,1,16,f)==16 &&
               fwrite(image+0x11faf00,1,16,f)==16 && fwrite(image+0xad5760,1,16,f)==16 &&
               fwrite(image+0x9e96b0,1,32,f)==32 && fwrite(image+0x12240a8,1,24,f)==24;
        if (!f || !ok || fclose(f))
            fail("cannot write SPARTAN_EOH_DUMP_PATCHES");
        printf("Runtime: 60 FPS patches written to %s\n",patch_dump);
        fflush(NULL);
        _exit(0);
    }
    runtime_watch_start(image, size);
    runtime_hang_monitor_frames(spartanportgpu_frames_submitted);
    runtime_hang_monitor_start();
    printf("Entering original x86-64 code at guest offset 0x%" PRIx64 "\n", entry);
    entered_game=1;
    struct { uint64_t argc; const char *argv[2]; } params = {1, {"/app0/eboot.bin", NULL}};
#ifdef _WIN32
    typedef void (ABI *Entry)(void *, void (ABI *)(void));
    ((Entry)(image + entry))(&params, guest_exit);
#else
    /* The guest main thread runs on a stack below 1 TiB like PS4 stacks. */
    enum { MAIN_STACK=8*1024*1024 };
    unsigned char *stack=runtime_low_map(MAIN_STACK,PROT_READ|PROT_WRITE);
    if (!stack) fail("cannot allocate guest main stack");
    enter_on_stack(image+entry,&params,(void *)guest_exit,stack+MAIN_STACK-64);
#endif
    fail("entry unexpectedly returned");
}
