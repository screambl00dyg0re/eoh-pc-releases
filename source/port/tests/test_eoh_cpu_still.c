/* SPDX-License-Identifier: GPL-2.0-or-later */
/* "Opponents: stand still, guard, jump" and "Partner: stand still": each holds only its own side, and the game's own
 * on/off switch is left as it was (made-up fighters and a made-up game update). */
#include "eoh_cpu_still.h"
#include <stdio.h>
#define CHECK(x) do { if (!(x)) { printf("FAIL %s:%d: %s\n",__FILE__,__LINE__,#x); return 1; } } while (0)

typedef struct { _Alignas(8) unsigned char unit[0x400], own[0x38], helper[0x38], own_link[16], helper_link[16], cmd[0x1f0], helper_cmd[0x1f0]; } Fighter;
static Fighter cpu, partner;
static int thoughts;
static uint32_t r4(const unsigned char *p) { uint32_t v; memcpy(&v,p,4); return v; }
static void w4(unsigned char *p, uint32_t v) { memcpy(p,&v,4); }
static void w8(unsigned char *p, const void *v) { memcpy(p,&v,8); }
/* As FUN_004ff470: clears the commands, then thinks only while the controller is on. */
static __attribute__((sysv_abi)) void game(uint64_t controller) {
    const unsigned char *c=(const unsigned char *)(uintptr_t)controller, *link; unsigned char *cmd;
    memcpy(&link,c+0x30,8); memcpy(&cmd,link+8,8);
    memset(cmd+0x18,0,0x1c4);
    if (r4(c+0x24)) { ++thoughts; w4(cmd+0x8c,1); }
}
static void make(Fighter *f, uint32_t team) {
    memset(f,0,sizeof *f);
    w4(f->unit+0x100,team); w8(f->unit+0xe8,f->own);
    w8(f->own+0x18,f->unit); w4(f->own+0x24,1); w8(f->own+0x30,f->own_link); w8(f->own_link+8,f->cmd);
    w8(f->helper+0x18,f->unit); w4(f->helper+0x24,1); w8(f->helper+0x30,f->helper_link); w8(f->helper_link+8,f->helper_cmd);
}
static int pressed(const unsigned char *cmd) { int n=0; for (int i=0x18;i<0x1dc;i+=4) n+=r4(cmd+i)!=0; return n; }
#define RUN(c,other,partner,t) (thoughts=0, eoh_dummy_update(game,(uint64_t)(uintptr_t)(c),other,partner,t))

int main(void) {
    make(&cpu,1); make(&partner,0);
    CHECK(!RUN(cpu.own,EOH_DUMMY_OFF,0,0) && thoughts==1 && pressed(cpu.cmd)==1);        /* off: the game as it is */
    CHECK(RUN(cpu.own,EOH_DUMMY_STAND,0,0) && !thoughts && !pressed(cpu.cmd) && r4(cpu.own+0x24)==1);
    CHECK(RUN(cpu.own,EOH_DUMMY_GUARD,0,0) && !thoughts && pressed(cpu.cmd)==1 && r4(cpu.cmd+0x118)==1 && r4(cpu.own+0x24)==1);
    CHECK(RUN(cpu.own,EOH_DUMMY_JUMP,0,0) && pressed(cpu.cmd)==3 && r4(cpu.cmd+0x1c)==1 && r4(cpu.cmd+0x18)==1 && r4(cpu.cmd+0x148)==1);
    CHECK(RUN(cpu.own,EOH_DUMMY_JUMP,0,1) && pressed(cpu.cmd)==2 && !r4(cpu.cmd+0x1c));   /* held, not pressed again */
    CHECK(RUN(cpu.own,EOH_DUMMY_JUMP,0,EOH_JUMP_HOLD) && !pressed(cpu.cmd));
    for (int w=EOH_DUMMY_STAND;w<EOH_DUMMY_COUNT;++w)                                     /* helpers only stand */
        CHECK(RUN(cpu.helper,w,0,0) && !thoughts && !pressed(cpu.helper_cmd) && r4(cpu.helper+0x24)==1);
    CHECK(!RUN(partner.own,EOH_DUMMY_GUARD,0,0) && thoughts==1);                          /* the partner plays on */
    CHECK(RUN(partner.own,EOH_DUMMY_OFF,EOH_DUMMY_STAND,0) && !thoughts && !pressed(partner.cmd) && r4(partner.own+0x24)==1);
    CHECK(!RUN(cpu.own,EOH_DUMMY_OFF,EOH_DUMMY_STAND,0) && thoughts==1);                  /* and the opponents fight on */
    CHECK(RUN(partner.own,EOH_DUMMY_JUMP,EOH_DUMMY_STAND,0) && !thoughts && !pressed(partner.cmd)); /* each its own choice */
    CHECK(RUN(cpu.own,EOH_DUMMY_JUMP,EOH_DUMMY_STAND,0) && pressed(cpu.cmd)==3);
    CHECK(!RUN(partner.own,EOH_DUMMY_STAND,EOH_DUMMY_COUNT,0) && thoughts==1);
    w4(cpu.own+0x24,0);                                                                   /* between rounds: the game has it off */
    CHECK(!RUN(cpu.own,EOH_DUMMY_GUARD,0,0) && !pressed(cpu.cmd) && !r4(cpu.own+0x24));
    w4(cpu.own+0x24,1);
    CHECK(!RUN(cpu.own,EOH_DUMMY_COUNT,0,0) && thoughts==1);                              /* an unknown choice */
    CHECK(!RUN(cpu.own,EOH_DUMMY_OFF,0,0) && thoughts==1);                                /* turned off: plays again at once */
    w8(cpu.own+0x18,NULL); CHECK(!RUN(cpu.own,EOH_DUMMY_GUARD,0,0) && thoughts==1);
    /* A fighter that is gone (an address nobody may read): not touched with the option off, or while the game has the controller off. */
    w8(cpu.own+0x18,(const void *)(uintptr_t)0x10);
    CHECK(!RUN(cpu.own,EOH_DUMMY_OFF,0,0) && thoughts==1);
    w4(cpu.own+0x24,0); CHECK(!RUN(cpu.own,EOH_DUMMY_GUARD,0,0) && !thoughts);
    puts("PASS eoh cpu still");
    return 0;
}
