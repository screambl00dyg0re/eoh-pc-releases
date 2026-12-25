// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: the encrypted connection to the online server (spartanport_channel.h) against servers made here.
// What must hold: the password only ever goes to a server that has the known key, and never unencrypted.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include "common/elf_info.h"
#include "shadnet.pb.h"
#include "shadnet/client.h"
#include "shadnet/server_probe.h"
#include "spartanport_channel_http.h"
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
using SpartanNet::Channel;
using Clock = Channel::Clock;
using Result = Channel::Result;

static int g_failed = 0;
#define CHECK(name, good)                                                                                              \
    do {                                                                                                               \
        const bool ok_ = (good);                                                                                       \
        std::printf("%s: %s\n", ok_ ? "ok" : "FAILED", name);                                                          \
        std::fflush(stdout);                                                                                           \
        g_failed += !ok_;                                                                                              \
    } while (0)

struct Key {
    EVP_PKEY* key = EVP_EC_gen("P-256");
    X509* certificate = X509_new();
    std::string pin;
    Key() {
        ASN1_INTEGER_set(X509_get_serialNumber(certificate), 1);
        X509_gmtime_adj(X509_getm_notBefore(certificate), -7200);
        X509_gmtime_adj(X509_getm_notAfter(certificate), -3600); // out of date on purpose: the key counts
        X509_set_pubkey(certificate, key);
        X509_sign(certificate, key, EVP_sha256());
        unsigned char* der = nullptr;
        const int size = i2d_PUBKEY(key, &der);
        unsigned char hash[32];
        EVP_Digest(der, size_t(size), hash, nullptr, EVP_sha256(), nullptr);
        for (unsigned char b : hash) {
            char hex[3];
            std::snprintf(hex, sizeof hex, "%02x", b);
            pin += hex;
        }
    }
};

// A listening port; every connection gets its own thread running serve.
struct Listener {
    SOCKET socket_ = ::socket(AF_INET, SOCK_STREAM, 0);
    u16 port = 0;
    std::atomic<int> connections{0};
    std::atomic<int> plain_bytes{0};
    explicit Listener(std::function<void(SOCKET, Listener&)> serve) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(socket_, reinterpret_cast<sockaddr*>(&a), sizeof(a));
        int size = sizeof(a);
        getsockname(socket_, reinterpret_cast<sockaddr*>(&a), &size);
        listen(socket_, 8);
        port = ntohs(a.sin_port);
        std::thread([this, serve] {
            for (;;) {
                const SOCKET s = accept(socket_, nullptr, nullptr);
                if (s == INVALID_SOCKET) return;
                ++connections;
                std::thread([this, serve, s] {
                    serve(s, *this);
                    closesocket(s);
                }).detach();
            }
        }).detach();
    }
};
using Serve = std::function<void(SSL*)>;
static std::atomic<int> g_secrets{0}; // bytes a server got after a handshake

static std::unique_ptr<Listener> TlsServer(const Key& key, Serve serve, int newest = TLS1_3_VERSION) {
    return std::make_unique<Listener>([&key, serve, newest](SOCKET s, Listener&) {
        SSL_CTX* context = SSL_CTX_new(TLS_server_method());
        SSL_CTX_set_max_proto_version(context, newest);
        SSL_CTX_use_certificate(context, key.certificate);
        SSL_CTX_use_PrivateKey(context, key.key);
        SSL* ssl = SSL_new(context);
        SSL_set_fd(ssl, int(s));
        if (SSL_accept(ssl) == 1) serve(ssl);
        SSL_free(ssl);
        SSL_CTX_free(context);
    });
}
static void Put32(std::vector<u8>& out, u32 v) {
    for (int i = 0; i < 4; ++i) out.push_back(u8(v >> (8 * i)));
}
static void SendPacket(SSL* ssl, PacketType type, CommandType command, u64 id, const std::vector<u8>& body) {
    std::vector<u8> out{u8(type), u8(u16(command)), u8(u16(command) >> 8)};
    Put32(out, u32(15 + body.size()));
    Put32(out, u32(id));
    Put32(out, u32(id >> 32));
    out.insert(out.end(), body.begin(), body.end());
    SSL_write(ssl, out.data(), int(out.size()));
}
static bool ReadAll(SSL* ssl, u8* out, int size) {
    while (size > 0) {
        const int n = SSL_read(ssl, out, size);
        if (n <= 0) return false;
        out += n;
        size -= n;
        g_secrets += n;
    }
    return true;
}
// Enough of shadNet to sign in and to make an account.
static void ShadNetServe(SSL* ssl) {
    std::vector<u8> version;
    Put32(version, SHAD_PROTOCOL_VERSION);
    SendPacket(ssl, PacketType::ServerInfo, CommandType(0), 0, version);
    u8 header[15];
    while (ReadAll(ssl, header, 15)) {
        const u32 size = header[3] | header[4] << 8 | header[5] << 16 | u32(header[6]) << 24;
        u64 id = 0;
        for (int i = 0; i < 8; ++i) id |= u64(header[7 + i]) << (8 * i);
        std::vector<u8> body(size - 15);
        if (!ReadAll(ssl, body.data(), int(body.size()))) return;
        const auto command = CommandType(header[1] | header[2] << 8);
        std::vector<u8> answer{u8(ErrorType::NoError)};
        std::string blob;
        if (command == CommandType::Login) {
            shadnet::LoginReply reply;
            reply.set_user_id(5);
            blob = reply.SerializeAsString();
        }
        Put32(answer, u32(blob.size()));
        answer.insert(answer.end(), blob.begin(), blob.end());
        SendPacket(ssl, PacketType::Reply, command, id, answer);
    }
}
static void Use(u16 port, u16 web, const std::string& pins) {
    _putenv_s("SPARTAN_ONLINE_SERVER_KEY",
              pins.empty() ? "" : (std::to_string(port) + ":" + std::to_string(web) + ":" + pins).c_str());
}
static double Seconds(Clock::time_point from) { return std::chrono::duration<double>(Clock::now() - from).count(); }

int main() {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    Core::Emulator::FillElfInfo();
    const Key good, spare, other;
    const std::string pins = good.pin + "," + spare.pin;
    // The plain port, as in server.txt: nothing may ever arrive here while a key is known.
    Listener plain([](SOCKET s, Listener& me) {
        char in[256];
        for (int n; (n = recv(s, in, sizeof in, 0)) > 0;) me.plain_bytes += n;
    });
    const auto open = [&](Channel& c, double seconds) {
        return c.Connect("127.0.0.1", plain.port, Clock::now() + std::chrono::milliseconds(int(seconds * 1000)));
    };

    // The text that names the keys.
    CHECK("two keys are read", SpartanNet::ParseSecurity("1:2:" + pins)->keys.size() == 2);
    bool refused = true;
    for (const std::string bad : {std::string(), std::string("1:2"), std::string("1:2:"), "0:2:" + pins, "1:70000:" + pins,
                                  "1:2:" + pins + ",", "1:2:" + good.pin.substr(1), "1:2:Z" + good.pin.substr(1)})
        refused &= !SpartanNet::ParseSecurity(bad);
    CHECK("anything else is not", refused);

    { // Lots of data both ways at the same time.
        const auto echo = TlsServer(good, [](SSL* ssl) {
            std::vector<u8> in(70000);
            for (int n; (n = SSL_read(ssl, in.data(), int(in.size()))) > 0;) SSL_write(ssl, in.data(), n);
        });
        Use(echo->port, 1, pins);
        Channel c;
        CHECK("the known key is accepted", open(c, 5) == Result::Ok && c.Encrypted());
        std::vector<u8> out(3 << 20), in(out.size());
        for (size_t i = 0; i < out.size(); ++i) out[i] = u8(i * 7 + (i >> 11));
        std::thread sender([&] {
            for (size_t at = 0; at < out.size(); at += 1 << 16) c.Send(out.data() + at, 1 << 16);
        });
        const bool all = c.Receive(in.data(), in.size(), Clock::now() + 20s);
        sender.join();
        CHECK("3 MB there and back, sending and receiving at once", all && in == out);
        auto start = Clock::now();
        u8 one;
        CHECK("waiting for an answer ends in time", !c.Receive(&one, 1, Clock::now() + 500ms) && Seconds(start) < 1);
        start = Clock::now();
        std::thread closer([&] {
            std::this_thread::sleep_for(200ms);
            c.Interrupt();
        });
        const bool got = c.Receive(&one, 1);
        closer.join();
        CHECK("ending the connection ends the waiting", !got && Seconds(start) < 1);
    }
    { // Signing in, making an account and the check at start-up, with the spare key.
        const auto server = TlsServer(spare, ShadNetServe);
        Use(server->port, 1, pins);
        CHECK("start-up check", ProbeServer("127.0.0.1", plain.port).result == ProbeResult::Ok);
        const auto account = SpartanNet::CreateAccount("127.0.0.1", plain.port, "a", "secret", "c");
        CHECK("making an account", account.answered && account.error == ErrorType::NoError);
        ShadNetClient client;
        client.Start("127.0.0.1", plain.port, "a", "secret");
        client.WaitForConnection();
        for (int i = 0; i < 100 && client.GetUserId() != 5; ++i) std::this_thread::sleep_for(20ms);
        CHECK("signing in", client.GetUserId() == 5);
        const auto start = Clock::now();
        client.Stop();
        CHECK("signing out ends at once", Seconds(start) < 1);
    }
    { // A server in between with a key of its own.
        const auto fake = TlsServer(other, ShadNetServe);
        Use(fake->port, 1, pins);
        g_secrets = 0;
        Channel c;
        CHECK("another key is refused", open(c, 5) == Result::WrongKey && !c.Encrypted());
        CHECK("start-up check says so", ProbeServer("127.0.0.1", plain.port).result == ProbeResult::WrongKey);
        CHECK("no account is made there",
              !SpartanNet::CreateAccount("127.0.0.1", plain.port, "a", "secret", "c").connected);
        ShadNetClient client;
        const auto start = Clock::now();
        client.Start("127.0.0.1", plain.port, "a", "secret");
        CHECK("no sign-in there, and no further tries",
              client.WaitForConnection() == ShadNetState::FailureServerKey && Seconds(start) < 3);
        client.Stop();
        CHECK("it got nothing", g_secrets == 0);
    }
    { // Older encryption, no encryption, no answer at all.
        const auto old = TlsServer(good, ShadNetServe, TLS1_2_VERSION);
        Use(old->port, 1, pins);
        g_secrets = 0;
        Channel c;
        CHECK("TLS 1.2 is refused", open(c, 3) == Result::NoAnswer && g_secrets == 0);
        Listener talker([](SOCKET s, Listener&) {
            const u8 info[19] = {3, 0, 0, 19, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
            send(s, reinterpret_cast<const char*>(info), sizeof info, 0);
            char in[4096];
            while (recv(s, in, sizeof in, 0) > 0) {
            }
        });
        Use(talker.port, 1, pins);
        CHECK("an unencrypted server on that port is refused", open(c, 3) == Result::NoAnswer);
        Listener silent([](SOCKET s, Listener&) {
            char in[4096];
            while (recv(s, in, sizeof in, 0) > 0) {
            }
        });
        Use(silent.port, 1, pins);
        const auto start = Clock::now();
        CHECK("a silent server is given up in time", open(c, 1) == Result::NoAnswer && Seconds(start) < 2);
        std::atomic<bool> cancel{false};
        Channel waiting(&cancel);
        std::thread canceller([&] {
            std::this_thread::sleep_for(200ms);
            cancel = true;
        });
        const auto from = Clock::now();
        const auto ended = open(waiting, 10);
        canceller.join();
        CHECK("closing the game does not wait for it", ended != Result::Ok && Seconds(from) < 1);
        _putenv_s("SPARTAN_ONLINE_SERVER_KEY", "broken");
        CHECK("a key that can't be read refuses every server", open(c, 3) == Result::WrongKey);
    }
    { // The web part.
        for (const Key* key : {&good, &other}) {
            httplib::SSLServer web([key](httplib::tls::ctx_t context) {
                return SSL_CTX_use_certificate(static_cast<SSL_CTX*>(context), key->certificate) == 1 &&
                       SSL_CTX_use_PrivateKey(static_cast<SSL_CTX*>(context), key->key) == 1;
            });
            std::atomic<int> asked{0};
            web.Get("/x", [&](const httplib::Request&, httplib::Response& answer) {
                ++asked;
                answer.set_content("yes", "text/plain");
            });
            const int port = web.bind_to_any_port("127.0.0.1");
            std::thread runner([&] { web.listen_after_bind(); });
            web.wait_until_ready();
            Use(1, u16(port), pins);
            _putenv_s("SPARTAN_ONLINE_SERVER", ("127.0.0.1:" + std::to_string(plain.port)).c_str());
            const std::string url = SpartanNet::SecureWebServer("127.0.0.1:" + std::to_string(plain.port));
            httplib::Client client(url);
            SpartanNet::CheckServerKey(client, url);
            const auto answer = client.Get("/x", {{"Authorization", "Bearer secret"}});
            if (key == &good) CHECK("web request to our server", answer && answer->body == "yes" && asked == 1);
            else CHECK("no web request to another one", !answer && asked == 0);
            httplib::Client unchecked(url);
            CHECK("without our check it is an unknown server", !unchecked.Get("/x"));
            web.stop();
            runner.join();
        }
    }
    CHECK("nothing went to the unencrypted port", plain.connections == 0 && plain.plain_bytes == 0);
    Use(0, 0, "");
    CHECK("a server without a known key stays plain",
          !SpartanNet::SecurityFor("127.0.0.1", plain.port) && SpartanNet::SecureWebServer("127.0.0.1:1").empty());
    Channel c;
    CHECK("and is reached as before", open(c, 3) == Result::Ok && !c.Encrypted());
    std::printf(g_failed ? "FAIL: encrypted connection (%d)\n" : "PASS: encrypted connection\n", g_failed);
    std::fflush(stdout);
    _exit(g_failed ? 1 : 0);
}
