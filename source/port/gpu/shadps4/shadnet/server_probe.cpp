// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>
#include <string>
#include <vector>
#include "common/logging/log.h"
#include "shadnet/client.h" // socket platform typedefs + protocol constants
#include "shadnet/server_probe.h"
#include "spartanport_channel.h"

namespace ShadNet {

static u32 ProbeGetLE32(const u8* p) {
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) | (static_cast<u32>(p[2]) << 16) |
           (static_cast<u32>(p[3]) << 24);
}

ProbeInfo ProbeServer(const std::string& host, u16 port, u32 timeout_ms) {
    ProbeInfo info{};

    if (host.empty()) {
        LOG_WARNING(ShadNet, "probe skipped: empty shadNet host");
        return info; // Unreachable
    }

    using Channel = SpartanNet::Channel; // spartanport: plain or encrypted
    Channel channel;
    const auto within = std::chrono::milliseconds(timeout_ms);
    const Channel::Result opened = channel.Connect(host, port, Channel::Clock::now() + within);
    if (opened != Channel::Result::Ok) {
        LOG_WARNING(ShadNet, "probe: server {}:{} is unreachable (timeout {} ms)", host, port, timeout_ms);
        if (opened == Channel::Result::WrongKey)
            info.result = ProbeResult::WrongKey;
        return info;
    }
    const auto deadline = Channel::Clock::now() + within;

    info.result = ProbeResult::ProtocolError;

    u8 hdr[SHAD_HEADER_SIZE];
    if (!channel.Receive(hdr, SHAD_HEADER_SIZE, deadline)) {
        LOG_WARNING(ShadNet, "probe: {}:{} reachable but no ServerInfo header received", host,
                    port);
        return info;
    }
    if (static_cast<PacketType>(hdr[0]) != PacketType::ServerInfo) {
        LOG_WARNING(ShadNet, "probe: {}:{} sent packet type {:02x} instead of ServerInfo", host,
                    port, hdr[0]);
        return info;
    }

    const u32 total_sz = ProbeGetLE32(hdr + 3);
    if (total_sz < SHAD_HEADER_SIZE || total_sz > SHAD_MAX_PACKET_SIZE) {
        LOG_WARNING(ShadNet, "probe: {}:{} sent corrupt ServerInfo (total_sz={})", host, port,
                    total_sz);
        return info;
    }
    const u32 payload_sz = total_sz - SHAD_HEADER_SIZE;
    std::vector<u8> payload(payload_sz);
    if (payload_sz > 0 && !channel.Receive(payload.data(), payload_sz, deadline)) {
        LOG_WARNING(ShadNet, "probe: {}:{} ServerInfo payload read failed", host, port);
        return info;
    }

    if (payload_sz < 4) {
        info.result = ProbeResult::Ok;
        LOG_INFO(ShadNet, "probe: server {}:{} is reachable (no version field in ServerInfo)", host,
                 port);
        return info;
    }

    info.server_version = ProbeGetLE32(payload.data());
    if (info.server_version != SHAD_PROTOCOL_VERSION) {
        info.result = ProbeResult::VersionMismatch;
        LOG_WARNING(ShadNet, "probe: server {}:{} protocol version mismatch (server v{}, ours v{})",
                    host, port, info.server_version, SHAD_PROTOCOL_VERSION);
        return info;
    }

    info.result = ProbeResult::Ok;
    LOG_INFO(ShadNet, "probe: server {}:{} is reachable (protocol v{})", host, port,
             info.server_version);
    return info;
}

} // namespace ShadNet
