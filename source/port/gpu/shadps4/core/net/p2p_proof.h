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

u64 SipHash(const Key& key, std::span<const u8> data); // for the test
void ResetForTesting();

} // namespace Core::Net::P2P::Proof
