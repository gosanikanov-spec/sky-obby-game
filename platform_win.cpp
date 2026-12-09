// platform_win.cpp: Windows network adapter lookup (kept apart from raylib's headers).
#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include "adapter.h"

std::vector<Adapter> Adapters(std::string* gateway) {
    std::vector<Adapter> out;
    ULONG size = 16 * 1024;
    std::vector<unsigned char> buf(size);
    ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_GATEWAYS;
    ULONG r = GetAdaptersAddresses(AF_INET, flags, nullptr, (IP_ADAPTER_ADDRESSES*)buf.data(), &size);
    if (r == ERROR_BUFFER_OVERFLOW) {
        buf.resize(size);
        r = GetAdaptersAddresses(AF_INET, flags, nullptr, (IP_ADAPTER_ADDRESSES*)buf.data(), &size);
    }
    if (r != NO_ERROR) return out;
    for (auto* a = (IP_ADAPTER_ADDRESSES*)buf.data(); a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp) continue;
        bool loop = a->IfType == IF_TYPE_SOFTWARE_LOOPBACK;
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            if (u->Address.lpSockaddr->sa_family != AF_INET) continue;
            uint32_t ip = ((sockaddr_in*)u->Address.lpSockaddr)->sin_addr.s_addr;
            uint32_t mask = u->OnLinkPrefixLength ? htonl(0xFFFFFFFFu << (32 - u->OnLinkPrefixLength)) : 0;
            out.push_back({ip, (ip & mask) | ~mask, loop});
        }
        if (gateway && gateway->empty() && !loop)
            for (auto* g = a->FirstGatewayAddress; g; g = g->Next)
                if (g->Address.lpSockaddr->sa_family == AF_INET) {
                    char s[INET_ADDRSTRLEN];
                    inet_ntop(AF_INET, &((sockaddr_in*)g->Address.lpSockaddr)->sin_addr, s, sizeof s);
                    *gateway = s;
                    break;
                }
    }
    return out;
}
#endif
