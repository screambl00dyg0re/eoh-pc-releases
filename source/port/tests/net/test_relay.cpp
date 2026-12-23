// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: the relay for players whose routers block each other. Checks the relay server's
// rules (tools/relay/eoh-relay.cpp) and the game's side (core/net/p2p_relay.cpp) against each other.
#include <cstdio>
#include <cstring>
#include <winsock2.h>
#include <ws2tcpip.h>

#include "core/net/p2p_relay.h"
#define EOH_RELAY_NO_MAIN
#include "../../tools/relay/eoh-relay.cpp"

namespace R = Core::Net::P2P::Relay;
using Core::Net::P2P::Clock;
using Core::Net::P2P::Endpoint;

static int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);                                    \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

static u32 Ip(const char* text) {
    u32 a = 0;
    inet_pton(AF_INET, text, &a);
    return a;
}

static Endpoint Ep(const char* ip, u16 port) {
    return Endpoint::IPv4(ip, port);
}

static eoh_relay::Addr AddrOf(const char* ip, u16 port) {
    return {Ip(ip), htons(port)};
}

// A register packet as the game builds it, with a code.
static std::vector<u8> RegisterPacket(const R::Tag& tag, u8 side, u64 code) {
    std::vector<u8> p{'R', 'L', 1, R::Register};
    p.insert(p.end(), tag.begin(), tag.end());
    p.push_back(side);
    const u8* c = reinterpret_cast<const u8*>(&code);
    p.insert(p.end(), c, c + 8);
    p.resize(R::kRegisterSize, 0);
    return p;
}

int main() {
    const auto now = Clock::now();
    R::Tag tag{};
    for (size_t i = 0; i < tag.size(); ++i) tag[i] = static_cast<u8>(17 * i + 3);
    const auto alice = AddrOf("203.0.113.200", 3658);  // this copy, as the relay sees it
    const auto bob = AddrOf("203.0.113.16", 3658);     // the other player
    const auto mallory = AddrOf("203.0.113.9", 4000);   // someone else
    const Endpoint bob_direct = Ep("203.0.113.16", 3658);
    const Endpoint server = Ep("161.35.189.165", R::kDefaultPort);

    // --- the relay server on its own ---
    {
        eoh_relay::Table table;
        std::vector<u8> reply;
        eoh_relay::Addr to;
        // First step: a code comes back, smaller than the request, to the sender's own address.
        auto reg = RegisterPacket(tag, 0, 0);
        CHECK(table.Handle(reg.data(), reg.size(), alice, now, &reply, &to));
        CHECK(reply.size() == R::kHeaderSize + 8 && reply.size() < reg.size());
        CHECK(reply[3] == R::Code && to == alice);
        CHECK(table.Pairs() == 0); // nothing is kept for an unproven address
        u64 code;
        std::memcpy(&code, reply.data() + R::kHeaderSize, 8);
        // Someone sending alice's code from another address gets only its own code back.
        reg = RegisterPacket(tag, 0, code);
        CHECK(table.Handle(reg.data(), reg.size(), mallory, now, &reply, &to));
        CHECK(reply[3] == R::Code && to == mallory && table.Pairs() == 0);
        // Second step from alice: registered, bob not there yet.
        CHECK(table.Handle(reg.data(), reg.size(), alice, now, &reply, &to));
        CHECK(reply[3] == R::Registered && reply.back() == 0 && to == alice);
        CHECK(table.Pairs() == 1 && table.BothThere() == 0);
        // Data before bob is there: nothing goes out.
        std::vector<u8> data{'R', 'L', 1, R::Data};
        data.insert(data.end(), tag.begin(), tag.end());
        data.insert(data.end(), {0xFF, 1, 2, 3});
        CHECK(!table.Handle(data.data(), data.size(), alice, now, &reply, &to));
        // Bob registers the other side.
        auto reg_b = RegisterPacket(tag, 1, table.CodeFor(tag, 1, bob));
        CHECK(table.Handle(reg_b.data(), reg_b.size(), bob, now, &reply, &to));
        CHECK(reply[3] == R::Registered && reply.back() == 1 && to == bob && table.BothThere() == 1);
        // Now alice's data goes to bob, same size, and bob's to alice.
        CHECK(table.Handle(data.data(), data.size(), alice, now, &reply, &to));
        CHECK(to == bob && reply.size() == data.size() && reply[3] == R::DataBack);
        CHECK(std::memcmp(reply.data() + R::kHeaderSize, data.data() + R::kHeaderSize, 4) == 0);
        CHECK(table.Handle(data.data(), data.size(), bob, now, &reply, &to) && to == alice);
        // Mallory, not registered, can't send through the pair even with the tag.
        CHECK(!table.Handle(data.data(), data.size(), mallory, now, &reply, &to));
        // Not ours, or too big: dropped.
        std::vector<u8> junk(40, 0x42);
        CHECK(!table.Handle(junk.data(), junk.size(), alice, now, &reply, &to));
        std::vector<u8> big = data;
        big.resize(eoh_relay::kMaxPacket + 1);
        CHECK(!table.Handle(big.data(), big.size(), alice, now, &reply, &to));
        // Idle players are forgotten.
        table.Sweep(now + std::chrono::seconds(30));
        CHECK(table.Pairs() == 1);
        table.Sweep(now + std::chrono::seconds(120));
        CHECK(table.Pairs() == 0);
    }
    // Rate limit: a flood from one player is cut after its allowance.
    {
        eoh_relay::Limits limits;
        limits.burst_bytes = 1000;
        limits.bytes_per_second = 1000;
        eoh_relay::Table table(limits);
        std::vector<u8> reply;
        eoh_relay::Addr to;
        auto a = RegisterPacket(tag, 0, table.CodeFor(tag, 0, alice));
        auto b = RegisterPacket(tag, 1, table.CodeFor(tag, 1, bob));
        table.Handle(a.data(), a.size(), alice, now, &reply, &to);
        table.Handle(b.data(), b.size(), bob, now, &reply, &to);
        std::vector<u8> data{'R', 'L', 1, R::Data};
        data.insert(data.end(), tag.begin(), tag.end());
        data.resize(400, 7);
        int passed = 0;
        for (int i = 0; i < 10; ++i) passed += table.Handle(data.data(), data.size(), alice, now, &reply, &to);
        CHECK(passed == 2);
        CHECK(table.Handle(data.data(), data.size(), alice, now + std::chrono::seconds(1), &reply, &to));
    }
    // One address can't hold more than its share of pairs.
    {
        eoh_relay::Limits limits;
        limits.max_slots_per_ip = 3;
        eoh_relay::Table table(limits);
        std::vector<u8> reply;
        eoh_relay::Addr to;
        int registered = 0;
        for (int i = 0; i < 6; ++i) {
            R::Tag t = tag;
            t[0] = static_cast<u8>(i);
            auto reg = RegisterPacket(t, 0, table.CodeFor(t, 0, mallory));
            registered += table.Handle(reg.data(), reg.size(), mallory, now, &reply, &to) && reply[3] == R::Registered;
        }
        CHECK(registered == 3 && table.Pairs() == 3);
    }

    // --- the game's side, talking to a relay table as the server would ---
    {
        eoh_relay::Table table;
        R::ResetForTesting(false);
        R::SetServer(Ip("161.35.189.165"), htons(R::kDefaultPort), htons(31314));
        R::SetPair("bob", tag, 0);
        R::NoteContact("bob", Ip("203.0.113.16"), htons(3658));
        std::vector<u8> wrapped, inner;
        Endpoint relay, peer;
        const std::vector<u8> game_packet{0xFF, 9, 8, 7};
        CHECK(!R::Wrap(game_packet, bob_direct, &wrapped, &relay)); // direct first

        // Registration in two steps against the table.
        const auto t0 = Clock::now();
        std::vector<std::pair<std::vector<u8>, Endpoint>> out;
        R::Tick(t0, &out);
        CHECK(out.size() == 1 && out[0].first.size() == R::kRegisterSize && out[0].second == server);
        std::vector<u8> reply;
        eoh_relay::Addr to;
        CHECK(table.Handle(out[0].first.data(), out[0].first.size(), alice, t0, &reply, &to) && reply[3] == R::Code);
        CHECK(R::Unwrap(reply, server, &inner, &peer) == R::Incoming::Consumed);
        out.clear();
        R::Tick(t0, &out); // sent again at once, with the code
        CHECK(out.size() == 1);
        CHECK(table.Handle(out[0].first.data(), out[0].first.size(), alice, t0, &reply, &to) && reply[3] == R::Registered);
        CHECK(R::Unwrap(reply, server, &inner, &peer) == R::Incoming::Consumed);
        CHECK(table.Pairs() == 1);

        // Still direct before the wait is over; relayed after it.
        out.clear();
        R::Tick(t0 + std::chrono::seconds(2), &out);
        CHECK(!R::Wrap(game_packet, bob_direct, &wrapped, &relay));
        R::Tick(t0 + std::chrono::seconds(6), &out);
        CHECK(R::Wrap(game_packet, bob_direct, &wrapped, &relay));
        CHECK(relay == server && wrapped.size() == R::kHeaderSize + game_packet.size());
        // A packet from bob through the relay arrives as if from bob's own address.
        auto reg_b = RegisterPacket(tag, 1, table.CodeFor(tag, 1, bob));
        table.Handle(reg_b.data(), reg_b.size(), bob, t0, &reply, &to);
        std::vector<u8> from_bob{'R', 'L', 1, R::Data};
        from_bob.insert(from_bob.end(), tag.begin(), tag.end());
        from_bob.insert(from_bob.end(), game_packet.begin(), game_packet.end());
        CHECK(table.Handle(from_bob.data(), from_bob.size(), bob, t0, &reply, &to) && to == alice);
        CHECK(R::Unwrap(reply, server, &inner, &peer) == R::Incoming::Packet);
        CHECK(peer == bob_direct && inner == game_packet);
        // Something else from the relay's address with an unknown tag is dropped, never handed on.
        std::vector<u8> stranger = reply;
        stranger[5] ^= 0x55;
        CHECK(R::Unwrap(stranger, server, &inner, &peer) == R::Incoming::Consumed);
        // Packets from anywhere else are not the relay's business.
        CHECK(R::Unwrap(reply, bob_direct, &inner, &peer) == R::Incoming::NotRelay);
    }
    // A peer that answers directly is never relayed.
    {
        R::ResetForTesting(false);
        R::SetServer(Ip("161.35.189.165"), htons(R::kDefaultPort), htons(31314));
        R::SetPair("carol", tag, 1);
        R::NoteContact("carol", Ip("203.0.113.16"), htons(3659));
        const Endpoint carol = Ep("203.0.113.16", 3659);
        R::NoteDirect(carol, Clock::now());
        std::vector<std::pair<std::vector<u8>, Endpoint>> out;
        R::Tick(Clock::now() + std::chrono::seconds(30), &out);
        std::vector<u8> wrapped;
        Endpoint relay;
        CHECK(!R::Wrap(std::vector<u8>{1, 2, 3}, carol, &wrapped, &relay));
    }
    // Two players claiming one address: neither is relayed, and relayed packets for either are dropped.
    {
        R::ResetForTesting(false);
        R::SetServer(Ip("161.35.189.165"), htons(R::kDefaultPort), htons(31314));
        R::Tag tag2 = tag;
        tag2[0] ^= 0xFF;
        R::SetPair("dave", tag, 0);
        R::SetPair("erin", tag2, 0);
        R::NoteContact("dave", Ip("203.0.113.16"), htons(3660));
        R::NoteContact("erin", Ip("203.0.113.16"), htons(3660));
        std::vector<std::pair<std::vector<u8>, Endpoint>> out;
        R::Tick(Clock::now() + std::chrono::seconds(30), &out); // both would be armed by now
        std::vector<u8> wrapped, inner;
        Endpoint relay, peer;
        CHECK(!R::Wrap(std::vector<u8>{1, 2, 3}, Ep("203.0.113.16", 3660), &wrapped, &relay));
        std::vector<u8> back{'R', 'L', 1, R::DataBack};
        back.insert(back.end(), tag.begin(), tag.end());
        back.push_back(9);
        CHECK(R::Unwrap(back, server, &inner, &peer) == R::Incoming::Consumed);
        // Once one of them moves to its own address, the other is fine again.
        R::NoteContact("erin", Ip("203.0.113.17"), htons(3660));
        CHECK(R::Wrap(std::vector<u8>{1, 2, 3}, Ep("203.0.113.16", 3660), &wrapped, &relay));
    }
    // The relay table's hash is keyed: two tables (two secret keys) file the same tags differently.
    {
        eoh_relay::Table one, two;
        bool differs = false;
        for (int i = 0; i < 8 && !differs; ++i) {
            R::Tag t = tag;
            t[15] = static_cast<u8>(i);
            differs = one.TagHashOf(t) != two.TagHashOf(t);
        }
        CHECK(differs);
    }
    // The blocking test switch lets the online server and the relay through, nothing else.
    {
        R::ResetForTesting(true);
        R::SetServer(Ip("127.0.0.1"), htons(R::kDefaultPort), htons(31314));
        CHECK(!R::BlocksDirect(Ep("127.0.0.1", R::kDefaultPort)));
        CHECK(!R::BlocksDirect(Ep("127.0.0.1", 31314)));
        CHECK(R::BlocksDirect(Ep("127.0.0.1", 3659))); // another copy on this PC
        CHECK(R::BlocksDirect(Ep("203.0.113.16", 3658)));
        R::ResetForTesting(false);
        CHECK(!R::BlocksDirect(Ep("203.0.113.16", 3658)));
    }

    // Telling the player who could not be reached, and why (TakeUnreachable). The game sends a
    // handshake every 500 ms while it tries to reach a player.
    {
        const auto t0 = Clock::now();
        const auto at = [&](int ms) { return t0 + std::chrono::milliseconds(ms); };
        const auto keep_trying = [&](const char* name, u16 port, int from_ms, int to_ms) {
            for (int ms = from_ms; ms <= to_ms; ms += 500) {
                R::NoteContact(name, Ip("203.0.113.16"), htons(port), at(ms));
            }
        };
        const auto registered = [&](bool other_there) {
            std::vector<u8> p{'R', 'L', 1, R::Registered};
            p.insert(p.end(), tag.begin(), tag.end());
            p.push_back(other_there ? 1 : 0);
            std::vector<u8> inner;
            Endpoint peer;
            CHECK(R::Unwrap(p, server, &inner, &peer) == R::Incoming::Consumed);
        };
        const auto reset = [&] {
            R::ResetForTesting(false);
            R::SetServer(Ip("161.35.189.165"), htons(R::kDefaultPort), htons(31314));
        };
        // No answer at all and the relay server silent: told once, after 15 s, with that reason.
        reset();
        R::SetPair("frank", tag, 0);
        keep_trying("frank", 3661, 0, 14000);
        CHECK(R::TakeUnreachable(at(14000)).empty());
        keep_trying("frank", 3661, 14500, 16000);
        auto told = R::TakeUnreachable(at(16000));
        CHECK(told.size() == 1 && told[0].peer == "frank" && told[0].why == R::NoAnswer::RelaySilent);
        CHECK(R::TakeUnreachable(at(16500)).empty()); // once per attempt
        // The game tries again after a pause: a new attempt, told again when that one fails too.
        keep_trying("frank", 3661, 30000, 46000);
        told = R::TakeUnreachable(at(46000));
        CHECK(told.size() == 1 && told[0].why == R::NoAnswer::RelaySilent);
        // The game gave up after the relay had its turn (the joiner's game does, with only "A
        // communication error has occurred"): told once the handshakes stop, with the reason.
        reset();
        R::SetPair("gina", tag, 0);
        keep_trying("gina", 3662, 0, 10000);
        CHECK(R::TakeUnreachable(at(12000)).empty()); // could still be a pause
        told = R::TakeUnreachable(at(13500));
        CHECK(told.size() == 1 && told[0].peer == "gina" && told[0].why == R::NoAnswer::RelaySilent);
        CHECK(R::TakeUnreachable(at(20000)).empty());
        // ... but not when it gave up before the relay's turn (the player left at once).
        reset();
        R::SetPair("gina", tag, 0);
        keep_trying("gina", 3662, 0, 4000);
        CHECK(R::TakeUnreachable(at(8000)).empty());
        // An attempt that ended long before anyone looked is not told late.
        reset();
        R::SetPair("gina", tag, 0);
        keep_trying("gina", 3662, 0, 8000);
        CHECK(R::TakeUnreachable(at(60000)).empty());
        // The connection came up although no packet matched the address we sent to (a router that
        // changes the port): the game says it is connected, so never told, whenever the handshakes end.
        reset();
        R::SetPair("hugo", tag, 0);
        keep_trying("hugo", 3668, 0, 2000);
        R::NoteDirect(Ep("203.0.113.16", 41000), at(1500));
        R::NoteConnected("hugo", at(2000));
        CHECK(R::TakeUnreachable(at(10000)).empty());
        CHECK(R::TakeUnreachable(at(20000)).empty());
        // It answered directly, or through the relay: never told, however long the handshake takes.
        reset();
        R::SetPair("hank", tag, 0);
        keep_trying("hank", 3663, 0, 16000);
        R::NoteDirect(Ep("203.0.113.16", 3663), at(40));
        CHECK(R::TakeUnreachable(at(16000)).empty());
        reset();
        R::SetPair("ivy", tag, 0);
        keep_trying("ivy", 3664, 0, 16000);
        registered(true);
        {
            std::vector<u8> back{'R', 'L', 1, R::DataBack};
            back.insert(back.end(), tag.begin(), tag.end());
            back.push_back(7);
            std::vector<u8> inner;
            Endpoint peer;
            CHECK(R::Unwrap(back, server, &inner, &peer) == R::Incoming::Packet);
        }
        CHECK(R::TakeUnreachable(at(16000)).empty());
        // The reasons: the other player never reached the relay; both there but nothing came back;
        // no relay for this pair at all.
        reset();
        R::SetPair("jack", tag, 0);
        keep_trying("jack", 3665, 0, 16000);
        registered(false);
        told = R::TakeUnreachable(at(16000));
        CHECK(told.size() == 1 && told[0].why == R::NoAnswer::OtherNotThere);
        reset();
        R::SetPair("kate", tag, 0);
        keep_trying("kate", 3666, 0, 16000);
        registered(true);
        told = R::TakeUnreachable(at(16000));
        CHECK(told.size() == 1 && told[0].why == R::NoAnswer::NothingThrough);
        reset();
        keep_trying("liam", 3667, 0, 16000); // no pair secret
        told = R::TakeUnreachable(at(16000));
        CHECK(told.size() == 1 && told[0].why == R::NoAnswer::NoRelay);
    }

    if (failures) {
        std::printf("FAIL: relay (%d checks failed)\n", failures);
        return 1;
    }
    std::printf("PASS: relay (registration needs the code, forwards only within a pair, rate and address limits, "
                "relays a peer only after %lld s without a direct answer, tells the player once after %lld s "
                "with no answer and says why)\n",
                static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(R::kDirectWait).count()),
                static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(R::kNoAnswerAfter).count()));
    return 0;
}
