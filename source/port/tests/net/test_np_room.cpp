// spartanport: the game's online room flow without the game, against a running shadNet server.
// Run two copies at once: "np-room-test host" and "np-room-test join" (tests/net/run_np_room.sh).
//   host: signs in, starts Matching2, creates a 4-slot room with a search attribute,
//         waits for the joiner, signaling, then swaps P2P datagrams with it.
//   join: signs in, searches the world for that room, joins, signaling, swaps datagrams.
// Both then leave. Exit code 0 and "PASS" when every step worked.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include "common/elf_info.h"
#include "core/libraries/net/net.h"
#include "core/libraries/net/net_types.h"
#include "core/libraries/np/np_manager.h"
#include "core/libraries/np/np_matching2/np_matching2.h"
#include "core/libraries/np/np_types2.h"

extern "C" int spartanportnet_start(const char* user_dir);
extern "C" void spartanportgpu_net_hello_set(const void* data, int size);
extern "C" int spartanportgpu_net_hello_heard(int max_age_ms, unsigned char* out, int entry_size, int max_entries,
                                              int* peers);
namespace Libraries::Np::NpManager { // defined in np_manager.cpp, not in its header
s32 PS4_SYSV_ABI sceNpGetState(Libraries::UserService::OrbisUserServiceUserId user_id, OrbisNpState* state);
}

namespace Core {
class Emulator {
public:
    static void FillElfInfo() {
        auto& info = Common::ElfInfo::Instance();
        info.initialized = true;
        info.game_serial = "CUSA04909";
        info.title = "JoJo's Bizarre Adventure: Eyes of Heaven";
    }
};
} // namespace Core

using namespace std::chrono_literals;
using namespace Libraries::Np::NpMatching2;
namespace Net = Libraries::Net;

namespace {
constexpr u32 kSearchAttrValue = 0xE0E0; // marks the test room (searchable int attribute 1)
constexpr u16 kGameVport = 1;

struct CommunicationId {
    char data[9];
    char term;
    u8 num;
    char dummy;
};

struct State {
    std::mutex mutex;
    bool context_started = false;
    int last_request_event = 0;
    int last_request_error = 0;
    std::vector<u8> world_ids; // first world only is used
    u16 world_id = 0;
    u64 room_id = 0;
    bool room_found = false;
    int members_joined = 0;
    u16 established_member = 0;
    std::atomic<int> requests_done{0};
} g;

void PS4_SYSV_ABI ContextCb(OrbisNpMatching2ContextId, OrbisNpMatching2Event event,
                            OrbisNpMatching2EventCause, int error, void*) {
    std::printf("  context event %#x error %#x\n", event, error);
    std::scoped_lock lock{g.mutex};
    if (event == ORBIS_NP_MATCHING2_CONTEXT_EVENT_STARTED && error == 0) g.context_started = true;
}

void PS4_SYSV_ABI RequestCb(OrbisNpMatching2ContextId, OrbisNpMatching2RequestId, OrbisNpMatching2Event event,
                            int error, const void* data, void*) {
    std::printf("  request event %#x error %#x\n", event, error);
    std::scoped_lock lock{g.mutex};
    g.last_request_event = event;
    g.last_request_error = error;
    if (error == 0 && data) {
        if (event == ORBIS_NP_MATCHING2_REQUEST_EVENT_GET_WORLD_INFO_LIST) {
            const auto* r = static_cast<const OrbisNpMatching2GetWorldInfoListResponse*>(data);
            if (r->worldNum > 0 && r->world) g.world_id = u16(r->world->worldId);
        } else if (event == ORBIS_NP_MATCHING2_REQUEST_EVENT_CREATE_JOIN_ROOM ||
                   event == ORBIS_NP_MATCHING2_REQUEST_EVENT_JOIN_ROOM) {
            const auto* r = static_cast<const OrbisNpMatching2CreateJoinRoomResponse*>(data);
            if (r->roomData) g.room_id = r->roomData->roomId;
        } else if (event == ORBIS_NP_MATCHING2_REQUEST_EVENT_SEARCH_ROOM) {
            const auto* r = static_cast<const OrbisNpMatching2SearchRoomResponse*>(data);
            for (auto* room = r->roomDataExt; room; room = room->next) {
                std::printf("  found room %llu (%u/%u members)\n", (unsigned long long)room->roomId,
                            room->curMembers, room->maxSlot);
                if (!g.room_found) {
                    g.room_id = room->roomId;
                    g.room_found = true;
                }
            }
        }
    }
    g.requests_done++;
}

void PS4_SYSV_ABI RoomEventCb(OrbisNpMatching2ContextId, OrbisNpMatching2RoomId room,
                              OrbisNpMatching2Event event, const void*, void*) {
    std::printf("  room %llu event %#x\n", (unsigned long long)room, event);
    std::scoped_lock lock{g.mutex};
    if (event == ORBIS_NP_MATCHING2_ROOM_EVENT_MEMBER_JOINED) g.members_joined++;
}

void PS4_SYSV_ABI SignalingCb(OrbisNpMatching2ContextId, OrbisNpMatching2RoomId,
                              OrbisNpMatching2RoomMemberId member, OrbisNpMatching2Event event,
                              int error, void*) {
    std::printf("  signaling member %u event %#x error %#x\n", member, event, error);
    std::scoped_lock lock{g.mutex};
    if (event == ORBIS_NP_MATCHING2_SIGNALING_EVENT_ESTABLISHED && error == 0)
        g.established_member = member;
}

template <class F>
bool WaitFor(F&& done, std::chrono::milliseconds limit) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        {
            std::scoped_lock lock{g.mutex};
            if (done()) return true;
        }
        std::this_thread::sleep_for(20ms);
    }
    return false;
}

bool Request(const char* what, int rc, int before) {
    if (rc < 0) {
        std::printf("FAIL %s: returned %#x\n", what, rc);
        return false;
    }
    if (!WaitFor([&] { return g.requests_done.load() > before; }, 15s)) {
        std::printf("FAIL %s: no answer in 15 s\n", what);
        return false;
    }
    std::scoped_lock lock{g.mutex};
    if (g.last_request_error != 0) {
        std::printf("FAIL %s: error %#x\n", what, g.last_request_error);
        return false;
    }
    std::printf("ok %s\n", what);
    return true;
}

int Run(bool host) {
    if (!spartanportnet_start(".")) {
        std::printf("FAIL: online start\n");
        return 1;
    }
    Libraries::Np::NpManager::OrbisNpState state{};
    const bool signed_in = WaitFor(
        [&] {
            Libraries::Np::NpManager::sceNpGetState(1, &state);
            return state == Libraries::Np::NpManager::OrbisNpState::SignedIn;
        },
        15s);
    if (!signed_in) {
        std::printf("FAIL: not signed in after 15 s\n");
        return 1;
    }
    std::printf("ok signed in\n");

    OrbisNpMatching2InitializeParameter init{};
    init.poolSize = 512 * 1024;
    init.size = sizeof(init);
    if (int rc = sceNpMatching2Initialize(&init); rc < 0) {
        std::printf("FAIL initialize %#x\n", rc);
        return 1;
    }
    Libraries::Np::OrbisNpId np_id{};
    Libraries::Np::NpManager::sceNpGetNpId(1, &np_id);
    CommunicationId com_id{{'N', 'P', 'W', 'R', '0', '0', '0', '0', '0'}, 0, 0, 0};
    u8 passphrase[128]{};
    OrbisNpMatching2CreateContextParameter ctx_param{};
    ctx_param.npId = &np_id;
    ctx_param.npCommunicationId = &com_id;
    ctx_param.npPassphrase = passphrase;
    ctx_param.size = sizeof(ctx_param);
    OrbisNpMatching2ContextId ctx = 0;
    if (int rc = sceNpMatching2CreateContext(&ctx_param, &ctx); rc < 0) {
        std::printf("FAIL create context %#x\n", rc);
        return 1;
    }
    sceNpMatching2RegisterContextCallback(ContextCb, nullptr);
    sceNpMatching2RegisterRoomEventCallback(ctx, RoomEventCb, nullptr);
    sceNpMatching2RegisterSignalingCallback(ctx, SignalingCb, nullptr);
    OrbisNpMatching2RequestOptParam opt{};
    opt.callback = RequestCb;
    opt.timeout = 15'000'000;
    sceNpMatching2SetDefaultRequestOptParam(ctx, &opt);
    if (int rc = sceNpMatching2ContextStart(ctx, 0); rc < 0 ||
        !WaitFor([] { return g.context_started; }, 15s)) {
        std::printf("FAIL context start (%#x)\n", rc);
        return 1;
    }
    std::printf("ok context started\n");

    OrbisNpMatching2ServerId server = 0;
    sceNpMatching2GetServerId(ctx, &server);
    OrbisNpMatching2GetWorldInfoListRequest worlds{server};
    OrbisNpMatching2RequestId req = 0;
    int before = g.requests_done;
    if (!Request("world list", sceNpMatching2GetWorldInfoList(ctx, &worlds, nullptr, &req), before))
        return 1;
    std::printf("  world %u\n", g.world_id);

    OrbisNpMatching2IntAttr search_attr{};
    search_attr.id = ORBIS_NP_MATCHING2_ROOM_SEARCHABLE_INT_ATTR_EXTERNAL_1_ID;
    search_attr.num = kSearchAttrValue;
    if (host) {
        OrbisNpMatching2CreateJoinRoomRequest create{};
        create.maxSlot = 4;
        create.worldId = g.world_id;
        create.externalSearchIntAttr = &search_attr;
        create.externalSearchIntAttrs = 1;
        before = g.requests_done;
        if (!Request("create room", sceNpMatching2CreateJoinRoom(ctx, &create, nullptr, &req), before))
            return 1;
        std::printf("  room %llu; waiting for a joiner\n", (unsigned long long)g.room_id);
        if (!WaitFor([] { return g.members_joined > 0; }, 60s)) {
            std::printf("FAIL: nobody joined in 60 s\n");
            return 1;
        }
        std::printf("ok member joined\n");
    } else {
        OrbisNpMatching2IntSearchFilter filter{};
        filter.searchOperator = 1; // equal
        filter.attr = search_attr;
        OrbisNpMatching2SearchRoomRequest search{};
        search.worldId = g.world_id;
        search.rangeFilter.start = 1;
        search.rangeFilter.max = 20;
        search.intFilter = &filter;
        search.intFilters = 1;
        for (int attempt = 0; attempt < 20 && !g.room_found; ++attempt) {
            before = g.requests_done;
            if (!Request("search", sceNpMatching2SearchRoom(ctx, &search, nullptr, &req), before))
                return 1;
            if (!g.room_found) std::this_thread::sleep_for(1s);
        }
        if (!g.room_found) {
            std::printf("FAIL: no room found\n");
            return 1;
        }
        OrbisNpMatching2JoinRoomRequest join{};
        join.roomId = g.room_id;
        before = g.requests_done;
        if (!Request("join room", sceNpMatching2JoinRoom(ctx, &join, nullptr, &req), before)) return 1;
    }

    const auto signaling_start = std::chrono::steady_clock::now();
    if (!WaitFor([] { return g.established_member != 0; }, 30s)) {
        std::printf("FAIL: signaling not established in 30 s\n");
        return 1;
    }
    // How long it took matters too: the game gives up sooner than this test (about 20 s).
    std::printf("ok signaling established with member %u in %lld ms\n", g.established_member,
                static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                           std::chrono::steady_clock::now() - signaling_start)
                                           .count()));
    OrbisNpMatching2SignalingConnectionInfo info{};
    if (int rc = sceNpMatching2SignalingGetConnectionInfo(ctx, g.room_id, g.established_member,
                                                          ORBIS_NP_MATCHING2_SIGNALING_CONN_INFO_PEER_ADDR,
                                                          &info);
        rc < 0) {
        std::printf("FAIL peer address %#x\n", rc);
        return 1;
    }
    const u32 a = Net::sceNetNtohl(info.address.addr);
    std::printf("  peer %u.%u.%u.%u:%u\n", a >> 24, (a >> 16) & 255, (a >> 8) & 255, a & 255,
                Net::sceNetNtohs(info.address.port));

    const auto sock = Net::sceNetSocket("room-test", 2, Net::ORBIS_NET_SOCK_DGRAM_P2P, 0);
    Net::OrbisNetSockaddrIn local{};
    local.sin_len = sizeof(local);
    local.sin_family = 2;
    local.sin_port = Net::sceNetHtons(3658);
    local.sin_vport = Net::sceNetHtons(kGameVport);
    if (sock < 0 || Net::sceNetBind(sock, reinterpret_cast<Net::OrbisNetSockaddr*>(&local), sizeof(local)) < 0) {
        std::printf("FAIL P2P socket %#x\n", sock);
        return 1;
    }
    int nbio = 1;
    Net::sceNetSetsockopt(sock, Net::ORBIS_NET_SOL_SOCKET, Net::ORBIS_NET_SO_NBIO, &nbio, sizeof(nbio));
    Net::OrbisNetSockaddrIn peer{};
    peer.sin_len = sizeof(peer);
    peer.sin_family = 2;
    peer.sin_addr = info.address.addr;
    peer.sin_port = info.address.port;
    peer.sin_vport = Net::sceNetHtons(kGameVport);
    const std::string mine = host ? "inputs from host" : "inputs from joiner";
    const std::string theirs = host ? "inputs from joiner" : "inputs from host";
    // The port's own hello must come through too: it only counts from a player whose connection messages came.
    unsigned char hello[23]{1, 2, static_cast<unsigned char>(host ? 60 : 30)};
    spartanportgpu_net_hello_set(hello, sizeof(hello));
    bool got = false, heard = false;
    int sent = 0;
    for (int i = 0; i < 100 && (!got || !heard || sent < 20); ++i) {
        unsigned char theirs_hello[4][24]{};
        int peers = 0;
        heard |= spartanportgpu_net_hello_heard(3000, &theirs_hello[0][0], 24, 4, &peers) == 1 &&
                 theirs_hello[0][2] == (host ? 30 : 60);
        Net::sceNetSendto(sock, mine.data(), mine.size(), 0,
                          reinterpret_cast<Net::OrbisNetSockaddr*>(&peer), sizeof(peer));
        ++sent;
        char buf[256]{};
        Net::OrbisNetSockaddrIn from{};
        u32 from_len = sizeof(from);
        const int n = Net::sceNetRecvfrom(sock, buf, sizeof(buf) - 1, 0,
                                          reinterpret_cast<Net::OrbisNetSockaddr*>(&from), &from_len);
        if (n > 0 && theirs == buf) got = true;
        std::this_thread::sleep_for(50ms);
    }
    Net::sceNetSocketClose(sock);
    if (!got) {
        std::printf("FAIL: no P2P datagram from the other copy\n");
        return 1;
    }
    std::printf("ok P2P datagrams both ways\n");
    if (!heard) {
        std::printf("FAIL: no hello from the other copy\n");
        return 1;
    }
    std::printf("ok hello from the other copy\n");

    std::this_thread::sleep_for(host ? 3s : 1s); // let the other side finish receiving
    OrbisNpMatching2LeaveRoomRequest leave{};
    leave.roomId = g.room_id;
    before = g.requests_done;
    if (!Request("leave room", sceNpMatching2LeaveRoom(ctx, &leave, nullptr, &req), before)) return 1;
    sceNpMatching2ContextStop(ctx);
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    const bool host = argc > 1 && std::strcmp(argv[1], "host") == 0;
    const std::string name = host ? "eohroom_host" : "eohroom_join";
    const std::string account = std::string(argc > 2 ? argv[2] : ".") + "/" + name + ".ini";
#ifdef _WIN32
    _putenv_s("SPARTAN_ONLINE", "1");
    _putenv_s("SPARTAN_ONLINE_UPNP", "0");
    _putenv_s("SPARTAN_ONLINE_NAME", name.c_str());
    _putenv_s("SPARTAN_ONLINE_ACCOUNT", account.c_str());
#else
    setenv("SPARTAN_ONLINE", "1", 1);
    setenv("SPARTAN_ONLINE_UPNP", "0", 1);
    setenv("SPARTAN_ONLINE_NAME", name.c_str(), 1);
    setenv("SPARTAN_ONLINE_ACCOUNT", account.c_str(), 1);
#endif
    Core::Emulator::FillElfInfo();
    std::printf("%s (%s)\n", host ? "host" : "join", name.c_str());
    const char* p2p_port = std::getenv("SPARTAN_P2P_PORT");
    std::printf("  SPARTAN_P2P_PORT=%s\n", p2p_port ? p2p_port : "(unset, 3658)");
    const int failed = Run(host);
    std::printf(failed ? "FAIL: np room %s\n" : "PASS: np room %s\n", host ? "host" : "join");
    std::fflush(stdout);
    std::_Exit(failed); // NP threads are still running; the process ends here
}
