// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: core/net/port_map.cpp against fake routers on 127.0.0.1 (PCP, NAT-PMP, silent, SSDP)
// and the owner's real adapter list (2026-12-13: Mullvad and Tailscale tunnels up, Ethernet behind).
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <thread>
#include <vector>
#include <winsock2.h>
#include <ws2tcpip.h>
#include "core/net/port_map.h"

namespace PM = Core::Net::PortMap;

static int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);                                    \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

static u32 Ip(const char* text) {
    u32 a = 0;
    inet_pton(AF_INET, text, &a);
    return a;
}

// A UDP "router" on 127.0.0.1: `answer` gets each packet and returns the reply (empty: none).
struct FakeRouter {
    SOCKET s = INVALID_SOCKET;
    u16 port = 0;
    std::atomic<bool> stop{false};
    std::thread thread;
    std::vector<std::vector<u8>> received;
    explicit FakeRouter(std::function<std::vector<u8>(const std::vector<u8>&, int)> answer) {
        s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = Ip("127.0.0.1");
        bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a));
        int size = sizeof(a);
        getsockname(s, reinterpret_cast<sockaddr*>(&a), &size);
        port = ntohs(a.sin_port);
        DWORD timeout = 50;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        thread = std::thread([this, answer] {
            while (!stop) {
                u8 buffer[1500];
                sockaddr_in from{};
                int from_size = sizeof(from);
                const int got = recvfrom(s, reinterpret_cast<char*>(buffer), sizeof(buffer), 0,
                                         reinterpret_cast<sockaddr*>(&from), &from_size);
                if (got <= 0)
                    continue;
                received.emplace_back(buffer, buffer + got);
                const auto reply = answer(received.back(), int(received.size()));
                if (!reply.empty())
                    sendto(s, reinterpret_cast<const char*>(reply.data()), int(reply.size()), 0,
                           reinterpret_cast<sockaddr*>(&from), from_size);
            }
        });
    }
    ~FakeRouter() {
        stop = true;
        thread.join();
        closesocket(s);
    }
};

static void TestRoute() {
    CHECK(PM::IsPrivate(Ip("192.168.1.1")));
    CHECK(PM::IsPrivate(Ip("10.64.0.1")));
    CHECK(PM::IsPrivate(Ip("172.31.255.1")));
    CHECK(!PM::IsPrivate(Ip("172.32.0.1")));
    CHECK(!PM::IsPrivate(Ip("100.64.0.37"))); // Tailscale's range is not a home network
    CHECK(!PM::IsPrivate(Ip("203.0.113.16")));
    // The owner's PC: Mullvad has the best metric and a private gateway, but is a tunnel.
    std::vector<PM::AdapterInfo> owner = {
        {"Wi-Fi", "Realtek 8922AE WiFi 7 PCI-E NIC", 71, false, 0, 0, 30},
        {"Mullvad", "Mullvad Tunnel", 53, true, Ip("10.157.42.255"), Ip("10.64.0.1"), 1},
        {"Tailscale", "Tailscale Tunnel", 53, true, Ip("100.64.0.37"), 0, 5},
        {"Ethernet", "Realtek PCIe 2.5GbE Family Controller", 6, true, Ip("192.168.1.26"),
         Ip("192.168.1.1"), 25},
    };
    auto route = PM::ChooseLanRoute(owner);
    CHECK(route && route->adapter == "Ethernet" && route->address == Ip("192.168.1.26") &&
          route->gateway == Ip("192.168.1.1"));
    // An OpenVPN TAP adapter looks like Ethernet but names itself; Hyper-V's switch is a real LAN.
    owner.push_back({"Ethernet 3", "TAP-Windows Adapter V9", 6, true, Ip("10.8.0.6"), Ip("10.8.0.1"), 5});
    route = PM::ChooseLanRoute(owner);
    CHECK(route && route->adapter == "Ethernet");
    owner.push_back({"vEthernet (External)", "Hyper-V Virtual Ethernet Adapter", 6, true,
                     Ip("192.168.1.30"), Ip("192.168.1.1"), 15});
    route = PM::ChooseLanRoute(owner);
    CHECK(route && route->adapter == "vEthernet (External)");
    CHECK(!PM::ChooseLanRoute({owner[1], owner[2]})); // only VPNs: no home router
    std::printf("PASS: port mapping finds the home router past VPN adapters\n");
}

static void TestSsdp() {
    const char* reply = "HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=120\r\n"
                        "ST: urn:schemas-upnp-org:device:InternetGatewayDevice:1\r\n"
                        "USN: uuid:x::urn:schemas-upnp-org:device:InternetGatewayDevice:1\r\n"
                        "EXT:\r\nSERVER: Debian/bullseye/sid UPnP/1.1 MiniUPnPd/2.1\r\n"
                        "location:  http://192.168.1.1:32993/rootDesc.xml\r\n\r\n";
    CHECK(PM::ParseSsdpLocation(reply) == "http://192.168.1.1:32993/rootDesc.xml");
    CHECK(PM::ParseSsdpLocation("HTTP/1.1 200 OK\r\n\r\n").empty());
    FakeRouter ssdp([&](const std::vector<u8>& in, int) {
        const std::string text(in.begin(), in.end());
        if (text.rfind("M-SEARCH", 0) != 0 || text.find("InternetGatewayDevice") == std::string::npos)
            return std::vector<u8>{};
        return std::vector<u8>(reply, reply + std::strlen(reply));
    });
    CHECK(PM::SsdpAskGateway(Ip("127.0.0.1"), Ip("127.0.0.1"), ssdp.port, 1500) ==
          "http://192.168.1.1:32993/rootDesc.xml");
    std::printf("PASS: port mapping asks the router directly (SSDP by unicast)\n");
}

static void TestPcp() {
    const auto nonce = PM::NewNonce();
    const auto request = PM::PcpMapRequest(Ip("192.168.1.26"), nonce, PM::Protocol::Udp, 3658, 3658, 3600);
    CHECK(request.size() == 60 && request[0] == 2 && request[1] == 1);
    CHECK(request[4] == 0 && request[5] == 0 && request[6] == 0x0e && request[7] == 0x10); // 3600
    CHECK(request[18] == 0xff && request[19] == 0xff && request[20] == 192 && request[23] == 26);
    CHECK(std::memcmp(&request[24], nonce.data(), 12) == 0 && request[36] == 17);
    CHECK(request[40] == 0x0e && request[41] == 0x4a && request[42] == 0x0e && request[43] == 0x4a);

    // Drops the first packet (the client must send again), then grants outside port 40000.
    u32 last_lifetime = 99;
    FakeRouter pcp([&](const std::vector<u8>& in, int count) {
        if (count == 1 || in.size() != 60 || in[0] != 2)
            return std::vector<u8>{};
        std::vector<u8> out(in);
        out[1] = 0x81;
        out[3] = 0; // success
        last_lifetime = u32(in[4]) << 24 | u32(in[5]) << 16 | u32(in[6]) << 8 | in[7];
        const u32 granted = last_lifetime ? 1800 : 0;
        out[4] = u8(granted >> 24); out[5] = u8(granted >> 16); out[6] = u8(granted >> 8); out[7] = u8(granted);
        out[42] = 40000 >> 8;
        out[43] = 40000 & 0xff;
        const u32 outside = Ip("203.0.113.16");
        std::memset(&out[44], 0, 10);
        out[54] = out[55] = 0xff;
        std::memcpy(&out[56], &outside, 4);
        return out;
    });
    auto m = PM::MapPort(Ip("127.0.0.1"), Ip("127.0.0.1"), pcp.port, PM::Protocol::Udp, 3658, 3600, nonce, 2000);
    CHECK(m.ok && m.pcp && m.result == 0 && m.external_port == 40000 && m.lifetime == 1800 &&
          m.external_address == Ip("203.0.113.16"));
    CHECK(pcp.received.size() >= 2 && last_lifetime == 3600);
    // A reply with someone else's nonce is not ours.
    PM::Mapping other;
    auto wrong = pcp.received.back();
    wrong[1] = 0x81;
    wrong[24] ^= 1;
    CHECK(!PM::ParsePcpMapResponse(wrong, nonce, other));
    // Removal: lifetime 0, same nonce, PCP known.
    m = PM::MapPort(Ip("127.0.0.1"), Ip("127.0.0.1"), pcp.port, PM::Protocol::Udp, 3658, 0, nonce, 2000, true);
    CHECK(m.ok && last_lifetime == 0 && std::memcmp(&pcp.received.back()[24], nonce.data(), 12) == 0);
    std::printf("PASS: port mapping with PCP (resend, outside port and address, removal)\n");
}

static void TestNatPmp() {
    u32 lifetime_seen = 99;
    FakeRouter natpmp([&](const std::vector<u8>& in, int) {
        std::vector<u8> out;
        if (!in.empty() && in[0] == 2) { // PCP: "unsupported version" in NAT-PMP's version 0
            out = {0, u8(128 + in[1]), 0, 1, 0, 0, 0, 0};
        } else if (in.size() == 2 && in[0] == 0 && in[1] == 0) { // external address
            const u32 outside = Ip("203.0.113.16");
            out = {0, 128, 0, 0, 0, 0, 0, 5, 0, 0, 0, 0};
            std::memcpy(&out[8], &outside, 4);
        } else if (in.size() == 12 && in[0] == 0 && in[1] == 1) { // UDP map
            lifetime_seen = u32(in[8]) << 24 | u32(in[9]) << 16 | u32(in[10]) << 8 | in[11];
            out = {0, 129, 0, 0, 0, 0, 0, 5, in[4], in[5], in[6], in[7], in[8], in[9], in[10], in[11]};
        }
        return out;
    });
    const auto nonce = PM::NewNonce();
    auto m = PM::MapPort(Ip("127.0.0.1"), Ip("127.0.0.1"), natpmp.port, PM::Protocol::Udp, 3658, 3600, nonce, 2000);
    CHECK(m.ok && !m.pcp && m.external_port == 3658 && m.lifetime == 3600 &&
          m.external_address == Ip("203.0.113.16") && lifetime_seen == 3600);
    m = PM::MapPort(Ip("127.0.0.1"), Ip("127.0.0.1"), natpmp.port, PM::Protocol::Udp, 3658, 0, nonce, 2000, false);
    CHECK(m.ok && lifetime_seen == 0);
    std::printf("PASS: port mapping falls back to NAT-PMP\n");
}

static void TestSilent() {
    FakeRouter silent([](const std::vector<u8>&, int) { return std::vector<u8>{}; });
    const auto start = std::chrono::steady_clock::now();
    const auto m = PM::MapPort(Ip("127.0.0.1"), Ip("127.0.0.1"), silent.port, PM::Protocol::Udp, 3658, 3600, PM::NewNonce(), 800);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    CHECK(!m.ok && m.result == -1 && ms >= 700 && ms < 1500);
    CHECK(silent.received.size() >= 2); // sent again while waiting
    std::printf("PASS: port mapping gives up on a silent router in time\n");
}

int main() {
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
    TestRoute();
    TestSsdp();
    TestPcp();
    TestNatPmp();
    TestSilent();
    if (failures)
        std::printf("FAIL: port mapping (%d checks)\n", failures);
    return failures ? 1 : 0;
}
