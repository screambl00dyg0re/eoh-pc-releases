/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef EOH_CPU_STILL_H
#define EOH_CPU_STILL_H
/* Practice, "Opponents" and "Partner": the other team's computer fighters stand still, guard or keep jumping,
 * and the player's own computer partner (team 0) stands still
 * (2026-12-14; found the right controller, and guard and jump, 2026-12-24).
 * A computer controller (ccPlayerControllerCom, vtable 0x1f52940) is updated once a game frame by FUN_004ff470
 * (vtable +0x48): it clears the fighter's commands, then thinks and writes new ones only while +0x24 is set.
 * Every place that asks a controller something looks at +0x24 first as well, so a controller that is simply left
 * off cannot guard. Here it is off only during that update: the commands stay cleared, as from a pad nobody
 * touches, and the button wanted is then pressed. Nothing has to be put back when the cheat is turned off, and a
 * controller the game itself has off (between rounds) stays off.
 * - +0x18 is the fighter (ccPlayerUnit) it belongs to: its team at +0x100, its own controller at +0xe8. A summoned
 *   helper (ccPlayer_Servant, FUN_0020af30) has a controller of its own for the same fighter: helpers only stand.
 * - The commands are the object at [controller+0x30]+8: one field per question (virtual method) the fighter asks.
 *   The person's controller (vtable 0x1f81e80, same methods) answers them from the pad through the button table at
 *   0x2027520 (0x14 bytes an entry; button bits 0x40 = Cross, 0x10 = R2), which tells what each field means:
 *     +0x118 method +0x70  R2 held: guard     +0x18, +0x148 methods +0x60, +0x300  Cross held
 *     +0x1c  method +0x68  Cross pressed: jump */
#include <stdint.h>
#include <string.h>

enum { EOH_COM_VTABLE=0x1f52940, EOH_COM_UPDATE_SLOT=0x48, EOH_COM_UPDATE=0x4ff470,
       EOH_CONTROLLER_UNIT=0x18, EOH_CONTROLLER_ACTIVE=0x24, EOH_CONTROLLER_COMMANDS=0x30,
       EOH_UNIT_CONTROLLER=0xe8, EOH_UNIT_TEAM=0x100, EOH_UNIT_CHARACTERS=0x50 };
enum { EOH_COMMAND_CROSS=0x18, EOH_COMMAND_JUMP=0x1c, EOH_COMMAND_GUARD=0x118, EOH_COMMAND_CROSS_TOO=0x148 };
enum { EOH_DUMMY_OFF, EOH_DUMMY_STAND, EOH_DUMMY_GUARD, EOH_DUMMY_JUMP, EOH_DUMMY_COUNT };
enum { EOH_JUMP_HOLD=6 };        /* game frames Cross stays down */
typedef __attribute__((sysv_abi)) void (*EohComUpdate)(uint64_t controller);

/* Calls the game's update of `controller`. `other`, `partner`: EOH_DUMMY_* for the other team and for the player's
 * computer partner; `since_jump`: game frames since the last jump began. Returns 1 when the cheat acted. */
static int eoh_dummy_update(EohComUpdate game, uint64_t controller, int other, int partner, unsigned since_jump) {
    unsigned char *const c=(unsigned char *)(uintptr_t)controller;
    const unsigned char *unit, *link;
    unsigned char *command=NULL;
    uint32_t team, active;
    const uint32_t off=0, down=1;
    /* The game's update looks only at +0x24, so the fighter is read only once there is something to do. */
    if (other==EOH_DUMMY_OFF && partner==EOH_DUMMY_OFF) { game(controller); return 0; }
    memcpy(&active,c+EOH_CONTROLLER_ACTIVE,4);
    memcpy(&unit,c+EOH_CONTROLLER_UNIT,8);
    if (!active || !unit) { game(controller); return 0; }
    memcpy(&team,unit+EOH_UNIT_TEAM,4);
    const int what=team ? other : partner;
    if (team>3 || what<=EOH_DUMMY_OFF || what>=EOH_DUMMY_COUNT) { game(controller); return 0; }
    memcpy(c+EOH_CONTROLLER_ACTIVE,&off,4);
    game(controller);
    memcpy(c+EOH_CONTROLLER_ACTIVE,&active,4);
    uint64_t own=0;
    memcpy(&own,unit+EOH_UNIT_CONTROLLER,8);
    memcpy(&link,c+EOH_CONTROLLER_COMMANDS,8);
    if (link) memcpy(&command,link+8,8);
    if (own!=controller || !command) return 1;
    if (what==EOH_DUMMY_GUARD) memcpy(command+EOH_COMMAND_GUARD,&down,4);
    if (what==EOH_DUMMY_JUMP && since_jump<EOH_JUMP_HOLD) {
        if (!since_jump) memcpy(command+EOH_COMMAND_JUMP,&down,4);
        memcpy(command+EOH_COMMAND_CROSS,&down,4);
        memcpy(command+EOH_COMMAND_CROSS_TOO,&down,4);
    }
    return 1;
}
#endif
