// Opens the server's ports on the router with PCP (TCP 31313, UDP 31314, TCP 31315) for N seconds.
// This router cannot remove PCP entries (result 8), so they end by their lifetime.
#include <cstdio>
#include <cstdlib>
#include <winsock2.h>
#include "core/net/port_map.h"
namespace PM = Core::Net::PortMap;
int main(int argc, char** argv) {
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
    const unsigned seconds = argc > 1 ? unsigned(std::atoi(argv[1])) : 7200;
    const auto route = PM::FindLanRoute();
    if (!route) { std::printf("no home route\n"); return 1; }
    struct { PM::Protocol p; u16 port; const char* name; } ports[] = {
        {PM::Protocol::Tcp, 31313, "TCP"}, {PM::Protocol::Udp, 31314, "UDP"}, {PM::Protocol::Tcp, 31315, "TCP"}};
    int bad = 0;
    for (const auto& x : ports) {
        const auto m = PM::MapPort(route->address, route->gateway, 5351, x.p, x.port, seconds, PM::NewNonce(), 2000);
        std::printf("%s %u: ok %d result %d outside %s:%u lifetime %u\n", x.name, x.port, m.ok, m.result,
                    PM::AddressText(m.external_address).c_str(), m.external_port, m.lifetime);
        bad += !m.ok || m.external_port != x.port;
    }
    return bad;
}
