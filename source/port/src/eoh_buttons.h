/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef EOH_BUTTONS_H
#define EOH_BUTTONS_H
/* Practice, "Button display" (2026-12-25): the buttons the player pressed last in a fight, newest first.
 * The pad layer (runtime_pad.c) reports what is held after each read, the probe keeps the list once a game frame and
 * the overlay draws it (EohMenu::DrawButtons). Nothing here reaches the game.
 * - A row begins with a press and shows everything held at that moment, with the way the left stick points. Walking
 *   alone makes no row: in this game it would push the buttons off the list at once.
 * - Two buttons pressed for one move rarely land in the same read: a press soon after the last one joins its row, as
 *   long as that row's buttons are all still down.
 * - On the keyboard a row holds the keys, not the buttons they stand for ("1", not L1 + Triangle). */
#include <stdint.h>
#include <string.h>

enum { EOH_HELD_KEYS=6, EOH_BUTTON_ROWS=8, EOH_CHORD_US=70000 };
typedef struct {
    uint32_t buttons;        /* the pad's bits; only the controller's own while a key is held */
    int32_t way;             /* the left stick: 0 centred, 1 up, then clockwise to 8 (up and left) */
    int32_t keys;            /* how many of `key` */
    int32_t key[EOH_HELD_KEYS];   /* sources of the key map: SDL scancodes, mouse buttons from 0x10000 */
} EohHeld;
typedef struct {
    EohHeld row[EOH_BUTTON_ROWS], before;
    int count;
    uint64_t started;        /* when the newest row began */
} EohButtons;

/* The stick (0 to 255, 128 centred, down is more) as one of eight ways, past a third of its travel. */
static inline int eoh_stick_way(int x, int y) {
    x-=128; y-=128;
    if (x*x+y*y<42*42) return 0;
    const int ax=x<0 ? -x : x, ay=y<0 ? -y : y;
    const int side=ax*5>ay*2, along=ay*5>ax*2;    /* 2/5: the tangent of 21.8 degrees, about half of 45 */
    if (!side) return y<0 ? 1 : 5;
    if (!along) return x>0 ? 3 : 7;
    return x>0 ? (y<0 ? 2 : 4) : (y<0 ? 8 : 6);
}
static inline int eoh_held_key(const EohHeld *h, int key) {
    for (int i=0;i<h->keys;++i) if (h->key[i]==key) return 1;
    return 0;
}
/* Everything in `part` is in `all`, too. */
static inline int eoh_held_all(const EohHeld *part, const EohHeld *all) {
    if (part->buttons & ~all->buttons) return 0;
    for (int i=0;i<part->keys;++i) if (!eoh_held_key(all,part->key[i])) return 0;
    return 1;
}
/* Once a game frame. Returns 1 while the newest row is still held. */
static inline int eoh_buttons_frame(EohButtons *b, const EohHeld *held, uint64_t us) {
    EohHeld now=*held;
    int kept=0, fresh=(now.buttons & ~b->before.buttons)!=0;
    for (int i=0;i<b->before.keys;++i) if (eoh_held_key(held,b->before.key[i])) now.key[kept++]=b->before.key[i];
    for (int i=0;i<held->keys;++i) if (!eoh_held_key(&b->before,held->key[i])) { now.key[kept++]=held->key[i]; fresh=1; }
    if (fresh) {
        const int joins=b->count && us-b->started<EOH_CHORD_US && eoh_held_all(&b->row[0],&b->before) && eoh_held_all(&b->row[0],&now);
        if (!joins) {
            memmove(b->row+1,b->row,sizeof b->row-sizeof *b->row);
            if (b->count<EOH_BUTTON_ROWS) ++b->count;
            b->started=us;
        }
        b->row[0]=now;
    }
    b->before=now;
    return b->count && eoh_held_all(&b->row[0],&now);
}
#endif
