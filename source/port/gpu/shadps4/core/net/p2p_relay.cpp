// spartanport: the relay, for two players whose routers block each other (see p2p_relay.h).

#include "core/net/p2p_relay.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#endif

namespace Core::Net::P2P::Relay {
namespace {

struct Route {
    std::string peer;
    Tag tag{};
    bool has_tag = false;
    u8 side = 0;
    Endpoint ep{};
    bool has_ep = false;
    std::optional<Clock::time_point> first_contact; // this round of trying to reach the peer
    Clock::time_point last_activity{};              // contact or relayed traffic
    bool heard_direct = false;
    bool armed = false; // its packets go through the relay
    Clock::time_point next_register{};
    u64 code = 0;             // from the relay, proves our address
    bool registered = false;  // the relay answered
    bool other_there = false; // ... and the other player is registered too
    bool warned_shared = false; // logged once: another player claims the same address
    u64 sent = 0, received = 0;
    // For telling the player (TakeUnreachable): this attempt to reach the peer, our last handshake to
    // it, its last packet (direct or relayed), and the relay's last answer for this pair.
    std::optional<Clock::time_point> attempt_start;
    Clock::time_point last_contact{};
    Clock::time_point last_heard{};
    Clock::time_point registered_at{};
    bool told = false;
};

struct State {
    std::mutex mutex;
    bool has_server = false;
    Endpoint server{};
    u32 server_ip = 0;    // network order
    u16 stun_port = 0;    // network order
    std::vector<Route> routes;
    int block_direct = -1; // -1: not read yet
};

State& S() {
    static State state;
    return state;
}

constexpr size_t kMaxRoutes = 32;
// Handshakes go out every 500 ms while the game tries to reach a peer: a gap this long means it
// stopped (gave up, or connected).
constexpr auto kStillTrying = std::chrono::seconds(3);
// Registrations go out every 2 s (10 s once both players are there) and are answered at once.
constexpr auto kRelaySilentAfter = std::chrono::seconds(25);
// An attempt that ended longer ago than this is not told any more (nothing was looking then).
constexpr auto kTellWithin = std::chrono::seconds(30);

void Log(const std::string& text) {
    std::fprintf(stderr, "Online: relay: %s\n", text.c_str());
    std::fflush(stderr);
}

u32 Ipv4Of(const Endpoint& e) {
    if (e.Family() != AF_INET) {
        return 0;
    }
    return reinterpret_cast<const sockaddr_in*>(&e.addr)->sin_addr.s_addr;
}

u16 PortOf(const Endpoint& e) {
    return e.Family() == AF_INET ? reinterpret_cast<const sockaddr_in*>(&e.addr)->sin_port : 0;
}

Endpoint MakeEndpoint(u32 addr_be, u16 port_be) {
    Endpoint e;
    auto* in = reinterpret_cast<sockaddr_in*>(&e.addr);
    in->sin_family = AF_INET;
    in->sin_addr.s_addr = addr_be;
    in->sin_port = port_be;
    return e;
}

std::string Describe(const Endpoint& e) {
    const u32 ip = ntohl(Ipv4Of(e));
    char text[32];
    std::snprintf(text, sizeof text, "%u.%u.%u.%u:%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255,
                  ip & 255, e.Port());
    return text;
}

Route* FindPeer(State& s, std::string_view peer) {
    for (auto& r : s.routes) {
        if (r.peer == peer) {
            return &r;
        }
    }
    return nullptr;
}

Route& PeerRoute(State& s, std::string_view peer, Clock::time_point now) {
    if (Route* r = FindPeer(s, peer)) {
        return *r;
    }
    if (s.routes.size() >= kMaxRoutes) { // full: the one quiet the longest goes
        s.routes.erase(std::min_element(s.routes.begin(), s.routes.end(), [](const Route& a, const Route& b) {
            return a.last_activity < b.last_activity;
        }));
    }
    Route r;
    r.peer = std::string(peer);
    r.last_activity = now;
    s.routes.push_back(std::move(r));
    return s.routes.back();
}

bool Active(const Route& r, Clock::time_point now) {
    return now - r.last_activity < kIdleAfter;
}

// Two players never share one address. If two routes claim the same one (only possible when someone
// overwrote a player's address on the online server), neither is relayed: packets for one could
// otherwise go out with the other's tag, and packets from the relay could be taken for the wrong
// player (security review 2026-12-17).
bool SharedAddress(State& s, Route& r) {
    if (!r.has_ep) {
        return false;
    }
    for (const auto& other : s.routes) {
        if (&other != &r && other.has_ep && other.ep == r.ep) {
            if (!r.warned_shared) {
                r.warned_shared = true;
                Log(r.peer + " and " + other.peer + " are both at " + Describe(r.ep) +
                    ": the relay is not used for either");
            }
            return true;
        }
    }
    return false;
}

std::vector<u8> Header(Type type, const Tag& tag) {
    std::vector<u8> out{kMagic0, kMagic1, kVersion, static_cast<u8>(type)};
    out.insert(out.end(), tag.begin(), tag.end());
    return out;
}

bool BlockDirectSetting(State& s) {
    if (s.block_direct < 0) {
        const char* v = std::getenv("SPARTAN_NET_TEST_NO_DIRECT");
        s.block_direct = v && *v && std::strcmp(v, "0") != 0 ? 1 : 0;
        if (s.block_direct) {
            Log("test switch SPARTAN_NET_TEST_NO_DIRECT: direct packets to and from other players are dropped");
        }
    }
    return s.block_direct == 1;
}

} // namespace

void SetServer(u32 addr_be, u16 relay_port_be, u16 stun_port_be) {
    State& s = S();
    std::scoped_lock lock{s.mutex};
    s.has_server = addr_be != 0 && relay_port_be != 0;
    s.server = MakeEndpoint(addr_be, relay_port_be);
    s.server_ip = addr_be;
    s.stun_port = stun_port_be;
    if (s.has_server) {
        Log("server " + Describe(s.server));
    }
}

void SetPair(std::string_view peer, const Tag& tag, u8 side) {
    State& s = S();
    std::scoped_lock lock{s.mutex};
    const auto now = Clock::now();
    Route& r = PeerRoute(s, peer, now);
    if (r.has_tag && r.tag == tag) {
        return;
    }
    r.tag = tag;
    r.has_tag = true;
    r.side = side;
    r.armed = false;
    r.heard_direct = false;
    r.registered = r.other_there = false;
    r.code = 0;
    r.next_register = now; // register at once
    r.last_activity = now;
    r.sent = r.received = 0;
    if (r.first_contact) {
        r.first_contact = now; // count the wait from now
    }
    Log("pair with " + r.peer + " ready (used only if a direct connection fails)");
}

void NoteContact(std::string_view peer, u32 addr_be, u16 port_be) {
    NoteContact(peer, addr_be, port_be, Clock::now());
}

void NoteContact(std::string_view peer, u32 addr_be, u16 port_be, Clock::time_point now) {
    if (addr_be == 0 || port_be == 0) {
        return;
    }
    State& s = S();
    std::scoped_lock lock{s.mutex};
    Route& r = PeerRoute(s, peer, now);
    if (!r.attempt_start || now - r.last_contact > kStillTrying) {
        r.attempt_start = now; // a new attempt: the player may be told about this one
        r.told = false;
    }
    r.last_contact = now;
    const Endpoint ep = MakeEndpoint(addr_be, port_be);
    if (!r.has_ep || !(r.ep == ep)) {
        r.ep = ep;
        r.has_ep = true;
    }
    if (!r.first_contact || !Active(r, now)) {
        r.first_contact = now; // a new round of trying
        r.heard_direct = false;
    }
    r.last_activity = now;
}

bool BlocksDirect(const Endpoint& peer) {
    State& s = S();
    std::scoped_lock lock{s.mutex};
    if (!BlockDirectSetting(s)) {
        return false;
    }
    if (s.has_server && Ipv4Of(peer) == s.server_ip &&
        (PortOf(peer) == PortOf(s.server) || PortOf(peer) == s.stun_port)) {
        return false; // the online server and the relay
    }
    return true;
}

bool Wrap(std::span<const u8> packet, const Endpoint& to, std::vector<u8>* out, Endpoint* relay) {
    State& s = S();
    std::scoped_lock lock{s.mutex};
    if (!s.has_server) {
        return false;
    }
    for (auto& r : s.routes) {
        if (r.armed && r.has_tag && r.has_ep && r.ep == to) {
            if (SharedAddress(s, r)) {
                return false;
            }
            *out = Header(Data, r.tag);
            out->insert(out->end(), packet.begin(), packet.end());
            *relay = s.server;
            if (r.sent++ == 0) {
                Log("first packet to " + r.peer + " sent through the relay");
            }
            r.last_activity = Clock::now();
            return true;
        }
    }
    return false;
}

Incoming Unwrap(std::span<const u8> packet, const Endpoint& from, std::vector<u8>* inner,
                Endpoint* peer) {
    State& s = S();
    std::scoped_lock lock{s.mutex};
    if (!s.has_server || !(from == s.server)) {
        return Incoming::NotRelay;
    }
    if (packet.size() < kHeaderSize || packet[0] != kMagic0 || packet[1] != kMagic1 ||
        packet[2] != kVersion) {
        return Incoming::Consumed; // from the relay's address but not ours: dropped
    }
    Tag tag;
    std::memcpy(tag.data(), packet.data() + 4, kTagSize);
    Route* route = nullptr;
    for (auto& r : s.routes) {
        if (r.has_tag && r.tag == tag) {
            route = &r;
            break;
        }
    }
    if (!route) {
        return Incoming::Consumed;
    }
    Route& r = *route;
    if (packet[3] == Code) {
        if (packet.size() >= kHeaderSize + 8) {
            std::memcpy(&r.code, packet.data() + kHeaderSize, 8);
            r.next_register = Clock::time_point::min(); // again at the next tick, with the code
        }
        return Incoming::Consumed;
    }
    if (packet[3] == Registered) {
        const bool there = packet.size() > kHeaderSize && packet[kHeaderSize] != 0;
        if (!r.registered || there != r.other_there) {
            Log("registered for " + r.peer + (there ? " (both players are there)" : " (waiting for the other player)"));
        }
        r.registered = true;
        r.other_there = there;
        r.registered_at = Clock::now();
        return Incoming::Consumed;
    }
    if (packet[3] != DataBack || !r.has_ep || SharedAddress(s, r)) {
        return Incoming::Consumed;
    }
    const auto now = Clock::now();
    if (!r.armed) {
        r.armed = true;
        Log(r.peer + " reached us through the relay: its packets now go that way too");
    }
    if (r.received++ == 0) {
        Log("first packet from " + r.peer + " came through the relay");
    }
    r.last_activity = now;
    r.last_heard = now;
    inner->assign(packet.begin() + kHeaderSize, packet.end());
    *peer = r.ep;
    return Incoming::Packet;
}

void NoteDirect(const Endpoint& from, Clock::time_point now) {
    State& s = S();
    std::scoped_lock lock{s.mutex};
    for (auto& r : s.routes) {
        if (!r.has_ep || !(r.ep == from)) {
            continue;
        }
        r.last_heard = now;
        if (!r.heard_direct) {
            r.heard_direct = true;
            if (r.first_contact) {
                const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - *r.first_contact).count();
                Log(r.peer + " answered directly after " + std::to_string(ms) + " ms: no relay needed");
            }
        }
    }
}

void NoteConnected(std::string_view peer, Clock::time_point now) {
    State& s = S();
    std::scoped_lock lock{s.mutex};
    if (Route* r = FindPeer(s, peer)) {
        r->last_heard = now;
    }
}

std::vector<Unreachable> TakeUnreachable(Clock::time_point now) {
    State& s = S();
    std::scoped_lock lock{s.mutex};
    std::vector<Unreachable> out;
    for (auto& r : s.routes) {
        if (r.told || !r.attempt_start || r.last_heard >= *r.attempt_start) {
            continue; // told already, never tried, or it answered (or the connection came up)
        }
        const bool trying = now - r.last_contact <= kStillTrying;
        const auto lasted = (trying ? now : r.last_contact) - *r.attempt_start;
        if (!trying && now - r.last_contact > kTellWithin) {
            r.told = true; // ended long ago: too late to say
            continue;
        }
        if (trying ? lasted < kNoAnswerAfter : lasted < kRelayTried) {
            continue; // not long enough yet, or it ended before the relay had its turn
        }
        r.told = true;
        NoAnswer why = NoAnswer::NothingThrough;
        const char* what = "both players are registered at the relay, nothing came back";
        if (!s.has_server || !r.has_tag) {
            why = NoAnswer::NoRelay;
            what = s.has_server ? "no relay for this pair (its secret never arrived)" : "no relay server";
        } else if (r.registered_at == Clock::time_point{} || now - r.registered_at > kRelaySilentAfter) {
            why = NoAnswer::RelaySilent;
            what = "the relay server did not answer us either";
        } else if (!r.other_there) {
            why = NoAnswer::OtherNotThere;
            what = "the other player never registered at the relay";
        }
        Log("no answer from " + r.peer + " in " +
            std::to_string(std::chrono::duration_cast<std::chrono::seconds>(lasted).count()) +
            (trying ? " s while the game is still trying: " : " s before the game gave up: ") + what +
            " (told the player)");
        out.push_back({r.peer, why});
    }
    return out;
}

void Tick(Clock::time_point now, std::vector<std::pair<std::vector<u8>, Endpoint>>* out) {
    State& s = S();
    std::scoped_lock lock{s.mutex};
    if (!s.has_server) {
        return;
    }
    for (auto& r : s.routes) {
        if (!r.has_tag || !Active(r, now)) {
            continue;
        }
        if (!r.armed && !r.heard_direct && r.has_ep && r.first_contact &&
            now - *r.first_contact >= kDirectWait) {
            r.armed = true;
            Log("no direct answer from " + r.peer + " (" + Describe(r.ep) + ") after " +
                std::to_string(std::chrono::duration_cast<std::chrono::seconds>(kDirectWait).count()) +
                " s: its packets now go through the relay");
        }
        if (now >= r.next_register) {
            auto packet = Header(Register, r.tag);
            packet.push_back(r.side);
            const u8* code = reinterpret_cast<const u8*>(&r.code);
            packet.insert(packet.end(), code, code + 8);
            packet.resize(kRegisterSize, 0);
            out->emplace_back(std::move(packet), s.server);
            r.next_register = now + (r.other_there ? kRegisterEvery : std::chrono::seconds(2));
        }
    }
}

std::optional<Clock::time_point> NextTick() {
    State& s = S();
    std::scoped_lock lock{s.mutex};
    if (!s.has_server) {
        return std::nullopt;
    }
    std::optional<Clock::time_point> next;
    const auto now = Clock::now();
    const auto consider = [&](Clock::time_point t) {
        if (!next || t < *next) {
            next = t;
        }
    };
    for (const auto& r : s.routes) {
        if (!r.has_tag || !Active(r, now)) {
            continue;
        }
        consider(r.next_register);
        if (!r.armed && !r.heard_direct && r.has_ep && r.first_contact) {
            consider(*r.first_contact + kDirectWait);
        }
    }
    return next;
}

void ResetForTesting(bool block_direct) {
    State& s = S();
    std::scoped_lock lock{s.mutex};
    s.routes.clear();
    s.has_server = false;
    s.block_direct = block_direct ? 1 : 0;
}

} // namespace Core::Net::P2P::Relay
