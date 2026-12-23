// spartanport: see spartanport_shadnet_account.h. Wire format: shadNet documentation/protocol.md
// (15-byte little-endian header; Create's payload is a u32 size + RegistrationRequest).
#include "spartanport_shadnet_account.h"

#include <cstring>
#include <fmt/format.h>
#include "shadnet.pb.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using SpartanSocket = SOCKET;
static constexpr SpartanSocket kNoSocket = INVALID_SOCKET;
static void CloseSpartanSocket(SpartanSocket s) { closesocket(s); }
#else
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>
using SpartanSocket = int;
static constexpr SpartanSocket kNoSocket = -1;
static void CloseSpartanSocket(SpartanSocket s) { close(s); }
#endif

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

bool SendAll(SpartanSocket s, const std::vector<u8>& data) {
    size_t done = 0;
    while (done < data.size()) {
        const int n = send(s, reinterpret_cast<const char*>(data.data() + done),
                           int(data.size() - done), 0);
        if (n <= 0) return false;
        done += size_t(n);
    }
    return true;
}
bool RecvAll(SpartanSocket s, u8* out, size_t size) {
    size_t done = 0;
    while (done < size) {
        const int n = recv(s, reinterpret_cast<char*>(out + done), int(size - done), 0);
        if (n <= 0) return false;
        done += size_t(n);
    }
    return true;
}
// One whole packet (header + body).
bool RecvPacket(SpartanSocket s, std::vector<u8>& packet) {
    packet.assign(kHeader, 0);
    if (!RecvAll(s, packet.data(), kHeader)) return false;
    const u32 size = GetU32(packet.data() + 3);
    if (size < kHeader || size > 0x800000) return false;
    packet.resize(size);
    return RecvAll(s, packet.data() + kHeader, size - kHeader);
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
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* found = nullptr;
    const std::string service = std::to_string(port);
    if (getaddrinfo(host.c_str(), service.c_str(), &hints, &found) != 0 || !found) {
        result.detail = fmt::format("cannot resolve {}", host);
        return result;
    }
    SpartanSocket s = kNoSocket;
    for (addrinfo* a = found; a && s == kNoSocket; a = a->ai_next) {
        s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (s != kNoSocket && connect(s, a->ai_addr, int(a->ai_addrlen)) != 0) {
            CloseSpartanSocket(s);
            s = kNoSocket;
        }
    }
    freeaddrinfo(found);
    if (s == kNoSocket) {
        result.detail = fmt::format("cannot connect to {}:{}", host, port);
        return result;
    }

    std::vector<u8> packet;
    if (!RecvPacket(s, packet) || packet[0] != u8(ShadNet::PacketType::ServerInfo) ||
        packet.size() < kHeader + 4) {
        result.detail = "no ServerInfo from the server";
        CloseSpartanSocket(s);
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
    if (!SendAll(s, Request(ShadNet::CommandType::Create, 1, payload))) {
        result.detail = "sending Create failed";
        CloseSpartanSocket(s);
        return result;
    }
    // Skip notifications until the reply to packet 1 arrives.
    for (;;) {
        if (!RecvPacket(s, packet)) {
            result.detail = "connection closed before the Create reply";
            break;
        }
        if (packet[0] != u8(ShadNet::PacketType::Reply)) continue;
        if (packet.size() < kHeader + 1) {
            result.detail = "short Create reply";
            break;
        }
        result.error = ShadNet::ErrorType(packet[kHeader]);
        result.detail = fmt::format("server answered {}", int(packet[kHeader]));
        break;
    }
    SendAll(s, Request(ShadNet::CommandType::Terminate, 2, {}));
    CloseSpartanSocket(s);
    return result;
}

} // namespace SpartanNet
