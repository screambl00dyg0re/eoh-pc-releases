// spartanport: see spartanport_shadnet_account.h. Wire format: shadNet documentation/protocol.md
// (15-byte little-endian header; Create's payload is a u32 size + RegistrationRequest).
#include "spartanport_shadnet_account.h"

#include <cstring>
#include <fmt/format.h>
#include "shadnet.pb.h"

#include "spartanport_channel.h"

namespace SpartanNet {
namespace {

constexpr size_t kHeader = 15;

void PutU16(std::vector<u8>& out, u16 v) {
    out.push_back(u8(v));
    out.push_back(u8(v >> 8));
}
void PutU32(std::vector<u8>& out, u32 v) {
    for (int i = 0; i < 4; ++i) out.push_back(u8(v >> (8 * i)));
}
void PutU64(std::vector<u8>& out, u64 v) {
    for (int i = 0; i < 8; ++i) out.push_back(u8(v >> (8 * i)));
}
u32 GetU32(const u8* p) {
    return u32(p[0]) | u32(p[1]) << 8 | u32(p[2]) << 16 | u32(p[3]) << 24;
}

// Everything below ends at one point in time: the game waits for this before it starts.
using Deadline = Channel::Clock::time_point;

// One whole packet (header + body).
bool RecvPacket(Channel& channel, std::vector<u8>& packet, Deadline deadline) {
    packet.assign(kHeader, 0);
    if (!channel.Receive(packet.data(), kHeader, deadline)) return false;
    const u32 size = GetU32(packet.data() + 3);
    if (size < kHeader || size > 0x800000) return false;
    packet.resize(size);
    return channel.Receive(packet.data() + kHeader, size - kHeader, deadline);
}
std::vector<u8> Request(ShadNet::CommandType command, u64 id, const std::vector<u8>& payload) {
    std::vector<u8> out;
    out.push_back(u8(ShadNet::PacketType::Request));
    PutU16(out, u16(command));
    PutU32(out, u32(kHeader + payload.size()));
    PutU64(out, id);
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

} // namespace

AccountResult CreateAccount(const std::string& host, u16 port, const std::string& npid,
                            const std::string& password, const std::string& email,
                            const std::string& secret_key) {
    AccountResult result;
    const Deadline deadline = std::chrono::steady_clock::now() + kAccountTimeout;
    Channel channel;
    if (const auto opened = channel.Connect(host, port, deadline); opened != Channel::Result::Ok) {
        result.detail = opened == Channel::Result::WrongKey    ? fmt::format("{}:{} is not our server", host, port)
                        : opened == Channel::Result::NoAddress ? fmt::format("cannot resolve {}", host)
                                                               : fmt::format("cannot connect to {}:{}", host, port);
        return result;
    }

    std::vector<u8> packet;
    if (!RecvPacket(channel, packet, deadline) || packet[0] != u8(ShadNet::PacketType::ServerInfo) ||
        packet.size() < kHeader + 4) {
        result.detail = "no ServerInfo from the server";
        return result;
    }
    result.connected = true;
    result.protocol_version = GetU32(packet.data() + kHeader);

    shadnet::RegistrationRequest request;
    request.set_npid(npid);
    request.set_password(password);
    request.set_email(email);
    if (!secret_key.empty()) request.set_secret_key(secret_key);
    const std::string blob = request.SerializeAsString();
    std::vector<u8> payload;
    PutU32(payload, u32(blob.size()));
    payload.insert(payload.end(), blob.begin(), blob.end());
    const auto create = Request(ShadNet::CommandType::Create, 1, payload);
    if (!channel.Send(create.data(), create.size())) {
        result.detail = "sending Create failed";
        return result;
    }
    // Skip notifications until the reply to packet 1 arrives.
    for (;;) {
        if (!RecvPacket(channel, packet, deadline)) {
            result.detail = std::chrono::steady_clock::now() >= deadline
                                ? "no answer to the request in time"
                                : "connection closed before the Create reply";
            break;
        }
        if (packet[0] != u8(ShadNet::PacketType::Reply)) continue;
        if (packet.size() < kHeader + 1) {
            result.detail = "short Create reply";
            break;
        }
        result.answered = true;
        result.error = ShadNet::ErrorType(packet[kHeader]);
        result.detail = fmt::format("server answered {}", int(packet[kHeader]));
        break;
    }
    const auto end = Request(ShadNet::CommandType::Terminate, 2, {});
    channel.Send(end.data(), end.size());
    return result;
}

} // namespace SpartanNet
