// What the network looks like right now, as one comparable string: the IPv4
// address of every interface that is up and has a link. A Wi-Fi or cable link
// going away, coming back, or a new DHCP address all change it. Reading it is
// one getifaddrs() call (an ioctl, no network traffic), so polling it every
// few seconds costs nothing.
#pragma once
#include <algorithm>
#include <string>
#include <vector>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>

namespace rsmb {
inline std::string NetworkSignature()
{
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0)
        return "?";
    std::vector<std::string> parts;
    for (ifaddrs* i = list; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET)
            continue;
        if (!(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK))
            continue;
#ifdef IFF_LINK
        // Haiku: the interface keeps its address for a while after the link is lost.
        if (!(i->ifa_flags & IFF_LINK))
            continue;
#endif
        auto* a = reinterpret_cast<const sockaddr_in*>(i->ifa_addr);
        if (a->sin_addr.s_addr == htonl(INADDR_ANY))
            continue;
        char text[INET_ADDRSTRLEN] = "";
        inet_ntop(AF_INET, &a->sin_addr, text, sizeof(text));
        // A tunnel (Tailscale's tun/N) is not the network the servers are on.
        std::string name = i->ifa_name ? i->ifa_name : "";
        std::string base = name.compare(0, 9, "/dev/net/") == 0 ? name.substr(9) : name;
        if (base.compare(0, 3, "tun") == 0 || base.compare(0, 4, "utun") == 0)
            continue;
        parts.push_back(name + "=" + text);
    }
    freeifaddrs(list);
    std::sort(parts.begin(), parts.end());
    std::string s;
    for (auto& p : parts)
        s += p + ";";
    return s; // "" = no usable network
}
} // namespace rsmb
