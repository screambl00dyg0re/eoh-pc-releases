// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "core/libraries/np/np_signaling/np_signaling_transport.h"

#include <atomic>
#include <cstring>

namespace Libraries::Np::NpSignaling::Transport {

namespace {
TransportHooks g_transport{};
PeerResolver g_peer_resolver = nullptr;
bool g_matching2_enabled = false;
u32 g_mm_server_addr = 0;
u16 g_mm_server_udp_port = 0;
std::atomic<u32> g_self_ext_addr{0};  // spartanport: our public address from the STUN echo
std::atomic<u32> g_self_home_addr{0}; // spartanport: our home-network address
} // namespace

void SetTransportHooks(const TransportHooks& hooks) {
    g_transport = hooks;
}

int SignalingSendTo(const void* data, u32 len, u32 dest_addr, u16 dest_port) {
    return g_transport.signaling_send ? g_transport.signaling_send(data, len, dest_addr, dest_port)
                                      : -1;
}

int SignalingRecvFrom(void* buf, u32 len, u32* from_addr, u16* from_port) {
    return g_transport.signaling_recv ? g_transport.signaling_recv(buf, len, from_addr, from_port)
                                      : -1;
}

int ControlSendTo(const void* data, u32 len, u32 dest_addr, u16 dest_port) {
    return g_transport.control_send ? g_transport.control_send(data, len, dest_addr, dest_port)
                                    : -1;
}

int ControlRecvFrom(void* buf, u32 len, u32* from_addr, u16* from_port) {
    return g_transport.control_recv ? g_transport.control_recv(buf, len, from_addr, from_port) : -1;
}

bool TransportIsReady() {
    return g_transport.transport_ready ? g_transport.transport_ready() : false;
}

u16 ConfiguredPort() {
    return g_transport.configured_port ? g_transport.configured_port() : 0;
}

u32 AdvertisedAddr() {
    return g_transport.advertised_addr ? g_transport.advertised_addr() : 0;
}

bool EnsureTransport() {
    return g_transport.ensure_transport ? g_transport.ensure_transport() : TransportIsReady();
}

void SetPeerResolver(PeerResolver fn) {
    g_peer_resolver = fn;
}

void SetMatching2Enabled(bool enabled) {
    g_matching2_enabled = enabled;
}

void SetMmServerEndpoint(u32 addr, u16 udp_port) {
    g_mm_server_addr = addr;
    g_mm_server_udp_port = udp_port;
}

bool ResolvePeer(std::string_view online_id, u32* out_addr, u16* out_port) {
    return g_peer_resolver ? g_peer_resolver(online_id, out_addr, out_port) : false;
}

bool Matching2Enabled() {
    return g_matching2_enabled;
}

u32 MmServerAddr() {
    return g_mm_server_addr;
}

u16 MmServerUdpPort() {
    return g_mm_server_udp_port;
}

bool IsPrivateAddr(u32 addr) {
    u8 b[4];
    std::memcpy(b, &addr, sizeof(b)); // network order: b[0] is the first number
    return b[0] == 127 || b[0] == 10 || (b[0] == 172 && (b[1] & 0xf0) == 16) ||
           (b[0] == 192 && b[1] == 168) || (b[0] == 169 && b[1] == 254);
}

u32 PeerAddrFromServer(u32 addr) {
    const u32 server = g_mm_server_addr;
    if (addr != 0 && IsPrivateAddr(addr) && server != 0 && !IsPrivateAddr(server)) {
        return server;
    }
    return addr;
}

u32 PeerAddrFromPacket(u32 mapped_addr, u32 from_addr) {
    if (mapped_addr == 0) {
        return from_addr;
    }
    if (IsPrivateAddr(mapped_addr) && from_addr != 0 && !IsPrivateAddr(from_addr)) {
        return from_addr;
    }
    // Same router: the peer reports our own public address but its packet came over the home
    // network, so answer it there.
    const u32 self = g_self_ext_addr.load();
    if (self != 0 && mapped_addr == self && from_addr != 0 && IsPrivateAddr(from_addr) &&
        SameHomeNetwork(from_addr, g_self_home_addr.load())) {
        return from_addr;
    }
    return mapped_addr;
}

u32 PeerAddrToAnswer(u32 mapped_addr, u32 from_addr, u32 server_addr) {
    const u32 addr = PeerAddrFromPacket(mapped_addr, from_addr);
    return addr == from_addr || (server_addr != 0 && addr == server_addr) ? addr : from_addr;
}

void SetSelfExternalAddr(u32 addr) {
    g_self_ext_addr.store(addr);
}

void SetSelfHomeAddr(u32 addr) {
    g_self_home_addr.store(addr);
}

bool SameHomeNetwork(u32 peer_home, u32 own_home) {
    u8 a[4], b[4];
    std::memcpy(a, &peer_home, sizeof(a)); // network order: a[0] is the first number
    std::memcpy(b, &own_home, sizeof(b));
    // Never this-PC-only (127/8) or no-router (169.254/16) addresses; otherwise the same first
    // two numbers as ours (home networks are /24 or at most /16).
    if (own_home == 0 || a[0] == 127 || (a[0] == 169 && a[1] == 254)) {
        return false;
    }
    return a[0] == b[0] && a[1] == b[1];
}

u32 SelfExternalAddr() {
    return g_self_ext_addr.load();
}

bool PeerEndpointFromServer(u32 server_addr, u16 server_port, u32 local_addr, u16 local_port,
                            u32* out_addr, u16* out_port) {
    const u32 self = g_self_ext_addr.load();
    const u32 home = g_self_home_addr.load();
    if (self != 0 && server_addr == self && !IsPrivateAddr(server_addr) && local_addr != 0 &&
        IsPrivateAddr(local_addr) && SameHomeNetwork(local_addr, home)) {
        *out_addr = local_addr;
        *out_port = local_port != 0 ? local_port : server_port;
        return true;
    }
    *out_addr = PeerAddrFromServer(server_addr);
    *out_port = server_port;
    return false;
}

} // namespace Libraries::Np::NpSignaling::Transport
