/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The launcher's controllers. The game reads them with SDL, which knows PlayStation, Xbox and many others; the launcher
 * uses the same bin\SDL3.dll, so both understand the same ones. Xbox controllers are also read with Windows' own XInput,
 * which works without that file. */
#ifndef EOH_PAD_H
#define EOH_PAD_H
#include <windows.h>
#ifdef __cplusplus
extern "C" {
#endif
/* What is held, on any controller. By place: SOUTH is Cross on a PlayStation controller and A on an Xbox one. */
enum {
    EOH_PAD_UP = 1 << 0, EOH_PAD_DOWN = 1 << 1, EOH_PAD_LEFT = 1 << 2, EOH_PAD_RIGHT = 1 << 3,
    EOH_PAD_SOUTH = 1 << 4, EOH_PAD_EAST = 1 << 5, EOH_PAD_WEST = 1 << 6, EOH_PAD_NORTH = 1 << 7,
    EOH_PAD_L1 = 1 << 8, EOH_PAD_R1 = 1 << 9,
    EOH_PAD_STICK_UP = 1 << 10, EOH_PAD_STICK_DOWN = 1 << 11, EOH_PAD_STICK_LEFT = 1 << 12, EOH_PAD_STICK_RIGHT = 1 << 13
};
/* Reads the controllers on a thread of its own while `window` is in front, and wakes it at every change. Does nothing
 * when it runs already. */
void eoh_pad_start(HWND window);
/* Lets go of the controllers and of bin\SDL3.dll: for the game, and before an update replaces bin. */
void eoh_pad_stop(void);
/* The next change since the last call, oldest first; 0 when there is none. */
int eoh_pad_next(unsigned *held);
/* 1 while a controller is there. */
int eoh_pad_there(void);
#ifdef __cplusplus
}
#endif
#endif
