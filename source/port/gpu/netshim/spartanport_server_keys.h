// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: the online servers this game signs in to only encrypted, with the SHA-256 of their public keys.
// Two keys each: the one in use and a spare that is kept away from the server, so a lost or stolen key can be
// replaced without locking out every copy of the game. tools/server/make-keys.sh makes them and prints these lines.
// A server that is not listed here stays plain, as in beta 6. A new server or key goes on the server first, then in a
// released game (tools/server/deploy.sh refuses a key that is not in this list).
#pragma once
#include "common/types.h"

namespace SpartanNet {
struct KnownServer {
    const char* host;
    u16 plain_port;       // as written in server.txt
    const char* security; // "port:web port:key in use,spare key"
};
inline constexpr KnownServer kKnownServers[] = {
    {"161.35.189.165", 31313, "31317:31318:005fe76151db39985bb61d34fd2098e7b2f30995e676b34a55981ab3c7485b6b,cff769bbbc13cd4a4cd24ca40f59a77ecdea187b0dbaf4e897ae530d4391ba09"},
};
} // namespace SpartanNet
