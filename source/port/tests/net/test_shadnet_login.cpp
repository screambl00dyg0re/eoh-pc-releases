// spartanport: signs two test players in to a running shadNet server (default 127.0.0.1:31313),
// creating their accounts first if needed. Usage: shadnet-login-test [host] [port]
// With SPARTAN_ONLINE_SERVER_KEY (spartanport_channel.h) all of it encrypted, and one web request too.
// Exit code 0 when both are signed in and the server accepted the version report.
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include "common/elf_info.h"
#include "shadnet/client.h"
#include "spartanport_channel_http.h"
#include "spartanport_shadnet_account.h"

namespace Core {
// ElfInfo is filled by its friend Core::Emulator (in the game: spartanportgpu.cpp).
class Emulator {
public:
    static void FillElfInfo(const char* serial, const char* title) {
        auto& info = Common::ElfInfo::Instance();
        info.initialized = true;
        info.game_serial = serial;
        info.title = title;
    }
};
} // namespace Core

using namespace std::chrono_literals;

static int SignIn(const std::string& host, u16 port, const std::string& npid) {
    const std::string password = "eoh-local-test-only";
    const auto created = SpartanNet::CreateAccount(host, port, npid, password, npid + "@eoh.local");
    if (!created.connected) {
        std::printf("FAIL %s: %s\n", npid.c_str(), created.detail.c_str());
        return 1;
    }
    const bool fresh = created.error == ShadNet::ErrorType::NoError;
    if (!fresh && created.error != ShadNet::ErrorType::CreationExistingUsername) {
        std::printf("FAIL %s: create %s\n", npid.c_str(), created.detail.c_str());
        return 1;
    }
    std::printf("%s: account %s (server protocol %u)\n", npid.c_str(),
                fresh ? "created" : "already there", created.protocol_version);

    ShadNet::ShadNetClient client;
    bool version_ok = false, version_done = false;
    u64 version_request = 0;
    client.onAsyncReply = [&](ShadNet::CommandType, u64 id, ShadNet::ErrorType error,
                         const std::vector<u8>&) {
        if (id == version_request) {
            version_ok = error == ShadNet::ErrorType::NoError;
            version_done = true;
        }
    };
    client.Start(host, port, npid, password);
    const auto state = client.WaitForAuthenticated();
    if (state != ShadNet::ShadNetState::Ok) {
        std::printf("FAIL %s: sign-in state %d\n", npid.c_str(), int(state));
        client.Stop();
        return 1;
    }
    version_request = client.ReportClientVersion();
    for (int i = 0; i < 100 && !version_done; ++i) std::this_thread::sleep_for(20ms);
    std::printf("%s: signed in, user id %llu, matching2 %s, version report %s\n", npid.c_str(),
                (unsigned long long)client.GetUserId(), client.IsMatching2Enabled() ? "on" : "off",
                !version_done ? "unanswered" : version_ok ? "accepted" : "refused");
    client.Stop();
    return version_ok ? 0 : 1;
}

int main(int argc, char** argv) {
    const std::string host = argc > 1 ? argv[1] : "127.0.0.1";
    const u16 port = u16(argc > 2 ? std::stoi(argv[2]) : 31313);
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    Core::Emulator::FillElfInfo("CUSA04909", "JoJo's Bizarre Adventure: Eyes of Heaven");
    int failures = SignIn(host, port, "eohtest_a");
    failures += SignIn(host, port, "eohtest_b");
    // The web part finds its server by SPARTAN_ONLINE_SERVER, as in the game.
    const std::string web = SpartanNet::SecureWebServer(host + ":" + std::to_string(port));
    if (!web.empty()) {
        httplib::Client client(web);
        SpartanNet::CheckServerKey(client, web);
        client.set_connection_timeout(5);
        const auto answer = client.Get("/status");
        const bool ok = answer && answer->status == 200;
        std::printf("web request to %s: %s\n", web.c_str(), ok ? "ok" : "FAIL");
        failures += !ok;
    }
    std::printf(failures ? "FAIL: shadnet login\n" : "PASS: shadnet login\n");
    return failures ? 1 : 0;
}
