/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What the launcher's setup needs besides its window: the game folder inside whatever the player picked,
 * the online name, the server's address, and single lines of the game's settings file. */
#ifndef EOH_SETUP_H
#define EOH_SETUP_H
#include <stddef.h>
#include <wchar.h>
#ifdef __cplusplus
extern "C" {
#endif

/* The parts of a game folder, in the order the setup lists them. */
enum { EOH_ITEM_EBOOT, EOH_ITEM_DATA, EOH_ITEM_SYS, EOH_ITEM_MODULE, EOH_ITEM_COUNT };
enum { EOH_ITEMS_ALL = (1 << EOH_ITEM_COUNT) - 1, EOH_SETUP_PATH = 32768 };

typedef struct {
    wchar_t folder[EOH_SETUP_PATH]; /* the game folder, or the most complete one; "" when none */
    unsigned have;                  /* bits (1 << EOH_ITEM_*) of what is in it */
    int package;                    /* 1: no game folder, but a .pkg was picked or is in there */
} EohFound;

/* The parts directly in `dir`: eboot.bin; data with something in it; sce_sys with param.sfo; sce_module
 * with libc.prx and libSceFios2.prx (the files the port reads). */
unsigned eoh_game_items(const wchar_t *dir);
/* Looks for the game in `picked` (a folder, or a file in one), up to four folders deep, then in the folders
 * around it. 1 when something of a game was found (see have), else 0. */
int eoh_find_game(const wchar_t *picked, EohFound *out);

/* Where the player's saves and settings are: root\user, or the folder RecompLauncher gives (`given`, its
 * RECOMPLAUNCHER_DATA: root\recompdata). Started without RecompLauncher, a folder it already used stays the one, and
 * a player who had root\user first keeps that: the saves are never in two places. */
void eoh_user_folder(const wchar_t *root, const wchar_t *given, wchar_t *out, size_t size);

/* 1 for a name the server accepts: 3 to 16 letters, digits, - or _. */
int eoh_name_ok(const char *name);
/* The first line of a small text file without spaces around it; 0 when there is none. */
int eoh_first_line(const wchar_t *path, char *out, size_t size);
/* 1 when a TCP connection to "host:port" opens within the time. Nothing is sent. */
int eoh_server_answers(const char *address, int timeout_ms);

/* The last key=value line of a settings file; 0 when the key is not there. */
int eoh_setting(const wchar_t *file, const char *key, char *out, size_t size);
/* Writes the pairs (key, value, key, value, ...), replacing older lines of these keys and of `drop` (may
 * be NULL) and keeping every other line. 0 when the file could not be written (it is unchanged then). */
int eoh_settings_write(const wchar_t *file, const char *const *pairs, int count, const char *drop);

/* 1 when a run's log says that the graphics card gave up ("Device lost"). */
int eoh_log_lost(const wchar_t *log);
/* What to try next after that, from the settings it ran with: first SMAA instead of DLSS or FSR (an AMD laptop
 * crashed at start-up with FSR chosen, 2026-12-19), then the lightest settings; NONE when these are in use. */
enum { EOH_SAFER_NONE, EOH_SAFER_SMAA, EOH_SAFER_LIGHT };
int eoh_safer_step(const char *fps60, const char *size, const char *aa);
#ifdef __cplusplus
}
#endif
#endif
