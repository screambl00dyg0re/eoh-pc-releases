// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: peer addresses when the shadNet server is hosted in a player's home
// (np_signaling_transport.cpp: IsPrivateAddr, PeerAddrFromServer, PeerAddrFromPacket).
// Layout from inet-run2 (2026-12-14): server and player A at home (public 203.0.113.16, A seen as
// 127.0.0.1 or 192.168.1.26), player B outside (203.0.113.200).
#include <cstdio>
#include <winsock2.h>
#include <ws2tcpip.h>
#include "core/libraries/np/np_signaling/np_signaling_transport.h"

namespace T = Libraries::Np::NpSignaling::Transport;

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

int main() {
    // Which addresses only work inside one PC or one home.
    for (const char* text : {"127.0.0.1", "10.1.2.3", "172.16.0.1", "172.31.255.255", "192.168.1.26",
                             "169.254.9.9"}) {
        CHECK(T::IsPrivateAddr(Ip(text)));
    }
    for (const char* text : {"203.0.113.16", "203.0.113.200", "172.32.0.1", "172.15.0.1",
                             "192.169.0.1", "100.64.0.1", "8.8.8.8"}) {
        CHECK(!T::IsPrivateAddr(Ip(text)));
    }

    const u32 home_public = Ip("203.0.113.16");
    const u32 outside = Ip("203.0.113.200");

    // Player B, outside, uses the server at the home's public address: A's private address from
    // the server becomes the server's address; public addresses stay as they are.
    T::SetMmServerEndpoint(home_public, htons(31314));
    CHECK(T::PeerAddrFromServer(Ip("127.0.0.1")) == home_public);
    CHECK(T::PeerAddrFromServer(Ip("192.168.1.26")) == home_public);
    CHECK(T::PeerAddrFromServer(outside) == outside);
    CHECK(T::PeerAddrFromServer(0) == 0);

    // Player A, at home, uses the server at 127.0.0.1 or 192.168.1.26: nothing changes, so two
    // games on one PC or one home still find each other directly.
    T::SetMmServerEndpoint(Ip("127.0.0.1"), htons(31314));
    CHECK(T::PeerAddrFromServer(Ip("192.168.1.27")) == Ip("192.168.1.27"));
    CHECK(T::PeerAddrFromServer(outside) == outside);
    T::SetMmServerEndpoint(Ip("192.168.1.26"), htons(31314));
    CHECK(T::PeerAddrFromServer(Ip("127.0.0.1")) == Ip("127.0.0.1"));
    T::SetMmServerEndpoint(0, 0);
    CHECK(T::PeerAddrFromServer(Ip("127.0.0.1")) == Ip("127.0.0.1"));

    // Packets: A reports its address as the server saw it (private), but its packet arrived from
    // the home's public address, so B answers there. Other cases keep the old rule.
    CHECK(T::PeerAddrFromPacket(Ip("127.0.0.1"), home_public) == home_public);
    CHECK(T::PeerAddrFromPacket(Ip("192.168.1.26"), home_public) == home_public);
    CHECK(T::PeerAddrFromPacket(0, home_public) == home_public);
    CHECK(T::PeerAddrFromPacket(outside, home_public) == outside);
    CHECK(T::PeerAddrFromPacket(Ip("127.0.0.1"), Ip("127.0.0.1")) == Ip("127.0.0.1"));
    CHECK(T::PeerAddrFromPacket(Ip("192.168.1.26"), Ip("192.168.1.27")) == Ip("192.168.1.26"));
    CHECK(T::PeerAddrFromPacket(home_public, Ip("192.168.1.26")) == home_public);
    CHECK(T::PeerAddrFromPacket(Ip("127.0.0.1"), 0) == Ip("127.0.0.1"));

    // Same house (2026-12-15, DigitalOcean server): two players behind one router both show up
    // at the home's public address; the router drops packets to its own public address from
    // inside, so they use each other's home address (local_addr from our patched shadNet).
    T::SetMmServerEndpoint(Ip("161.35.189.165"), htons(31314));
    u32 a = 0;
    u16 p = 0;
    // Before our own public address is known: no change.
    CHECK(!T::PeerEndpointFromServer(home_public, htons(3659), Ip("192.168.1.30"), htons(3659), &a,
                                     &p));
    CHECK(a == home_public && p == htons(3659));
    T::SetSelfExternalAddr(home_public);
    // Our own home address still unknown: no change.
    CHECK(!T::PeerEndpointFromServer(home_public, htons(3659), Ip("192.168.1.30"), htons(3658), &a,
                                     &p));
    T::SetSelfHomeAddr(Ip("192.168.1.26"));
    CHECK(T::PeerEndpointFromServer(home_public, htons(3659), Ip("192.168.1.30"), htons(3658), &a,
                                    &p));
    CHECK(a == Ip("192.168.1.30") && p == htons(3658));
    // No home port from the server: keep the reported one.
    CHECK(T::PeerEndpointFromServer(home_public, htons(3659), Ip("192.168.1.30"), 0, &a, &p));
    CHECK(a == Ip("192.168.1.30") && p == htons(3659));
    // Old server (no home address), another house, or a public "home" address: unchanged.
    CHECK(!T::PeerEndpointFromServer(home_public, htons(3659), 0, 0, &a, &p));
    CHECK(a == home_public && p == htons(3659));
    CHECK(!T::PeerEndpointFromServer(outside, htons(3658), Ip("192.168.0.5"), htons(3658), &a, &p));
    CHECK(a == outside && p == htons(3658));
    CHECK(!T::PeerEndpointFromServer(home_public, htons(3658), outside, htons(3658), &a, &p));
    CHECK(a == home_public);
    // A home address on another private network, this PC only, or no-router: never used (a player
    // or a fake ping must not point our packets at other machines).
    CHECK(!T::PeerEndpointFromServer(home_public, htons(3659), Ip("10.0.0.5"), htons(3658), &a, &p));
    CHECK(a == home_public);
    CHECK(!T::PeerEndpointFromServer(home_public, htons(3659), Ip("127.0.0.1"), htons(3658), &a,
                                     &p));
    CHECK(!T::PeerEndpointFromServer(home_public, htons(3659), Ip("169.254.1.1"), htons(3658), &a,
                                     &p));
    CHECK(T::PeerEndpointFromServer(home_public, htons(3659), Ip("192.168.7.9"), htons(3658), &a,
                                    &p)); // same /16 (some home networks are bigger than /24)
    CHECK(T::SameHomeNetwork(Ip("10.0.3.4"), Ip("10.0.0.2")));
    CHECK(!T::SameHomeNetwork(Ip("10.1.0.2"), Ip("10.0.0.2")));
    CHECK(!T::SameHomeNetwork(Ip("192.168.1.30"), 0));
    // A packet that claims our public address but came over the home network: answer it there.
    CHECK(T::PeerAddrFromPacket(home_public, Ip("192.168.1.30")) == Ip("192.168.1.30"));
    CHECK(T::PeerAddrFromPacket(home_public, Ip("10.0.0.5")) == home_public);
    CHECK(T::PeerAddrFromPacket(outside, Ip("192.168.1.30")) == outside);
    CHECK(T::PeerAddrFromPacket(home_public, outside) == home_public);
    // The address to answer at (a packet anyone could have sent): the reported one only when the packet came
    // from there or our server gave it for this player.
    CHECK(T::PeerAddrToAnswer(outside, outside, 0) == outside);
    CHECK(T::PeerAddrToAnswer(outside, Ip("203.0.113.5"), 0) == Ip("203.0.113.5"));
    CHECK(T::PeerAddrToAnswer(outside, Ip("203.0.113.5"), home_public) == Ip("203.0.113.5"));
    CHECK(T::PeerAddrToAnswer(outside, Ip("203.0.113.5"), outside) == outside);
    CHECK(T::PeerAddrToAnswer(0, outside, home_public) == outside);
    CHECK(T::PeerAddrToAnswer(home_public, Ip("192.168.1.30"), Ip("192.168.1.30")) == Ip("192.168.1.30"));
    CHECK(T::PeerAddrToAnswer(Ip("127.0.0.1"), Ip("127.0.0.1"), Ip("127.0.0.1")) == Ip("127.0.0.1"));
    // Server hosted at home again (it echoes 127.0.0.1): the old rules still apply.
    T::SetSelfExternalAddr(Ip("127.0.0.1"));
    T::SetMmServerEndpoint(home_public, htons(31314));
    CHECK(!T::PeerEndpointFromServer(Ip("127.0.0.1"), htons(3658), Ip("192.168.1.26"), htons(3658),
                                     &a, &p));
    CHECK(a == home_public);
    T::SetSelfExternalAddr(0);
    T::SetSelfHomeAddr(0);
    T::SetMmServerEndpoint(0, 0);

    if (failures == 0) {
        std::printf("PASS: peer addresses with a server hosted at home (private address from the "
                    "server or a packet becomes the home's public one; one-PC and LAN play "
                    "unchanged)\n");
        return 0;
    }
    std::printf("FAIL: %d peer address checks\n", failures);
    return 1;
}
