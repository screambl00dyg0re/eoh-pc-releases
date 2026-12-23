/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The launcher's update: downloads a release's zip, checks it, unpacks it beside the program and swaps it in. Until the
 * swap nothing of the installed version is touched, and a swap that fails or is cut off is undone.
 *   update\download.zip     what comes from GitHub
 *   update\new\...          unpacked and checked
 *   update\old\...          the parts of the installed version, moved here during the swap
 *   update\done             the swap is finished: the next start removes the folder
 *   update.lock             open while one launcher works in update; gone when it is closed, or ends in any way
 * The player's own things (user, recompdata, mods) are never replaced: such names in a zip stop the update. */
#ifndef EOH_INSTALL_H
#define EOH_INSTALL_H
#include <windows.h>
#include "eoh_update.h"

enum {
    EOH_INSTALL_OK, EOH_INSTALL_STOPPED /* by the player */, EOH_INSTALL_NETWORK, EOH_INSTALL_DISK /* full, or read-only */,
    EOH_INSTALL_CHANGED /* not the file GitHub has */, EOH_INSTALL_WRONG /* not a version of this port */, EOH_INSTALL_IN_USE
};
typedef struct {
    volatile LONG done, total; /* KB so far, and in all */
    volatile LONG stop;        /* set to 1 to stop the download */
} EohProgress;

/* One launcher at a time: take this before the download, and close it (CloseHandle) when the swap is done or given up,
 * before the new launcher starts. 0: another launcher has it. *lock is INVALID_HANDLE_VALUE when the folder takes no
 * new file: then nothing can be updated either. */
int eoh_install_lock(const wchar_t *root, HANDLE *lock);
/* Downloads the release's zip of owner/repo and checks its size and SHA-256. */
int eoh_install_download(const wchar_t *root, const wchar_t *owner_repo, const EohRelease *release, EohProgress *progress);
/* Unpacks update\download.zip into update\new, and checks that it holds the port. */
int eoh_install_unpack(const wchar_t *root);
/* Swaps the new version in. The game must be closed. Any result but OK: the installed version is as it was. */
int eoh_install_swap(const wchar_t *root);
/* Back to the version before, when the new launcher cannot even start. */
void eoh_install_undo(const wchar_t *root);
/* At every start: undoes a swap that was cut off, or ends a finished update: what the player had put beside the game
 * program (ReShade's settings, say) moves to the new version, and the old one is removed. Leaves
 * everything alone while another launcher updates. */
void eoh_install_tidy(const wchar_t *root);
/* A file's SHA-256; 0 when it cannot be read. For tests too. */
int eoh_sha256(const wchar_t *file, unsigned char out[32]);
#endif
