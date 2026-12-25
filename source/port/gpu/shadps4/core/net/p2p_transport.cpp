// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cstring>
#include <tuple>

#include "core/net/p2p_transport.h"
#include "core/net/p2p_proof.h"
#include "core/net/p2p_relay.h"

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#endif

namespace Core::Net::P2P {

// spartanport: a small message of the port's own between two copies (the "hello": frame-rate
// setting and online version, filled by src/probe.c through spartanportgpu_net_hello_set). It
// goes through this socket like the game's packets but starts with HelloMarker, which the game's
// framing never uses first (FramingCodec wants Marker 0xFF), so HandlePacket takes it before the
// codec and the game never sees it. Every HelloEvery it goes to each copy that sent the game's own
// P2P traffic (datagrams or streams, not signaling) in the last HelloPeerAge, and once straight
// back to a copy whose hello is new or old, so both learn the other's at once. Only those copies
// are heard or answered (a hello from any other address is dropped), both lists are capped at
// HelloPeersMax (when full the oldest goes), old entries go, and a reply is at most 8 bytes bigger than the hello
// it answers. Only players whose connection messages came from that address count as copies (p2p_proof.h), and
// the hello ends with the pair's proof, which beta 6 ignores (it reads the first 23 bytes).
namespace {
constexpr u8 HelloMarker = 0x5E;
constexpr u8 HelloMagic[3] = {'E', 'o', 'H'};
constexpr size_t HelloMax = 64;
constexpr auto HelloEvery = std::chrono::milliseconds(250);
constexpr auto HelloPeerAge = std::chrono::seconds(5);
constexpr size_t HelloPeersMax = 16;
struct HelloHeard {
    std::vector<u8> data;
    Clock::time_point when;
};
struct HelloState {
    std::mutex mutex;
    std::vector<u8> own;                          // the payload, without the 4-byte header
    std::map<Endpoint, Clock::time_point> peers;  // copies seen sending game traffic
    std::map<Endpoint, HelloHeard> heard;         // their latest hellos
    std::atomic<bool> refuse{false};              // the game's traffic is dropped (spartanportgpu_net_refuse)
    // Bad-connection tests (SPARTAN_NET_TEST_TROUBLE in probe.c): a pulled cable (nothing in or out, for good)
    // and a lag spike (what this copy sends waits until hold_until, then goes out in order).
    std::atomic<bool> test_cut{false};
    std::atomic<s64> test_hold_until{0};          // Clock ticks since its epoch; 0 = no hold
    // Loss bursts: from loss_from to loss_until, nothing goes in or out for the first loss_bad ticks of every
    // loss_cycle (a Gilbert-Elliott channel with 100% loss in its bad state and fixed state lengths).
    std::atomic<s64> test_loss_from{0}, test_loss_until{0}, test_loss_bad{0}, test_loss_cycle{1};
};
HelloState& Hello() {
    static HelloState state;
    return state;
}
// spartanport bad-connection tests: true while no packet may go in or out (a pulled cable or a loss burst).
bool TestCut() {
    HelloState& h = Hello();
    if (h.test_cut.load(std::memory_order_relaxed)) {
        return true;
    }
    const s64 from = h.test_loss_from.load(std::memory_order_relaxed);
    if (from == 0) {
        return false;
    }
    const s64 now = Clock::now().time_since_epoch().count();
    if (now < from || now >= h.test_loss_until.load(std::memory_order_relaxed)) {
        return false;
    }
    const s64 cycle = std::max<s64>(1, h.test_loss_cycle.load(std::memory_order_relaxed));
    return (now - from) % cycle < h.test_loss_bad.load(std::memory_order_relaxed);
}
} // namespace

struct DatagramBinding {
    struct Packet {
        std::vector<u8> payload;
        Endpoint from;
        u16 src_vport;
    };
    u16 vport = 0;
    std::shared_ptr<Readiness> readiness;
    std::optional<std::pair<Endpoint, u16>> peer; // set by SetPeer
    std::deque<Packet> queue;
    size_t bytes = 0;
};

struct Connection {
    ConnectionKey key;
    Protection protection;
    std::unique_ptr<TcpConnection> tcp;
    std::shared_ptr<Readiness> readiness;
    std::weak_ptr<ListenerState> listener; // during handshake
    bool pending_accept = false;           // not in accept queue yet
    bool released = true;                  // no socket owns it
};

struct ListenerState {
    u16 vport = 0;
    int backlog = 1;
    Protection protection;
    std::shared_ptr<Readiness> readiness;
    std::deque<std::shared_ptr<Connection>> accept_queue;
    int half_open = 0;
    bool closed = false;
};

namespace {

auto Canonical(const Endpoint& e) {
    std::array<u8, 16> address{};
    u16 port = 0;
    u32 scope = 0;
    if (e.Family() == AF_INET) {
        const auto* in = reinterpret_cast<const sockaddr_in*>(&e.addr);
        std::memcpy(address.data(), &in->sin_addr, 4);
        port = in->sin_port;
    } else if (e.Family() == AF_INET6) {
        const auto* in6 = reinterpret_cast<const sockaddr_in6*>(&e.addr);
        std::memcpy(address.data(), &in6->sin6_addr, 16);
        port = in6->sin6_port;
        scope = in6->sin6_scope_id;
    }
    return std::tuple{e.Family(), address, port, scope};
}

} // namespace

Endpoint Endpoint::FromSockaddr(const sockaddr* sa, socklen_t len) {
    Endpoint e;
    std::memcpy(&e.addr, sa, std::min<size_t>(static_cast<size_t>(len), sizeof(e.addr)));
    return e;
}

Endpoint Endpoint::IPv4(const char* dotted, u16 port) {
    Endpoint e;
    auto* in = reinterpret_cast<sockaddr_in*>(&e.addr);
    in->sin_family = AF_INET;
    in->sin_port = htons(port);
    inet_pton(AF_INET, dotted, &in->sin_addr);
    return e;
}

socklen_t Endpoint::Length() const {
    return Family() == AF_INET6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in);
}

u16 Endpoint::Port() const {
    return ntohs(std::get<2>(Canonical(*this)));
}

bool Endpoint::operator<(const Endpoint& other) const {
    return Canonical(*this) < Canonical(other);
}

bool Endpoint::operator==(const Endpoint& other) const {
    return Canonical(*this) == Canonical(other);
}

bool ConnectionKey::operator<(const ConnectionKey& other) const {
    if (!(peer == other.peer)) {
        return peer < other.peer;
    }
    return std::tie(peer_vport, local_vport) < std::tie(other.peer_vport, other.local_vport);
}

void ReadinessFlag::Set(bool ready) {
    if (ready == ready_) {
        return;
    }
    ready_ = ready;
    if (ready) {
        wake_.Signal();
    } else {
        wake_.Drain();
    }
}

Transport::Transport(int family, std::unique_ptr<Codec> codec, const TransportConfig& config)
    : family_(family), codec_(std::move(codec)), config_(config),
      signaling_(std::max<size_t>(config.signaling_channels, 1)),
      iss_state_(static_cast<u64>(Clock::now().time_since_epoch().count()) ^
                 reinterpret_cast<uintptr_t>(this)),
      receive_buffer_(65536) {
    loss_for_testing_ = config.simulation.loss; // spartanport: simulated loss (0 = off)
}

std::shared_ptr<Transport> Transport::Create(int family, const Endpoint& bind_address,
                                             std::unique_ptr<Codec> codec,
                                             const TransportConfig& config, Error* error) {
    std::shared_ptr<Transport> t(new Transport(family, std::move(codec), config));
    if (!t->kick_.Valid()) {
        *error = Error::NoBufs;
        return nullptr;
    }
    t->socket_ = Host::CreateSocket(family, SOCK_DGRAM, 0, error);
    if (t->socket_ == Host::InvalidSocket) {
        return nullptr;
    }
    // Exclusive port. Nobody else should get the port we advertise.
    if ((*error = Host::PrepareBind(t->socket_, false, false)) != Error::Ok ||
        (*error = Host::Bind(t->socket_, bind_address.Sockaddr(), bind_address.Length())) !=
            Error::Ok) {
        return nullptr;
    }
    const int buffer = 1 << 20; // absorb bursts
    setsockopt(t->socket_, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buffer),
               sizeof(buffer));
    sockaddr_storage actual{};
    socklen_t actual_len = sizeof(actual);
    getsockname(t->socket_, reinterpret_cast<sockaddr*>(&actual), &actual_len);
    t->bound_port_ =
        Endpoint::FromSockaddr(reinterpret_cast<sockaddr*>(&actual), actual_len).Port();
    t->thread_ = std::thread([raw = t.get()] { raw->ThreadMain(); });
    *error = Error::Ok;
    return t;
}

Transport::~Transport() {
    stop_.store(true);
    kick_.Signal();
    if (thread_.joinable()) {
        thread_.join();
    }
    Host::CloseSocket(socket_); // thread is stopped by now
}

void Transport::SetOutgoingLossForTesting(double probability) {
    std::scoped_lock lock{mutex_};
    loss_for_testing_ = probability;
}

std::shared_ptr<DatagramSocket> Transport::CreateDatagram() {
    return std::shared_ptr<DatagramSocket>(new DatagramSocket(shared_from_this()));
}

std::shared_ptr<StreamSocket> Transport::CreateStream() {
    return std::shared_ptr<StreamSocket>(new StreamSocket(shared_from_this(), nullptr));
}

Error Transport::SendSignaling(std::span<const u8> data, const Endpoint& to) {
    std::scoped_lock lock{mutex_};
    return SendPacket(codec_->EncodeSignaling(data, to), to);
}

bool Transport::RecvSignaling(size_t channel, std::vector<u8>* data, Endpoint* from) {
    std::scoped_lock lock{mutex_};
    if (channel >= signaling_.size() || signaling_[channel].empty()) {
        return false;
    }
    auto& queue = signaling_[channel];
    *data = std::move(queue.front().first);
    *from = queue.front().second;
    queue.pop_front();
    return true;
}

void Transport::ThreadMain() {
    while (!stop_.load()) {
        std::optional<Clock::time_point> deadline;
        {
            std::scoped_lock lock{mutex_};
            deadline = EarliestDeadline();
            sleeping_until_ = deadline.value_or(Clock::time_point::max());
        }
        const auto result = Host::WaitOne(socket_, Host::Readable, kick_, deadline);
        if (stop_.load()) {
            return;
        }
        if (result == Host::WaitResult::Woken) {
            kick_.Drain();
        }

        std::scoped_lock lock{mutex_};
        sleeping_until_ = Clock::time_point::min();
        const auto now = Clock::now();
        for (int i = 0; i < 1024; ++i) { // don't starve timers
            sockaddr_storage from{};
            socklen_t from_len = sizeof(from);
            const auto r = Host::RecvFrom(socket_, receive_buffer_.data(), receive_buffer_.size(),
                                          0, reinterpret_cast<sockaddr*>(&from), &from_len);
            if (r.error != Error::Ok) {
                break;
            }
            HandlePacket({receive_buffer_.data(), static_cast<size_t>(r.value)},
                         Endpoint::FromSockaddr(reinterpret_cast<sockaddr*>(&from), from_len), now);
        }
        RunTimers(now);
    }
}

std::optional<Clock::time_point> Transport::EarliestDeadline() const {
    std::optional<Clock::time_point> earliest;
    if (!delayed_.empty()) {
        earliest = delayed_.front().due; // spartanport: simulated delay
    }
    {
        HelloState& h = Hello(); // spartanport: wake for the next hello while copies are about
        std::scoped_lock lock{h.mutex};
        if (!h.own.empty() && !h.peers.empty() && (!earliest || next_hello_ < *earliest)) {
            earliest = next_hello_;
        }
    }
    if (const auto relay = Relay::NextTick(); relay && (!earliest || *relay < *earliest)) {
        earliest = relay; // spartanport: relay registrations and the direct-path wait
    }
    for (const auto& [_, connection] : connections_) {
        const auto d = connection->tcp->NextDeadline();
        if (d && (!earliest || *d < *earliest)) {
            earliest = d;
        }
    }
    return earliest;
}

void Transport::FlushDelayed(Clock::time_point now) {
    while (!delayed_.empty() && delayed_.front().due <= now) {
        const auto& p = delayed_.front();
        Host::SendTo(socket_, p.bytes.data(), p.bytes.size(), 0, p.to.Sockaddr(), p.to.Length());
        delayed_.pop_front();
    }
}

void Transport::RunTimers(Clock::time_point now) {
    FlushDelayed(Clock::now()); // spartanport: simulated delay; "now" was taken before receiving
    if (now >= next_hello_) {   // spartanport: the hello to every copy seen lately
        next_hello_ = now + HelloEvery;
        SendHellos(now, nullptr);
    }
    {   // spartanport: relay registrations (p2p_relay.h)
        std::vector<std::pair<std::vector<u8>, Endpoint>> relay_out;
        Relay::Tick(now, &relay_out);
        for (const auto& [bytes, to] : relay_out) {
            SendPacket(bytes, to);
        }
    }
    std::vector<std::shared_ptr<Connection>> due;
    for (const auto& [_, connection] : connections_) {
        if (const auto d = connection->tcp->NextDeadline(); d && *d <= now) {
            due.push_back(connection);
        }
    }
    for (const auto& connection : due) {
        connection->tcp->OnTimer(now);
        Update(connection);
    }
}

void Transport::Reschedule(const Connection& connection) {
    if (const auto d = connection.tcp->NextDeadline(); d && *d < sleeping_until_) {
        sleeping_until_ = *d;
        kick_.Signal();
    }
}

u64 Transport::NextRandom() {
    loss_rng_ ^= loss_rng_ << 13;
    loss_rng_ ^= loss_rng_ >> 7;
    loss_rng_ ^= loss_rng_ << 17;
    return loss_rng_;
}

Error Transport::SendPacket(std::span<const u8> packet, const Endpoint& to) {
    if (TestCut()) {
        return Error::Ok; // spartanport test: the cable is pulled
    }
    {   // spartanport: a peer that never answered directly goes through the relay (p2p_relay.h)
        std::vector<u8> wrapped;
        Endpoint relay;
        if (Relay::Wrap(packet, to, &wrapped, &relay)) {
            return SendPacket(wrapped, relay); // the relay has no route of its own: no loop
        }
        if (Relay::BlocksDirect(to)) {
            return Error::Ok; // spartanport test SPARTAN_NET_TEST_NO_DIRECT: a router that blocks it
        }
    }
    if (const s64 hold = Hello().test_hold_until.load(std::memory_order_relaxed); hold != 0) {
        // spartanport test: a lag spike; held packets and any sent right after keep their order
        // Once the spike is over: with a simulated delay its queue keeps the order by itself (below); without one,
        // packets keep queueing until the held ones are out, so nothing overtakes them.
        const auto until = Clock::time_point(Clock::duration(hold));
        if (Clock::now() < until || (!delayed_.empty() && !config_.simulation.Delays())) {
            auto due = std::max(until, Clock::now());
            if (due < last_delayed_due_) {
                due = last_delayed_due_;
            }
            last_delayed_due_ = due;
            delayed_.push_back({due, std::vector<u8>(packet.begin(), packet.end()), to});
            if (due < sleeping_until_) {
                sleeping_until_ = due;
                kick_.Signal();
            }
            return Error::Ok;
        }
    }
    if (loss_for_testing_ > 0) {
        if (static_cast<double>(NextRandom() >> 11) / static_cast<double>(1ull << 53) <
            loss_for_testing_) {
            return Error::Ok;
        }
    }
    // spartanport: simulated delay (TransportConfig::simulation). The transport thread sends it
    // when due (EarliestDeadline / RunTimers). Callers hold mutex_.
    if (config_.simulation.Delays()) {
        auto wait = config_.simulation.delay;
        if (const auto jitter = config_.simulation.jitter.count(); jitter > 0) {
            wait += std::chrono::microseconds(static_cast<s64>(NextRandom() % u64(jitter + 1)));
        }
        auto due = Clock::now() + wait;
        if (due < last_delayed_due_) {
            due = last_delayed_due_; // in order, like one link
        }
        last_delayed_due_ = due;
        delayed_.push_back({due, std::vector<u8>(packet.begin(), packet.end()), to});
        if (due < sleeping_until_) {
            sleeping_until_ = due;
            kick_.Signal();
        }
        return Error::Ok;
    }
    const auto r =
        Host::SendTo(socket_, packet.data(), packet.size(), 0, to.Sockaddr(), to.Length());
    return r.error;
}

u32 Transport::NewIss() {
    iss_state_ += 0x9e3779b97f4a7c15ull;
    u64 z = iss_state_;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    z ^= z >> 31;
    const auto clock =
        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch())
            .count() /
        4;
    return static_cast<u32>(z) + static_cast<u32>(clock);
}

u16 Transport::AllocateVport(bool stream) {
    const u16 first = stream ? 49152 : 32768;
    const u16 last = stream ? 65535 : 49999;
    u16& next = stream ? next_stream_port_ : next_datagram_vport_;
    for (int attempt = 0; attempt <= last - first; ++attempt) {
        const u16 vport = next;
        next = next == last ? first : static_cast<u16>(next + 1);
        const bool used =
            stream ? (stream_vports_in_use_.contains(vport) || listeners_.contains(vport))
                   : datagram_bindings_.contains(vport);
        if (!used) {
            return vport;
        }
    }
    return 0;
}

bool Transport::HandleHello(std::span<const u8> packet, const Endpoint& from,
                            Clock::time_point now) {
    if (packet.size() < 4 || packet[0] != HelloMarker ||
        std::memcmp(packet.data() + 1, HelloMagic, 3) != 0) {
        return false;
    }
    packet = Proof::AcceptHello(from, packet, now);
    if (packet.size() <= 4) {
        return true; // not from a player here, or it says nothing
    }
    bool reply = false;
    {
        HelloState& h = Hello();
        std::scoped_lock lock{h.mutex};
        const auto peer = h.peers.find(from);
        if (peer == h.peers.end() || now - peer->second > HelloPeerAge) {
            return true; // not a copy seen in the game's own traffic: dropped
        }
        if (!h.heard.contains(from) && h.heard.size() >= HelloPeersMax) {
            // full: the oldest goes, so a new copy is never shut out
            h.heard.erase(std::min_element(h.heard.begin(), h.heard.end(), [](const auto& a, const auto& b) {
                return a.second.when < b.second.when;
            }));
        }
        HelloHeard& heard = h.heard[from];
        reply = heard.data.empty() || now - heard.when > HelloEvery * 4;
        const size_t n = std::min(packet.size() - 4, HelloMax);
        heard.data.assign(packet.begin() + 4, packet.begin() + 4 + n);
        heard.when = now;
    }
    if (reply) {
        SendHellos(now, &from);
    }
    return true;
}

void Transport::SendHellos(Clock::time_point now, const Endpoint* only) {
    std::vector<u8> packet{HelloMarker, HelloMagic[0], HelloMagic[1], HelloMagic[2]};
    std::vector<Endpoint> to;
    {
        HelloState& h = Hello();
        std::scoped_lock lock{h.mutex};
        if (h.own.empty()) {
            return;
        }
        packet.insert(packet.end(), h.own.begin(), h.own.end());
        std::erase_if(h.peers, [now](const auto& p) { return now - p.second > HelloPeerAge; });
        std::erase_if(h.heard, [now](const auto& p) { return now - p.second.when > HelloPeerAge; });
        if (only) {
            to.push_back(*only);
        } else {
            for (const auto& [peer, _] : h.peers) {
                to.push_back(peer);
            }
        }
    }
    const size_t size = packet.size();
    for (const auto& peer : to) {
        packet.resize(size);
        if (std::array<u8, Proof::kSize> proof; Proof::MakeHello(peer, packet, &proof)) {
            packet.insert(packet.end(), proof.begin(), proof.end());
        }
        SendPacket(packet, peer);
    }
}

void Transport::HandlePacket(std::span<const u8> packet, const Endpoint& from,
                             Clock::time_point now) {
    if (TestCut()) {
        return; // spartanport test: the cable is pulled, nothing arrives
    }
    // spartanport: a packet through the relay is handled as if it came straight from the peer.
    std::vector<u8> inner;
    Endpoint peer;
    switch (Relay::Unwrap(packet, from, &inner, &peer)) {
    case Relay::Incoming::Consumed:
        return;
    case Relay::Incoming::Packet:
        HandleArrived(inner, peer, now);
        return;
    case Relay::Incoming::NotRelay:
        break;
    }
    if (Relay::BlocksDirect(from)) {
        return; // spartanport test SPARTAN_NET_TEST_NO_DIRECT: a router that blocks it
    }
    Relay::NoteDirect(from, now);
    HandleArrived(packet, from, now);
}

void Transport::HandleArrived(std::span<const u8> packet, const Endpoint& from,
                              Clock::time_point now) {
    if (HandleHello(packet, from, now)) {
        return; // spartanport: the port's own hello, never the game's
    }
    Codec::Decoded decoded = codec_->Decode(packet, from);
    if ((decoded.kind == Codec::Kind::Stream || decoded.kind == Codec::Kind::Datagram) &&
        Proof::IsPlayer(from, now)) {
        HelloState& h = Hello(); // spartanport: a copy to send hellos to
        std::scoped_lock lock{h.mutex};
        if (!h.peers.contains(from) && h.peers.size() >= HelloPeersMax) {
            // full: the oldest goes, so a new copy is never shut out
            h.peers.erase(std::min_element(h.peers.begin(), h.peers.end(), [](const auto& a, const auto& b) {
                return a.second < b.second;
            }));
        }
        h.peers[from] = now;
    }
    if (Hello().refuse.load(std::memory_order_relaxed)) {
        return; // spartanport: this match is refused (another online version, or a 60 FPS only room): the game
                // hears nothing more from the other copy and ends the room as a lost connection; hellos go on
    }
    switch (decoded.kind) {
    case Codec::Kind::Stream:
        HandleStreamSegment(decoded.payload, from, now);
        break;
    case Codec::Kind::Datagram:
        HandleDatagram(decoded, from);
        break;
    case Codec::Kind::Signaling: {
        const size_t channel =
            config_.classify_signaling ? config_.classify_signaling(decoded.payload) : 0;
        if (channel < signaling_.size() &&
            signaling_[channel].size() < config_.signaling_queue_packets) {
            signaling_[channel].emplace_back(std::move(decoded.payload), from);
        }
        break;
    }
    case Codec::Kind::Invalid:
        break;
    }
}

void Transport::HandleDatagram(Codec::Decoded& decoded, const Endpoint& from) {
    const auto it = datagram_bindings_.find(decoded.dst_vport);
    if (it == datagram_bindings_.end()) {
        return;
    }
    DatagramBinding& binding = *it->second;
    if (binding.peer &&
        !(binding.peer->first == from && binding.peer->second == decoded.src_vport)) {
        return; // not from the connected peer
    }
    if (binding.bytes + decoded.payload.size() > config_.datagram_queue_bytes ||
        binding.queue.size() >= config_.datagram_queue_packets) {
        return; // queue full, drop like UDP
    }
    binding.bytes += decoded.payload.size();
    binding.queue.push_back({std::move(decoded.payload), from, decoded.src_vport});
    binding.readiness->readable.Set(true);
}

void Transport::HandleStreamSegment(std::span<const u8> bytes, const Endpoint& from,
                                    Clock::time_point now) {
    std::optional<PseudoHeader> pseudo;
    if (config_.verify_stream_checksum) {
        pseudo = codec_->StreamPseudoHeader(from);
    }
    const auto seg = ParseTcpSegment(bytes, pseudo ? &*pseudo : nullptr);
    if (!seg) {
        return;
    }
    const ConnectionKey key{from, seg->src_port, seg->dst_port};
    if (const auto it = connections_.find(key); it != connections_.end()) {
        const auto connection = it->second;
        if (connection->tcp->State() != TcpState::Closed) {
            connection->tcp->OnSegment(*seg, now);
            Update(connection);
            return;
        }
        if (connection->released) {
            connections_.erase(it);
        }
    }

    const bool bare_syn =
        (seg->flags & (TcpFlag::Syn | TcpFlag::Ack | TcpFlag::Rst)) == TcpFlag::Syn;
    if (bare_syn && !connections_.contains(key)) {
        const auto lit = listeners_.find(seg->dst_port);
        if (lit != listeners_.end()) {
            const auto listener = lit->second;
            if (static_cast<int>(listener->accept_queue.size()) + listener->half_open >=
                listener->backlog) {
                return; // backlog full, peer will retry
            }
            const auto connection =
                NewConnection(key, listener->protection, std::make_shared<Readiness>());
            connection->listener = listener;
            connection->pending_accept = true;
            ++listener->half_open;
            connection->tcp->AcceptSyn(*seg, now);
            Update(connection);
            return;
        }
    }
    // Nobody listening, RST so the peer fails fast.
    if (!pseudo) {
        pseudo = codec_->StreamPseudoHeader(from);
    }
    if (const auto rst = BuildResetFor(*pseudo, *seg)) {
        SendPacket(codec_->EncodeStream(*rst, from, {}), from);
    }
}

std::shared_ptr<Connection> Transport::NewConnection(const ConnectionKey& key,
                                                     Protection protection,
                                                     std::shared_ptr<Readiness> readiness) {
    auto connection = std::make_shared<Connection>();
    connection->key = key;
    connection->protection = protection;
    connection->readiness = std::move(readiness);
    const Endpoint peer = key.peer;
    connection->tcp = std::make_unique<TcpConnection>(
        config_.tcp, codec_->StreamPseudoHeader(peer), key.local_vport, key.peer_vport, NewIss(),
        [this, peer, protection](std::span<const u8> segment) {
            SendPacket(codec_->EncodeStream(segment, peer, protection), peer);
        });
    connections_[key] = connection;
    return connection;
}

void Transport::Update(const std::shared_ptr<Connection>& connection) {
    TcpConnection& tcp = *connection->tcp;
    if (connection->pending_accept) {
        const auto listener = connection->listener.lock();
        const TcpState state = tcp.State();
        if (!listener || listener->closed) {
            connection->pending_accept = false;
            tcp.Abort(); // listener is gone
        } else if (state != TcpState::SynReceived) {
            connection->pending_accept = false;
            --listener->half_open;
            connection->listener.reset();
            if (state != TcpState::Closed) {
                listener->accept_queue.push_back(connection);
                listener->readiness->readable.Set(true);
            }
        }
    }
    connection->readiness->readable.Set(tcp.Readable());
    connection->readiness->writable.Set(tcp.Writable());
    if (tcp.State() == TcpState::Closed && connection->released) {
        const auto it = connections_.find(connection->key);
        if (it != connections_.end() && it->second == connection) {
            connections_.erase(it);
        }
    }
}

DatagramSocket::DatagramSocket(std::shared_ptr<Transport> transport)
    : transport_(std::move(transport)), readiness_(std::make_shared<Readiness>()) {
    readiness_->writable.Set(true); // UDP is always writable
}

DatagramSocket::~DatagramSocket() {
    Close();
}

Error DatagramSocket::Bind(u16 vport) {
    std::scoped_lock lock{transport_->mutex_};
    return BindLocked(vport);
}

Error DatagramSocket::BindLocked(u16 vport) {
    if (binding_) {
        return Error::Inval;
    }
    if (vport == 0 && (vport = transport_->AllocateVport(false)) == 0) {
        return Error::AddrNotAvail;
    }
    if (transport_->datagram_bindings_.contains(vport)) {
        return Error::AddrInUse;
    }
    binding_ = std::make_shared<DatagramBinding>();
    binding_->vport = vport;
    binding_->readiness = readiness_;
    binding_->peer = peer_;
    transport_->datagram_bindings_[vport] = binding_;
    return Error::Ok;
}

Error DatagramSocket::SetPeer(const Endpoint& peer, u16 vport) {
    std::scoped_lock lock{transport_->mutex_};
    if (vport == 0) {
        return Error::AddrNotAvail;
    }
    peer_ = std::pair{peer, vport};
    if (binding_) {
        binding_->peer = peer_;
    }
    return Error::Ok;
}

void DatagramSocket::SetProtection(Protection protection) {
    std::scoped_lock lock{transport_->mutex_};
    protection_ = protection;
}

IoResult DatagramSocket::SendTo(std::span<const u8> data, const Endpoint* to, u16 to_vport,
                                Protection extra) {
    std::scoped_lock lock{transport_->mutex_};
    if (!binding_ && BindLocked(0) != Error::Ok) { // implicit bind
        return {0, Error::AddrNotAvail};
    }
    if (to == nullptr) {
        if (!peer_) {
            return {0, Error::DestAddrReq};
        }
        to = &peer_->first;
        to_vport = peer_->second;
    }
    if (to_vport == 0) {
        return {0, Error::AddrNotAvail};
    }
    const Protection protection{protection_.crypto || extra.crypto,
                                protection_.signature || extra.signature};
    const auto packet =
        transport_->codec_->EncodeDatagram(binding_->vport, to_vport, data, *to, protection);
    const Error e = transport_->SendPacket(packet, *to);
    if (e == Error::WouldBlock || e == Error::NoBufs) {
        // PS4 drops instead of returning ENOBUFS
        return {data.size(), Error::Ok};
    }
    return e == Error::Ok ? IoResult{data.size(), Error::Ok} : IoResult{0, e};
}

IoResult DatagramSocket::RecvFrom(std::span<u8> out, bool peek, Endpoint* from, u16* from_vport) {
    std::scoped_lock lock{transport_->mutex_};
    if (!binding_ || binding_->queue.empty()) {
        return {0, Error::WouldBlock};
    }
    auto& packet = binding_->queue.front();
    const size_t n = std::min(out.size(), packet.payload.size()); // rest is discarded
    std::copy_n(packet.payload.begin(), n, out.begin());
    if (from) {
        *from = packet.from;
    }
    if (from_vport) {
        *from_vport = packet.src_vport;
    }
    if (!peek) {
        binding_->bytes -= packet.payload.size();
        binding_->queue.pop_front();
        if (binding_->queue.empty()) {
            readiness_->readable.Set(false);
        }
    }
    return {n, Error::Ok};
}

u32 DatagramSocket::Events() const {
    std::scoped_lock lock{transport_->mutex_};
    return Host::EvOut | (binding_ && !binding_->queue.empty() ? static_cast<u32>(Host::EvIn) : 0u);
}

u16 DatagramSocket::BoundVport() const {
    std::scoped_lock lock{transport_->mutex_};
    return binding_ ? binding_->vport : 0;
}

u16 DatagramSocket::TransportPort() const {
    return transport_->BoundPort();
}

bool DatagramSocket::GetPeer(Endpoint* peer, u16* peer_vport) const {
    std::scoped_lock lock{transport_->mutex_};
    if (!peer_) {
        return false;
    }
    *peer = peer_->first;
    *peer_vport = peer_->second;
    return true;
}

Protection DatagramSocket::GetProtection() const {
    std::scoped_lock lock{transport_->mutex_};
    return protection_;
}

void DatagramSocket::Close() {
    std::scoped_lock lock{transport_->mutex_};
    if (!binding_) {
        return;
    }
    const auto it = transport_->datagram_bindings_.find(binding_->vport);
    if (it != transport_->datagram_bindings_.end() && it->second == binding_) {
        transport_->datagram_bindings_.erase(it);
    }
    binding_.reset();
}

StreamSocket::StreamSocket(std::shared_ptr<Transport> transport,
                           std::shared_ptr<Readiness> readiness)
    : transport_(std::move(transport)),
      readiness_(readiness ? std::move(readiness) : std::make_shared<Readiness>()) {}

StreamSocket::~StreamSocket() {
    Close();
}

void StreamSocket::SetProtection(Protection protection) {
    std::scoped_lock lock{transport_->mutex_};
    protection_ = protection;
}

Error StreamSocket::Bind(u16 vport) {
    std::scoped_lock lock{transport_->mutex_};
    return BindLocked(vport);
}

Error StreamSocket::BindLocked(u16 vport) {
    if (bound_vport_ != 0 || closed_) {
        return Error::Inval;
    }
    if (vport == 0 && (vport = transport_->AllocateVport(true)) == 0) {
        return Error::AddrNotAvail;
    }
    if (transport_->stream_vports_in_use_.contains(vport)) {
        return Error::AddrInUse;
    }
    ++transport_->stream_vports_in_use_[vport];
    bound_vport_ = vport;
    owns_vport_ = true;
    return Error::Ok;
}

Error StreamSocket::Listen(int backlog) {
    std::scoped_lock lock{transport_->mutex_};
    if (connection_ || closed_) {
        return Error::Inval;
    }
    if (bound_vport_ == 0 && BindLocked(0) != Error::Ok) {
        return Error::AddrNotAvail;
    }
    const int clamped = std::clamp(backlog, 1, transport_->config_.max_backlog);
    if (listener_) {
        listener_->backlog = clamped;
        return Error::Ok;
    }
    listener_ = std::make_shared<ListenerState>();
    listener_->vport = bound_vport_;
    listener_->backlog = clamped;
    listener_->protection = protection_;
    listener_->readiness = readiness_;
    transport_->listeners_[bound_vport_] = listener_;
    return Error::Ok;
}

Error StreamSocket::Connect(const Endpoint& peer, u16 peer_vport) {
    std::scoped_lock lock{transport_->mutex_};
    if (listener_ || closed_) {
        return Error::Inval;
    }
    if (connection_) {
        const TcpState state = connection_->tcp->State();
        return state == TcpState::SynSent || state == TcpState::SynReceived ? Error::Already
                                                                            : Error::IsConn;
    }
    if (peer_vport == 0) {
        return Error::AddrNotAvail;
    }
    if (bound_vport_ == 0 && BindLocked(0) != Error::Ok) {
        return Error::AddrNotAvail;
    }
    const ConnectionKey key{peer, peer_vport, bound_vport_};
    if (transport_->connections_.contains(key)) {
        return Error::AddrInUse; // e.g. old connection in TIME-WAIT
    }
    connection_ = transport_->NewConnection(key, protection_, readiness_);
    connection_->released = false;
    connection_->tcp->Connect(Clock::now());
    transport_->Update(connection_);
    transport_->Reschedule(*connection_);
    return Error::InProgress;
}

Error StreamSocket::ConnectResult() const {
    std::scoped_lock lock{transport_->mutex_};
    if (!connection_) {
        return Error::NotConn;
    }
    const TcpConnection& tcp = *connection_->tcp;
    if (tcp.PendingError() != Error::Ok) {
        return tcp.PendingError();
    }
    switch (tcp.State()) {
    case TcpState::SynSent:
    case TcpState::SynReceived:
        return Error::InProgress;
    case TcpState::Closed:
        return Error::NotConn;
    default:
        return Error::Ok;
    }
}

std::shared_ptr<StreamSocket> StreamSocket::Accept(Endpoint* peer, u16* peer_vport, Error* error) {
    std::scoped_lock lock{transport_->mutex_};
    if (!listener_) {
        *error = Error::Inval;
        return nullptr;
    }
    if (listener_->accept_queue.empty()) {
        *error = Error::WouldBlock;
        return nullptr;
    }
    auto connection = std::move(listener_->accept_queue.front());
    listener_->accept_queue.pop_front();
    if (listener_->accept_queue.empty()) {
        readiness_->readable.Set(false);
    }
    connection->released = false;
    std::shared_ptr<StreamSocket> accepted(new StreamSocket(transport_, connection->readiness));
    accepted->protection_ = connection->protection;
    accepted->bound_vport_ = connection->key.local_vport; // listener owns the vport
    accepted->connection_ = connection;
    if (peer) {
        *peer = connection->key.peer;
    }
    if (peer_vport) {
        *peer_vport = connection->key.peer_vport;
    }
    transport_->Update(connection);
    *error = Error::Ok;
    return accepted;
}

IoResult StreamSocket::Send(std::span<const u8> data) {
    std::scoped_lock lock{transport_->mutex_};
    if (!connection_) {
        return {0, Error::NotConn};
    }
    const auto r = connection_->tcp->Send(data, Clock::now());
    transport_->Update(connection_);
    transport_->Reschedule(*connection_);
    return {r.bytes, r.error};
}

IoResult StreamSocket::Recv(std::span<u8> out, bool peek) {
    std::scoped_lock lock{transport_->mutex_};
    if (!connection_) {
        return {0, Error::NotConn};
    }
    if (read_shutdown_) {
        return {0, Error::Ok};
    }
    const auto r = connection_->tcp->Recv(out, peek, Clock::now());
    transport_->Update(connection_);
    return {r.bytes, r.error};
}

Error StreamSocket::Shutdown(int how) {
    std::scoped_lock lock{transport_->mutex_};
    if (!connection_) {
        return Error::NotConn;
    }
    if (how < 0 || how > 2) {
        return Error::Inval;
    }
    if (how != 1) {
        read_shutdown_ = true;
        readiness_->readable.Set(true); // reads return EOF now
    }
    if (how != 0) {
        connection_->tcp->Shutdown(Clock::now());
        transport_->Update(connection_);
        transport_->Reschedule(*connection_);
    }
    return Error::Ok;
}

void StreamSocket::Close() {
    std::scoped_lock lock{transport_->mutex_};
    if (closed_) {
        return;
    }
    closed_ = true;
    if (listener_) {
        listener_->closed = true;
        const auto it = transport_->listeners_.find(listener_->vport);
        if (it != transport_->listeners_.end() && it->second == listener_) {
            transport_->listeners_.erase(it);
        }
        for (const auto& pending : listener_->accept_queue) {
            pending->tcp->Abort(); // reset unaccepted, like BSD
            transport_->Update(pending);
        }
        listener_->accept_queue.clear();
        listener_.reset();
    }
    if (connection_) {
        connection_->released = true;
        connection_->tcp->Close(Clock::now()); // FIN, or RST if data is unread
        transport_->Update(connection_);
        transport_->Reschedule(*connection_);
        connection_.reset();
    }
    if (owns_vport_) {
        auto& count = transport_->stream_vports_in_use_[bound_vport_];
        if (--count <= 0) {
            transport_->stream_vports_in_use_.erase(bound_vport_);
        }
        owns_vport_ = false;
    }
}

void StreamSocket::Abort() {
    std::scoped_lock lock{transport_->mutex_};
    if (connection_) {
        connection_->tcp->Abort();
        transport_->Update(connection_);
    }
}

u32 StreamSocket::Events() const {
    std::scoped_lock lock{transport_->mutex_};
    if (listener_) {
        return listener_->accept_queue.empty() ? 0u : static_cast<u32>(Host::EvIn);
    }
    if (!connection_) {
        return 0;
    }
    const TcpConnection& tcp = *connection_->tcp;
    u32 events = 0;
    if (tcp.Readable() || read_shutdown_) {
        events |= Host::EvIn;
    }
    if (tcp.Writable()) {
        events |= Host::EvOut;
    }
    if (tcp.PendingError() != Error::Ok) {
        events |= Host::EvErr;
    }
    if (tcp.State() == TcpState::Closed || tcp.State() == TcpState::TimeWait || tcp.ReceivedFin()) {
        events |= Host::EvHup; // TODO: peer FIN alone is RDHUP on Linux, not HUP
    }
    return events;
}

std::optional<TcpState> StreamSocket::State() const {
    std::scoped_lock lock{transport_->mutex_};
    return connection_ ? std::optional{connection_->tcp->State()} : std::nullopt;
}

bool StreamSocket::GetPeer(Endpoint* peer, u16* peer_vport) const {
    std::scoped_lock lock{transport_->mutex_};
    if (!connection_) {
        return false;
    }
    *peer = connection_->key.peer;
    *peer_vport = connection_->key.peer_vport;
    return true;
}

u16 StreamSocket::BoundVport() const {
    std::scoped_lock lock{transport_->mutex_};
    return bound_vport_;
}

u16 StreamSocket::TransportPort() const {
    return transport_->BoundPort();
}

Protection StreamSocket::GetProtection() const {
    std::scoped_lock lock{transport_->mutex_};
    return protection_;
}

} // namespace Core::Net::P2P

// spartanport: C side of the hello (declared in gpu/spartanportgpu.h).
extern "C" void spartanportgpu_net_hello_set(const void* data, int size) {
    auto& h = Core::Net::P2P::Hello();
    std::scoped_lock lock{h.mutex};
    const auto* bytes = static_cast<const u8*>(data);
    h.own.assign(bytes, bytes + std::clamp(size, 0, int(Core::Net::P2P::HelloMax)));
}

extern "C" void spartanportgpu_net_refuse(int on) {
    Core::Net::P2P::Hello().refuse.store(on != 0);
}

// spartanport bad-connection tests (probe.c SPARTAN_NET_TEST_TROUBLE).
extern "C" void spartanportgpu_net_test_cut(int on) {
    Core::Net::P2P::Hello().test_cut.store(on != 0);
}
extern "C" void spartanportgpu_net_test_hold(int ms) {
    const auto until = Core::Net::P2P::Clock::now() + std::chrono::milliseconds(ms);
    Core::Net::P2P::Hello().test_hold_until.store(until.time_since_epoch().count());
}
extern "C" void spartanportgpu_net_test_loss(int total_ms, int bad_ms, int good_ms) {
    using namespace std::chrono;
    auto& h = Core::Net::P2P::Hello();
    const auto now = Core::Net::P2P::Clock::now();
    const auto ticks = [](int ms) {
        return duration_cast<Core::Net::P2P::Clock::duration>(milliseconds(ms)).count();
    };
    h.test_loss_bad.store(ticks(bad_ms));
    h.test_loss_cycle.store(ticks(bad_ms + good_ms));
    h.test_loss_until.store((now + milliseconds(total_ms)).time_since_epoch().count());
    h.test_loss_from.store(now.time_since_epoch().count()); // last: the window opens with all of it set
}

extern "C" int spartanportgpu_net_hello_heard(int max_age_ms, unsigned char* out, int entry_size,
                                              int max_entries, int* peers) {
    auto& h = Core::Net::P2P::Hello();
    std::scoped_lock lock{h.mutex};
    const auto now = Core::Net::P2P::Clock::now();
    const auto age = std::chrono::milliseconds(max_age_ms);
    int n = 0, seen = 0;
    for (const auto& [peer, when] : h.peers) {
        seen += now - when <= age;
    }
    for (const auto& [peer, heard] : h.heard) {
        const auto known = h.peers.find(peer);
        if (now - heard.when > age || known == h.peers.end() || now - known->second > age) {
            continue; // only copies still sending the game's own traffic
        }
        if (n < max_entries) {
            std::memset(out + n * entry_size, 0, entry_size);
            std::memcpy(out + n * entry_size, heard.data.data(),
                        std::min<size_t>(heard.data.size(), entry_size));
        }
        ++n;
    }
    if (peers) {
        *peers = seen;
    }
    return std::min(n, max_entries);
}

