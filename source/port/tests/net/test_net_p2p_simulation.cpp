// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: the simulated network conditions in P2P::Transport (TransportConfig::simulation),
// used to test the game's netcode with delay, jitter and loss on one PC.
#include <chrono>
#include <cstring>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "core/net/host_net.h"
#include "core/net/p2p_codec.h"
#include "core/net/p2p_crypto.h"
#include "core/net/p2p_proof.h"
#include "core/net/p2p_transport.h"

using namespace Core::Net;
using namespace Core::Net::P2P;
using namespace std::chrono_literals;

extern "C" void spartanportgpu_net_hello_set(const void* data, int size);
extern "C" int spartanportgpu_net_hello_heard(int max_age_ms, unsigned char* out, int entry_size, int max_entries,
                                              int* peers);

namespace {

// Same framing as the guest tests: kind, source vport, destination vport, payload.
class FrameCodec final : public Codec {
public:
    Decoded Decode(std::span<const u8> packet, const Endpoint&) override {
        Decoded d;
        if (packet.size() < 5) return d;
        d.kind = packet[0] == 2 ? Kind::Datagram : packet[0] == 3 ? Kind::Signaling : Kind::Invalid;
        d.src_vport = static_cast<u16>((packet[1] << 8) | packet[2]);
        d.dst_vport = static_cast<u16>((packet[3] << 8) | packet[4]);
        d.payload.assign(packet.begin() + 5, packet.end());
        return d;
    }
    std::vector<u8> EncodeStream(std::span<const u8> seg, const Endpoint&, Protection) override {
        return Frame(1, 0, 0, seg);
    }
    std::vector<u8> EncodeDatagram(u16 src, u16 dst, std::span<const u8> payload, const Endpoint&,
                                   Protection) override {
        return Frame(2, src, dst, payload);
    }
    std::vector<u8> EncodeSignaling(std::span<const u8> data, const Endpoint&) override {
        return Frame(3, 0, 0, data);
    }
    PseudoHeader StreamPseudoHeader(const Endpoint&) override {
        PseudoHeader p;
        p.local = p.remote = {127, 0, 0, 1};
        return p;
    }

private:
    static std::vector<u8> Frame(u8 kind, u16 src, u16 dst, std::span<const u8> payload) {
        std::vector<u8> v{kind, static_cast<u8>(src >> 8), static_cast<u8>(src),
                          static_cast<u8>(dst >> 8), static_cast<u8>(dst)};
        v.insert(v.end(), payload.begin(), payload.end());
        return v;
    }
};

std::shared_ptr<Transport> Make(NetworkSimulation sim) {
    TransportConfig config;
    config.simulation = sim;
    Error e;
    auto t = Transport::Create(AF_INET, Endpoint::IPv4("127.0.0.1", 0),
                               std::make_unique<FrameCodec>(), config, &e);
    EXPECT_TRUE(t) << "transport creation failed: " << static_cast<int>(e);
    return t;
}

// Receives datagrams on `socket` for up to `limit`, returning each first byte and arrival time.
std::vector<std::pair<u8, double>> Receive(DatagramSocket& socket, size_t count,
                                           std::chrono::milliseconds limit,
                                           Clock::time_point start) {
    std::vector<std::pair<u8, double>> got;
    const auto end = Clock::now() + limit;
    while (got.size() < count && Clock::now() < end) {
        u8 buf[64];
        Endpoint from;
        u16 vport = 0;
        const auto r = socket.RecvFrom(buf, false, &from, &vport);
        if (r.bytes > 0) {
            got.push_back(
                {buf[0], std::chrono::duration<double, std::milli>(Clock::now() - start).count()});
        } else {
            std::this_thread::sleep_for(1ms);
        }
    }
    return got;
}

class NetP2PSimulation : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        ASSERT_TRUE(Host::Initialize());
    }
};

TEST_F(NetP2PSimulation, DelayHoldsPacketsBack) {
    auto sender = Make({.delay = 80ms});
    auto receiver = Make({});
    auto out = sender->CreateDatagram();
    auto in = receiver->CreateDatagram();
    ASSERT_EQ(out->Bind(5001), Error::Ok);
    ASSERT_EQ(in->Bind(5002), Error::Ok);
    const auto to = Endpoint::IPv4("127.0.0.1", receiver->BoundPort());
    const u8 msg[] = {7};
    const auto start = Clock::now();
    out->SendTo(msg, &to, 5002);
    const auto got = Receive(*in, 1, 2000ms, start);
    ASSERT_EQ(got.size(), 1u);
    EXPECT_EQ(got[0].first, 7);
    EXPECT_GE(got[0].second, 75.0);  // held back
    EXPECT_LT(got[0].second, 500.0); // but not lost
}

TEST_F(NetP2PSimulation, JitterKeepsOrder) {
    auto sender = Make({.delay = 20ms, .jitter = 40ms});
    auto receiver = Make({});
    auto out = sender->CreateDatagram();
    auto in = receiver->CreateDatagram();
    ASSERT_EQ(out->Bind(5003), Error::Ok);
    ASSERT_EQ(in->Bind(5004), Error::Ok);
    const auto to = Endpoint::IPv4("127.0.0.1", receiver->BoundPort());
    const auto start = Clock::now();
    for (u8 i = 0; i < 30; ++i) {
        const u8 msg[] = {i};
        out->SendTo(msg, &to, 5004);
        std::this_thread::sleep_for(2ms);
    }
    const auto got = Receive(*in, 30, 3000ms, start);
    ASSERT_EQ(got.size(), 30u);
    for (u8 i = 0; i < 30; ++i) {
        EXPECT_EQ(got[i].first, i) << "packet " << int(i) << " out of order";
    }
}

TEST_F(NetP2PSimulation, FullLossDropsEverything) {
    auto sender = Make({.loss = 1.0});
    auto receiver = Make({});
    auto out = sender->CreateDatagram();
    auto in = receiver->CreateDatagram();
    ASSERT_EQ(out->Bind(5005), Error::Ok);
    ASSERT_EQ(in->Bind(5006), Error::Ok);
    const auto to = Endpoint::IPv4("127.0.0.1", receiver->BoundPort());
    for (u8 i = 0; i < 10; ++i) {
        const u8 msg[] = {i};
        out->SendTo(msg, &to, 5006);
    }
    EXPECT_TRUE(Receive(*in, 1, 300ms, Clock::now()).empty());
}

TEST_F(NetP2PSimulation, OffByDefault) {
    auto sender = Make({});
    auto receiver = Make({});
    auto out = sender->CreateDatagram();
    auto in = receiver->CreateDatagram();
    ASSERT_EQ(out->Bind(5007), Error::Ok);
    ASSERT_EQ(in->Bind(5008), Error::Ok);
    const auto to = Endpoint::IPv4("127.0.0.1", receiver->BoundPort());
    const u8 msg[] = {9};
    const auto start = Clock::now();
    out->SendTo(msg, &to, 5008);
    const auto got = Receive(*in, 1, 2000ms, start);
    ASSERT_EQ(got.size(), 1u);
    EXPECT_LT(got[0].second, 50.0);
}

// What Eyes of Heaven does after joining a room: the joiner opens two protected stream
// connections to the host (ccNetTCPSocket, ccNetSessionTCPSocket) at once. With 75 ms delay
// each way (2026-12-02) the host accepted both but the joiner never sent a byte: its first
// message, sent right after the non-blocking connect, was refused and the game never retries.
TEST_F(NetP2PSimulation, ProtectedStreamsConnectUnderDelay) {
    const NetworkSimulation sim{.delay = 75ms, .jitter = 15ms};
    auto keys_a = std::make_shared<Keyring>();
    auto keys_b = std::make_shared<Keyring>();
    TransportConfig config;
    config.simulation = sim;
    Error e;
    const auto a = Transport::Create(AF_INET, Endpoint::IPv4("127.0.0.1", 0),
                                     std::make_unique<FramingCodec>(keys_a), config, &e);
    const auto b = Transport::Create(AF_INET, Endpoint::IPv4("127.0.0.1", 0),
                                     std::make_unique<FramingCodec>(keys_b), config, &e);
    ASSERT_TRUE(a && b);
    const auto a_addr = Endpoint::IPv4("127.0.0.1", a->BoundPort());
    const auto b_addr = Endpoint::IPv4("127.0.0.1", b->BoundPort());
    P2PKey key;
    key.value.fill(0x33);
    for (auto* keys : {keys_a.get(), keys_b.get()}) {
        keys->SetCommunicationId(CommunicationId{'E', 'O', 'H', '1'});
    }
    keys_a->SetPeerKey(b_addr, key);
    keys_b->SetPeerKey(a_addr, key);

    std::shared_ptr<StreamSocket> listeners[2];
    std::shared_ptr<StreamSocket> clients[2];
    for (int i = 0; i < 2; ++i) {
        listeners[i] = b->CreateStream();
        listeners[i]->SetProtection({true, true});
        ASSERT_EQ(listeners[i]->Bind(static_cast<u16>(8996 + i)), Error::Ok);
        ASSERT_EQ(listeners[i]->Listen(5), Error::Ok);
    }
    const auto start = Clock::now();
    for (int i = 0; i < 2; ++i) {
        clients[i] = a->CreateStream();
        clients[i]->SetProtection({true, true});
        ASSERT_EQ(clients[i]->Connect(b_addr, static_cast<u16>(8996 + i)), Error::InProgress);
        // Like the game: the first message goes out at once, while still connecting.
        const u8 hello[] = {'h', 'i', static_cast<u8>(i)};
        const auto sent = clients[i]->Send(hello);
        EXPECT_EQ(sent.error, Error::Ok) << "send while connecting refused";
        EXPECT_EQ(sent.bytes, sizeof(hello));
    }
    for (int i = 0; i < 2; ++i) {
        Error result = Error::InProgress;
        while (result == Error::InProgress && Clock::now() - start < 5s) {
            result = clients[i]->ConnectResult();
            std::this_thread::sleep_for(1ms);
        }
        EXPECT_EQ(result, Error::Ok) << "connection " << i << " did not complete";
    }
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    EXPECT_LT(ms, 1000.0) << "connecting took " << ms << " ms";

    for (int i = 0; i < 2; ++i) {
        std::shared_ptr<StreamSocket> server;
        while (!server && Clock::now() - start < 5s) {
            server = listeners[i]->Accept(nullptr, nullptr, &e);
            std::this_thread::sleep_for(1ms);
        }
        ASSERT_TRUE(server) << "connection " << i << " not accepted";
        const u8 hello[] = {'h', 'i', static_cast<u8>(i)};
        u8 buf[8]{};
        size_t got = 0;
        while (got < sizeof(hello) && Clock::now() - start < 5s) {
            got += server->Recv(std::span(buf).subspan(got), false).bytes;
            std::this_thread::sleep_for(1ms);
        }
        EXPECT_EQ(got, sizeof(hello)) << "connection " << i << ": data did not arrive";
        EXPECT_EQ(std::memcmp(buf, hello, sizeof(hello)), 0);
        server->Close();
        clients[i]->Close();
        listeners[i]->Close();
    }
}

// spartanport: the port's own hello, and packets from strangers (review findings of 2026-12-23). A plain
// UDP socket on this PC plays the other player or the stranger.
class NetP2PHello : public NetP2PSimulation {
protected:
    struct Raw {
        Host::NativeSocket socket;
        Endpoint address;
        Raw() {
            Error e;
            socket = Host::CreateSocket(AF_INET, SOCK_DGRAM, 0, &e);
            const auto any = Endpoint::IPv4("127.0.0.1", 0);
            Host::Bind(socket, any.Sockaddr(), any.Length());
            sockaddr_storage actual{};
            socklen_t len = sizeof(actual);
            getsockname(socket, reinterpret_cast<sockaddr*>(&actual), &len);
            address = Endpoint::FromSockaddr(reinterpret_cast<sockaddr*>(&actual), len);
        }
        ~Raw() {
            Host::CloseSocket(socket);
        }
        void Send(const std::vector<u8>& v, u16 port) {
            const auto to = Endpoint::IPv4("127.0.0.1", port);
            Host::SendTo(socket, v.data(), v.size(), 0, to.Sockaddr(), to.Length());
        }
        // Everything that came within `wait`.
        std::vector<std::vector<u8>> Take(std::chrono::milliseconds wait) {
            std::this_thread::sleep_for(wait);
            std::vector<std::vector<u8>> got;
            for (;;) {
                unsigned long waiting = 0;
                ioctlsocket(socket, FIONREAD, &waiting);
                if (waiting == 0) {
                    return got;
                }
                std::vector<u8> v(2048);
                const int n = recv(socket, reinterpret_cast<char*>(v.data()), 2048, 0);
                v.resize(static_cast<size_t>(std::max(n, 0)));
                got.push_back(std::move(v));
            }
        }
    };
    void SetUp() override {
        start_ = Clock::now();
        std::this_thread::sleep_for(2ms); // Heard counts in whole milliseconds
        Proof::ResetForTesting();
        std::vector<u8> own(23, 9);
        spartanportgpu_net_hello_set(own.data(), 23);
    }
    void TearDown() override {
        spartanportgpu_net_hello_set("", 0);
        Proof::ResetForTesting();
    }
    static std::vector<u8> HelloOf(u8 rate, const Proof::Key* key = nullptr) {
        std::vector<u8> v{0x5E, 'E', 'o', 'H'};
        v.resize(4 + 23, rate);
        if (key) {
            const u64 hash = Proof::SipHash(*key, v);
            v.resize(v.size() + 8);
            std::memcpy(v.data() + v.size() - 8, &hash, 8);
        }
        return v;
    }
    // The rate in the only hello heard since this test began, -1 for none. (The list outlives a test: with a
    // fixed 3 s, the hello of the test before counted too when its port was another one.)
    static int Heard() {
        std::this_thread::sleep_for(60ms);
        unsigned char out[4][24]{};
        int peers = 0;
        const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start_);
        const int n = spartanportgpu_net_hello_heard(int(age.count()), &out[0][0], 24, 4, &peers);
        return n == 1 ? out[0][2] : n == 0 ? -1 : -n;
    }
    inline static Clock::time_point start_;
    inline static const std::vector<u8> kGame{2, 0, 100, 0, 100, 42}; // a game datagram (FrameCodec)
};

TEST_F(NetP2PHello, StrangersAreNotHeardAndPushNobodyOut) {
    auto t = Make({});
    Raw player;
    Proof::NotePlace("bob", player.address, Clock::now());
    player.Send(kGame, t->BoundPort());
    player.Send(HelloOf(30), t->BoundPort());
    EXPECT_EQ(Heard(), 30);
    std::vector<std::unique_ptr<Raw>> strangers;
    for (int i = 0; i < 20; ++i) {
        strangers.push_back(std::make_unique<Raw>());
        strangers.back()->Send(kGame, t->BoundPort());
        strangers.back()->Send(HelloOf(77), t->BoundPort());
    }
    EXPECT_EQ(Heard(), 30);
    EXPECT_TRUE(strangers[0]->Take(300ms).empty()); // and gets no hello from us
}

TEST_F(NetP2PHello, OnlyWithTheProofOnceOneCame) {
    auto t = Make({});
    Raw player;
    Proof::Key key{1, 2, 3}, wrong{4, 5, 6};
    Proof::SetKey("bob", key, Clock::now());
    Proof::NotePlace("bob", player.address, Clock::now());
    player.Send(kGame, t->BoundPort());
    player.Send(HelloOf(30), t->BoundPort()); // beta 6: a key, but no proof in the hello
    EXPECT_EQ(Heard(), 30);
    player.Send(HelloOf(60, &key), t->BoundPort());
    EXPECT_EQ(Heard(), 60);
    player.Send(HelloOf(30), t->BoundPort()); // from his address, but not his
    player.Send(HelloOf(31, &wrong), t->BoundPort());
    EXPECT_EQ(Heard(), 60);
    // Ours: the 23 bytes beta 6 reads, then the proof.
    const auto got = player.Take(300ms);
    ASSERT_FALSE(got.empty());
    ASSERT_EQ(got.back().size(), 4u + 23 + 8);
    const u64 hash = Proof::SipHash(key, std::span(got.back()).first(27));
    EXPECT_EQ(std::memcmp(got.back().data() + 27, &hash, 8), 0);
}

TEST_F(NetP2PHello, MadeUpPlayersDoNotCountNextToAProvenOne) {
    auto t = Make({});
    Raw player, stranger;
    Proof::SetKey("bob", Proof::Key{1}, Clock::now());
    Proof::NotePlace("bob", player.address, Clock::now());
    Proof::NotePlace("made up", stranger.address, Clock::now());
    stranger.Send(kGame, t->BoundPort());
    stranger.Send(HelloOf(77), t->BoundPort());
    EXPECT_EQ(Heard(), -1);
}

TEST_F(NetP2PHello, AnotherNameAtTheSameAddress) {
    auto t = Make({});
    Raw player;
    const Proof::Key old_key{1}, key{2};
    Proof::SetKey("bob", old_key, Clock::now());
    Proof::NotePlace("bob", player.address, Clock::now());
    player.Send(kGame, t->BoundPort());
    player.Send(HelloOf(30, &old_key), t->BoundPort());
    EXPECT_EQ(Heard(), 30);
    Proof::NotePlace("made up", player.address, Clock::now()); // without a key: changes nothing
    player.Send(HelloOf(31), t->BoundPort());
    EXPECT_EQ(Heard(), 30);
    Proof::SetKey("bob2", key, Clock::now());
    Proof::NotePlace("bob2", player.address, Clock::now());
    player.Send(HelloOf(60, &key), t->BoundPort());
    EXPECT_EQ(Heard(), 60);
}

TEST_F(NetP2PHello, EmptyHellosAreNotAnswered) {
    auto t = Make({});
    Raw player;
    Proof::NotePlace("bob", player.address, Clock::now());
    player.Send(kGame, t->BoundPort());
    player.Take(50ms);
    for (int i = 0; i < 100; ++i) {
        player.Send({0x5E, 'E', 'o', 'H'}, t->BoundPort());
    }
    EXPECT_LE(player.Take(100ms).size(), 2u); // only the hello every 250 ms
}

TEST_F(NetP2PHello, EmptyPacketsDoNotPileUp) {
    auto t = Make({});
    auto socket = t->CreateDatagram();
    ASSERT_EQ(socket->Bind(100), Error::Ok);
    Raw stranger;
    for (int i = 0; i < 6000; ++i) {
        stranger.Send({2, 0, 100, 0, 100}, t->BoundPort());
        if (i % 50 == 0) {
            std::this_thread::sleep_for(1ms);
        }
    }
    std::this_thread::sleep_for(100ms);
    u8 buf[16];
    size_t n = 0;
    while (socket->RecvFrom(buf, false, nullptr, nullptr).error == Error::Ok) {
        ++n;
    }
    EXPECT_EQ(n, TransportConfig{}.datagram_queue_packets);
}

} // namespace
