/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Discord status ("Rich Presence") for Eyes of Heaven: what the player is doing shows on their Discord
 * profile. Talks to the Discord app on the same PC over its local pipe (\\.\pipe\discord-ipc-0..9),
 * as Discord's public RPC documents it; no Discord library, no account, no network of its own.
 * Inert without an application ID, when switched off, and when Discord is not running. */
#ifndef EOH_DISCORD_H
#define EOH_DISCORD_H

/* Starts the background thread. app_id: the Discord application's ID (digits); NULL or "" = inert.
 * pipe_base: NULL for Discord's own pipes, or a test's pipe name without its final digit. */
void eoh_discord_start(const char *app_id, const char *pipe_base);
/* What to show. details: first line ("Story Mode"), state: second line ("Watching a cutscene").
 * The elapsed-time clock restarts when details changes. enabled=0 clears the status. Cheap: copies
 * the strings under a lock and wakes the thread only when something changed. */
void eoh_discord_set(int enabled, const char *details, const char *state);
/* Clears the status and stops the thread (waits at most ~1 s). */
void eoh_discord_stop(void);
/* For tests and the log: 1 once Discord answered the handshake, 0 otherwise. */
int eoh_discord_connected(void);
/* The menu's live on/off byte (0 = cleared), checked every second; NULL = always on. */
void eoh_discord_switch(const volatile unsigned char *on);

#endif
