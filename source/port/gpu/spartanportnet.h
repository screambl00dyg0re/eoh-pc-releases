/* spartanport: online play (shadPS4's network and PSN libraries talking to a shadNet server),
 * built from gpu/net.cmake. The C loader uses it only when built with SPARTAN_ONLINE_BUILD and
 * run with SPARTAN_ONLINE=1; otherwise the game's network imports keep their offline answers
 * (runtime_services.c). */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* 1 when SPARTAN_ONLINE=1. */
int spartanportnet_enabled(void);
/* Reads the game's NP communication IDs (NPWR....._..) from <game_dir>/sce_sys/npbind.dat, as shadPS4's
 * emulator.cpp does; rankings (NpScore) and online storage (NpTus/NpTss) refuse every request without them.
 * Call before spartanportnet_start. Returns how many were found. */
int spartanportnet_set_game_dir(const char *game_dir);
/* The ID this copy signs in to shadNet with in place of the bare title ID: title, game files version and the port's
 * online version, e.g. "CUSA04909-0100-N1". shadNet keeps rooms apart by it (worlds.cfg can group several IDs), so
 * copies that would not stay in step never meet. It also goes in the version report that the server's
 * clientversions.cfg rules check. Call before spartanportnet_start; without it the bare title ID is used. */
void spartanportnet_set_match_id(const char *match_id);
/* Messages for the player from the online libraries (server offline, this version refused by the server, matchmaking
 * full). Without a hook they only go to the log. */
void spartanportnet_set_notice_hook(void (*hook)(const char *title, const char *detail));
/* Session invitations (spartanport_net_invite.cpp). The PS4 system events the online libraries post (an accepted
 * invitation: SESSION_INVITATION) for sceSystemServiceReceiveEvent: copies the next one (8196 bytes) into out,
 * 1 when there was one. */
int spartanportnet_system_event(void *out);
/* How many such events wait (sceSystemServiceGetStatus eventNum: the game reads them only when it is not 0). */
int spartanportnet_system_event_count(void);
/* Sends an invitation to the game session session_id (the game's own, from its InvitationDialog) to the players
 * named; returns 0 when it cannot start (one is already being sent). Poll: -2 none, 0 sending, 1 sent, -1 failed,
 * -3 no player of that name on the server. */
int spartanportnet_invite_send_begin(const char *session_id, const char *const *names, int count, const char *message);
int spartanportnet_invite_send_poll(void);
/* The people the invite list offers: shadNet friends (online ones first), then the players met in rooms (newest
 * first, <user dir>/online-players.txt). Writes up to `most` names (online IDs) and a note for each ("Friend, online
 * now", "Played together on 2026-12-15"); returns how many. */
int spartanportnet_invite_people(char (*names)[17], char (*notes)[64], int most);
/* Friends for the port's menu: up to `most` names with a kind each (0 friend offline, 1 friend online, 2 asks to be
 * this player's friend, 3 this player asked, 4 played together); returns how many. Blocked players are left out. */
int spartanportnet_friends_list(char (*names)[17], int *kinds, int most);
/* Sends a friend request, or accepts the one received from `name`; 1 when it went to the server. */
int spartanportnet_friend_request(const char *name);
/* Removes a friend, or declines or cancels a request; 1 when it went to the server. */
int spartanportnet_friend_remove(const char *name);
/* The oldest invitation this player has not answered: 1 and its sender and ID, else 0. One not answered in
 * 15 minutes is dropped (its room has most likely ended). */
int spartanportnet_invite_arrived(char *from, int from_size, char *invitation_id, int id_size);
/* Accept (the game then joins the inviter's session) or decline; runs in the background. */
void spartanportnet_invite_answer(const char *invitation_id, int accept);
/* Signs in (creating the account in <user_dir>/online.ini the first time) and registers the
 * network libraries. Returns 1 when online mode is on and ready, 0 when off or refused. */
int spartanportnet_start(const char *user_dir);
/* Address for a NID#library import from the network libraries, 0 when not online or not one. */
uintptr_t spartanportnet_resolve(const char *scoped_nid);
/* How many import lookups the online libraries answered. */
unsigned spartanportnet_routed_count(void);
/* Closes the game's UDP port and removes its router entry (PCP and UPnP). The game ends without
 * destructors, so without this the entry stays; one common router never drops it and
 * stops opening ports once enough pile up (2026-12-14). */
void spartanportnet_stop(void);
#ifdef __cplusplus
}
#endif
