/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Practice, "Button display": which presses make a row (src/eoh_buttons.h). */
#include "eoh_buttons.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n",__LINE__,#x); exit(1); } } while (0)
enum { L1=0x400, R1=0x800, SQUARE=0x8000, CROSS=0x4000, FRAME=33333 };
static EohButtons b;
static uint64_t t;
static int pad(uint32_t buttons, int way) { const EohHeld h={.buttons=buttons,.way=way}; t+=FRAME; return eoh_buttons_frame(&b,&h,t); }
static int keys(int a, int c, int way) {
    EohHeld h={.way=way};
    if (a) h.key[h.keys++]=a;
    if (c) h.key[h.keys++]=c;
    t+=FRAME; return eoh_buttons_frame(&b,&h,t);
}
static void wait(int frames) { while (frames--) pad(0,0); }
int main(void) {
    CHECK(eoh_stick_way(128,128)==0 && eoh_stick_way(150,120)==0);
    CHECK(eoh_stick_way(128,0)==1 && eoh_stick_way(255,0)==2 && eoh_stick_way(255,128)==3 && eoh_stick_way(255,255)==4);
    CHECK(eoh_stick_way(128,255)==5 && eoh_stick_way(0,255)==6 && eoh_stick_way(0,128)==7 && eoh_stick_way(0,0)==8);
    CHECK(eoh_stick_way(160,0)==1 && eoh_stick_way(255,100)==3);

    CHECK(!pad(0,0) && !b.count);
    CHECK(!pad(0,3) && !pad(0,5) && !b.count);             /* walking makes no row */
    CHECK(pad(SQUARE,3) && b.count==1 && b.row[0].buttons==SQUARE && b.row[0].way==3);
    CHECK(pad(SQUARE,5) && b.count==1 && b.row[0].way==3); /* held: one row, as it was pressed */
    CHECK(!pad(0,0) && b.count==1);                        /* let go: it stays, no longer held */
    CHECK(pad(SQUARE,0) && b.count==2);                    /* the same again is a second press, however quick */

    wait(5);
    CHECK(pad(L1,0) && pad(L1|SQUARE,0) && b.count==3 && b.row[0].buttons==(L1|SQUARE)); /* one frame apart: one move */
    for (int i=0;i<10;++i) CHECK(pad(L1,0)==0);
    CHECK(pad(L1|CROSS,0) && b.count==4 && b.row[0].buttons==(L1|CROSS));  /* the next skill with L1 kept down */
    wait(5);
    CHECK(pad(L1,0) && pad(L1,0) && pad(L1,0) && pad(L1,0) && b.count==5);
    CHECK(pad(L1|R1,0) && b.count==6 && b.row[1].buttons==L1);             /* well after: its own row */
    wait(5);
    CHECK(pad(SQUARE,0) && pad(CROSS,0) && b.count==8 && b.row[0].buttons==CROSS && b.row[1].buttons==SQUARE); /* rolled, not together */

    for (int i=0;i<20;++i) { wait(3); pad(R1,0); }
    CHECK(b.count==EOH_BUTTON_ROWS && b.row[EOH_BUTTON_ROWS-1].buttons==R1);

    /* Keys: in the order they went down, whatever order the map lists them in. */
    memset(&b,0,sizeof b);
    CHECK(keys(30,0,1) && b.count==1 && b.row[0].keys==1 && b.row[0].key[0]==30 && b.row[0].way==1);
    wait(5);
    CHECK(keys(225,0,0) && keys(4,225,0) && b.count==2 && b.row[0].keys==2 && b.row[0].key[0]==225 && b.row[0].key[1]==4);
    CHECK(!keys(4,0,0) && b.count==2);
    CHECK(keys(4,0x10000,0) && b.count==3 && b.row[0].key[0]==4 && b.row[0].key[1]==0x10000);
    puts("PASS: button display (rows, chords, keys, stick)");
    return 0;
}
