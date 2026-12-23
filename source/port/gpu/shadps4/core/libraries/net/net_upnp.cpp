// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <chrono>
#include <cstring>
#include <upnperrors.h>
#include "common/logging/log.h"
#include "net_upnp.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <net/if.h>
#endif

namespace Libraries::Net {

UPnPClient& UPnPClient::Instance() {
    static UPnPClient instance;
    return instance;
}

UPnPClient::~UPnPClient() {
    if (m_thread.joinable())
        m_thread.join();
    StopMapThread();
    // Leave nothing behind on the router (UPnP leases and PCP lifetimes also run out by themselves).
    if (const u16 port = m_mapped_port.exchange(0); port != 0)
        RemoveMapping(port);
    if (m_upnp)
        FreeUPNPUrls(&m_urls);
}

void UPnPClient::Start() {
    if (!m_p2p_features_enabled.load()) {
        LOG_INFO(Lib_Net, "UPNP: skipped because Matching2 is disabled");
        return;
    }

    bool expected = false;
    if (!m_started.compare_exchange_strong(expected, true))
        return;
    LOG_INFO(Lib_Net, "UPNP: starting discovery thread");
    m_thread = std::thread(&UPnPClient::DiscoverThread, this);
}

void UPnPClient::SetP2PFeaturesEnabled(bool enabled) {
    m_p2p_features_enabled.store(enabled);
}

bool UPnPClient::WaitReady(int timeout_ms) {
    std::unique_lock lock(m_mutex);
    m_cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), [this] { return m_done.load(); });
    return m_available.load();
}

bool UPnPClient::IsAvailable() const {
    return m_available.load();
}

u32 UPnPClient::GetExternalIp() const {
    return m_external_ip_nbo.load();
}

std::string UPnPClient::GetExternalIpString() const {
    return m_available.load() ? std::string(m_external_ip_str) : std::string{};
}

u16 UPnPClient::GetExternalPort() const {
    return m_external_port.load();
}

namespace {
// Asked of the router. Renewed only near the end of what it grants: a Sagemcom router
// gives a NEW outside port on every refresh (2026-12-13/14), and players keep using the one the
// server saw first, so a session should not need a refresh. A crashed game's entry still ends.
constexpr u32 kLeaseSeconds = 4 * 3600;
u32 RenewAfter(u32 granted) {
    return granted > 600 ? granted - 300 : std::max<u32>(60, granted / 2);
}
constexpr u16 kPcpPort = 5351;
} // namespace

bool UPnPClient::LoadIgd(int found) {
    if (found == 1)
        return true;
    if (found != 0) // other non-zero results still filled m_urls
        FreeUPNPUrls(&m_urls);
    m_urls = {};
    m_data = {};
    return false;
}

void UPnPClient::DiscoverThread() {
    namespace PortMap = Core::Net::PortMap;
    // spartanport: a VPN with the best route (Mullvad: metric 1) takes the UPnP search's multicast
    // into its tunnel and the router never hears it. Search through the adapter that reaches the
    // home router; if that finds nothing, ask the router itself; the plain search comes last.
    m_route = PortMap::FindLanRoute();
    if (m_route) {
        LOG_INFO(Lib_Net, "UPNP: home network through '{}' ({}, router {})", m_route->adapter,
                 PortMap::AddressText(m_route->address), PortMap::AddressText(m_route->gateway));
    } else {
        LOG_INFO(Lib_Net, "UPNP: no home-network adapter with a router found");
    }

    char wan_addr[40]{};
    bool found = false;
    int error = 0;
    if (m_route) {
        const std::string local = PortMap::AddressText(m_route->address);
        if (UPNPDev* devlist =
                upnpDiscover(2000, local.c_str(), nullptr, UPNP_LOCAL_PORT_ANY, 0, 2, &error)) {
            found = LoadIgd(UPNP_GetValidIGD(devlist, &m_urls, &m_data, m_lan_addr,
                                             sizeof(m_lan_addr), wan_addr, sizeof(wan_addr)));
            freeUPNPDevlist(devlist);
        }
        if (!found) {
            const std::string location =
                PortMap::SsdpAskGateway(m_route->address, m_route->gateway, 1900, 1500);
            if (!location.empty()) {
                LOG_INFO(Lib_Net, "UPNP: the router answered directly: {}", location);
                found = LoadIgd(UPNP_GetIGDFromUrl(location.c_str(), &m_urls, &m_data, m_lan_addr,
                                                   sizeof(m_lan_addr)));
            }
        }
    }
    if (!found) {
        if (UPNPDev* devlist =
                upnpDiscover(2000, nullptr, nullptr, UPNP_LOCAL_PORT_ANY, 0, 2, &error)) {
            found = LoadIgd(UPNP_GetValidIGD(devlist, &m_urls, &m_data, m_lan_addr,
                                             sizeof(m_lan_addr), wan_addr, sizeof(wan_addr)));
            freeUPNPDevlist(devlist);
        }
    }

    char external_ip[40]{};
    if (found && UPNP_GetExternalIPAddress(m_urls.controlURL, m_data.first.servicetype,
                                           external_ip) == UPNPCOMMAND_SUCCESS) {
        u32 ip_nbo = 0;
        inet_pton(AF_INET, external_ip, &ip_nbo);
        m_external_ip_nbo.store(ip_nbo);
        std::strncpy(m_external_ip_str, external_ip, sizeof(m_external_ip_str) - 1);
        m_upnp = true;
        LOG_INFO(Lib_Net, "UPNP: IGD found - external IP={} lan={} (port mapping available)",
                 external_ip, m_lan_addr);
    } else {
        if (found) {
            LOG_WARNING(Lib_Net, "UPNP: IGD found but failed to get external IP");
            FreeUPNPUrls(&m_urls);
        } else {
            LOG_INFO(Lib_Net, "UPNP: no IGD found (error={})", error);
        }
    }
    // PCP / NAT-PMP need only the router's address; whether it answers shows when mapping.
    m_available = m_upnp || m_route.has_value();
    m_done = true;
    m_cv.notify_all();
}

u32 UPnPClient::AddMapping(u16 port) {
    namespace PortMap = Core::Net::PortMap;
    if (!m_p2p_features_enabled.load() || !m_available.load())
        return 0;

    if (m_route && m_method != Method::Upnp) {
        if (!m_have_nonce) {
            m_nonce = PortMap::NewNonce();
            m_have_nonce = true;
        }
        std::optional<bool> use_pcp;
        if (m_method != Method::None)
            use_pcp = m_method == Method::Pcp;
        const auto mapping =
            PortMap::MapPort(m_route->address, m_route->gateway, kPcpPort, PortMap::Protocol::Udp,
                             port, kLeaseSeconds, m_nonce, 2000, use_pcp,
                             use_pcp ? m_external_port.load() : u16{0});
        const char* how = mapping.pcp ? "PCP" : "NAT-PMP";
        if (mapping.ok) {
            const bool fresh = m_method == Method::None;
            m_method = mapping.pcp ? Method::Pcp : Method::NatPmp;
            const u16 before = m_external_port.exchange(mapping.external_port);
            // A Sagemcom router (MiniUPnPd 2.1) answers a refresh with a NEW outside
            // port (3662 -> 3664, 2026-12-13); RFC 6887 routers keep it. The old one lives until its
            // lifetime ends.
            if (!fresh && before != mapping.external_port) {
                LOG_WARNING(Lib_Net, "UPNP: the router moved the outside port on renewal: {} -> {}",
                            before, mapping.external_port);
            }
            if (mapping.external_address != 0) {
                m_external_ip_nbo.store(mapping.external_address);
                const std::string text = PortMap::AddressText(mapping.external_address);
                std::strncpy(m_external_ip_str, text.c_str(), sizeof(m_external_ip_str) - 1);
            }
            if (fresh) {
                LOG_INFO(Lib_Net, "UPNP: {} mapped UDP port {} (outside {}:{}, {} s)", how, port,
                         PortMap::AddressText(mapping.external_address), mapping.external_port,
                         mapping.lifetime);
            }
            // Players reach us at the port the server sees (its STUN echo), which matches this one
            // only when the router kept the port: say so when it did not.
            if (fresh && mapping.external_port != port) {
                LOG_WARNING(Lib_Net,
                            "UPNP: the router gave outside port {} instead of {} (another entry holds "
                            "it); players may not reach this one",
                            mapping.external_port, port);
            }
            return RenewAfter(mapping.lifetime);
        }
        if (mapping.result < 0) {
            LOG_INFO(Lib_Net, "UPNP: no PCP / NAT-PMP answer from the router");
        } else {
            LOG_INFO(Lib_Net, "UPNP: the router refused {} (result {})", how, mapping.result);
        }
        m_method = Method::None;
    }

    if (!m_upnp)
        return 0;
    const std::string port_str = std::to_string(port);
    const std::string lease = std::to_string(kLeaseSeconds);
    int ret = UPNP_AddPortMapping(m_urls.controlURL, m_data.first.servicetype, port_str.c_str(),
                                  port_str.c_str(), m_lan_addr, "shadPS4", "UDP", nullptr,
                                  lease.c_str());
    if (ret == 725) // OnlyPermanentLeasesSupported: removed on exit as before
        ret = UPNP_AddPortMapping(m_urls.controlURL, m_data.first.servicetype, port_str.c_str(),
                                  port_str.c_str(), m_lan_addr, "shadPS4", "UDP", nullptr, "0");
    // Store the requested port as best-guess even on failure so callers still get a value.
    m_external_port.store(port);
    if (ret != UPNPCOMMAND_SUCCESS) {
        LOG_WARNING(Lib_Net, "UPNP: failed to map port {} ({})", port, strupnperror(ret));
        return 0;
    }
    if (m_method != Method::Upnp)
        LOG_INFO(Lib_Net, "UPNP: mapped UDP port {}", port);
    m_method = Method::Upnp;
    return RenewAfter(kLeaseSeconds);
}

void UPnPClient::StopMapThread() {
    {
        std::scoped_lock lock{m_renew_mutex};
        ++m_generation;
    }
    m_renew_cv.notify_all();
    if (m_map_thread.joinable())
        m_map_thread.join();
}

void UPnPClient::MapPortAsync(u16 port) {
    std::scoped_lock lock{m_map_mutex};
    StopMapThread();
    u64 generation;
    {
        std::scoped_lock renew{m_renew_mutex};
        generation = m_generation;
    }
    m_map_thread = std::thread([this, port, generation] {
        if (!WaitReady(10'000)) {
            LOG_INFO(Lib_Net, "UPNP: no router found, UDP port {} is not forwarded", port);
            return;
        }
        const u16 previous = m_mapped_port.exchange(port);
        if (previous != 0 && previous != port)
            RemoveMapping(previous);
        // Keep the mapping alive while the game runs: routers drop it when its time runs out.
        for (u32 renew = AddMapping(port); renew != 0; renew = AddMapping(port)) {
            std::unique_lock wait{m_renew_mutex};
            if (m_renew_cv.wait_for(wait, std::chrono::seconds(renew),
                                    [&] { return m_generation != generation; }))
                return;
        }
    });
}

void UPnPClient::UnmapPort(u16 port) {
    std::scoped_lock lock{m_map_mutex};
    StopMapThread();
    u16 expected = port;
    if (m_mapped_port.compare_exchange_strong(expected, 0))
        RemoveMapping(port);
}

void UPnPClient::RemoveMapping(u16 port) {
    namespace PortMap = Core::Net::PortMap;
    switch (m_method) {
    case Method::Pcp:
    case Method::NatPmp: {
        const u16 outside = m_external_port.load();
        const auto removed =
            PortMap::MapPort(m_route->address, m_route->gateway, kPcpPort, PortMap::Protocol::Udp,
                             port, 0, m_nonce, 1000, m_method == Method::Pcp, outside);
        LOG_INFO(Lib_Net, "UPNP: removed {} mapping of UDP port {} (outside {}): {}",
                 m_method == Method::Pcp ? "PCP" : "NAT-PMP", port, outside,
                 removed.ok ? "ok" : "the router refused");
        // spartanport: a Sagemcom router (MiniUPnPd 2.1) does not remove PCP entries
        // when asked or when they run out (2026-12-14: UDP 3658-3661 left as "lease 0"), and once
        // enough pile up it accepts no new ones (226 entries, 2026-12-13). The same router does
        // remove them through UPnP, by outside port; an entry already gone answers "no such entry".
        if (m_upnp && outside != 0) {
            const std::string outside_str = std::to_string(outside);
            const int r = UPNP_DeletePortMapping(m_urls.controlURL, m_data.first.servicetype,
                                                 outside_str.c_str(), "UDP", nullptr);
            LOG_INFO(Lib_Net, "UPNP: removed outside UDP port {} through UPnP too: {}", outside,
                     r == UPNPCOMMAND_SUCCESS ? "ok" : strupnperror(r));
        }
        break;
    }
    case Method::Upnp: {
        const std::string port_str = std::to_string(port);
        UPNP_DeletePortMapping(m_urls.controlURL, m_data.first.servicetype, port_str.c_str(), "UDP",
                               nullptr);
        LOG_INFO(Lib_Net, "UPNP: removed UDP port mapping {}", port);
        break;
    }
    case Method::None:
        break;
    }
    m_method = Method::None;
}

} // namespace Libraries::Net
