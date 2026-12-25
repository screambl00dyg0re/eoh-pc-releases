// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string_view>

#include "common/types.h"

namespace Libraries::Np::NpSignaling::Transport {

struct TransportHooks {
    int (*signaling_send)(const void* data, u32 len, u32 dest_addr, u16 dest_port) = nullptr;
    int (*signaling_recv)(void* buf, u32 len, u32* from_addr, u16* from_port) = nullptr;
    int (*control_send)(const void* data, u32 len, u32 dest_addr, u16 dest_port) = nullptr;
    int (*control_recv)(void* buf, u32 len, u32* from_addr, u16* from_port) = nullptr;
    bool (*transport_ready)() = nullptr;
    u16 (*configured_port)() = nullptr;
    u32 (*advertised_addr)() = nullptr;
    bool (*ensure_transport)() = nullptr;
};
void SetTransportHooks(const TransportHooks& hooks);

int SignalingSendTo(const void* data, u32 len, u32 dest_addr, u16 dest_port);
int SignalingRecvFrom(void* buf, u32 len, u32* from_addr, u16* from_port);
int ControlSendTo(const void* data, u32 len, u32 dest_addr, u16 dest_port);
int ControlRecvFrom(void* buf, u32 len, u32* from_addr, u16* from_port);
bool TransportIsReady();
u16 ConfiguredPort();
u32 AdvertisedAddr();
bool EnsureTransport();

using PeerResolver = bool (*)(std::string_view online_id, u32* out_addr, u16* out_port);
void SetPeerResolver(PeerResolver fn);
void SetMatching2Enabled(bool enabled);
void SetMmServerEndpoint(u32 addr, u16 udp_port);

bool ResolvePeer(std::string_view online_id, u32* out_addr, u16* out_port);
bool Matching2Enabled();
u32 MmServerAddr();
u16 MmServerUdpPort();

// spartanport: a server hosted in a player's home. The server hands out each player's address as
// it saw it, so a game on the server's own network shows up as 127.x / 192.168.x and nobody
// outside can reach that. Addresses are IPv4 in network order.
// True for 127/8, 10/8, 172.16/12, 192.168/16 and 169.254/16 (one PC or one home only).
bool IsPrivateAddr(u32 addr);
// A peer address from the server: private while the server we use is public means the peer
// sits on the server's network, so it is reached at the server's public address.
u32 PeerAddrFromServer(u32 addr);
// The address to answer a peer's packet at: its own report (mapped) unless that is private and
// the packet came from a public address (the peer's game shares a home with the server).
u32 PeerAddrFromPacket(u32 mapped_addr, u32 from_addr);
// The same for a packet anyone could have sent: the address it reports counts only when the packet came
// from there or our server gave that address for this player (server_addr, 0 = none). Otherwise the
// sender's own, so nobody can point our packets at someone else.
u32 PeerAddrToAnswer(u32 mapped_addr, u32 from_addr, u32 server_addr);

// spartanport: players behind the same home router. The server sees them all at one public
// address, and most routers drop packets sent to their own public address from inside, so they
// must use each other's home-network address (sent by our patched shadNet as local_addr).
// Our own public address, as the server's STUN echo reported it (network order).
void SetSelfExternalAddr(u32 addr);
u32 SelfExternalAddr();
// Our own home-network address (network order). A peer's home address is used only when it is on
// the same home network (same first two numbers), never 127/8 or 169.254/16.
void SetSelfHomeAddr(u32 addr);
bool SameHomeNetwork(u32 peer_home, u32 own_home);
// The address and port to reach a peer the server reported at server_addr:server_port (both
// network order) with home-network address local_addr:local_port (0 when unknown). Uses the
// home address when the peer's public address is ours; otherwise PeerAddrFromServer.
// Returns true when it chose the home address.
bool PeerEndpointFromServer(u32 server_addr, u16 server_port, u32 local_addr, u16 local_port,
                            u32* out_addr, u16* out_port);

} // namespace Libraries::Np::NpSignaling::Transport
