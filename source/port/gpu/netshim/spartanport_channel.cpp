// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: see spartanport_channel.h.
#include "spartanport_channel.h"

#include <algorithm>
#include <cstdlib>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include "common/logging/log.h"
#include "spartanport_server_keys.h"

namespace SpartanNet {
namespace {

using Clock = Channel::Clock;
constexpr auto kSendTime = std::chrono::seconds(30); // a server that takes nothing for this long is gone

bool WouldBlock() {
#ifdef _WIN32
    return WSAGetLastError() == WSAEWOULDBLOCK;
#else
    return errno == EWOULDBLOCK || errno == EAGAIN || errno == EINPROGRESS || errno == EINTR;
#endif
}

void StartSockets() {
#ifdef _WIN32
    static const int started = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data);
    }();
    (void)started;
#endif
}

bool ParsePort(const std::string& text, u16& port) {
    if (text.empty() || text.size() > 5 || text.find_first_not_of("0123456789") != std::string::npos) return false;
    const int value = std::stoi(text);
    port = u16(value);
    return value > 0 && value <= 0xffff;
}

std::string KeyOf(X509* certificate) {
    unsigned char* der = nullptr;
    const int size = certificate ? i2d_X509_PUBKEY(X509_get_X509_PUBKEY(certificate), &der) : 0;
    if (size <= 0) return {};
    unsigned char hash[EVP_MAX_MD_SIZE];
    unsigned int hash_size = 0;
    const bool hashed = EVP_Digest(der, size_t(size), hash, &hash_size, EVP_sha256(), nullptr) == 1;
    OPENSSL_free(der);
    std::string hex;
    for (unsigned int i = 0; hashed && i < hash_size; ++i) {
        hex += "0123456789abcdef"[hash[i] >> 4];
        hex += "0123456789abcdef"[hash[i] & 15];
    }
    return hex;
}

bool Known(const ServerSecurity& security, X509* certificate) {
    const std::string key = KeyOf(certificate);
    return !key.empty() && std::find(security.keys.begin(), security.keys.end(), key) != security.keys.end();
}

// During the handshake, instead of OpenSSL's check: no company vouches for our server, its key does. Dates and
// names in the certificate don't matter then. OpenSSL itself checks next that the server really holds the key.
int CheckKey(X509_STORE_CTX* store, void* security) {
    const bool known = Known(*static_cast<const ServerSecurity*>(security), X509_STORE_CTX_get0_cert(store));
    X509_STORE_CTX_set_error(store, known ? X509_V_OK : X509_V_ERR_APPLICATION_VERIFICATION);
    return known ? 1 : 0;
}

void SplitHost(const std::string& server, std::string& host, u16& port) {
    const auto colon = server.rfind(':');
    host = server.substr(0, colon);
    port = 31313;
    if (colon != std::string::npos) ParsePort(server.substr(colon + 1), port);
}

const char* KeyFromEnvironment() {
    const char* text = std::getenv("SPARTAN_ONLINE_SERVER_KEY");
    return text && *text ? text : nullptr;
}

} // namespace

std::optional<ServerSecurity> ParseSecurity(const std::string& text) {
    ServerSecurity security;
    const auto first = text.find(':'), second = first == std::string::npos ? first : text.find(':', first + 1);
    if (second == std::string::npos || !ParsePort(text.substr(0, first), security.port) ||
        !ParsePort(text.substr(first + 1, second - first - 1), security.web_port))
        return {};
    for (size_t at = second + 1; at <= text.size();) {
        const auto end = std::min(text.find(',', at), text.size());
        const std::string key = text.substr(at, end - at);
        if (key.size() != 64 || key.find_first_not_of("0123456789abcdef") != std::string::npos) return {};
        security.keys.push_back(key);
        at = end + 1;
    }
    return security;
}

std::optional<ServerSecurity> SecurityFor(const std::string& host, u16 port) {
    const char* text = nullptr;
    for (const auto& server : kKnownServers)
        if (*server.host && host == server.host && port == server.plain_port) text = server.security;
    if (!text) text = KeyFromEnvironment();
    if (!text) return {};
    if (auto security = ParseSecurity(text)) return security;
    LOG_ERROR(ShadNet, "The key of the server can't be read; not connecting without it");
    return ServerSecurity{};
}

std::string SecureWebServer(const std::string& server) {
    std::string host;
    u16 port = 0;
    SplitHost(server, host, port);
    const auto security = SecurityFor(host, port);
    return security ? "https://" + host + ":" + std::to_string(security->web_port) : "";
}

namespace {
// The security behind a SecureWebServer address, which names the web port instead of the sign-in port.
std::optional<ServerSecurity> SecurityForWeb(const std::string& url) {
    const auto matches = [&](const std::string& host, const char* text) -> std::optional<ServerSecurity> {
        auto security = ParseSecurity(text);
        if (security && url == "https://" + host + ":" + std::to_string(security->web_port)) return security;
        return {};
    };
    for (const auto& server : kKnownServers)
        if (*server.host)
            if (auto security = matches(server.host, server.security)) return security;
    if (const char* text = KeyFromEnvironment()) {
        const char* server = std::getenv("SPARTAN_ONLINE_SERVER");
        std::string host;
        u16 port = 0;
        SplitHost(server && *server ? server : "127.0.0.1", host, port);
        return matches(host, text);
    }
    return {};
}
} // namespace

bool IsSecureWebServer(const std::string& url) { return SecurityForWeb(url).has_value(); }

bool HasServerKey(const std::string& url, ssl_st* connection) {
    const auto security = SecurityForWeb(url);
    X509* certificate = SSL_get1_peer_certificate(connection);
    const bool known = security && Known(*security, certificate);
    X509_free(certificate);
    return known;
}

bool Channel::Wait(bool write, Clock::time_point deadline) {
    using namespace std::chrono;
    for (;;) {
        const ShadSocketHandle s = m_socket;
        const auto left = duration_cast<microseconds>(deadline - Clock::now()).count();
        if (m_interrupted || (m_cancel && *m_cancel) || s == SHAD_INVALID_SOCK || left <= 0) return false;
        const auto slice = std::min<long long>(left, 250000); // so m_cancel is seen
        timeval tv{};
        tv.tv_usec = static_cast<decltype(tv.tv_usec)>(slice);
        fd_set set, failed; // Windows reports a refused connection in the third set only
        FD_ZERO(&set);
        FD_ZERO(&failed);
        FD_SET(s, &set);
        FD_SET(s, &failed);
        const int ready = select(int(s) + 1, write ? nullptr : &set, write ? &set : nullptr, &failed, &tv);
        if (ready < 0) return false;
        if (ready > 0) return FD_ISSET(s, &set) != 0;
    }
}

bool Channel::ConnectSocket(const std::string& host, u16 port, Clock::time_point deadline, bool& found) {
    addrinfo hints{}, *list = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    found = getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &list) == 0 && list;
    if (!found) return false;
    const ShadSocketHandle s = socket(list->ai_family, SOCK_STREAM, IPPROTO_TCP);
    bool connected = false;
    if (s != SHAD_INVALID_SOCK) {
        m_socket = s;
#ifdef _WIN32
        u_long nonblocking = 1;
        ioctlsocket(s, FIONBIO, &nonblocking);
#else
        fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
        connected = ::connect(s, list->ai_addr, int(list->ai_addrlen)) == 0;
        if (!connected && WouldBlock() && Wait(true, deadline)) {
            int error = 0;
            socklen_t size = sizeof(error);
            connected = getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size) == 0 && !error;
        }
    }
    freeaddrinfo(list);
    if (!connected) return false;
    sockaddr_in address{};
    socklen_t size = sizeof(address);
    if (getsockname(s, reinterpret_cast<sockaddr*>(&address), &size) == 0) m_local = address.sin_addr.s_addr;
    size = sizeof(address);
    if (getpeername(s, reinterpret_cast<sockaddr*>(&address), &size) == 0) m_peer = address.sin_addr.s_addr;
    return true;
}

bool Channel::Handshake(const ServerSecurity& security, Clock::time_point deadline) {
    m_context = SSL_CTX_new(TLS_client_method());
    if (!m_context) return false;
    SSL_CTX_set_min_proto_version(m_context, TLS1_3_VERSION);
    SSL_CTX_set_mode(m_context, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
    SSL_CTX_set_verify(m_context, SSL_VERIFY_PEER, nullptr);
    SSL_CTX_set_cert_verify_callback(m_context, CheckKey, const_cast<ServerSecurity*>(&security));
    m_ssl = SSL_new(m_context);
    if (!m_ssl || SSL_set_fd(m_ssl, int(m_socket.load())) != 1) return false;
    for (;;) {
        ERR_clear_error();
        const int result = SSL_connect(m_ssl);
        if (result == 1) {
            SSL_CTX_set_cert_verify_callback(m_context, nullptr, nullptr); // security ends with this function
            return true;
        }
        const int error = SSL_get_error(m_ssl, result);
        if ((error != SSL_ERROR_WANT_READ && error != SSL_ERROR_WANT_WRITE) ||
            !Wait(error == SSL_ERROR_WANT_WRITE, deadline))
            return false;
    }
}

Channel::Result Channel::Connect(const std::string& host, u16 port, Clock::time_point deadline) {
    Close();
    StartSockets();
    m_interrupted = false;
    const auto security = SecurityFor(host, port);
    if (security && security->keys.empty()) return Result::WrongKey;
    bool found = false;
    if (!ConnectSocket(host, security ? security->port : port, deadline, found)) {
        Close();
        return found ? Result::NoAnswer : Result::NoAddress;
    }
    if (security && !Handshake(*security, deadline)) {
        const bool wrong = m_ssl && SSL_get_verify_result(m_ssl) == X509_V_ERR_APPLICATION_VERIFICATION;
        Close();
        if (wrong) LOG_ERROR(ShadNet, "{}:{} does not have our server's key; not signing in", host, security->port);
        else LOG_WARNING(ShadNet, "no encrypted connection to {}:{}", host, security->port);
        return wrong ? Result::WrongKey : Result::NoAnswer;
    }
    return Result::Ok;
}

// 1: some bytes moved; 0: the connection is over; -1: wait to read, -2: wait to write.
int Channel::SslStep(int (*step)(ssl_st*, void*, size_t, size_t*), void* data, size_t size, size_t* done) {
    std::lock_guard lock(m_ssl_mutex);
    ERR_clear_error();
    const int result = step(m_ssl, data, size, done);
    if (result == 1) return 1;
    const int error = SSL_get_error(m_ssl, result);
    return error == SSL_ERROR_WANT_READ ? -1 : error == SSL_ERROR_WANT_WRITE ? -2 : 0;
}

bool Channel::Receive(u8* out, size_t size, Clock::time_point deadline) {
    while (size > 0) {
        if (m_interrupted || (m_cancel && *m_cancel)) return false;
        size_t got = 0;
        int state;
        if (m_ssl) {
            state = SslStep([](ssl_st* s, void* d, size_t n, size_t* r) { return SSL_read_ex(s, d, n, r); }, out, size,
                            &got);
        } else {
            const int n = int(recv(m_socket, reinterpret_cast<char*>(out), int(std::min<size_t>(size, 1 << 20)), 0));
            state = n > 0 ? 1 : n < 0 && WouldBlock() ? -1 : 0;
            got = n > 0 ? size_t(n) : 0;
        }
        if (state == 0 || (state < 0 && !Wait(state == -2, deadline))) return false;
        out += got;
        size -= got;
    }
    return true;
}

bool Channel::Send(const u8* data, size_t size) {
    std::lock_guard whole(m_send_mutex);
    const auto deadline = Clock::now() + kSendTime;
    while (size > 0) {
        if (m_interrupted) return false;
        size_t sent = 0;
        int state;
        if (m_ssl) {
            state = SslStep([](ssl_st* s, void* d, size_t n, size_t* w) { return SSL_write_ex(s, d, n, w); },
                            const_cast<u8*>(data), size, &sent);
        } else {
            const int n = int(send(m_socket, reinterpret_cast<const char*>(data), int(std::min<size_t>(size, 1 << 20)), 0));
            state = n > 0 ? 1 : n < 0 && WouldBlock() ? -2 : 0;
            sent = n > 0 ? size_t(n) : 0;
        }
        if (state == 0 || (state < 0 && !Wait(state == -2, deadline))) return false;
        data += sent;
        size -= sent;
    }
    return true;
}

void Channel::Interrupt() {
    m_interrupted = true;
    const ShadSocketHandle s = m_socket;
#ifdef _WIN32
    if (s != SHAD_INVALID_SOCK) shutdown(s, SD_BOTH);
#else
    if (s != SHAD_INVALID_SOCK) shutdown(s, SHUT_RDWR);
#endif
}

void Channel::Close() {
    SSL_free(m_ssl);
    SSL_CTX_free(m_context);
    m_ssl = nullptr;
    m_context = nullptr;
    const ShadSocketHandle s = m_socket.exchange(SHAD_INVALID_SOCK);
    if (s != SHAD_INVALID_SOCK) SHAD_CLOSE(s);
}

} // namespace SpartanNet
