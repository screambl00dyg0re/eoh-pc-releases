// spartanport: the relay, for two players whose routers block each other.
//
// Every player-to-player packet goes through Transport (p2p_transport.cpp). When a peer has never
// answered directly some seconds after we started contacting it, the transport sends that peer's
// packets to the relay server instead, wrapped in a small header, and the relay passes them on to
// the peer. Packets that come back through the relay are unwrapped and handed to the transport as
// if they had come straight from the peer, so the game never notices. Only that pair is relayed.
//
// The relay only forwards between the two players that registered the same pair tag. The tag is
// value(A) XOR value(B), two random values the players swapped as hidden room messages through the
// online server (np_matching2_mm.cpp), so only the two of them know it. The relay never sends to an
// address a packet asks for, so it can't be used to reach anyone else.
// Server: port/tools/relay/eoh-relay.cpp. Notes: D:/EoH recomp/relay-2026-12-17.md.

#pragma once

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/net/p2p_transport.h"

namespace Core::Net::P2P::Relay {

// Wire format (both ways): 'R' 'L' version type, then the 16-byte pair tag, then:
//   Register (to the relay): side 0/1, the 8-byte code (zeros at first), 3 padding bytes
//   Code (back): the 8-byte code for our address; Register is sent again with it
//   Registered (back): 1 when the other side is registered too
//   Data (to the relay) / DataBack (from it): the packet
// The code proves to the relay that the address is really ours (see eoh-relay.cpp).
constexpr u8 kMagic0 = 'R';
constexpr u8 kMagic1 = 'L';
constexpr u8 kVersion = 1;
constexpr size_t kTagSize = 16;
constexpr size_t kHeaderSize = 4 + kTagSize;
constexpr u16 kDefaultPort = 31316;
enum Type : u8 { Register = 1, Registered = 2, Data = 3, DataBack = 4, Code = 5 };
constexpr size_t kRegisterSize = kHeaderSize + 1 + 8 + 3;
using Tag = std::array<u8, kTagSize>;

// How long a peer may stay silent on the direct path before its packets go through the relay.
constexpr auto kDirectWait = std::chrono::seconds(5);
// How often a pair is registered again while it is in use (keeps the router's path to the relay open).
constexpr auto kRegisterEvery = std::chrono::seconds(10);
// A pair with no contact for this long stops registering (its tag is kept for later).
constexpr auto kIdleAfter = std::chrono::seconds(60);

// Online side (np code) -----------------------------------------------------------------------
// The relay server (IPv4 and its port, network order) and the online server's UDP (STUN) port on
// the same host. addr 0 turns the relay off.
void SetServer(u32 addr_be, u16 relay_port_be, u16 stun_port_be);
// The pair tag for `peer` (its online name) and our side (0 when our name sorts first).
void SetPair(std::string_view peer, const Tag& tag, u8 side);
// We are trying to reach `peer` at this address (a signaling handshake was sent).
void NoteContact(std::string_view peer, u32 addr_be, u16 port_be);
void NoteContact(std::string_view peer, u32 addr_be, u16 port_be, Clock::time_point now);
// The game's connection to `peer` is up (signaling established): that counts as its answer, from
// whatever address it came.
void NoteConnected(std::string_view peer, Clock::time_point now);

// Telling the player (np_handler.cpp WorkerThread) ----------------------------------------------
// How long the game may keep trying to reach a player with no answer, directly or through the
// relay, before the player is told who could not be reached and why. The relay takes over after
// kDirectWait, and both players are normally registered by then, so a relayed pair answers well
// before this.
constexpr auto kNoAnswerAfter = std::chrono::seconds(15);
// The game may also give up first: the joiner's game does, with only "A communication error has
// occurred" (msg-blocked, 2026-12-17). An attempt that lasted this long (the relay had its turn)
// and ended with no answer is told too.
constexpr auto kRelayTried = kDirectWait + std::chrono::seconds(1);
enum class NoAnswer : u8 {
    NoRelay,        // no relay for this pair (no relay server, or the pair's secret never arrived)
    RelaySilent,    // the relay server didn't answer us either
    OtherNotThere,  // the relay answered us, but the other player never registered there
    NothingThrough, // both are registered at the relay, but nothing came back from the other player
};
struct Unreachable {
    std::string peer;
    NoAnswer why;
};
// Players with no answer since the game started trying to reach them: still trying after
// kNoAnswerAfter, or given up after at least kRelayTried. Each one once per attempt. An attempt ends
// when the game stops trying for a few seconds (it gave up, or connected: then it was answered).
std::vector<Unreachable> TakeUnreachable(Clock::time_point now);

// Transport side (called with the transport's mutex held) ------------------------------------
// Test switch SPARTAN_NET_TEST_NO_DIRECT=1: every direct packet to or from another player is
// dropped, as by a router that blocks them; only the online server and the relay get through.
bool BlocksDirect(const Endpoint& peer);
// A packet for `to`: when that peer is relayed, *out is the wrapped packet and *relay where it goes.
bool Wrap(std::span<const u8> packet, const Endpoint& to, std::vector<u8>* out, Endpoint* relay);
enum class Incoming { NotRelay, Consumed, Packet };
// A packet that arrived from `from`. Packet: *inner came through the relay from *peer.
Incoming Unwrap(std::span<const u8> packet, const Endpoint& from, std::vector<u8>* inner,
                Endpoint* peer);
// A packet came straight from `from` (not through the relay).
void NoteDirect(const Endpoint& from, Clock::time_point now);
// Registrations due now, to send as they are (to the relay).
void Tick(Clock::time_point now, std::vector<std::pair<std::vector<u8>, Endpoint>>* out);
std::optional<Clock::time_point> NextTick();

// Tests -------------------------------------------------------------------------------------
void ResetForTesting(bool block_direct);

} // namespace Core::Net::P2P::Relay
