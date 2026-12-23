// SPDX-License-Identifier: GPL-2.0-or-later
/* Rollback track, step R0: is Eyes of Heaven's fight deterministic? (D:\EoH recomp\rollback-r0-notes.md)
 *
 * SPARTAN_R0=<folder> turns it on. One launch, several fights against the CPU:
 *  - Fight 1 is played by hand and RECORDED: every pad read the game makes from the first round's
 *    start (scene ccSceneBattleRoundBegin) until the battle ends (scene ccSceneBattleEnd).
 *  - Every later fight (Rematch, same characters and stage) REPLAYS that recording read for read; the
 *    controller is ignored meanwhile.
 *  - At every round start the game's random generator (MT19937, state 0x22886f0, index 0x2028f30,
 *    seeded by FUN_00af15b0) is reseeded to SPARTAN_R0_SEED+round, as online play does per round.
 *  - It is also reseeded just before the battle is built, as online play does (FUN_00783a50 seeds, then calls
 *    FUN_00872e30). Until then it runs from the clock, and what it picks lasts into the fight: which entrance is
 *    shown, and when the stage's bystanders take their next random number (FUN_000d7cd0). Two runs of one fight
 *    differed from about frame 30 on because of that. The other generator (state 0x22881b0) starts alike too.
 *  - Each pad read during a fight writes a fingerprint: read number, round, random index and a hash
 *    of the random state. Replays are compared with fight 1 as they run; the first difference and a
 *    summary per fight are printed ("R0:" lines) and every fight's fingerprints are saved to
 *    <folder>/fight-<n>.txt (and the recording to <folder>/inputs.txt).
 * SPARTAN_R0_REPLAY=0: every fight is played by hand and recorded instead (for SPARTAN_R1).
 * SPARTAN_R0_BOT=1: in recorded fights, made-up input (moves and attacks) replaces the controller.
 * The pad is read once per game frame (FUN_00cdf280 works out presses and releases against the
 * previous read), so read numbers are fight frames. Each line also keeps the host time, to check. */
#include "runtime.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#endif

enum { MT_STATE=0x22886f0, MT_INDEX=0x2028f30, MT_N=624, OTHER_RANDOM=0x22881b0 };

typedef struct { uint32_t buttons; uint8_t sticks[4], l2, r2; } R0Input;
typedef struct { uint32_t round, mt_index; uint64_t hash, fighters; } R0Print;

static unsigned char *r0_image;
static char r0_dir[512];
static uint32_t r0_seed=12345;
static int r0_fight;          /* fights started so far (1 = the recorded one) */
static int r0_active;         /* between the first round start and the battle's end */
static int r0_replay=1;       /* later fights replay fight 1 (SPARTAN_R0_REPLAY=0: they are recorded too) */
static int r0_paused;         /* the pause menu is open (scene ccSceneBattlePause) */
static uint32_t r0_round, r0_read;
static R0Input *r0_inputs; static size_t r0_input_count, r0_input_cap;
static R0Print *r0_prints; static size_t r0_print_count, r0_print_cap; /* fight 1's */
static FILE *r0_print_file, *r0_input_file;
static long long r0_first_diff;   /* -1 while replay matches */
static long long r0_start_us;

static uint32_t r0_held, r0_wrong; /* runtime_r0_guess */
static int r0_learn;              /* a replay with other buttons: take its fingerprints */
static int r0_bot;                /* SPARTAN_R0_BOT=1 */
static uint32_t r0_again;         /* step R2 rewound: reads before this one replay this fight's own recording */
static long long r0_again_diff;   /* first replayed read whose fingerprint differs, or -1 */

static int r0_recording(void) { return r0_fight==1 || !r0_replay; }
static long long now_us(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t);
    return (long long)t.tv_sec*1000000+t.tv_nsec/1000;
}

/* The game's own seeding (FUN_00af15b0), written straight into its memory. */
static void r0_reseed(uint32_t seed) {
    uint64_t *state=(uint64_t *)(r0_image+MT_STATE);
    uint32_t x=seed;
    state[0]=x;
    for (uint32_t i=1;i<MT_N;++i) {
        x=((x>>30)^x)*0x6c078965u+i;
        state[i]=x;
    }
    *(uint32_t *)(r0_image+MT_INDEX)=MT_N;
}

static uint64_t fnv(uint64_t h, const void *data, size_t n) {
    const unsigned char *p=data;
    for (size_t i=0;i<n;++i) { h^=p[i]; h*=1099511628211ull; }
    return h;
}

/* Fighter state (step R0b). Read only, through checked reads: these objects come and go between fights.
 *   DAT_02094a60 -> +0x28 -> +0xa08 is ccPlayerUnitManager (FUN_0049e120 / FUN_0049fda0); its units
 *   (ccPlayerUnit, 0x8b0 bytes, made by FUN_0049fba0) are the pointers between +0x50 and +0x58.
 *   A unit's player number is +0x104, its team +0x100. Its value table (+0x140, a std::map of uint32
 *   key -> 4-byte value, FUN_007e7d10) holds constant character parameters: hashed at round starts only.
 *   Its health object is at +0x358 (see SPARTAN_EOH_HEALTH_LOG in probe.c: current at +0x18, one
 *   bar's size at +0x84). Its 32 gauges (FUN_0049cf70: the array at +0x6e8; current at +0x18, maximum
 *   at +0x1c) behave like skill cooldowns: they empty and refill during a fight.
 *   Its active character is +0x50[+0xb0] (character+0x6140 points back at the unit); the character's
 *   position is at +0x80 (x, y, height: about 1663 on the ground; measured in the 2026-12-03 fights). */
enum { UNIT_ROOT=0x2094a60, LIFE_KEY=0x20a59b0, MAX_UNITS=8, MAX_NODES=512 };
enum { GAUGES=32 };
typedef struct { uint32_t id, team, entries, life_bits; float pos[3]; int has_pos; float health, bar; float gauge[GAUGES][2]; } R0Fighter;

static int r0_read_mem(uint64_t at, void *out, size_t n) {
    if (at<0x10000) return 0;
#ifdef _WIN32
    SIZE_T got=0;
    return ReadProcessMemory(GetCurrentProcess(),(const void *)(uintptr_t)at,out,n,&got) && got==n;
#else
    memcpy(out,(const void *)(uintptr_t)at,n);
    return 1;
#endif
}
static uint64_t r0_ptr(uint64_t at) { uint64_t v=0; return r0_read_mem(at,&v,8) ? v : 0; }

/* Calls visit(key, value) for each entry of the unit's table, in key order; returns the count. */
static uint32_t r0_table(uint64_t unit, void (*visit)(void *, uint32_t, uint32_t), void *ctx) {
    const uint64_t head=r0_ptr(unit+0x140+0x20);
    if (!head) return 0;
    uint64_t node=r0_ptr(head);            /* head's left: the smallest key */
    uint32_t count=0;
    while (node && node!=head && count<MAX_NODES) {
        uint8_t nil=1; uint32_t kv[2];
        if (!r0_read_mem(node+0x19,&nil,1) || nil || !r0_read_mem(node+0x1c,kv,8)) break;
        visit(ctx,kv[0],kv[1]); ++count;
        uint64_t right=r0_ptr(node+0x10); uint8_t right_nil=1;
        if (right && r0_read_mem(right+0x19,&right_nil,1) && !right_nil) {   /* leftmost of the right side */
            node=right;
            for (int guard=0;guard<64;++guard) {
                uint64_t left=r0_ptr(node); uint8_t left_nil=1;
                if (!left || !r0_read_mem(left+0x19,&left_nil,1) || left_nil) break;
                node=left;
            }
        } else {                                                               /* up while coming from the right */
            uint64_t parent=r0_ptr(node+8);
            for (int guard=0;guard<64 && parent && parent!=head && r0_ptr(parent+0x10)==node;++guard) {
                node=parent; parent=r0_ptr(node+8);
            }
            node=parent;
        }
    }
    return count;
}
typedef struct { uint64_t hash; uint32_t life_key, life_bits; FILE *dump; } R0TableCtx;
static void r0_table_visit(void *c, uint32_t key, uint32_t value) {
    R0TableCtx *t=c;
    uint32_t kv[2]={key,value};
    t->hash=fnv(t->hash,kv,8);
    if (key==t->life_key) t->life_bits=value;
    if (t->dump) { float f; memcpy(&f,&value,4); fprintf(t->dump,"  %08x = %08x (%g)\n",key,value,(double)f); }
}

/* The unit's 32 gauges: current and maximum (zeros for an empty slot). */
static void r0_gauges(uint64_t unit, float out[GAUGES][2]) {
    memset(out,0,sizeof(float)*GAUGES*2);
    uint64_t list[GAUGES];
    const uint64_t array=r0_ptr(unit+0x6e8);
    if (!array || !r0_read_mem(array,list,sizeof(list))) return;
    for (int i=0;i<GAUGES;++i) if (list[i]) r0_read_mem(list[i]+0x18,out[i],8);
}

/* Reads up to MAX_UNITS fighters and returns their hash (player, team, position, gauges). With a dump
 * file, also walks each value table (constant parameters, so not every frame) into it. */
static uint64_t r0_fighters(R0Fighter *out, uint32_t *count, FILE *dump) {
    uint64_t h=1469598103934665603ull;
    *count=0;
    const uint64_t root=*(const uint64_t *)(r0_image+UNIT_ROOT);
    const uint64_t battle=root ? r0_ptr(root+0x28) : 0;
    const uint64_t manager=battle ? r0_ptr(battle+0xa08) : 0;
    if (!manager) return h;
    const uint64_t first=r0_ptr(manager+0x50), last=r0_ptr(manager+0x58);
    if (!first || last<first || (last-first)/8>MAX_UNITS) return h;
    for (uint64_t slot=first;slot<last;slot+=8) {
        const uint64_t unit=r0_ptr(slot);
        if (!unit) continue;
        R0Fighter f={0};
        r0_read_mem(unit+0x104,&f.id,4); r0_read_mem(unit+0x100,&f.team,4);
        if (dump) {
            fprintf(dump," player %u (team %u):\n",f.id,f.team);
            R0TableCtx t={1469598103934665603ull,*(const uint32_t *)(r0_image+LIFE_KEY),0,dump};
            f.entries=r0_table(unit,r0_table_visit,&t);
            f.life_bits=t.life_bits;
        }
        uint32_t active=0;
        if (r0_read_mem(unit+0xb0,&active,4) && active<8) {
            const uint64_t character=r0_ptr(unit+0x50+active*8ull);
            f.has_pos=character && r0_read_mem(character+0x80,f.pos,12);
        }
        r0_gauges(unit,f.gauge);
        const uint64_t health=r0_ptr(unit+0x358);
        if (health) { r0_read_mem(health+0x18,&f.health,4); r0_read_mem(health+0x84,&f.bar,4); }
        if (dump) {
            fprintf(dump,"  health %g (bar %g)\n",(double)f.health,(double)f.bar);
            if (f.has_pos) fprintf(dump,"  position %g %g %g\n",(double)f.pos[0],(double)f.pos[1],(double)f.pos[2]);
            for (int i=0;i<GAUGES;++i)
                if (f.gauge[i][0]!=0 || f.gauge[i][1]!=0)
                    fprintf(dump,"  gauge %d: %g of %g\n",i,(double)f.gauge[i][0],(double)f.gauge[i][1]);
        }
        h=fnv(h,&f.id,4); h=fnv(h,&f.team,4);
        if (f.has_pos) h=fnv(h,f.pos,12);
        h=fnv(h,&f.health,4);
        h=fnv(h,f.gauge,sizeof(f.gauge));
        if (*count<MAX_UNITS) out[(*count)++]=f;
    }
    return h;
}

/* Raw memory snapshots, to look for more live state by comparing them. Every SNAP_EVERY reads, and at
 * round starts and the fight's end, each fighter is appended to <folder>/snap-<fight>.bin:
 *   "R0SN" u32 frame, u32 player, u32 team, u32 regions, then per region: u64 address, u32 size, bytes
 *   (unreadable pages are zeros). Regions: unit, active character, gauges (current and maximum of the
 *   32, as floats; the address is the gauge list's), health object. tools/r0_snap_diff.py reads them. */
enum { SNAP_EVERY=120, CHAR_SIZE=0x6400 };
static void r0_read_pages(uint64_t at, unsigned char *out, size_t n) {
    memset(out,0,n);
    for (size_t done=0;done<n;) {
        const size_t chunk=4096-((at+done)&4095) < n-done ? 4096-((at+done)&4095) : n-done;
        r0_read_mem(at+done,out+done,chunk);
        done+=chunk;
    }
}
static void r0_snap_region(FILE *f, uint64_t at, uint32_t size) {
    static unsigned char buf[CHAR_SIZE];
    if (size>sizeof(buf)) size=sizeof(buf);
    if (at) r0_read_pages(at,buf,size); else memset(buf,0,size);
    fwrite(&at,8,1,f); fwrite(&size,4,1,f); fwrite(buf,1,size,f);
}
static void r0_snapshot(void) {
    char path[600];
    snprintf(path,sizeof(path),"%s/snap-%d.bin",r0_dir,r0_fight);
    FILE *f=fopen(path,"ab");
    if (!f) return;
    const uint64_t root=*(const uint64_t *)(r0_image+UNIT_ROOT);
    const uint64_t battle=root ? r0_ptr(root+0x28) : 0;
    const uint64_t manager=battle ? r0_ptr(battle+0xa08) : 0;
    const uint64_t first=manager ? r0_ptr(manager+0x50) : 0, last=manager ? r0_ptr(manager+0x58) : 0;
    for (uint64_t slot=first;first && last>=first && (last-first)/8<=MAX_UNITS && slot<last;slot+=8) {
        const uint64_t unit=r0_ptr(slot);
        if (!unit) continue;
        uint32_t head[5]={0x4e533052u,r0_read,0,0,4}, active=0;
        r0_read_mem(unit+0x104,&head[2],4); r0_read_mem(unit+0x100,&head[3],4);
        r0_read_mem(unit+0xb0,&active,4);
        const uint64_t character=active<8 ? r0_ptr(unit+0x50+active*8ull) : 0;
        fwrite(head,4,5,f);
        r0_snap_region(f,unit,0x8b0);
        r0_snap_region(f,character,CHAR_SIZE);
        float gauges[GAUGES][2];
        r0_gauges(unit,gauges);
        const uint64_t list=r0_ptr(unit+0x6e8);
        const uint32_t size=sizeof(gauges);
        fwrite(&list,8,1,f); fwrite(&size,4,1,f); fwrite(gauges,1,size,f);
        r0_snap_region(f,r0_ptr(unit+0x358),0x100);
    }
    fclose(f);
}

static void r0_state_dump(const char *when) {
    r0_snapshot();
    char path[600];
    snprintf(path,sizeof(path),"%s/state-%d.txt",r0_dir,r0_fight);
    FILE *f=fopen(path,"a");
    if (!f) return;
    fprintf(f,"%s (frame %u):\n",when,r0_read);
    R0Fighter fighters[MAX_UNITS]; uint32_t n;
    r0_fighters(fighters,&n,f);
    fclose(f);
    printf("R0: fight %d %s: %u fighters",r0_fight,when,n);
    for (uint32_t i=0;i<n;++i) {
        const R0Fighter *x=&fighters[i];
        printf("%s player %u team %u: position %s%.0f %.0f %.0f, health %g (bar %g)",i ? ";" : "",x->id,x->team,
               x->has_pos ? "" : "(none) ",(double)x->pos[0],(double)x->pos[1],(double)x->pos[2],
               (double)x->health,(double)x->bar);
    }
    printf("\n");
    fflush(stdout);
}

static R0Print r0_fingerprint(void) {
    R0Print p={r0_round,*(const uint32_t *)(r0_image+MT_INDEX),0,0};
    p.hash=fnv(1469598103934665603ull,r0_image+MT_STATE,MT_N*8); /* FNV-1a over the 624 state slots */
    R0Fighter fighters[MAX_UNITS]; uint32_t n;
    p.fighters=r0_fighters(fighters,&n,NULL);
    return p;
}

/* Online fights (probe.c eoh_net_frame, SPARTAN_NET_PRINTS): the same fingerprint plus the second generator, read
 * only. Nothing is reseeded or replaced, and the R0 test itself stays off. Both players' files must match line for line. */
/* A sharper per-fighter hash for the online prints: the unit (0x8b0 bytes) and its active character (CHAR_SIZE), every
 * 8-byte value but those that look like addresses (the two PCs' heaps are laid out differently). The coarse "fighters"
 * hash (position, health, gauges) showed a split only once someone moved differently, hundreds of frames late (rb-run16). */
static uint64_t r0_sharp(uint64_t at, size_t n, size_t skip) {
    static unsigned char buf[CHAR_SIZE];
    uint64_t h=1469598103934665603ull;
    if (!at || n>sizeof(buf)) return h;
    r0_read_pages(at,buf,n);
    for (size_t i=0;i+8<=n;i+=8) {
        if (i==skip) continue;
        uint64_t v; memcpy(&v,buf+i,8);
        if ((v>=0x800000000ull && v<0x2000000000ull) || v>=0x7f0000000000ull) continue;   /* guest or host addresses */
        h=fnv(h,buf+i,8);
    }
    return h;
}
/* The fight's fingerprint as one number, for the live check both players compare during the fight (probe.c
 * eoh_net_check): the columns tools/online-test/roundcmp.py compares, which every passing test had identical on both
 * PCs: the generator's index and state and the coarse fighter hash (position, health, gauges). Not the second generator
 * (cosmetic, differs between PCs) nor the sharp per-fighter hashes of the prints (fields that differ between PCs in
 * every normal match: 2026-12-14, lan-check-peeraddr, inet-run6, router-release). */
uint64_t runtime_r0_net_hash(unsigned char *image) {
    unsigned char *keep=r0_image;
    r0_image=image;
    const R0Print p=r0_fingerprint();
    r0_image=keep;
    uint64_t h=fnv(1469598103934665603ull,&p.mt_index,sizeof(p.mt_index));
    h=fnv(h,&p.hash,8);
    return fnv(h,&p.fighters,8);
}
void runtime_r0_net_print(unsigned char *image, void *file, int frame) {
    FILE *f=file;
    unsigned char *keep=r0_image;
    r0_image=image;
    const R0Print p=r0_fingerprint();
    r0_image=keep;
    fprintf(f,"%d %u %016llx %016llx %016llx",frame,p.mt_index,(unsigned long long)p.hash,
            (unsigned long long)p.fighters,(unsigned long long)*(const uint64_t *)(image+OTHER_RANDOM));
    const uint64_t root=*(const uint64_t *)(image+UNIT_ROOT);
    const uint64_t battle=root ? r0_ptr(root+0x28) : 0;
    const uint64_t manager=battle ? r0_ptr(battle+0xa08) : 0;
    const uint64_t first=manager ? r0_ptr(manager+0x50) : 0, last=manager ? r0_ptr(manager+0x58) : 0;
    for (uint64_t slot=first;first && last>=first && (last-first)/8<=MAX_UNITS && slot<last;slot+=8) {
        const uint64_t unit=r0_ptr(slot);
        if (!unit) continue;
        uint32_t id=0, active=0;
        r0_read_mem(unit+0x104,&id,4); r0_read_mem(unit+0xb0,&active,4);
        const uint64_t character=active<8 ? r0_ptr(unit+0x50+active*8ull) : 0;
        /* character +0xd4: 1 for the fighter played on this PC (rb-run18 raw dumps: the only field that differed) */
        const uint64_t hu=r0_sharp(unit,0x8b0,(size_t)-1), hc=r0_sharp(character,CHAR_SIZE,0xd0);
        fprintf(f," %u:%08x/%08x",id,(unsigned)(hu^(hu>>32)),(unsigned)(hc^(hc>>32)));
        /* SPARTAN_NET_DETAIL=1: the fingerprint's fighter values in plain numbers (position, health, the gauges in use),
         * to name the value when the "fighters" hash differs. */
        static int detail=-1;
        if (detail<0) { const char *d=getenv("SPARTAN_NET_DETAIL"); detail=d && *d && strcmp(d,"0"); }
        if (detail) {
            float pos[3]={0,0,0}, health=0, g[GAUGES][2];
            if (character) r0_read_mem(character+0x80,pos,12);
            const uint64_t hp=r0_ptr(unit+0x358);
            if (hp) r0_read_mem(hp+0x18,&health,4);
            r0_gauges(unit,g);
            fprintf(f," [p %.4f %.4f %.4f h %.2f",(double)pos[0],(double)pos[1],(double)pos[2],(double)health);
            for (int i=0;i<GAUGES;++i) if (g[i][0]!=0 || g[i][1]!=0) fprintf(f," g%d %.4f/%.4f",i,(double)g[i][0],(double)g[i][1]);
            fputc(']',f);
        }
        /* SPARTAN_NET_UNITS=<file>: every 60th fight frame, each fighter's raw unit and character bytes, to find which
         * fields the two PCs disagree on ("NETU", frame, id, unit 0x8b0 bytes, character CHAR_SIZE bytes). */
        static FILE *units; static int units_checked;
        if (!units_checked) { units_checked=1; const char *u=getenv("SPARTAN_NET_UNITS"); if (u && *u) units=fopen(u,"wb"); }
        if (units && frame%60==0) {
            static unsigned char ub[0x8b0], cb[CHAR_SIZE];
            r0_read_pages(unit,ub,sizeof(ub));
            if (character) r0_read_pages(character,cb,sizeof(cb)); else memset(cb,0,sizeof(cb));
            const uint32_t head[3]={0x5554454eu,(uint32_t)frame,id};
            fwrite(head,4,3,units); fwrite(ub,1,sizeof(ub),units); fwrite(cb,1,sizeof(cb),units); fflush(units);
        }
    }
    fputc('\n',f);
}

static void *grow(void *array, size_t *cap, size_t need, size_t item) {
    if (need<=*cap) return array;
    size_t n=*cap ? *cap*2 : 4096;
    while (n<need) n*=2;
    void *p=realloc(array,n*item);
    if (!p) { fprintf(stderr,"R0: out of memory\n"); exit(1); }
    *cap=n;
    return p;
}

static void r0_end_fight(const char *why) {
    if (!r0_active) return;
    r0_state_dump("end");
    r0_active=0;
    runtime_r1_end(r0_dir,r0_fight);
    const double s=(now_us()-r0_start_us)/1e6;
    if (r0_recording()) {
        printf("R0: fight %d recorded: %u frames, %u rounds, %.1f s (%s)%s\n",r0_fight,r0_read,r0_round,s,why,
               r0_replay ? ". Choose Rematch and keep your hands off the controller: the next fights replay it." : "");
    } else if (r0_read!=r0_print_count && r0_first_diff<0) {
        printf("R0: fight %d DIFFERENT LENGTH: %u frames, fight 1 had %zu (%s)\n",r0_fight,r0_read,r0_print_count,why);
    } else if (r0_first_diff<0) {
        printf("R0: fight %d IDENTICAL to fight 1: all %u frames match (%s, %.1f s)\n",r0_fight,r0_read,why,s);
    } else {
        printf("R0: fight %d DIFFERENT from fight 1, first at frame %lld (%u frames played, %s)\n",
               r0_fight,r0_first_diff,r0_read,why);
    }
    fflush(stdout);
    if (r0_print_file) { fclose(r0_print_file); r0_print_file=NULL; }
    if (r0_input_file) { fclose(r0_input_file); r0_input_file=NULL; }
}

/* Made-up input that depends on the frame only: a direction and an attack, changed every 10 frames. */
static void r0_bot_input(uint32_t frame, uint32_t *buttons, uint8_t sticks[4], uint8_t *l2, uint8_t *r2) {
    static const uint32_t attacks[]={0x8000,0x1000,0x2000,0x4000,0x400|0x8000,0x400|0x1000,0x400|0x2000,0}; /* square triangle circle cross, with L1 */
    static const uint8_t ways[][2]={{128,0},{255,128},{128,255},{0,128},{128,128},{255,0},{0,0},{128,0}};
    uint32_t x=(frame/10+1)*2654435761u; x^=x>>15; x*=2246822519u; x^=x>>13;
    *buttons=frame%10<4 ? attacks[x&7] : 0;
    sticks[0]=ways[x>>3&7][0]; sticks[1]=ways[x>>3&7][1]; sticks[2]=sticks[3]=128;
    *l2=*r2=0;
}

/* Step R2 (src/runtime_r2.c): the fight frame about to run, or -1 when none is being recorded. */
long long runtime_r0_frame(void) { return r0_active && !r0_paused && r0_recording() ? (long long)r0_read : -1; }
/* The fight's memory is back at frame `from`: replay the inputs read since, up to frame `until`. */
void runtime_r0_rewind(uint32_t from, uint32_t until, int learn) { r0_read=from; r0_again=until; r0_again_diff=-1; r0_learn=learn; }
int runtime_r0_guess(uint32_t held) { const int wrong=(int)r0_wrong; r0_held=held; r0_wrong=0; return wrong; }
long long runtime_r0_rewind_result(void) { return r0_again_diff; }
static void r0_pad_again(uint32_t frame, uint32_t *buttons, uint8_t sticks[4], uint8_t *l2, uint8_t *r2) {
    const R0Input *in=&r0_inputs[frame];
    *buttons=in->buttons; memcpy(sticks,in->sticks,4); *l2=in->l2; *r2=in->r2;
    const R0Print p=r0_fingerprint(), *q=&r0_prints[frame];
    if (r0_learn) { r0_prints[frame]=p; return; }
    if (r0_again_diff>=0 || (p.round==q->round && p.mt_index==q->mt_index && p.hash==q->hash && p.fighters==q->fighters)) return;
    r0_again_diff=frame;
    printf("R2: frame %u differs when played again: random %s, fighters %s\n",frame,
           p.mt_index==q->mt_index && p.hash==q->hash ? "same" : "DIFFERENT",p.fighters==q->fighters ? "same" : "DIFFERENT");
    fflush(stdout);
}

static void r0_pad(uint32_t *buttons, uint8_t sticks[4], uint8_t *l2, uint8_t *r2) {
    if (!r0_active) return;
    const uint32_t frame=r0_read++;
    if (frame<r0_again) { r0_pad_again(frame,buttons,sticks,l2,r2); return; }
    if (r0_bot && r0_recording() && !r0_paused) r0_bot_input(frame,buttons,sticks,l2,r2);
    if (r0_recording()) {
        r0_inputs=grow(r0_inputs,&r0_input_cap,r0_input_count+1,sizeof(*r0_inputs));
        R0Input in={*buttons,{sticks[0],sticks[1],sticks[2],sticks[3]},*l2,*r2};
        r0_inputs[r0_input_count++]=in;
        if (r0_input_file) fprintf(r0_input_file,"%u %u %u %u %u %u %u %u\n",frame,in.buttons,in.sticks[0],
                                   in.sticks[1],in.sticks[2],in.sticks[3],in.l2,in.r2);
        if (r0_held) {
            const R0Input *g=&r0_inputs[r0_held-1];
            r0_wrong+=in.buttons!=g->buttons || memcmp(in.sticks,g->sticks,4) || in.l2!=g->l2 || in.r2!=g->r2;
            *buttons=g->buttons; memcpy(sticks,g->sticks,4); *l2=g->l2; *r2=g->r2;
        }
    } else if (frame<r0_input_count) {
        const R0Input *in=&r0_inputs[frame];
        *buttons=in->buttons;
        memcpy(sticks,in->sticks,4);
        *l2=in->l2; *r2=in->r2;
    } else {
        *buttons=0; sticks[0]=sticks[1]=sticks[2]=sticks[3]=128; *l2=*r2=0; /* past the recording */
    }
    /* The fingerprint at read N is the state the previous frame left. */
    const R0Print p=r0_fingerprint();
    if (r0_recording()) {
        r0_prints=grow(r0_prints,&r0_print_cap,r0_print_count+1,sizeof(*r0_prints));
        r0_prints[r0_print_count++]=p;
    } else if (r0_first_diff<0) {
        const int differs=frame>=r0_print_count || r0_prints[frame].round!=p.round ||
                          r0_prints[frame].mt_index!=p.mt_index || r0_prints[frame].hash!=p.hash ||
                          r0_prints[frame].fighters!=p.fighters;
        if (differs) {
            r0_first_diff=frame;
            if (frame<r0_print_count) {
                const R0Print *q=&r0_prints[frame];
                printf("R0: fight %d first differs at frame %u (%s): round %u/%u, random index %u/%u, random "
                       "hash %016llx/%016llx, fighter hash %016llx/%016llx (this fight/fight 1)\n",r0_fight,frame,
                       q->fighters!=p.fighters && q->hash==p.hash ? "fighters only" : "random generator",p.round,
                       q->round,p.mt_index,q->mt_index,(unsigned long long)p.hash,(unsigned long long)q->hash,
                       (unsigned long long)p.fighters,(unsigned long long)q->fighters);
                r0_state_dump("first difference");
            } else {
                printf("R0: fight %d runs past fight 1's %zu frames\n",r0_fight,r0_print_count);
            }
            fflush(stdout);
        }
    }
    if (r0_print_file) fprintf(r0_print_file,"%u %u %u %016llx %016llx %lld\n",frame,p.round,p.mt_index,
                               (unsigned long long)p.hash,(unsigned long long)p.fighters,(now_us()-r0_start_us)/1000);
    runtime_r1_frame(r0_paused); /* SPARTAN_R1 (src/runtime_r1.c), no-op when off */
    if (frame%1800==0) r0_state_dump("check"); /* about every 30 s: shows the values moving */
    else if (frame%SNAP_EVERY==0) r0_snapshot();
}

void runtime_r0_scene_begin(const char *name) {
    if (!r0_image || !name) return;
    runtime_r2_scene();
    if (!strcmp(name,"ccSceneBattle")) {          /* its constructor: nothing of the battle exists yet */
        r0_reseed(r0_seed);
        *(uint64_t *)(r0_image+OTHER_RANDOM)=r0_seed;
        printf("R0: battle about to be built, random generators set to %u\n",r0_seed);
    } else if (!strcmp(name,"ccSceneBattleRoundBegin")) {
        if (!r0_active) {
            ++r0_fight;
            r0_active=1; r0_round=0; r0_read=0; r0_again=0; r0_first_diff=-1; r0_start_us=now_us();
            if (r0_recording()) { r0_input_count=0; r0_print_count=0; }
            char path[600];
            snprintf(path,sizeof(path),"%s/fight-%d.txt",r0_dir,r0_fight);
            r0_print_file=fopen(path,"w");
            if (r0_recording()) {
                snprintf(path,sizeof(path),"%s/inputs.txt",r0_dir);
                r0_input_file=fopen(path,"w");
            }
            runtime_r1_begin(r0_dir,r0_fight);
            printf("R0: fight %d starts (%s)\n",r0_fight,r0_recording() ? "recording: play it" : "replaying fight 1: hands off");
        }
        ++r0_round;
        r0_reseed(r0_seed+r0_round);
        char when[32]; snprintf(when,sizeof(when),"round %u start",r0_round);
        r0_state_dump(when);
        printf("R0: fight %d round %u at frame %u, random generator reseeded to %u\n",r0_fight,r0_round,r0_read,
               r0_seed+r0_round);
        fflush(stdout);
    } else if (!strcmp(name,"ccSceneBattlePause")) {
        r0_paused=1;
    } else if (!strcmp(name,"ccSceneBattleEnd")) {
        r0_end_fight("battle end");
    }
}
void runtime_r0_scene_end(const char *name) {
    if (r0_image) runtime_r2_scene();
    if (r0_image && name && !strcmp(name,"ccSceneBattlePause")) r0_paused=0;
}

int runtime_r0_init(unsigned char *image) {
    const char *dir=getenv("SPARTAN_R0");
    if (!dir || !*dir) return 0;
    snprintf(r0_dir,sizeof(r0_dir),"%s",dir);
#ifdef _WIN32
    _mkdir(r0_dir); /* the folder itself; its parent must exist */
#else
    mkdir(r0_dir,0755);
#endif
    const char *seed=getenv("SPARTAN_R0_SEED");
    if (seed && *seed) r0_seed=(uint32_t)strtoul(seed,NULL,0);
    const char *replay=getenv("SPARTAN_R0_REPLAY");
    r0_replay=!(replay && !strcmp(replay,"0"));
    const char *bot=getenv("SPARTAN_R0_BOT");
    r0_bot=bot && !strcmp(bot,"1");
    runtime_r2_init(image,dir);
    r0_image=image;
    runtime_pad_r0_hook=r0_pad;
    printf("R0: determinism test on (folder %s, seed %u). %s\n",r0_dir,r0_seed,
           r0_replay ? "Fight 1 is recorded, Rematch replays it." : "Every fight is recorded, none replayed.");
    fflush(stdout);
    return 1;
}
