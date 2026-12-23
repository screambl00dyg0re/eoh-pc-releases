/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Backups of the player's saves. The game writes straight over its save file, so a crash or a power cut in that moment
 * can ruin it. The launcher copies user\savedata to user\save-backups\<date> before each start, when it changed. */
#ifndef EOH_SAVES_H
#define EOH_SAVES_H
#include <windows.h>

#define EOH_SAVES_NEWEST 5 /* these stay whatever their date is */
#define EOH_SAVES_DAYS 5   /* and the last one of each of this many earlier days */
#define EOH_SAVES_MAX (EOH_SAVES_NEWEST + EOH_SAVES_DAYS)

typedef struct {
    wchar_t name[24]; /* the folder: "2026-12-22 08-35-12" */
    SYSTEMTIME when;  /* when the game wrote that save, local time */
    int now;          /* it is the same as the save the game uses now */
} EohSaveCopy;

enum { EOH_SAVES_FAILED, EOH_SAVES_COPIED, EOH_SAVES_SAME /* nothing new */, EOH_SAVES_NONE /* no save, or an empty one */ };

/* Copies the saves unless there is such a copy already, then removes copies that are too many. */
int eoh_saves_keep(const wchar_t *user);
/* The finished copies, the newest save first. */
int eoh_saves_list(const wchar_t *user, EohSaveCopy *out, int max);
/* Puts a copy back. The saves of now become a copy first, so this can be undone. 0 when it failed: then the saves
 * are what they were. Not while the game runs. */
int eoh_saves_restore(const wchar_t *user, const wchar_t *name);

/* A save from shadPS4, or from another port that keeps it the same way: savedata\<user>\CUSA04909\JOJOEOH.S, or
 * home\<user>\savedata\CUSA04909\JOJOEOH.S, with its picture and title in sce_sys inside it. Looks in the folder and
 * up to six deep in it for the newest that is whole. 1 when there is one: its folder, and when it was written. */
int eoh_saves_find(const wchar_t *picked, wchar_t *folder, size_t size, SYSTEMTIME *when);
/* Copies that save in as the one the game uses; the folder it comes from is only read. As with a restore, the saves of
 * now become a backup first, and 0 means that nothing changed. Not while the game runs. */
int eoh_saves_bring(const wchar_t *user, const wchar_t *folder);
#endif
