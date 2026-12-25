/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef EOH_DAMAGE_H
#define EOH_DAMAGE_H
/* Options > Cheats, "Damage display" (practice, 2026-12-24): what the last hit on the other team took, and the
 * combo it belongs to. The game has no such numbers: its only hit counter is for Dual Combos.
 * Every attack takes health through FUN_00887930(amount, character, flag, hit); the amount can still change in
 * there (life bars, shields, hits that must not kill), so the loss is measured around the call (probe.c).
 * - A combo is every hit that lands while the fighter is still reeling (actions 0x14 to 0x3c, 0x3f and 0x40, names
 *   from FUN_004ed530; not 0x1f and 0x3c, getting up) or held by a Heat Attack (0x11d, GHA_Follower), or within a
 *   third of a second after it.
 * - Only the player's own hits start a combo (owner, 2026-12-24: "hits constantly showed 1 even as I sat there": his
 *   computer partner's single hits). The partner's add to a combo the player has going, and show nothing alone.
 * - A blocked hit (actions 0xf5 to 0xf7) shows what it took but is no combo.
 * - Continuous damage (hit kinds 2 and 3) adds to the total of a combo; it is not a hit per bite. Poison and fire bite
 *   on while the fighter walks about (seen 2026-12-24: 15 twice a second for 40 s): that starts no combo, keeps none
 *   open and does not push the last combo off the screen. */
#include <stdint.h>
#include <string.h>

enum { EOH_DAMAGE_APPLY=0x887930, EOH_CHARACTER_UNIT=0x6140, EOH_HIT_KIND=0x1d8, EOH_UNIT_HEALTH=0x358,
       EOH_HEALTH_NOW=0x18, EOH_HEALTH_SHIELD=0xe8, EOH_HIT_ATTACKER=0x1e4 };
enum { EOH_COMBO_FIGHTERS=8 };
typedef struct { uint64_t unit; float total; int hits, open; unsigned calm; } EohCombo;
typedef struct {
    EohCombo fighter[EOH_COMBO_FIGHTERS];
    float last, total, best;            /* what is shown: the fighter hit last, `shown` */
    int hits, any;
    uint64_t shown;
} EohDamage;

static int eoh_reeling(uint32_t action) {
    return (action>=0x14 && action<0x3c && action!=0x1f) || action==0x3f || action==0x40 || action==0x11d;
}
static int eoh_blocking(uint32_t action) { return action>=0xf5 && action<=0xf7; }

/* A hit took `lost` from the fighter `unit`, who was doing `action`. `own`: the player's, not the partner's. */
static void eoh_damage_hit(EohDamage *d, uint64_t unit, float lost, uint32_t kind, uint32_t action, int own) {
    if (!unit || !(lost>0.0f && lost<1e7f)) return;
    EohCombo *c=NULL;
    for (int i=0;i<EOH_COMBO_FIGHTERS && !c;++i) if (d->fighter[i].unit==unit) c=&d->fighter[i];
    for (int i=0;i<EOH_COMBO_FIGHTERS && !c;++i) if (!d->fighter[i].unit) c=&d->fighter[i];
    if (!c) return;
    c->unit=unit;
    const int bite=(kind&~1u)==2;
    if (!c->open && (!own || (bite && !eoh_reeling(action)))) return;
    d->any=1;
    if (eoh_blocking(action)) {
        if (!bite && own) d->last=lost;
        return;
    }
    if (!c->open) { c->open=1; c->total=0.0f; c->hits=0; }
    c->total+=lost;
    if (!bite) c->calm=0;
    if (!bite || !c->hits) { ++c->hits; d->last=lost; d->shown=unit; }
    if (d->shown==unit) { d->total=c->total; d->hits=c->hits; }
    if (c->total>d->best) d->best=c->total;
}
/* Once a game frame for each fighter; `patience`: how many frames after the reeling a combo stays open. */
static void eoh_damage_frame(EohDamage *d, uint64_t unit, uint32_t action, unsigned patience) {
    for (int i=0;i<EOH_COMBO_FIGHTERS;++i) {
        EohCombo *const c=&d->fighter[i];
        if (!unit || c->unit!=unit || !c->open) continue;
        if (eoh_reeling(action)) c->calm=0;
        else if (++c->calm>patience) c->open=0;
    }
}
/* The combo on the screen is still going. */
static int eoh_damage_running(const EohDamage *d) {
    for (int i=0;i<EOH_COMBO_FIGHTERS;++i) if (d->fighter[i].unit && d->fighter[i].unit==d->shown) return d->fighter[i].open;
    return 0;
}
#endif
