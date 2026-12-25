// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: the connection to the online server, for signing in, making an account and the check at start-up.
// Encrypted (TLS 1.3) for a server whose key this game knows, and then only with that key: never plain instead, or
// someone in between could make the game fall back to it by blocking the encrypted port. Any other server (one on
// this PC or on a friend's) stays plain, as before. Design: D:/EoH recomp/encrypted-signin-2026-12-24.md.
#pragma once
#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "common/types.h"
#include "shadnet/client_socket.h"

struct ssl_st;
struct ssl_ctx_st;

namespace SpartanNet {

struct ServerSecurity {
    u16 port = 0;                  // the encrypted sign-in port
    u16 web_port = 0;              // the encrypted web port
    std::vector<std::string> keys; // SHA-256 of the server's public key (SPKI, lower-case hex); any one is enough
};
// How to reach host:port encrypted; nothing for a server without a known key. SPARTAN_ONLINE_SERVER_KEY
// ("port:web port:key[,key]") names the keys of another server. If it can't be read, no key fits: never plain.
std::optional<ServerSecurity> SecurityFor(const std::string& host, u16 port);
std::optional<ServerSecurity> ParseSecurity(const std::string& text);

// "https://host:port" for the web part of server ("host[:port]"), or "" when it is a plain one.
std::string SecureWebServer(const std::string& server);
bool IsSecureWebServer(const std::string& url);
// Does the other end of this connection, opened for url (a SecureWebServer), have that server's key?
bool HasServerKey(const std::string& url, ssl_st* connection);

class Channel {
public:
    using Clock = std::chrono::steady_clock;
    enum class Result { Ok, NoAddress, NoAnswer, WrongKey };

    // cancel: every wait ends soon after it becomes true.
    explicit Channel(const std::atomic<bool>* cancel = nullptr) : m_cancel(cancel) {}
    ~Channel() { Close(); }
    Channel(const Channel&) = delete;
    Channel& operator=(const Channel&) = delete;

    Result Connect(const std::string& host, u16 port, Clock::time_point deadline);
    // One thread may receive while others send.
    bool Receive(u8* out, size_t size, Clock::time_point deadline = Clock::time_point::max());
    bool Send(const u8* data, size_t size);
    // From any thread: the connection ends and so does every wait on it.
    void Interrupt();
    // Only when no other thread uses the channel any more.
    void Close();

    bool Encrypted() const { return m_ssl != nullptr; }
    u32 LocalAddress() const { return m_local; } // IPv4, network order
    u32 PeerAddress() const { return m_peer; }

private:
    bool Wait(bool write, Clock::time_point deadline);
    bool ConnectSocket(const std::string& host, u16 port, Clock::time_point deadline, bool& found);
    bool Handshake(const ServerSecurity& security, Clock::time_point deadline);
    int SslStep(int (*step)(ssl_st*, void*, size_t, size_t*), void* data, size_t size, size_t* done);

    const std::atomic<bool>* m_cancel;
    std::atomic<bool> m_interrupted{false};
    std::atomic<ShadSocketHandle> m_socket{SHAD_INVALID_SOCK};
    ssl_ctx_st* m_context = nullptr;
    ssl_st* m_ssl = nullptr;
    std::mutex m_ssl_mutex;  // OpenSSL: one thread at a time; never held while waiting
    std::mutex m_send_mutex; // whole packets
    u32 m_local = 0, m_peer = 0;
};

} // namespace SpartanNet
