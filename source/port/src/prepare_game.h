/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PREPARE_GAME_H
#define PREPARE_GAME_H
/* Writes OUT/boot-linked.bin and OUT/content.bin from the game folder GAME (eboot.bin, sce_module,
 * sce_sys), as scripts/prepare.py + link_modules.py + content_profile.py do. OUT must exist.
 * Returns 0, or 1 after printing "prepare failed: ..." to stderr. */
int prepare_game(const char *game, const char *out_dir, int quiet);
/* The reason of the last failure (empty after a success). */
const char *prepare_game_error(void);
/* `--check-game GAME`: is this the Eyes of Heaven build the port supports? Prints "key: value"
 * lines ending with "result: ok|warning|error" and a plain-language "message:". Returns 0 ok,
 * 2 warning (may still run), 1 error (will not run). Writes nothing. */
int check_game(const char *game);
#endif
