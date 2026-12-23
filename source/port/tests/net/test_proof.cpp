// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: connection messages only count with the pair's proof (core/net/p2p_proof.cpp).
#include <cstdio>
#include <vector>

#include "core/net/p2p_proof.h"

namespace P = Core::Net::P2P::Proof;
using namespace std::chrono_literals;

static int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);                                    \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

int main() {
    const auto t0 = Core::Net::P2P::Clock::now();
    P::Key key{}, other{}, next{};
    for (size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<u8>(i), other[i] = static_cast<u8>(i + 1), next[i] = static_cast<u8>(200 - i);
    }

    // SipHash-2-4's own published values: key 00..0f, message 00 01 02 ...
    std::vector<u8> data;
    CHECK(P::SipHash(key, data) == 0x726fdb47dd0e0e31ULL);
    for (u8 i = 0; i < 15; ++i) data.push_back(i);
    CHECK(P::SipHash(key, data) == 0xa129ca6149be45e5ULL);

    std::vector<u8> bye(50, 7);
    std::array<u8, P::kSize> proof{}, wrong{};

    // An older version: nothing is added, everything counts, as before.
    CHECK(!P::Make("bob", bye, &proof));
    CHECK(P::Accept("bob", bye, {}, t0));
    P::Begin("bob", t0);
    CHECK(!P::Make("bob", bye, &proof) && P::Accept("bob", bye, {}, t0 + 1h));

    // Both values swapped. Until bob's first right message (at most 2 seconds) others still count.
    P::SetKey("bob", key, t0);
    CHECK(P::Make("bob", bye, &proof));
    CHECK(P::Accept("bob", bye, {}, t0 + 1s));
    CHECK(!P::Accept("bob", bye, {}, t0 + 3s));
    P::SetKey("bob", other, t0), P::SetKey("bob", key, t0);
    CHECK(P::Accept("bob", bye, proof, t0 + 100ms));

    // From then on: only with the right proof. This is the attack: a "bye" with only bob's name.
    CHECK(!P::Accept("bob", bye, {}, t0 + 200ms));
    CHECK(!P::Accept("bob", bye, wrong, t0 + 200ms));
    CHECK(P::Accept("bob", bye, proof, t0 + 10min));
    std::vector<u8> changed = bye;
    changed[40] ^= 1; // the address in it changed
    CHECK(!P::Accept("bob", changed, proof, t0 + 10min));
    CHECK(P::Accept("carol", bye, {}, t0 + 10min)); // others are not touched

    // A new room: bob may still use the old key for a moment; then only the new one.
    P::Begin("bob", t0 + 20min);
    P::SetKey("bob", next, t0 + 20min);
    CHECK(P::Accept("bob", bye, proof, t0 + 20min + 10ms));
    CHECK(!P::Accept("bob", bye, {}, t0 + 20min + 10ms)); // a new room opens no gap
    CHECK(P::Make("bob", bye, &wrong) && wrong != proof);
    CHECK(P::Accept("bob", bye, wrong, t0 + 20min + 10s));

    // Joining the same room again changes nothing.
    P::Begin("bob", t0 + 21min);
    CHECK(!P::Accept("bob", bye, {}, t0 + 21min) && P::Accept("bob", bye, wrong, t0 + 21min));

    // Bob comes back with an older version: as before again.
    P::Forget("bob");
    CHECK(!P::Make("bob", bye, &proof) && P::Accept("bob", bye, {}, t0 + 30min));

    // The one we play with stays protected however many others come by.
    P::SetKey("rival", key, t0 + 31min);
    CHECK(P::Make("rival", bye, &proof));
    for (int i = 0; i < 3000; ++i) {
        const auto t = t0 + 31min + std::chrono::seconds(i);
        P::SetKey("p" + std::to_string(i), key, t);
        CHECK(P::Accept("rival", bye, proof, t) && !P::Accept("rival", bye, {}, t + 5s));
    }
    CHECK(P::Make("p2999", bye, &proof) && !P::Make("p0", bye, &proof));

    std::puts(failures ? "proof-test: FAIL" : "PASS: connection messages count only with the pair's proof");
    return failures != 0;
}
