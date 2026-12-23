// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: finding the home router past VPN adapters, and asking it to forward a port with PCP
// (RFC 6887) or NAT-PMP (RFC 6886). Research and measurements: D:\EoH recomp\
// online-vpn-router-research-2026-12-13.md. A VPN with the best route (Mullvad: metric 1) takes the
// UPnP search's multicast into its tunnel, so the router never hears it; PCP and NAT-PMP go by
// unicast to the router's own address, and the SSDP question can too. No logging here: callers log.
#pragma once

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include "common/types.h"

namespace Core::Net::PortMap {

// IPv4 addresses are in network byte order throughout.
struct AdapterInfo {
    std::string name;        // friendly name, for the log
    std::string description; // driver description ("Mullvad Tunnel", "Realtek PCIe 2.5GbE ...")
    u32 if_type = 0;         // IANA ifType: 6 Ethernet, 71 Wi-Fi, 53 virtual, 131 tunnel
    bool up = false;
    u32 address = 0;
    u32 gateway = 0;
    u32 metric = 0;
};

struct LanRoute {
    std::string adapter;
    u32 address = 0; // this PC on the home network
    u32 gateway = 0; // the home router
};

// 10/8, 172.16/12, 192.168/16 (not 100.64/10, which VPNs such as Tailscale use).
bool IsPrivate(u32 address);
// Tunnels and virtual adapters, or a VPN by its description.
bool LooksLikeVpn(const AdapterInfo& adapter);
// The adapter that reaches the home router: up, with an IPv4 address and a private IPv4 gateway,
// not a VPN; the lowest metric wins.
std::optional<LanRoute> ChooseLanRoute(const std::vector<AdapterInfo>& adapters);
// This PC's adapters (Windows: GetAdaptersAddresses).
std::vector<AdapterInfo> ListAdapters();
std::optional<LanRoute> FindLanRoute();

std::string AddressText(u32 address);

// SSDP M-SEARCH for an Internet Gateway Device, sent by unicast to `gateway`:`port` from `local`.
// Returns the reply's LOCATION URL, or "" when nothing answered in time.
std::string SsdpAskGateway(u32 local, u32 gateway, u16 port, int timeout_ms);
std::string ParseSsdpLocation(std::string_view reply);

enum class Protocol : u8 { Tcp = 6, Udp = 17 };

struct Mapping {
    bool ok = false;
    bool pcp = false;          // true: PCP; false: NAT-PMP
    int result = -1;           // the router's result code (0 success), -1 no answer
    u16 external_port = 0;
    u32 external_address = 0;  // PCP gives it with the mapping; NAT-PMP asks for it separately
    u32 lifetime = 0;          // seconds the router granted
};

using Nonce = std::array<u8, 12>;
Nonce NewNonce();

// Wire formats (exposed for the tests).
std::vector<u8> PcpMapRequest(u32 client, const Nonce& nonce, Protocol protocol, u16 internal_port,
                              u16 suggested_external_port, u32 lifetime);
bool ParsePcpMapResponse(std::span<const u8> reply, const Nonce& nonce, Mapping& out);
std::vector<u8> NatPmpMapRequest(Protocol protocol, u16 internal_port, u16 suggested_external_port,
                                 u32 lifetime);
bool ParseNatPmpMapResponse(std::span<const u8> reply, Protocol protocol, u16 internal_port,
                            Mapping& out);
bool ParseNatPmpAddressResponse(std::span<const u8> reply, u32& external_address);

// Asks the router (`gateway`:`server_port`, 5351 on real routers) with PCP, and with NAT-PMP when
// the router answers PCP in NAT-PMP's version 0. lifetime 0 removes the mapping (same nonce).
// `use_pcp` reuses what an earlier call learned (Mapping::pcp), so refreshes skip the version step.
// `external_port`: the outside port to ask for, 0 = the internal one. Refreshes and removals must
// name the port the router gave (a MiniUPnPd router answered a removal naming another port with
// NO_RESOURCES, 2026-12-13).
Mapping MapPort(u32 local, u32 gateway, u16 server_port, Protocol protocol, u16 internal_port,
                u32 lifetime, const Nonce& nonce, int timeout_ms, std::optional<bool> use_pcp = {},
                u16 external_port = 0);

} // namespace Core::Net::PortMap
