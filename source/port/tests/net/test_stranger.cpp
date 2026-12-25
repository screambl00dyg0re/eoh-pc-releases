// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: connection messages from someone we do not know (np/signaling_handler.cpp). One such
// message must not make our game send to an address of the sender's choice, start connections that never
// end, or start many. What a real match needs must keep working. The network is made up: nothing is sent.
//   stranger-test          every case at the same time, each in its own process (about 35 s)
//   stranger-test <case>   one case
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "core/libraries/np/np_handler/np_handler.h"
#include "core/libraries/np/np_matching2/np_matching2_internal.h"
#include "core/libraries/np/np_signaling/np_signaling_state.h"
#include "core/libraries/np/np_signaling/np_signaling_transport.h"
#include "core/libraries/np/signaling_handler.h"

using namespace Libraries::Np;
using namespace std::chrono_literals;
namespace T = NpSignaling::Transport;

static int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);                                    \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

// Addresses as numbers in network order; all from the ranges kept for examples.
static u32 Ip(u8 a, u8 b, u8 c, u8 d) {
    return u32(a) | u32(b) << 8 | u32(c) << 16 | u32(d) << 24;
}
static const u32 kSender = Ip(203, 0, 113, 5), kThird = Ip(198, 51, 100, 9), kFriend = Ip(203, 0, 113, 77);
static constexpr u16 kPort = 0x4a0e; // 3658, network order

struct Sent {
    u32 addr;
    std::vector<u8> bytes;
};
static std::mutex g_mutex;
static std::deque<std::vector<u8>> g_control, g_handshake; // on their way to our game, from g_from
static u32 g_from = kSender;
static std::vector<Sent> g_sent;

static int Send(const void* data, u32 len, u32 addr, u16) {
    std::scoped_lock lock(g_mutex);
    const auto* bytes = static_cast<const u8*>(data);
    g_sent.push_back({addr, {bytes, bytes + len}});
    return int(len);
}
static int Take(std::deque<std::vector<u8>>& from, void* out, u32 len, u32* addr, u16* port) {
    std::scoped_lock lock(g_mutex);
    if (from.empty()) return -1;
    const auto packet = std::move(from.front());
    from.pop_front();
    std::memcpy(out, packet.data(), std::min<size_t>(len, packet.size()));
    *addr = g_from;
    *port = kPort;
    return int(packet.size());
}
static int TakeControl(void* out, u32 len, u32* addr, u16* port) {
    return Take(g_control, out, len, addr, port);
}
static int TakeHandshake(void* out, u32 len, u32* addr, u16* port) {
    return Take(g_handshake, out, len, addr, port);
}
static size_t SentTo(u32 addr) {
    std::scoped_lock lock(g_mutex);
    size_t n = 0;
    for (const auto& s : g_sent) n += s.addr == addr;
    return n;
}
static void ForgetSent() {
    std::scoped_lock lock(g_mutex);
    g_sent.clear();
}
template <typename Packet>
static void Fill(Packet& p, const std::string& from, const std::string& to, u32 mapped) {
    std::strncpy(reinterpret_cast<char*>(p.online_id_from), from.c_str(), 16);
    std::strncpy(reinterpret_cast<char*>(p.online_id_to), to.c_str(), 16);
    p.mapped_addr = mapped;
}
static void Request(const std::string& from, const std::string& to, u32 mapped) {
    NpSignaling::SignalingControl p{};
    p.kind = u8(NpSignaling::ControlKind::ActivationRequest);
    Fill(p, from, to, mapped);
    std::vector<u8> bytes(sizeof(p));
    std::memcpy(bytes.data(), &p, sizeof(p));
    std::scoped_lock lock(g_mutex);
    g_control.push_back(std::move(bytes));
}
static void Offer(const std::string& from, const std::string& to, u32 mapped) {
    NpSignaling::SignalingHandshake p{};
    p.kind = u8(NpSignaling::HandshakeKind::Offer);
    Fill(p, from, to, mapped);
    std::vector<u8> bytes(sizeof(p));
    std::memcpy(bytes.data(), &p, sizeof(p));
    std::scoped_lock lock(g_mutex);
    g_handshake.push_back(std::move(bytes));
}
static size_t Connections() {
    NpSignaling::SignalingMutexGuard lock;
    return NpHandler::GetInstance().GetSignalingState().peer_transports.size();
}
static OrbisNpId Id(const std::string& name) {
    OrbisNpId id{};
    std::strncpy(reinterpret_cast<char*>(id.handle.data), name.c_str(), 16);
    return id;
}
// Our own player, for the older connection functions (sceNpSignaling).
static void MakeOwnContext() {
    NpSignaling::SignalingMutexGuard lock;
    auto& state = NpHandler::GetInstance().GetSignalingState();
    state.initialized = true;
    auto& ctx = state.contexts[1];
    ctx.owner_npid = Id("me");
    ctx.owner_online_id = ctx.owner_npid.handle;
    ctx.active = true;
}
static void PS4_SYSV_ABI SignalingEvent(NpMatching2::OrbisNpMatching2ContextId, NpMatching2::OrbisNpMatching2RoomId,
                                        NpMatching2::OrbisNpMatching2RoomMemberId, NpMatching2::OrbisNpMatching2Event, s32,
                                        void*) {}
// A room with us (member 1) and "friend" (member 2), whose address our server gave.
static std::shared_ptr<NpMatching2::ContextObject> MakeRoom() {
    const OrbisNpId me = Id("me");
    NpMatching2::OrbisNpMatching2ContextId id = 0;
    auto& manager = NpHandler::GetInstance().GetMatching2ContextManager();
    CHECK(manager.CreateContext(&me, 0, &id) == 0);
    auto ctx = manager.Get(id);
    if (!ctx) {
        std::printf("FAIL: no room context\n");
        std::fflush(stdout);
        _exit(1);
    }
    ctx->online_id = me.handle;
    ctx->my_member_id = 1;
    ctx->signaling_callback = SignalingEvent;
    auto cache = NpHandler::GetInstance().LockMatching2Cache(id);
    auto& room = cache->rooms[7];
    room.signaling_type = NpMatching2::ORBIS_NP_MATCHING2_SIGNALING_TYPE_MESH;
    room.members[1].np_id = me;
    auto& other = room.members[2];
    other.np_id = Id("friend");
    other.addr = kFriend;
    other.port = kPort;
    return ctx;
}

// ---- cases ----
static void NotForUs() { // to a name that is not ours, from nobody we know
    SignalingHandler::AddContextRef();
    for (int i = 0; i < 40; ++i) Request("s" + std::to_string(i), "nobody", kThird);
    std::this_thread::sleep_for(3s);
    CHECK(Connections() == 0);
    CHECK(SentTo(kThird) == 0);
    CHECK(SentTo(kSender) == 0);
}
static void OtherAddress() { // to our name: answered, but only where it came from, and not for ever
    MakeOwnContext();
    SignalingHandler::AddContextRef();
    Request("stranger", "me", kThird);
    std::this_thread::sleep_for(3s);
    CHECK(Connections() == 1);
    CHECK(SentTo(kSender) > 0); // the older functions still work for a player who really asks
    CHECK(SentTo(kThird) == 0);
    std::this_thread::sleep_for(29s);
    CHECK(Connections() == 0);
    ForgetSent();
    std::this_thread::sleep_for(2s);
    CHECK(SentTo(kSender) == 0);
    CHECK(SentTo(kThird) == 0);
}
static void ManyNames() {
    MakeOwnContext();
    SignalingHandler::AddContextRef();
    for (int i = 0; i < 2000; ++i) Request("s" + std::to_string(i), "me", kThird);
    std::this_thread::sleep_for(4s);
    CHECK(Connections() <= 16);
    CHECK(SentTo(kThird) == 0);
    // Someone in our room is not held up by them.
    auto ctx = MakeRoom();
    ForgetSent();
    SignalingHandler::StartMatching2(*ctx);
    std::this_thread::sleep_for(2s);
    CHECK(SentTo(kFriend) >= 2);
}
static void RoomPlayer() { // a player in our room, before our own side has started
    auto ctx = MakeRoom();
    SignalingHandler::AddContextRef();
    g_from = kFriend;
    Request("friend", "me", kFriend);
    std::this_thread::sleep_for(2s);
    CHECK(Connections() == 1);
    CHECK(SentTo(kFriend) >= 2);
}
static void SlowRoomPlayer() { // a room connection keeps trying for as long as the room is there
    auto ctx = MakeRoom();
    SignalingHandler::AddContextRef();
    Request("friend", "me", kThird); // someone else uses the name first: the room's own start takes over
    std::this_thread::sleep_for(1s);
    SignalingHandler::StartMatching2(*ctx);
    std::this_thread::sleep_for(32s);
    CHECK(Connections() == 1);
    ForgetSent();
    std::this_thread::sleep_for(2s);
    CHECK(SentTo(kFriend) >= 2);
    CHECK(SentTo(kThird) == 0);
}
static void RoomPlayerMoves() { // in a room: the address in a message
    auto ctx = MakeRoom();
    SignalingHandler::AddContextRef();
    SignalingHandler::StartMatching2(*ctx);
    std::this_thread::sleep_for(300ms);
    Offer("friend", "me", kThird); // names someone else's address: answered at the sender's
    std::this_thread::sleep_for(1500ms);
    CHECK(SentTo(kThird) == 0);
    CHECK(SentTo(kSender) > 0);
    ForgetSent();
    Offer("friend", "me", kFriend); // names the address our server gave: that one, as before
    std::this_thread::sleep_for(1500ms);
    CHECK(SentTo(kFriend) > 0);
    CHECK(SentTo(kSender) == 0);
}

int main(int argc, char** argv) {
    const std::map<std::string, void (*)()> cases{
        {"not-for-us", NotForUs},         {"other-address", OtherAddress},
        {"many-names", ManyNames},        {"room-player", RoomPlayer},
        {"slow-room-player", SlowRoomPlayer}, {"room-player-moves", RoomPlayerMoves},
    };
    if (argc < 2) {
        std::vector<std::thread> threads;
        std::mutex print;
        std::atomic<int> failed{0};
        for (const auto& [name, unused] : cases) {
            threads.emplace_back([&, name] {
                std::string out;
                FILE* p = _popen(("\"\"" + std::string(argv[0]) + "\" " + name + " 2>&1\"").c_str(), "r");
                char line[512];
                while (p && std::fgets(line, sizeof(line), p))
                    if (std::strstr(line, "FAIL") || std::strstr(line, "PASS")) out += line;
                const int rc = p ? _pclose(p) : 1;
                std::scoped_lock lock(print);
                std::printf("%s: %s\n%s", name.c_str(), rc == 0 ? "ok" : "FAILED", rc == 0 ? "" : out.c_str());
                failed += rc != 0;
            });
        }
        for (auto& t : threads) t.join();
        std::printf(failed ? "FAIL: messages from strangers (%d cases)\n" : "PASS: messages from strangers\n",
                    failed.load());
        return failed ? 1 : 0;
    }
    const auto found = cases.find(argv[1]);
    if (found == cases.end()) return 2;
    T::SetTransportHooks({.signaling_send = Send,
                          .signaling_recv = TakeHandshake,
                          .control_send = Send,
                          .control_recv = TakeControl,
                          .transport_ready = [] { return true; },
                          .configured_port = []() -> u16 { return 3658; },
                          .advertised_addr = []() -> u32 { return 0; },
                          .ensure_transport = [] { return true; }});
    T::SetPeerResolver([](std::string_view, u32*, u16*) { return false; });
    found->second();
    std::printf(failures ? "FAIL\n" : "PASS\n");
    std::fflush(stdout);
    _exit(failures ? 1 : 0); // the game's threads are still running
}
