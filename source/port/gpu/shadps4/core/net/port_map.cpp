// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: see port_map.h.

#include "core/net/port_map.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <random>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace Core::Net::PortMap {

namespace {

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kNoSocket = INVALID_SOCKET;
void CloseSocket(Socket s) {
    closesocket(s);
}
#else
using Socket = int;
constexpr Socket kNoSocket = -1;
void CloseSocket(Socket s) {
    close(s);
}
#endif

u32 HostOrder(u32 address) {
    return ntohl(address);
}

void Put16(std::vector<u8>& out, size_t at, u16 v) {
    out[at] = u8(v >> 8);
    out[at + 1] = u8(v);
}
void Put32(std::vector<u8>& out, size_t at, u32 v) {
    for (int i = 0; i < 4; ++i)
        out[at + i] = u8(v >> (24 - 8 * i));
}
u16 Get16(std::span<const u8> in, size_t at) {
    return u16(in[at] << 8 | in[at + 1]);
}
u32 Get32(std::span<const u8> in, size_t at) {
    return u32(in[at]) << 24 | u32(in[at + 1]) << 16 | u32(in[at + 2]) << 8 | u32(in[at + 3]);
}
// IPv4-mapped IPv6 (::ffff:a.b.c.d), as PCP carries IPv4 addresses.
void PutMapped(std::vector<u8>& out, size_t at, u32 address) {
    std::memset(&out[at], 0, 10);
    out[at + 10] = 0xff;
    out[at + 11] = 0xff;
    std::memcpy(&out[at + 12], &address, 4);
}

// A UDP socket bound to `local`, so the packet leaves through that adapter and not a VPN's.
Socket OpenBound(u32 local) {
    Socket s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kNoSocket)
        return s;
    sockaddr_in from{};
    from.sin_family = AF_INET;
    from.sin_addr.s_addr = local;
    if (bind(s, reinterpret_cast<sockaddr*>(&from), sizeof(from)) != 0) {
        CloseSocket(s);
        return kNoSocket;
    }
    return s;
}

// Sends `request` to `to`:`port` and waits for a reply from that address that `accept` takes,
// sending again after 250, 500, 1000 ... ms (RFC 6887 section 8.1.1) until `timeout_ms` is used up.
template <typename Accept>
bool Exchange(u32 local, u32 to, u16 port, const std::vector<u8>& request, int timeout_ms,
              Accept&& accept) {
    const Socket s = OpenBound(local);
    if (s == kNoSocket)
        return false;
    sockaddr_in dest{};
    dest.sin_family = AF_INET;
    dest.sin_addr.s_addr = to;
    dest.sin_port = htons(port);
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    int wait_ms = 250;
    bool done = false;
    while (!done && Clock::now() < deadline) {
        sendto(s, reinterpret_cast<const char*>(request.data()), int(request.size()), 0,
               reinterpret_cast<const sockaddr*>(&dest), sizeof(dest));
        const auto resend = std::min(deadline, Clock::now() + std::chrono::milliseconds(wait_ms));
        wait_ms *= 2;
        while (!done) {
            const auto left =
                std::chrono::duration_cast<std::chrono::microseconds>(resend - Clock::now());
            if (left.count() <= 0)
                break;
            fd_set read;
            FD_ZERO(&read);
            FD_SET(s, &read);
            timeval tv{long(left.count() / 1'000'000), long(left.count() % 1'000'000)};
            if (select(int(s) + 1, &read, nullptr, nullptr, &tv) <= 0)
                break;
            u8 buffer[1500];
            sockaddr_in from{};
            socklen_t from_size = sizeof(from);
            const int got = recvfrom(s, reinterpret_cast<char*>(buffer), sizeof(buffer), 0,
                                     reinterpret_cast<sockaddr*>(&from), &from_size);
            if (got <= 0 || from.sin_addr.s_addr != to || from.sin_port != htons(port))
                continue;
            done = accept(std::span<const u8>(buffer, size_t(got)));
        }
    }
    CloseSocket(s);
    return done;
}

bool ContainsNoCase(std::string_view text, std::string_view word) {
    return std::search(text.begin(), text.end(), word.begin(), word.end(), [](char a, char b) {
               return std::tolower(u8(a)) == std::tolower(u8(b));
           }) != text.end();
}

} // namespace

bool IsPrivate(u32 address) {
    const u32 a = HostOrder(address);
    return (a >> 24) == 10 || (a >> 20) == (172u << 4 | 1) || (a >> 16) == (192u << 8 | 168);
}

bool LooksLikeVpn(const AdapterInfo& adapter) {
    if (adapter.if_type == 53 /* propVirtual: Wintun, WireGuard */ || adapter.if_type == 131 /* tunnel */)
        return true;
    // VPN drivers that present themselves as Ethernet (TAP) still name themselves.
    static constexpr std::string_view words[] = {"tap-windows", "tap-", "wintun", "wireguard",
                                                 "openvpn", "vpn", "tunnel", "mullvad",
                                                 "tailscale", "zerotier", "nordlynx", "radmin"};
    for (const auto word : words)
        if (ContainsNoCase(adapter.description, word) || ContainsNoCase(adapter.name, word))
            return true;
    return false;
}

std::optional<LanRoute> ChooseLanRoute(const std::vector<AdapterInfo>& adapters) {
    const AdapterInfo* best = nullptr;
    for (const auto& a : adapters) {
        if (!a.up || a.address == 0 || a.gateway == 0 || !IsPrivate(a.gateway) || LooksLikeVpn(a))
            continue;
        if (!best || a.metric < best->metric)
            best = &a;
    }
    if (!best)
        return std::nullopt;
    return LanRoute{best->name, best->address, best->gateway};
}

std::vector<AdapterInfo> ListAdapters() {
    std::vector<AdapterInfo> list;
#ifdef _WIN32
    ULONG size = 16 * 1024;
    std::vector<u8> buffer;
    ULONG ret = ERROR_BUFFER_OVERFLOW;
    for (int attempt = 0; attempt < 3 && ret == ERROR_BUFFER_OVERFLOW; ++attempt) {
        buffer.resize(size);
        ret = GetAdaptersAddresses(AF_INET,
                                   GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST |
                                       GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                   nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()),
                                   &size);
    }
    if (ret != NO_ERROR)
        return list;
    const auto utf8 = [](const wchar_t* text) {
        std::string out;
        if (!text)
            return out;
        const int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
        if (n > 1) {
            out.resize(size_t(n - 1));
            WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), n, nullptr, nullptr);
        }
        return out;
    };
    for (auto* a = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()); a; a = a->Next) {
        AdapterInfo info;
        info.name = utf8(a->FriendlyName);
        info.description = utf8(a->Description);
        info.if_type = a->IfType;
        info.up = a->OperStatus == IfOperStatusUp;
        info.metric = a->Ipv4Metric;
        for (auto* u = a->FirstUnicastAddress; u && !info.address; u = u->Next)
            if (u->Address.lpSockaddr && u->Address.lpSockaddr->sa_family == AF_INET)
                info.address =
                    reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr)->sin_addr.s_addr;
        for (auto* g = a->FirstGatewayAddress; g && !info.gateway; g = g->Next)
            if (g->Address.lpSockaddr && g->Address.lpSockaddr->sa_family == AF_INET)
                info.gateway =
                    reinterpret_cast<sockaddr_in*>(g->Address.lpSockaddr)->sin_addr.s_addr;
        list.push_back(std::move(info));
    }
#endif
    return list;
}

std::optional<LanRoute> FindLanRoute() {
    return ChooseLanRoute(ListAdapters());
}

std::string AddressText(u32 address) {
    char text[INET_ADDRSTRLEN] = "";
    inet_ntop(AF_INET, &address, text, sizeof(text));
    return text;
}

std::string ParseSsdpLocation(std::string_view reply) {
    size_t line = 0;
    while (line < reply.size()) {
        size_t end = reply.find('\n', line);
        if (end == std::string_view::npos)
            end = reply.size();
        std::string_view text = reply.substr(line, end - line);
        if (text.size() > 9 && ContainsNoCase(text.substr(0, 9), "location:")) {
            text.remove_prefix(9);
            while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
                text.remove_prefix(1);
            while (!text.empty() && (text.back() == '\r' || text.back() == ' '))
                text.remove_suffix(1);
            return std::string(text);
        }
        line = end + 1;
    }
    return {};
}

std::string SsdpAskGateway(u32 local, u32 gateway, u16 port, int timeout_ms) {
    static constexpr std::string_view question =
        "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\n"
        "ST: urn:schemas-upnp-org:device:InternetGatewayDevice:1\r\n\r\n";
    const std::vector<u8> request(question.begin(), question.end());
    std::string location;
    Exchange(local, gateway, port, request, timeout_ms, [&](std::span<const u8> reply) {
        location = ParseSsdpLocation(
            std::string_view(reinterpret_cast<const char*>(reply.data()), reply.size()));
        return !location.empty();
    });
    return location;
}

Nonce NewNonce() {
    std::random_device random;
    Nonce nonce{};
    for (auto& b : nonce)
        b = u8(random());
    return nonce;
}

std::vector<u8> PcpMapRequest(u32 client, const Nonce& nonce, Protocol protocol, u16 internal_port,
                              u16 suggested_external_port, u32 lifetime) {
    std::vector<u8> out(60, 0);
    out[0] = 2; // version
    out[1] = 1; // MAP, request
    Put32(out, 4, lifetime);
    PutMapped(out, 8, client);
    std::memcpy(&out[24], nonce.data(), nonce.size());
    out[36] = u8(protocol);
    Put16(out, 40, internal_port);
    Put16(out, 42, suggested_external_port);
    PutMapped(out, 44, 0); // ::ffff:0.0.0.0, any IPv4 address
    return out;
}

bool ParsePcpMapResponse(std::span<const u8> reply, const Nonce& nonce, Mapping& out) {
    if (reply.size() < 60 || reply[0] != 2 || reply[1] != 0x81)
        return false;
    if (std::memcmp(&reply[24], nonce.data(), nonce.size()) != 0)
        return false;
    out.pcp = true;
    out.result = reply[3];
    out.lifetime = Get32(reply, 4);
    out.external_port = Get16(reply, 42);
    std::memcpy(&out.external_address, &reply[56], 4);
    out.ok = out.result == 0;
    return true;
}

std::vector<u8> NatPmpMapRequest(Protocol protocol, u16 internal_port, u16 suggested_external_port,
                                 u32 lifetime) {
    std::vector<u8> out(12, 0);
    out[1] = protocol == Protocol::Udp ? 1 : 2;
    Put16(out, 4, internal_port);
    Put16(out, 6, suggested_external_port);
    Put32(out, 8, lifetime);
    return out;
}

bool ParseNatPmpMapResponse(std::span<const u8> reply, Protocol protocol, u16 internal_port,
                            Mapping& out) {
    const u8 opcode = protocol == Protocol::Udp ? 129 : 130;
    if (reply.size() < 16 || reply[0] != 0 || reply[1] != opcode || Get16(reply, 8) != internal_port)
        return false;
    out.pcp = false;
    out.result = Get16(reply, 2);
    out.external_port = Get16(reply, 10);
    out.lifetime = Get32(reply, 12);
    out.ok = out.result == 0;
    return true;
}

bool ParseNatPmpAddressResponse(std::span<const u8> reply, u32& external_address) {
    if (reply.size() < 12 || reply[0] != 0 || reply[1] != 128 || Get16(reply, 2) != 0)
        return false;
    std::memcpy(&external_address, &reply[8], 4);
    return true;
}

Mapping MapPort(u32 local, u32 gateway, u16 server_port, Protocol protocol, u16 internal_port,
                u32 lifetime, const Nonce& nonce, int timeout_ms, std::optional<bool> use_pcp,
                u16 external_port) {
    Mapping mapping;
    const u16 outside = external_port ? external_port : internal_port;
    bool natpmp = use_pcp.has_value() && !*use_pcp;
    if (!natpmp) {
        const auto request =
            PcpMapRequest(local, nonce, protocol, internal_port, outside, lifetime);
        Exchange(local, gateway, server_port, request, timeout_ms, [&](std::span<const u8> reply) {
            if (ParsePcpMapResponse(reply, nonce, mapping))
                return true;
            // A NAT-PMP router answers any version-2 packet in version 0 ("unsupported version").
            if (!reply.empty() && reply[0] == 0) {
                natpmp = true;
                return true;
            }
            return false;
        });
        if (!natpmp)
            return mapping;
    }
    const auto request = NatPmpMapRequest(protocol, internal_port, outside, lifetime);
    Exchange(local, gateway, server_port, request, timeout_ms, [&](std::span<const u8> reply) {
        return ParseNatPmpMapResponse(reply, protocol, internal_port, mapping);
    });
    if (mapping.ok && lifetime != 0) {
        const std::vector<u8> ask{0, 0};
        Exchange(local, gateway, server_port, ask, timeout_ms, [&](std::span<const u8> reply) {
            return ParseNatPmpAddressResponse(reply, mapping.external_address);
        });
    }
    return mapping;
}

} // namespace Core::Net::PortMap
