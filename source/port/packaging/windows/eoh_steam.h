/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The launcher's "Add to Steam": the game as two non-Steam games (offline, and "... Online", which starts Play
 * Online) in every Steam account on this PC, with pictures made from the player's own game folder (sce_sys/icon0.png, pic0.png, pic1.png). */
#ifndef EOH_STEAM_H
#define EOH_STEAM_H
#include <stddef.h>
#include <wchar.h>

enum { EOH_STEAM_ADDED = 0, EOH_STEAM_ALREADY = 1, EOH_STEAM_NO_STEAM = 2, EOH_STEAM_RUNNING = 3, EOH_STEAM_FAILED = 4 };

/* Steam's folder from the registry (HKCU\Software\Valve\Steam SteamPath); 0 if Steam is not installed. */
int eoh_steam_folder(wchar_t *out, size_t size);
/* 1 if Steam is running (it rewrites its shortcut list on exit, so it must be closed first). */
int eoh_steam_running(void);
/* Adds (or finds) both shortcuts in every account under steam\userdata. exe: the launcher; start_dir: its
 * folder; sce_sys: the game's sce_sys folder for the pictures (pictures are skipped when missing).
 * band: launcher_art/steam_band.png, the ONLINE stripe on the second entry's pictures (NULL: no stripe).
 * Writes shortcuts.vdf.eoh-backup next to each list it changes. what: a line for the player. */
int eoh_steam_add(const wchar_t *steam, const wchar_t *exe, const wchar_t *start_dir, const wchar_t *sce_sys,
                  const void *band, size_t band_size, wchar_t *what, size_t what_size);
/* The shortcut's ID as Steam uses it in picture names (exposed for the test). */
unsigned eoh_steam_appid(const wchar_t *exe, int online);

#endif
