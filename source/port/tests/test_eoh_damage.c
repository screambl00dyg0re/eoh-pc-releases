/* SPDX-License-Identifier: GPL-2.0-or-later */
/* "Damage display": which hits belong to one combo, and what is shown for them. */
#include "eoh_damage.h"
#include <stdio.h>
#define CHECK(x) do { if (!(x)) { printf("FAIL %s:%d: %s\n",__FILE__,__LINE__,#x); return 1; } } while (0)
enum { STAND=1, BASIC=0x14, DOWN=0x18, RISE=0x1f, RUSH=0x31, GUARD=0xf5, GUARD_HIT=0xf6, HELD=0x11d, WAIT=10, A=0x1000, B=0x2000 };
static EohDamage d;
static void hit(uint64_t who, float lost, uint32_t kind, uint32_t action) { eoh_damage_hit(&d,who,lost,kind,action,1); }
static void partner(uint64_t who, float lost, uint32_t kind, uint32_t action) { eoh_damage_hit(&d,who,lost,kind,action,0); }
static void frames(uint64_t who, int n, uint32_t action) { while (n--) eoh_damage_frame(&d,who,action,WAIT); }

int main(void) {
    /* The partner alone: nothing is shown, however often he hits (the owner's "1 hit, 400" while standing still). */
    for (int i=0;i<5;++i) { partner(A,400,0,STAND); frames(A,60,STAND); }
    CHECK(!d.any && !d.hits && d.last==0 && d.best==0 && !eoh_damage_running(&d));
    CHECK(!d.any);
    hit(A,100,0,STAND); CHECK(d.any && d.last==100 && d.total==100 && d.hits==1 && d.best==100);
    frames(A,40,BASIC); hit(A,50,0,BASIC);                       /* long reeling: still the same combo */
    CHECK(d.last==50 && d.total==150 && d.hits==2);
    frames(A,40,DOWN); frames(A,WAIT,STAND); hit(A,10,1,STAND);  /* just in time */
    CHECK(d.total==160 && d.hits==3 && d.best==160);
    frames(A,5,BASIC); frames(A,WAIT+1,STAND);                   /* over; the numbers stay */
    CHECK(d.total==160 && d.hits==3 && d.last==10 && !eoh_damage_running(&d));
    partner(A,400,0,STAND); CHECK(d.total==160 && d.hits==3 && d.last==10 && d.best==160);   /* and leaves them alone */
    hit(A,30,0,STAND); CHECK(d.total==30 && d.hits==1 && d.best==160);
    frames(A,5,DOWN); frames(A,WAIT+1,RISE); hit(A,7,0,RISE);    /* getting up is no reeling */
    CHECK(d.total==7 && d.hits==1);
    /* Two fighters at once: each has its own combo, the one hit last is shown. */
    hit(B,500,0,STAND); CHECK(d.total==500 && d.hits==1 && d.best==500);
    hit(A,3,0,RUSH); CHECK(d.total==10 && d.hits==2 && d.last==3);
    frames(A,WAIT+1,STAND); hit(B,1,0,BASIC); CHECK(d.total==501 && d.hits==2);   /* A's end does not end B's */
    /* Blocked: shown, but no combo. */
    frames(B,WAIT+1,STAND);
    hit(A,22,0,GUARD); hit(A,21,0,GUARD_HIT); CHECK(d.last==21 && d.total==501 && d.hits==2 && d.best==501);
    /* Continuous damage: adds up as one hit, and leaves the last real hit alone. */
    for (int i=0;i<100;++i) hit(A,2,2,BASIC);
    CHECK(d.hits==1 && d.total==200);
    hit(A,40,0,BASIC); hit(A,2,2,BASIC); CHECK(d.hits==2 && d.total==242 && d.last==40);
    /* Poison while walking about: starts no combo, keeps none open, and leaves the numbers alone (test fight dmg60b). */
    for (int i=0;i<WAIT+1;++i) { frames(A,1,STAND); hit(A,2,2,STAND); }
    { const float total=d.total; const int hits=d.hits;
      for (int i=0;i<50;++i) { frames(A,1,STAND); hit(A,2,2,STAND); }
      CHECK(d.total==total && d.hits==hits && d.last==40); }
    hit(A,60,0,STAND); CHECK(d.total==60 && d.hits==1);
    /* ... and on the other fighter, reeling from an older hit: still A's combo on the screen. */
    hit(B,5,0,STAND); hit(A,60,0,BASIC); hit(B,2,2,BASIC); CHECK(d.total==120 && d.hits==2 && d.last==60);
    /* Held by a Heat Attack: a pause between its hits does not end the combo. */
    frames(A,40,HELD); hit(A,50,1,HELD); CHECK(d.total==170 && d.hits==3);
    /* Nothing taken, or nonsense: nothing changes. */
    const EohDamage was=d;
    hit(A,0,0,BASIC); hit(A,-5,0,BASIC); hit(0,5,0,BASIC); hit(A,1e9f,0,BASIC);
    { const float zero=0.0f; hit(A,zero/zero,0,BASIC); }
    CHECK(!memcmp(&was,&d,sizeof d));
    for (int i=1;i<20;++i) hit(0x5000+(uint64_t)i,1,0,STAND);    /* more fighters than places */
    CHECK(d.best==501);
    CHECK(eoh_reeling(0x14) && eoh_reeling(0x2b) && eoh_reeling(0x3f) && !eoh_reeling(0x13) && !eoh_reeling(0x3c) && !eoh_reeling(0x3d));
    /* In the player's combo the partner's hits do count. */
    { const EohDamage none={0}; d=none; }
    hit(A,100,0,STAND); partner(A,50,0,BASIC); CHECK(d.total==150 && d.hits==2 && d.last==50 && eoh_damage_running(&d));
    partner(B,70,0,STAND); CHECK(d.total==150 && d.hits==2);
    puts("Damage display test: PASS");
    return 0;
}
