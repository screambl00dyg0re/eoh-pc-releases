// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: signing in and making an account with a server that stops answering. The game starts only
// after both, so each must end by itself. Every case has its own made-up server on this PC and all run at
// the same time (about 16 s; a case that never ends is reported after 25 s).
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>
#include <winsock2.h>
#include <ws2tcpip.h>
#include "common/elf_info.h"
#include "shadnet.pb.h"
#include "shadnet/client.h"
#include "spartanport_shadnet_account.h"

namespace Core {
class Emulator { // ElfInfo is filled by its friend Core::Emulator (in the game: spartanportgpu.cpp)
public:
    static void FillElfInfo() {
        auto& info = Common::ElfInfo::Instance();
        info.initialized = true;
        info.game_serial = "CUSA04909";
        info.title = "test";
    }
};
} // namespace Core

using namespace std::chrono_literals;
using namespace ShadNet;
using Clock = std::chrono::steady_clock;

enum class Mode { Silent, EmptyLogin, LoginThenSilent, WrongPassword, Drip };

static void Put32(std::vector<u8>& out, u32 v) {
    for (int i = 0; i < 4; ++i) out.push_back(u8(v >> (8 * i)));
}
static void Send(SOCKET s, PacketType type, CommandType command, u64 id, const std::vector<u8>& body) {
    std::vector<u8> out{u8(type), u8(u16(command)), u8(u16(command) >> 8)};
    Put32(out, u32(15 + body.size()));
    Put32(out, u32(id));
    Put32(out, u32(id >> 32));
    out.insert(out.end(), body.begin(), body.end());
    send(s, reinterpret_cast<const char*>(out.data()), int(out.size()), 0);
}
static void Serve(SOCKET s, Mode mode) {
    std::vector<u8> version;
    Put32(version, SHAD_PROTOCOL_VERSION);
    Send(s, PacketType::ServerInfo, CommandType(0), 0, version);
    char in[4096];
    if (recv(s, in, sizeof(in), 0) <= 0) return;
    if (mode == Mode::EmptyLogin) Send(s, PacketType::Reply, CommandType::Login, 1, {});
    if (mode == Mode::WrongPassword)
        Send(s, PacketType::Reply, CommandType::Login, 1, {u8(ErrorType::LoginInvalidPassword)});
    if (mode == Mode::LoginThenSilent) {
        shadnet::LoginReply reply;
        reply.set_user_id(5);
        const std::string blob = reply.SerializeAsString();
        std::vector<u8> body{u8(ErrorType::NoError)};
        Put32(body, u32(blob.size()));
        body.insert(body.end(), blob.begin(), blob.end());
        Send(s, PacketType::Reply, CommandType::Login, 1, body);
    }
    if (mode == Mode::Drip) { // something every second, but never the answer
        for (;;) {
            Send(s, PacketType::Notification, CommandType(0), 0, {0, 0, 0, 0});
            if (WSAGetLastError() == WSAECONNRESET || WSAGetLastError() == WSAECONNABORTED) return;
            std::this_thread::sleep_for(1s);
        }
    }
    while (recv(s, in, sizeof(in), 0) > 0) {
    }
}
static u16 StartServer(Mode mode) {
    SOCKET l = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(l, reinterpret_cast<sockaddr*>(&a), sizeof(a));
    int size = sizeof(a);
    getsockname(l, reinterpret_cast<sockaddr*>(&a), &size);
    listen(l, 4);
    std::thread([l, mode] {
        for (;;) {
            const SOCKET s = accept(l, nullptr, nullptr);
            if (s == INVALID_SOCKET) return;
            std::thread(Serve, s, mode).detach();
        }
    }).detach();
    return ntohs(a.sin_port);
}

struct Case {
    const char* name;
    Mode mode;
    bool account; // makes an account instead of signing in
    double most;  // seconds it may take
    std::atomic<bool> ended{false};
    bool ok = false;
};

static void Run(Case& c) {
    const u16 port = StartServer(c.mode);
    const auto start = Clock::now();
    std::string result;
    bool right = false;
    if (c.account) {
        const auto r = SpartanNet::CreateAccount("127.0.0.1", port, "a", "b", "c");
        right = r.connected && r.error != ErrorType::NoError;
        result = r.detail;
    } else {
        ShadNetClient client;
        client.Start("127.0.0.1", port, "a", "b", "");
        right = client.WaitForConnection() == ShadNetState::Ok;
        const auto state = client.WaitForAuthenticated();
        right = right && (c.mode == Mode::WrongPassword ? state == ShadNetState::FailurePassword
                                                        : state != ShadNetState::Ok);
        result = "state " + std::to_string(int(state));
        client.Stop(); // must not hang either: the game stops the client after a failure
    }
    const double took = std::chrono::duration<double>(Clock::now() - start).count();
    c.ok = right && took <= c.most;
    std::printf("%s: %s after %.1f s (%s)\n", c.name, c.ok ? "ok" : "FAILED", took, result.c_str());
    c.ended = true;
}

int main() {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    Core::Emulator::FillElfInfo();
    Case cases[]{
        {"sign-in, silent server", Mode::Silent, false, 17},
        {"sign-in, silent after the login answer", Mode::LoginThenSilent, false, 17},
        {"sign-in, other messages only", Mode::Drip, false, 17},
        {"sign-in, empty answer", Mode::EmptyLogin, false, 2},
        {"sign-in, wrong password", Mode::WrongPassword, false, 2},
        {"account, silent server", Mode::Silent, true, 17},
        {"account, other messages only", Mode::Drip, true, 17},
    };
    for (auto& c : cases) std::thread(Run, std::ref(c)).detach();
    const auto end = Clock::now() + 25s;
    for (auto& c : cases)
        while (!c.ended && Clock::now() < end) std::this_thread::sleep_for(50ms);
    int failed = 0;
    for (auto& c : cases) {
        if (!c.ended) std::printf("%s: FAILED, still waiting after 25 s\n", c.name);
        failed += !c.ended || !c.ok;
    }
    std::printf(failed ? "FAIL: sign-in limits (%d cases)\n" : "PASS: sign-in limits\n", failed);
    std::fflush(stdout);
    _exit(failed ? 1 : 0);
}
