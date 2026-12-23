// eoh-relay: passes game packets between two Eyes of Heaven PC port players whose routers block a
// direct connection. Runs next to the shadNet server (same host), UDP port 31316 by default.
//
// Players never tell it where to send anything. Each player registers a pair tag (16 random bytes
// that only the two players of a pair know, swapped through the shadNet room) and which side of the
// pair it is. The relay forwards a pair's packets only between the two addresses that registered
// that tag. Registering takes two steps: the relay first answers with a short code made from the
// address it saw, and only a second request carrying that code is accepted, so nobody can register
// someone else's address (the faker never sees the code). Nothing it sends is bigger than the
// packet it answers. Limits per pair and per address keep one player from flooding it.
//
// Wire format (all packets): 'R' 'L' 1 type, the 16-byte pair tag, then:
//   1 Register (player -> relay): side (0/1), 8-byte code (zeros the first time), 3 padding bytes
//   5 Code     (relay -> player): the 8-byte code to send back
//   2 Registered (relay -> player): 1 if the other side is registered too
//   3 Data     (player -> relay): the packet       4 DataBack (relay -> the other player): the packet
// Client side: gpu/shadps4/core/net/p2p_relay.cpp. Notes: D:/EoH recomp/relay-2026-12-17.md.
//
// Build: Windows  clang++ -O2 -std=c++17 eoh-relay.cpp -o eoh-relay.exe -lws2_32 -static
//        Linux    g++ -O2 -std=c++17 eoh-relay.cpp -o eoh-relay
// Run:   eoh-relay [--port 31316] [--stats 60] [--bind 127.0.0.1 (tests on one PC: no firewall prompt)]

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using socklen_t = int;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace eoh_relay {

using Clock = std::chrono::steady_clock;
constexpr size_t kTagSize = 16;
constexpr size_t kHeader = 4 + kTagSize;
constexpr size_t kRegisterSize = kHeader + 1 + 8 + 3;
constexpr size_t kMaxPacket = 1600;
enum Type : uint8_t { Register = 1, Registered = 2, Data = 3, DataBack = 4, Code = 5 };

struct Limits {
    size_t max_pairs = 50000;
    int max_slots_per_ip = 64;
    double bytes_per_second = 256 * 1024; // per player in a pair
    double burst_bytes = 64 * 1024;
    std::chrono::seconds idle{60};
};

struct Addr {
    uint32_t ip = 0;   // network order
    uint16_t port = 0; // network order
    bool operator==(const Addr& o) const { return ip == o.ip && port == o.port; }
};

using Tag = std::array<uint8_t, kTagSize>;

// SipHash-2-4 (Aumasson and Bernstein), for the registration code.
uint64_t SipHash(const uint8_t key[16], const uint8_t* data, size_t len) {
    auto rotl = [](uint64_t x, int b) { return (x << b) | (x >> (64 - b)); };
    uint64_t k0, k1;
    std::memcpy(&k0, key, 8);
    std::memcpy(&k1, key + 8, 8);
    uint64_t v0 = 0x736f6d6570736575ULL ^ k0, v1 = 0x646f72616e646f6dULL ^ k1;
    uint64_t v2 = 0x6c7967656e657261ULL ^ k0, v3 = 0x7465646279746573ULL ^ k1;
    auto round = [&] {
        v0 += v1; v1 = rotl(v1, 13); v1 ^= v0; v0 = rotl(v0, 32);
        v2 += v3; v3 = rotl(v3, 16); v3 ^= v2;
        v0 += v3; v3 = rotl(v3, 21); v3 ^= v0;
        v2 += v1; v1 = rotl(v1, 17); v1 ^= v2; v2 = rotl(v2, 32);
    };
    const size_t end = len - len % 8;
    for (size_t i = 0; i < end; i += 8) {
        uint64_t m;
        std::memcpy(&m, data + i, 8);
        v3 ^= m; round(); round(); v0 ^= m;
    }
    uint64_t b = static_cast<uint64_t>(len) << 56;
    for (size_t i = 0; i < len % 8; ++i) {
        b |= static_cast<uint64_t>(data[end + i]) << (8 * i);
    }
    v3 ^= b; round(); round(); v0 ^= b;
    v2 ^= 0xff;
    round(); round(); round(); round();
    return v0 ^ v1 ^ v2 ^ v3;
}

// The table's hashes use its secret key: players choose the tags (and their addresses), so a plain hash
// would let someone put every pair in one bucket and make each packet slow to look up (hash flooding).
struct TagHash {
    const uint8_t* key;
    size_t operator()(const Tag& t) const { return static_cast<size_t>(SipHash(key, t.data(), t.size())); }
};
struct IpHash {
    const uint8_t* key;
    size_t operator()(uint32_t ip) const {
        return static_cast<size_t>(SipHash(key, reinterpret_cast<const uint8_t*>(&ip), sizeof ip));
    }
};

struct Stats {
    uint64_t forwarded = 0, forwarded_bytes = 0, registered = 0, dropped = 0, limited = 0;
};

class Table {
public:
    explicit Table(const Limits& limits = {})
        : limits_(limits), pairs_(64, TagHash{key_}), per_ip_(64, IpHash{key_}) {
        std::random_device random;
        for (auto& b : key_) b = static_cast<uint8_t>(random());
    }

    // One packet in; *reply / *to filled when something goes out. True when something does.
    bool Handle(const uint8_t* p, size_t n, const Addr& from, Clock::time_point now,
                std::vector<uint8_t>* reply, Addr* to) {
        if (n < kHeader || n > kMaxPacket || p[0] != 'R' || p[1] != 'L' || p[2] != 1) {
            ++stats_.dropped;
            return false;
        }
        Tag tag;
        std::memcpy(tag.data(), p + 4, kTagSize);
        if (p[3] == Register) {
            return HandleRegister(p, n, tag, from, now, reply, to);
        }
        if (p[3] != Data) {
            ++stats_.dropped;
            return false;
        }
        const auto it = pairs_.find(tag);
        if (it == pairs_.end()) {
            ++stats_.dropped;
            return false;
        }
        Pair& pair = it->second;
        int side = -1;
        for (int s = 0; s < 2; ++s) {
            if (pair.slot[s].used && pair.slot[s].addr == from) side = s;
        }
        if (side < 0 || !pair.slot[1 - side].used) {
            ++stats_.dropped;
            return false;
        }
        Slot& me = pair.slot[side];
        me.last = now;
        const double seconds = std::chrono::duration<double>(now - me.refill).count();
        me.tokens = std::min(limits_.burst_bytes, me.tokens + seconds * limits_.bytes_per_second);
        me.refill = now;
        if (me.tokens < static_cast<double>(n)) {
            ++stats_.limited;
            return false;
        }
        me.tokens -= static_cast<double>(n);
        reply->assign(p, p + n);
        (*reply)[3] = DataBack;
        *to = pair.slot[1 - side].addr;
        ++stats_.forwarded;
        stats_.forwarded_bytes += n;
        return true;
    }

    // Forgets players not heard from for a while.
    void Sweep(Clock::time_point now) {
        for (auto it = pairs_.begin(); it != pairs_.end();) {
            for (auto& slot : it->second.slot) {
                if (slot.used && now - slot.last > limits_.idle) Release(slot);
            }
            if (!it->second.slot[0].used && !it->second.slot[1].used) {
                it = pairs_.erase(it);
            } else {
                ++it;
            }
        }
    }

    size_t Pairs() const { return pairs_.size(); }
    size_t BothThere() const {
        size_t n = 0;
        for (const auto& [_, pair] : pairs_) n += pair.slot[0].used && pair.slot[1].used;
        return n;
    }
    const Stats& GetStats() const { return stats_; }
    size_t TagHashOf(const Tag& t) const { return pairs_.hash_function()(t); } // tests
    uint64_t CodeFor(const Tag& tag, uint8_t side, const Addr& from) const {
        uint8_t data[kTagSize + 1 + 6];
        std::memcpy(data, tag.data(), kTagSize);
        data[kTagSize] = side;
        std::memcpy(data + kTagSize + 1, &from.ip, 4);
        std::memcpy(data + kTagSize + 5, &from.port, 2);
        return SipHash(key_, data, sizeof data);
    }

private:
    struct Slot {
        bool used = false;
        Addr addr{};
        Clock::time_point last{}, refill{};
        double tokens = 0;
    };
    struct Pair {
        Slot slot[2];
    };

    bool HandleRegister(const uint8_t* p, size_t n, const Tag& tag, const Addr& from,
                        Clock::time_point now, std::vector<uint8_t>* reply, Addr* to) {
        if (n != kRegisterSize) {
            ++stats_.dropped;
            return false;
        }
        const uint8_t side = p[kHeader] & 1;
        uint64_t code;
        std::memcpy(&code, p + kHeader + 1, 8);
        const uint64_t expected = CodeFor(tag, side, from);
        reply->assign(p, p + kHeader);
        *to = from;
        if (code != expected) { // first step: the code goes back to the address it came from
            (*reply)[3] = Code;
            const uint8_t* c = reinterpret_cast<const uint8_t*>(&expected);
            reply->insert(reply->end(), c, c + 8); // 28 bytes, smaller than the 32 it answers
            return true;
        }
        auto it = pairs_.find(tag);
        if (it == pairs_.end()) {
            if (pairs_.size() >= limits_.max_pairs) {
                ++stats_.limited;
                return false;
            }
            it = pairs_.emplace(tag, Pair{}).first;
        }
        Slot& slot = it->second.slot[side];
        if (!slot.used || !(slot.addr == from)) {
            if (per_ip_[from.ip] >= limits_.max_slots_per_ip) {
                ++stats_.limited;
                if (!it->second.slot[0].used && !it->second.slot[1].used) pairs_.erase(it);
                return false;
            }
            if (slot.used) Release(slot);
            slot.used = true;
            slot.addr = from;
            slot.tokens = limits_.burst_bytes;
            slot.refill = now;
            ++per_ip_[from.ip];
            ++stats_.registered;
        }
        slot.last = now;
        (*reply)[3] = Registered;
        reply->push_back(it->second.slot[1 - side].used ? 1 : 0);
        return true;
    }

    void Release(Slot& slot) {
        if (!slot.used) return;
        auto ip = per_ip_.find(slot.addr.ip);
        if (ip != per_ip_.end() && --ip->second <= 0) per_ip_.erase(ip);
        slot.used = false;
    }

    Limits limits_;
    uint8_t key_[16];
    std::unordered_map<Tag, Pair, TagHash> pairs_;     // declared after key_: the hashes point at it
    std::unordered_map<uint32_t, int, IpHash> per_ip_;
    Stats stats_;
};

} // namespace eoh_relay

#ifndef EOH_RELAY_NO_MAIN
int main(int argc, char** argv) {
    using namespace eoh_relay;
    int port = 31316, stats_every = 60;
    const char* bind_ip = "0.0.0.0";
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "--port")) port = std::atoi(argv[i + 1]);
        else if (!std::strcmp(argv[i], "--stats")) stats_every = std::atoi(argv[i + 1]);
        else if (!std::strcmp(argv[i], "--bind")) bind_ip = argv[i + 1];
    }
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    const auto s = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in bind_to{};
    bind_to.sin_family = AF_INET;
    bind_to.sin_port = htons(static_cast<uint16_t>(port));
    inet_pton(AF_INET, bind_ip, &bind_to.sin_addr);
    if (bind(s, reinterpret_cast<sockaddr*>(&bind_to), sizeof bind_to) != 0) {
        std::fprintf(stderr, "eoh-relay: cannot use UDP port %d (in use?)\n", port);
        return 1;
    }
#ifdef _WIN32
    { // a player that went away must not make the next read fail (Windows reports ICMP "unreachable" there)
        BOOL report = FALSE;
        DWORD unused = 0;
        WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12) /* SIO_UDP_CONNRESET */, &report, sizeof report, nullptr, 0,
                 &unused, nullptr, nullptr);
    }
#endif
    const int buffer = 1 << 20;
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buffer), sizeof buffer);
    std::printf("eoh-relay: listening on UDP %s:%d\n", bind_ip, port);
    std::fflush(stdout);

    Table table;
    std::vector<uint8_t> in(kMaxPacket + 64), reply;
    auto next_sweep = Clock::now() + std::chrono::seconds(5);
    auto next_stats = Clock::now() + std::chrono::seconds(stats_every);
    Stats shown{};
    for (;;) {
        fd_set read;
        FD_ZERO(&read);
        FD_SET(s, &read);
        timeval wait{1, 0};
        if (select(static_cast<int>(s) + 1, &read, nullptr, nullptr, &wait) > 0) {
            for (int i = 0; i < 256; ++i) {
                sockaddr_in from{};
                socklen_t from_len = sizeof from;
#ifdef _WIN32
                u_long pending = 0;
                if (i > 0 && (ioctlsocket(s, FIONREAD, &pending) != 0 || pending == 0)) break;
#endif
                const int n = static_cast<int>(recvfrom(s, reinterpret_cast<char*>(in.data()),
                                                        static_cast<int>(in.size()),
#ifdef _WIN32
                                                        0,
#else
                                                        i > 0 ? MSG_DONTWAIT : 0,
#endif
                                                        reinterpret_cast<sockaddr*>(&from), &from_len));
                if (n <= 0) break;
                Addr to;
                if (table.Handle(in.data(), static_cast<size_t>(n),
                                 Addr{from.sin_addr.s_addr, from.sin_port}, Clock::now(), &reply, &to)) {
                    sockaddr_in dst{};
                    dst.sin_family = AF_INET;
                    dst.sin_addr.s_addr = to.ip;
                    dst.sin_port = to.port;
                    sendto(s, reinterpret_cast<const char*>(reply.data()), static_cast<int>(reply.size()), 0,
                           reinterpret_cast<sockaddr*>(&dst), sizeof dst);
                }
            }
        }
        const auto now = Clock::now();
        if (now >= next_sweep) {
            table.Sweep(now);
            next_sweep = now + std::chrono::seconds(5);
        }
        if (stats_every > 0 && now >= next_stats) {
            next_stats = now + std::chrono::seconds(stats_every);
            const Stats& st = table.GetStats();
            if (st.forwarded != shown.forwarded || st.registered != shown.registered ||
                st.dropped != shown.dropped || st.limited != shown.limited) {
                std::printf("eoh-relay: %zu pairs (%zu with both players), forwarded %llu packets / %llu bytes, "
                            "%llu registrations, %llu dropped, %llu over limits (totals)\n",
                            table.Pairs(), table.BothThere(),
                            static_cast<unsigned long long>(st.forwarded),
                            static_cast<unsigned long long>(st.forwarded_bytes),
                            static_cast<unsigned long long>(st.registered),
                            static_cast<unsigned long long>(st.dropped),
                            static_cast<unsigned long long>(st.limited));
                std::fflush(stdout);
                shown = st;
            }
        }
    }
}
#endif
