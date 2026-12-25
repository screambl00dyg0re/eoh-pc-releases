// spartanport: proof that a connection message really comes from the other player (see p2p_proof.h).

#include "core/net/p2p_proof.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace Core::Net::P2P::Proof {
namespace {

struct Peer {
    std::string name;
    Key key{}, before{};
    bool has_key = false, has_before = false;
    bool seen = false; // a message with the right proof came since the key was set
    Clock::time_point swap{};
    Clock::time_point used{};
    u32 dropped = 0;
    std::vector<Endpoint> places;  // where its messages come from, newest first
    bool hello_seen = false;       // a hello with the right proof came since the key was set
    u32 hellos_dropped = 0;
};

std::mutex g_mutex;
std::vector<Peer> g_peers;
constexpr size_t kMaxPlaces = 4;   // direct, home network, through the relay
constexpr auto kPlaceFresh = std::chrono::minutes(2); // connection messages come every 45 s at least
constexpr size_t kMaxPeers = 1024; // more than one evening's players; whoever is in use stays (used)

Peer* Find(std::string_view name) {
    const auto it = std::find_if(g_peers.begin(), g_peers.end(), [&](const Peer& p) { return p.name == name; });
    return it == g_peers.end() ? nullptr : &*it;
}

bool At(const Peer& p, const Endpoint& e) {
    return std::find(p.places.begin(), p.places.end(), e) != p.places.end();
}

// The player at `from`: one with a key first. Null: nobody, or only one without a key while one with a key is about.
Peer* FindAt(const Endpoint& from, Clock::time_point now) {
    Peer* without = nullptr;
    bool keyed_about = false;
    for (Peer& p : g_peers) {
        if (p.places.empty()) {
            continue;
        }
        keyed_about |= p.has_key && now - p.used < kPlaceFresh;
        if (At(p, from)) {
            if (p.has_key) {
                return &p;
            }
            without = &p;
        }
    }
    return keyed_about ? nullptr : without;
}

Peer& Get(std::string_view name, Clock::time_point now) {
    Peer* p = Find(name);
    if (!p) {
        if (g_peers.size() >= kMaxPeers) { // full: the one met the longest ago goes
            g_peers.erase(std::min_element(g_peers.begin(), g_peers.end(),
                                           [](const Peer& a, const Peer& b) { return a.used < b.used; }));
        }
        g_peers.push_back({.name = std::string(name)});
        p = &g_peers.back();
    }
    p->used = now;
    return *p;
}

void Log(const std::string& text) {
    std::fprintf(stderr, "Online: proof: %s\n", text.c_str());
    std::fflush(stderr);
}

bool Same(u64 want, std::span<const u8> proof) {
    u64 got = 0;
    std::memcpy(&got, proof.data(), kSize);
    return got == want;
}

} // namespace

u64 SipHash(const Key& key, std::span<const u8> data) {
    static_assert(std::endian::native == std::endian::little);
    u64 k0 = 0, k1 = 0;
    std::memcpy(&k0, key.data(), 8);
    std::memcpy(&k1, key.data() + 8, 8);
    u64 v0 = k0 ^ 0x736f6d6570736575ULL, v1 = k1 ^ 0x646f72616e646f6dULL;
    u64 v2 = k0 ^ 0x6c7967656e657261ULL, v3 = k1 ^ 0x7465646279746573ULL;
    const auto round = [&] {
        v0 += v1, v1 = std::rotl(v1, 13), v1 ^= v0, v0 = std::rotl(v0, 32);
        v2 += v3, v3 = std::rotl(v3, 16), v3 ^= v2;
        v0 += v3, v3 = std::rotl(v3, 21), v3 ^= v0;
        v2 += v1, v1 = std::rotl(v1, 17), v1 ^= v2, v2 = std::rotl(v2, 32);
    };
    const auto word = [&](u64 m) { v3 ^= m, round(), round(), v0 ^= m; };
    size_t at = 0;
    for (; at + 8 <= data.size(); at += 8) {
        u64 m = 0;
        std::memcpy(&m, data.data() + at, 8);
        word(m);
    }
    u64 last = static_cast<u64>(data.size()) << 56;
    for (size_t i = 0; at + i < data.size(); ++i) {
        last |= static_cast<u64>(data[at + i]) << (8 * i);
    }
    word(last);
    v2 ^= 0xff;
    round(), round(), round(), round();
    return v0 ^ v1 ^ v2 ^ v3;
}

void Begin(std::string_view peer, Clock::time_point now) {
    std::scoped_lock lock{g_mutex};
    Peer& p = Get(peer, now);
    if (!p.has_key) { // with a key, that one counts until the new one is there: nothing without a proof gets in
        p.swap = now;
    }
}

void SetKey(std::string_view peer, const Key& key, Clock::time_point now) {
    std::scoped_lock lock{g_mutex};
    Peer& p = Get(peer, now);
    if (p.has_key && p.key == key) {
        return;
    }
    p.before = p.key;
    p.has_before = p.has_key;
    p.key = key;
    p.has_key = true;
    p.seen = p.hello_seen = false;
    p.swap = now;
    Log("on for " + p.name);
}

void Forget(std::string_view peer) {
    std::scoped_lock lock{g_mutex};
    if (Peer* p = Find(peer); p && p->has_key) {
        Log("off for " + p->name + " (an older version)");
        p->has_key = p->has_before = p->seen = p->hello_seen = false;
    }
}

bool Make(std::string_view peer, std::span<const u8> message, std::array<u8, kSize>* out) {
    std::scoped_lock lock{g_mutex};
    const Peer* p = Find(peer);
    if (!p || !p->has_key) {
        return false;
    }
    const u64 hash = SipHash(p->key, message);
    std::memcpy(out->data(), &hash, kSize);
    return true;
}

bool Accept(std::string_view peer, std::span<const u8> message, std::span<const u8> proof, Clock::time_point now) {
    std::scoped_lock lock{g_mutex};
    Peer* p = Find(peer);
    if (!p || !p->has_key) {
        return true; // an older version, or the values are still on their way
    }
    if (proof.size() == kSize) {
        if (Same(SipHash(p->key, message), proof)) {
            p->seen = true;
            p->used = now;
            return true;
        }
        if (p->has_before && Same(SipHash(p->before, message), proof)) {
            return true;
        }
    }
    if (!p->seen && !p->has_before && now - p->swap < kSwapTime) {
        return true;
    }
    if (p->dropped++ == 0) {
        Log("dropped a connection message that only claimed to be from " + p->name);
    }
    return false;
}

void NotePlace(std::string_view peer, const Endpoint& from, Clock::time_point now) {
    std::scoped_lock lock{g_mutex};
    if (!Find(peer) && g_peers.size() >= kMaxPeers) {
        return; // a name we never swapped values with does not push anyone out
    }
    Peer& p = Get(peer, now);
    if (p.has_key) { // the same address under another name now (another account): the old name is gone
        for (Peer& other : g_peers) {
            std::erase(other.places, from);
        }
    }
    std::erase(p.places, from);
    p.places.insert(p.places.begin(), from);
    if (p.places.size() > kMaxPlaces) {
        p.places.pop_back();
    }
}

bool IsPlayer(const Endpoint& from, Clock::time_point now) {
    std::scoped_lock lock{g_mutex};
    return FindAt(from, now) != nullptr;
}

bool MakeHello(const Endpoint& to, std::span<const u8> hello, std::array<u8, kSize>* out) {
    std::scoped_lock lock{g_mutex};
    for (const Peer& p : g_peers) {
        if (p.has_key && At(p, to)) {
            const u64 hash = SipHash(p.key, hello);
            std::memcpy(out->data(), &hash, kSize);
            return true;
        }
    }
    return false;
}

std::span<const u8> AcceptHello(const Endpoint& from, std::span<const u8> packet, Clock::time_point now) {
    std::scoped_lock lock{g_mutex};
    Peer* p = FindAt(from, now);
    if (!p) {
        return {};
    }
    if (p->has_key && packet.size() > kSize) {
        const auto hello = packet.first(packet.size() - kSize);
        const auto proof = packet.last(kSize);
        if (Same(SipHash(p->key, hello), proof) || (p->has_before && Same(SipHash(p->before, hello), proof))) {
            if (!p->hello_seen) {
                Log("hellos from " + p->name + " have the proof");
            }
            p->hello_seen = true;
            p->used = now;
            return hello;
        }
    }
    if (!p->has_key || !p->hello_seen) {
        return packet;
    }
    if (p->hellos_dropped++ == 0) {
        Log("dropped a hello that only claimed to be from " + p->name);
    }
    return {};
}

void ResetForTesting() {
    std::scoped_lock lock{g_mutex};
    g_peers.clear();
}

} // namespace Core::Net::P2P::Proof
