// spartanport: the players met in online rooms, for the invite list (spartanport_net_invite.cpp).
#pragma once
#include <string>

// Reads <user_dir>/online-players.txt (spartanportnet_start); later meetings are written back to it.
void SpartanNetPlayersLoad(const char* user_dir);
// Another player shared a room with this one (np_matching2_internal.cpp: the members found on joining a room and
// every member who joins later). Keeps the newest 20; the player's own name is ignored.
void SpartanNetPlayerMet(const std::string& name);
