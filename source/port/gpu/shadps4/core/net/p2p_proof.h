// spartanport: proof that a connection message (np/signaling_handler.cpp) really comes from the other
// player. Those messages say who sent them only by name, and anyone can write a name: without a proof,
// someone who knows a player's address and the opponent's name could end the match or point the packets
// somewhere else.
//
// Two players who share a room each send the other 16 random bytes as a hidden room message through the
// online server, next to the relay's (np_matching2_mm.cpp); the server fills in the real sender. The two
// values XORed are the pair's key. Every connection message to that player then ends with 8 more bytes:
// SipHash-2-4 of the message with that key. A message without the right 8 bytes is dropped.
//
// Older versions (up to beta 5) never send their 16 bytes: with them everything stays as it was.
// A copy of a real message can be sent again by someone who can read the traffic; that person could cut
// the connection anyway.

#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

#include "core/net/p2p_transport.h"

namespace Core::Net::P2P::Proof {

using Key = std::array<u8, 16>;
constexpr size_t kSize = 8;

// While the two sides swap their values, one is ready a moment before the other. For this long after a
// first swap with a player, messages without the right proof still count, unless a right one came already.
constexpr auto kSwapTime = std::chrono::seconds(2);

// We sent `peer` our value for a new room.
void Begin(std::string_view peer, Clock::time_point now);
// Both values are known. The key before it still counts as right (the other side may be a moment behind).
void SetKey(std::string_view peer, const Key& key, Clock::time_point now);
// `peer` sent no value for this room: an older version.
void Forget(std::string_view peer);

// The 8 bytes for a message to `peer`; false when there is no key (send it without).
bool Make(std::string_view peer, std::span<const u8> message, std::array<u8, kSize>* out);
// Whether a message that says it is from `peer` counts. proof: the bytes after it, or empty.
bool Accept(std::string_view peer, std::span<const u8> message, std::span<const u8> proof, Clock::time_point now);

// The port's own hello (p2p_transport.cpp) comes from an address, not from a name. `peer` answered our
// connection messages from `from`: that is where its hellos come from too.
void NotePlace(std::string_view peer, const Endpoint& from, Clock::time_point now);
// Whether a player we are connecting or connected to is at `from`. While one with a key is there, places of
// players without a key do not count: every version we can meet has one, so those are made up.
bool IsPlayer(const Endpoint& from, Clock::time_point now);
// The 8 bytes for a hello to `to`; false when there is no key.
bool MakeHello(const Endpoint& to, std::span<const u8> hello, std::array<u8, kSize>* out);
// What a hello from `from` says: `packet` without its proof, or empty when it does not count. Beta 6 has a
// key but sends hellos without a proof: those count until the first one with the right proof.
std::span<const u8> AcceptHello(const Endpoint& from, std::span<const u8> packet, Clock::time_point now);

u64 SipHash(const Key& key, std::span<const u8> data); // for the test
void ResetForTesting();

} // namespace Core::Net::P2P::Proof
