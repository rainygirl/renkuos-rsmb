#include "Core.h"
#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <ifaddrs.h>
#include <map>
#include <mutex>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <random>
#include <set>
#include <stdexcept>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
namespace smb {
static std::string IP(uint32_t ip)
{
    in_addr address;
    address.s_addr = htonl(ip);
    char text[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &address, text, sizeof(text));
    return text;
}
Network ParseNetwork(const std::string& cidr)
{
    auto slash = cidr.find('/');
    in_addr ip;
    if (slash == std::string::npos || inet_pton(AF_INET, cidr.substr(0, slash).c_str(), &ip) != 1)
        throw std::runtime_error("Enter an IPv4 CIDR such as 192.168.1.0/24.");
    std::string suffix = cidr.substr(slash + 1);
    if (suffix.empty() || suffix.find_first_not_of("0123456789") != std::string::npos)
        throw std::runtime_error("Invalid network prefix.");
    int bits = std::stoi(suffix);
    if (bits < 20 || bits > 32)
        throw std::runtime_error("Choose /20 through /32 (at most 4096 addresses).");
    uint32_t mask = bits == 32 ? 0xffffffffu : (0xffffffffu << (32 - bits));
    uint32_t first = ntohl(ip.s_addr) & mask, last = first | ~mask;
    if (bits < 31) {
        ++first;
        --last;
    }
    return { cidr, first, last };
}
bool TryLocalNetworks(std::vector<Network>& result)
{
    result.clear();
    ifaddrs* interfaces = nullptr;
    if (getifaddrs(&interfaces) != 0)
        return false;
    std::set<uint32_t> seen;
    for (auto* p = interfaces; p; p = p->ifa_next) {
        if (!p->ifa_addr || !p->ifa_netmask || p->ifa_addr->sa_family != AF_INET || !(p->ifa_flags & IFF_UP)
            || (p->ifa_flags & IFF_LOOPBACK))
            continue;
        uint32_t ip = ntohl(((sockaddr_in*)p->ifa_addr)->sin_addr.s_addr);
        uint32_t mask = ntohl(((sockaddr_in*)p->ifa_netmask)->sin_addr.s_addr);
        if (ip == 0)
            continue; // not configured yet (DHCP still asking)
        // Very large LANs are bounded to the local /24; a different CIDR can be entered explicitly.
        if ((~mask) > 4095)
            mask = 0xffffff00u;
        uint32_t first = ip & mask, last = first | ~mask;
        if (!seen.insert(first).second)
            continue;
        unsigned bits = 0;
        for (uint32_t m = mask; m; m <<= 1)
            ++bits;
        auto label = IP(first) + "/" + std::to_string(bits);
        if (bits < 31) {
            ++first;
            --last;
        }
        result.push_back({ label, first, last });
    }
    freeifaddrs(interfaces);
    return true;
}
std::vector<Network> LocalNetworks()
{
    std::vector<Network> result;
    if (!TryLocalNetworks(result))
        throw std::runtime_error("Cannot read network interfaces.");
    return result;
}
uint32_t BroadcastAddress(const Network& network)
{
    auto slash = network.label.rfind('/');
    if (slash == std::string::npos)
        return 0;
    int bits = atoi(network.label.c_str() + slash + 1);
    return bits >= 31 || bits <= 0 ? 0 : network.last + 1;
}
bool ProbeSMB(const std::string& host, uint16_t port, int timeoutMs)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return false;
    struct Guard {
        int fd;
        ~Guard()
        {
            close(fd);
        }
    } guard { fd };
    fcntl(fd, F_SETFL, O_NONBLOCK);
    sockaddr_in address { };
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    if (inet_pton(AF_INET, host.c_str(), &address.sin_addr) != 1)
        return false;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    auto wait = [&](short events) {
        int left = (int)std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now())
                       .count();
        if (left <= 0)
            return false;
        pollfd p { fd, events, 0 };
        return poll(&p, 1, left) > 0 && (p.revents & events);
    };
    if (connect(fd, (sockaddr*)&address, sizeof(address)) != 0 && errno != EINPROGRESS)
        return false;
    if (!wait(POLLOUT))
        return false;
    int error = 0;
    socklen_t len = sizeof(error);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len) != 0 || error)
        return false;
    // SMB2 NEGOTIATE, dialects 2.0.2, 2.1, 3.0 and 3.0.2. No login or credentials are sent during discovery.
    // Frame: 4-byte length, 64-byte header, 36-byte request body, then the dialects. macOS drops
    // requests whose dialect array is misplaced.
    unsigned char packet[112] { };
    packet[3] = 108;
    packet[4] = 0xfe;
    packet[5] = 'S';
    packet[6] = 'M';
    packet[7] = 'B';
    packet[8] = 64;
    packet[18] = 1;
    packet[68] = 36;
    packet[70] = 4;
    packet[72] = 1;
    packet[104] = 2;
    packet[105] = 2;
    packet[106] = 0x10;
    packet[107] = 2;
    packet[108] = 0;
    packet[109] = 3;
    packet[110] = 2;
    packet[111] = 3;
    size_t sent = 0;
    while (sent < sizeof(packet)) {
        if (!wait(POLLOUT))
            return false;
        ssize_t n = send(fd, packet + sent, sizeof(packet) - sent, 0);
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            continue;
        if (n <= 0)
            return false;
        sent += n;
    }
    unsigned char reply[68] { };
    size_t got = 0;
    while (got < sizeof(reply)) {
        if (!wait(POLLIN))
            return false;
        ssize_t n = recv(fd, reply + got, sizeof(reply) - got, 0);
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            continue;
        if (n <= 0)
            return false;
        got += n;
    }
    return IsSMBNegotiateResponse(reply, got);
}
bool IsSMBNegotiateResponse(const uint8_t* reply, size_t length)
{
    if (length < 68)
        return false;
    uint32_t frameSize = (uint32_t(reply[1]) << 16) | (uint32_t(reply[2]) << 8) | reply[3];
    return reply[0] == 0 && frameSize >= 64 && !memcmp(reply + 4, "\xfeSMB", 4) && reply[8] == 64
        && reply[9] == 0 && reply[16] == 0 && reply[17] == 0 && (reply[20] & 1) && reply[12] == 0
        && reply[13] == 0 && reply[14] == 0 && reply[15] == 0;
}
static std::string Lower(std::string s)
{
    for (auto& c : s)
        c = (char)std::tolower((unsigned char)c);
    return s;
}
// Reads a DNS name at offset, following compression pointers. Returns false on malformed data.
static bool ReadName(const uint8_t* m, size_t length, size_t& offset, std::string& name)
{
    size_t at = offset;
    bool jumped = false;
    for (int hops = 0; hops < 32; ++hops) {
        if (at >= length)
            return false;
        uint8_t n = m[at];
        if (n == 0) {
            if (!jumped)
                offset = at + 1;
            return true;
        }
        if ((n & 0xc0) == 0xc0) {
            if (at + 1 >= length)
                return false;
            if (!jumped)
                offset = at + 2;
            at = ((n & 0x3f) << 8) | m[at + 1];
            jumped = true;
            continue;
        }
        if (n > 63 || at + 1 + n > length)
            return false;
        if (!name.empty())
            name += '.';
        name.append((const char*)m + at + 1, n);
        at += 1 + n;
    }
    return false;
}
// Sends packet to dest, again every 500 ms, until accept() takes a reply or time runs out.
static bool Ask(const sockaddr_in& dest, const std::vector<uint8_t>& packet, int timeoutMs, bool broadcast,
    const std::function<bool(const uint8_t*, size_t)>& accept)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
        return false;
    struct Guard {
        int fd;
        ~Guard()
        {
            close(fd);
        }
    } guard { fd };
    int on = 1;
    if (broadcast)
        setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));
    unsigned char ttl = 255;
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    auto next = std::chrono::steady_clock::now();
    for (;;) {
        auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
            return false;
        if (now >= next) {
            sendto(fd, packet.data(), packet.size(), 0, (const sockaddr*)&dest, sizeof(dest));
            next = now + std::chrono::milliseconds(500);
        }
        int left = (int)std::chrono::duration_cast<std::chrono::milliseconds>(std::min(deadline, next) - now)
                       .count();
        pollfd p { fd, POLLIN, 0 };
        if (poll(&p, 1, std::max(left, 1)) <= 0)
            continue;
        uint8_t m[1500];
        ssize_t got = recv(fd, m, sizeof(m), 0);
        if (got > 0 && accept(m, got))
            return true;
    }
}
// One-shot mDNS question (RFC 6762 5.1) with unicast response. Returns the first answer
// for the name: a dotted IPv4 address for A (1), a name for PTR (12).
static std::string MulticastQuery(const std::string& name, uint16_t type, int timeoutMs)
{
    std::vector<uint8_t> query { 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0 };
    size_t start = 0;
    while (start <= name.size()) {
        size_t dot = name.find('.', start);
        if (dot == std::string::npos)
            dot = name.size();
        size_t n = dot - start;
        if (n == 0 || n > 63)
            return "";
        query.push_back((uint8_t)n);
        query.insert(query.end(), name.begin() + start, name.begin() + dot);
        start = dot + 1;
    }
    query.insert(query.end(), { 0, (uint8_t)(type >> 8), (uint8_t)type, 0x80, 1 });
    sockaddr_in group { };
    group.sin_family = AF_INET;
    group.sin_port = htons(5353);
    group.sin_addr.s_addr = htonl(0xe00000fb); // 224.0.0.251
    std::string result;
    Ask(group, query, timeoutMs, false, [&](const uint8_t* m, size_t length) {
        if (length < 12 || !(m[2] & 0x80))
            return false;
        size_t offset = 12;
        unsigned questions = (m[4] << 8) | m[5];
        unsigned records = ((m[6] << 8) | m[7]) + ((m[8] << 8) | m[9]) + ((m[10] << 8) | m[11]);
        for (unsigned i = 0; i < questions; ++i) {
            std::string ignored;
            if (!ReadName(m, length, offset, ignored) || (offset += 4) > length)
                return false;
        }
        for (unsigned i = 0; i < records; ++i) {
            std::string owner;
            if (!ReadName(m, length, offset, owner) || offset + 10 > length)
                return false;
            unsigned rtype = (m[offset] << 8) | m[offset + 1];
            unsigned size = (m[offset + 8] << 8) | m[offset + 9];
            offset += 10;
            if (offset + size > length)
                return false;
            if (rtype == type && Lower(owner) == name) {
                if (type == 1 && size == 4) {
                    char text[INET_ADDRSTRLEN];
                    if (inet_ntop(AF_INET, m + offset, text, sizeof(text))) {
                        result = text;
                        return true;
                    }
                } else if (type == 12) {
                    size_t at = offset;
                    if (ReadName(m, length, at, result) && !result.empty())
                        return true;
                    result.clear();
                }
            }
            offset += size;
        }
        return false;
    });
    return result;
}
// NetBIOS first-level encoding (RFC 1001 14.1) of a 16-byte name: 0x20, 32 letters, 0.
static std::vector<uint8_t> NetBIOSName(const std::string& name, uint8_t suffix, char pad)
{
    std::string raw = name.substr(0, 15);
    for (auto& c : raw)
        c = (char)std::toupper((unsigned char)c);
    raw.resize(15, pad);
    raw += (char)suffix;
    std::vector<uint8_t> out { 32 };
    for (unsigned char c : raw) {
        out.push_back((uint8_t)('A' + (c >> 4)));
        out.push_back((uint8_t)('A' + (c & 15)));
    }
    out.push_back(0);
    return out;
}
static std::vector<uint8_t> NetBIOSPacket(uint16_t flags, const std::vector<uint8_t>& name, uint16_t type)
{
    std::vector<uint8_t> p { 0x52, 0x53, (uint8_t)(flags >> 8), (uint8_t)flags, 0, 1, 0, 0, 0, 0, 0, 0 };
    p.insert(p.end(), name.begin(), name.end());
    p.insert(p.end(), { (uint8_t)(type >> 8), (uint8_t)type, 0, 1 });
    return p;
}
// NetBIOS node status (RFC 1002 4.2.17) sent to one host: its workstation or server name.
static std::string NetBIOSStatus(const std::string& address, int timeoutMs)
{
    sockaddr_in dest { };
    dest.sin_family = AF_INET;
    dest.sin_port = htons(137);
    if (inet_pton(AF_INET, address.c_str(), &dest.sin_addr) != 1)
        return "";
    std::string result;
    Ask(dest, NetBIOSPacket(0, NetBIOSName("*", 0, '\0'), 0x21), timeoutMs, false,
        [&](const uint8_t* m, size_t length) {
            size_t offset = 12;
            std::string ignored;
            if (length < 12 || m[0] != 0x52 || m[1] != 0x53 || !(m[2] & 0x80) || ((m[6] << 8) | m[7]) == 0
                || !ReadName(m, length, offset, ignored) || offset + 11 > length)
                return false;
            offset += 10; // type, class, TTL, RDLENGTH
            unsigned count = m[offset++];
            for (unsigned i = 0; i < count && offset + 18 <= length; ++i, offset += 18) {
                uint8_t suffix = m[offset + 15];
                bool group = m[offset + 16] & 0x80;
                if (group || (suffix != 0x00 && suffix != 0x20))
                    continue;
                std::string name((const char*)m + offset, 15);
                while (!name.empty() && (name.back() == ' ' || name.back() == '\0'))
                    name.pop_back();
                if (!name.empty() && SafeName(name)) {
                    result = Lower(name);
                    return true;
                }
            }
            return false;
        });
    return result;
}
// NetBIOS name query (RFC 1002 4.2.12) broadcast on the LAN: the host's IPv4 address.
static std::string NetBIOSQuery(const std::string& name, int timeoutMs)
{
    sockaddr_in dest { };
    dest.sin_family = AF_INET;
    dest.sin_port = htons(137);
    dest.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    std::string result;
    Ask(dest, NetBIOSPacket(0x0110, NetBIOSName(name, 0x20, ' '), 0x20), timeoutMs, true,
        [&](const uint8_t* m, size_t length) {
            size_t offset = 12;
            std::string ignored;
            if (length < 12 || m[0] != 0x52 || m[1] != 0x53 || !(m[2] & 0x80) || (m[3] & 0x0f)
                || ((m[6] << 8) | m[7]) == 0 || !ReadName(m, length, offset, ignored) || offset + 16 > length)
                return false;
            char text[INET_ADDRSTRLEN];
            if (!inet_ntop(AF_INET, m + offset + 12, text, sizeof(text)))
                return false;
            result = text;
            return true;
        });
    return result;
}
// Names learned from discovery, and lookups that failed recently.
static std::mutex namesLock;
static std::map<std::string, std::string> addresses; // lower-case name -> IPv4
static std::map<std::string, std::string> names; // IPv4 -> name as announced
static std::map<std::string, std::chrono::steady_clock::time_point> unresolved;
std::string ResolveHost(const std::string& host, int timeoutMs)
{
    std::string name = Lower(host);
    while (!name.empty() && name.back() == '.')
        name.pop_back();
    in_addr ignored;
    if (name.empty() || inet_pton(AF_INET, name.c_str(), &ignored) == 1)
        return host;
    bool local = name.size() > 6 && name.compare(name.size() - 6, 6, ".local") == 0;
    bool single = name.find('.') == std::string::npos;
    if (!local && !single)
        return host; // ordinary DNS name
    {
        std::lock_guard<std::mutex> l(namesLock);
        auto i = addresses.find(name);
        if (i != addresses.end())
            return i->second;
        auto u = unresolved.find(name);
        if (u != unresolved.end() && std::chrono::steady_clock::now() < u->second)
            return host;
    }
    // Haiku has no mDNS or NetBIOS resolver; unicast DNS would get these wrong.
    std::string address = local ? MulticastQuery(name, 1, timeoutMs) : NetBIOSQuery(name, timeoutMs / 2);
    if (address.empty() && single)
        address = MulticastQuery(name + ".local", 1, timeoutMs / 2);
    std::lock_guard<std::mutex> l(namesLock);
    if (address.empty()) {
        unresolved[name] = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        return host;
    }
    addresses[name] = address;
    return address;
}
std::string HostName(const std::string& address)
{
    {
        std::lock_guard<std::mutex> l(namesLock);
        auto i = names.find(address);
        if (i != names.end())
            return i->second;
    }
    in_addr ip;
    if (inet_pton(AF_INET, address.c_str(), &ip) != 1)
        return address;
    uint32_t a = ntohl(ip.s_addr);
    std::string reverse = std::to_string(a & 255) + "." + std::to_string((a >> 8) & 255) + "."
        + std::to_string((a >> 16) & 255) + "." + std::to_string(a >> 24) + ".in-addr.arpa";
    std::string name = MulticastQuery(reverse, 12, 1500); // Wi-Fi Macs can take over a second
    while (!name.empty() && name.back() == '.')
        name.pop_back();
    std::string lower = Lower(name);
    bool announced = lower.size() > 6 && lower.compare(lower.size() - 6, 6, ".local") == 0 && SafeName(name);
    if (!announced)
        name = NetBIOSStatus(address, 800);
    if (name.empty())
        return address;
    std::lock_guard<std::mutex> l(namesLock);
    addresses[Lower(name)] = address;
    // A Mac on Wi-Fi can miss the mDNS window and answer only NetBIOS ("mac-43c14f");
    // keep asking mDNS next time instead of pinning that name.
    if (announced)
        names[address] = name;
    return name;
}

// ---- Lighter discovery: the cache, mDNS/DNS-SD, NetBIOS, WS-Discovery, ARP ----

static int64_t Now()
{
    return (int64_t)time(nullptr);
}
static bool ParseIP(const std::string& text, uint32_t& ip)
{
    in_addr a;
    if (inet_pton(AF_INET, text.c_str(), &a) != 1)
        return false;
    ip = ntohl(a.s_addr);
    return true;
}
static bool OnNetworks(const std::vector<Network>& networks, uint32_t ip)
{
    for (auto& n : networks)
        if (ip >= n.first && ip <= n.last)
            return true;
    return false;
}
static std::string HexText(const std::string& s)
{
    static const char* d = "0123456789abcdef";
    std::string o;
    for (unsigned char c : s) {
        o += d[c >> 4];
        o += d[c & 15];
    }
    return o.empty() ? "-" : o;
}
static bool UnhexText(const std::string& s, std::string& o)
{
    o.clear();
    if (s == "-")
        return true;
    if (s.size() % 2)
        return false;
    for (size_t i = 0; i < s.size(); i += 2) {
        auto a = std::string("0123456789abcdef").find(s[i]), b = std::string("0123456789abcdef").find(s[i + 1]);
        if (a > 15 || b > 15)
            return false;
        o += char(a * 16 + b);
    }
    return true;
}

#ifdef __HAIKU__
// The kernel's ARP table, as the arp command reads it (headers/private/net/arp_control.h).
extern "C" int32_t _kern_generic_syscall(const char* subsystem, uint32_t function, void* buffer, size_t size);
namespace {
struct ArpControl {
    in_addr_t address;
    uint8_t ethernet[6];
    uint32_t flags;
    uint32_t cookie;
};
const uint32_t kArpGetEntries = 3, kArpLocal = 0x01, kArpReject = 0x02, kArpValid = 0x10;
}
// Addresses that answered ARP (valid), and those that did not (rejected).
// False when the table cannot be read.
static bool ArpTable(std::set<uint32_t>* valid, std::set<uint32_t>* rejected)
{
    ArpControl c { };
    c.cookie = 0;
    bool any = false;
    for (int i = 0; i < 4096; ++i) {
        if (_kern_generic_syscall("network/arp", kArpGetEntries, &c, sizeof(c)) != 0)
            break;
        any = true;
        uint32_t ip = ntohl(c.address);
        if (c.flags & kArpLocal)
            continue; // this computer's own address
        if ((c.flags & kArpValid) && valid)
            valid->insert(ip);
        else if ((c.flags & kArpReject) && rejected)
            rejected->insert(ip);
    }
    // An empty table reads like an unreadable one; with an interface up there
    // is always at least the computer's own (local) entry.
    return any;
}
#else
static bool ArpTable(std::set<uint32_t>*, std::set<uint32_t>*)
{
    return false;
}
#endif

// Probes hosts for SMB, at most threads at a time; ok() gets each that answered,
// one call at a time. Exceptions from ok() are passed on after every thread ended.
static void ProbeAll(const std::vector<std::string>& hosts, size_t threads, std::atomic<bool>& cancel,
    const std::function<void(const std::string&)>& ok, const std::function<void()>& each = nullptr)
{
    std::atomic<size_t> next { 0 };
    std::mutex callbacks;
    std::vector<std::thread> pool;
    std::atomic<bool> failed { false };
    std::exception_ptr error;
    auto work = [&] {
        try {
            while (!cancel && !failed) {
                size_t index = next++;
                if (index >= hosts.size())
                    break;
                bool smb = ProbeSMB(hosts[index]);
                std::lock_guard<std::mutex> lock(callbacks);
                if (smb && !cancel)
                    ok(hosts[index]);
                if (each)
                    each();
            }
        } catch (...) {
            std::lock_guard<std::mutex> lock(callbacks);
            if (!error)
                error = std::current_exception();
            failed = true;
        }
    };
    size_t n = std::min(threads, hosts.size());
    for (size_t i = 0; i < n; ++i) {
        try {
            pool.emplace_back(work);
        } catch (...) {
            break; // no more threads: the ones started do the rest
        }
    }
    if (pool.empty() && !hosts.empty())
        work();
    for (auto& t : pool)
        t.join();
    if (error)
        std::rethrow_exception(error);
}

const size_t kSweepThreads = 4; // was 24: a sweep no longer floods a slow Wi-Fi link

void Scan(const std::vector<Network>& networks, std::atomic<bool>& cancel, const Found& found,
    const Progress& progress)
{
    std::set<uint32_t> unique;
    for (auto& n : networks)
        for (uint64_t i = n.first; i <= n.last; ++i)
            unique.insert((uint32_t)i);
    std::vector<uint32_t> addresses(unique.begin(), unique.end());
    uint64_t total = addresses.size() * 2, done = 0;
    std::set<uint32_t> live, dead;
    if (!ArpTable(&live, &dead)) {
        // No ARP table to read (not Haiku): probe every address, a few at a time.
        std::vector<std::string> hosts;
        for (auto a : addresses)
            hosts.push_back(IP(a));
        ProbeAll(hosts, kSweepThreads, cancel, found, [&] { progress(std::min(done += 2, total), total); });
        return;
    }
    // One small datagram to each address (a NetBIOS node status question) makes
    // the kernel ask ARP for it; only the addresses that answered ARP are then
    // probed over TCP. An address with a fresh rejected entry is skipped.
    std::set<uint32_t> probed;
    std::vector<std::string> batch;
    auto take = [&] {
        std::set<uint32_t> now;
        ArpTable(&now, nullptr);
        batch.clear();
        for (auto a : now)
            if (unique.count(a) && probed.insert(a).second)
                batch.push_back(IP(a));
    };
    auto probe = [&] {
        ProbeAll(batch, kSweepThreads, cancel, found, [&] { progress(std::min(++done, total), total); });
    };
    take(); // hosts already known to ARP need no question
    probe();
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd >= 0) {
        fcntl(fd, F_SETFL, O_NONBLOCK);
        auto packet = NetBIOSPacket(0, NetBIOSName("*", 0, '\0'), 0x21);
        for (auto a : addresses) {
            if (cancel)
                break;
            if (!probed.count(a) && !dead.count(a)) {
                sockaddr_in to { };
                to.sin_family = AF_INET;
                to.sin_port = htons(137);
                to.sin_addr.s_addr = htonl(a);
                sendto(fd, packet.data(), packet.size(), 0, (const sockaddr*)&to, sizeof(to));
                usleep(15000); // about 65 ARP questions a second
            }
            progress(std::min(++done, total), total);
        }
    }
    // ARP asks again every second, five times; a dozing Wi-Fi host answers late.
    for (int wait : { 1500, 1500, 2500 }) {
        if (cancel)
            break;
        usleep(wait * 1000);
        take();
        probe();
    }
    if (fd >= 0)
        close(fd);
    progress(total, total);
}

std::string DiscoveryCachePath()
{
    if (const char* path = getenv("RSMB_DISCOVERY_CACHE"))
        if (*path)
            return path;
#ifdef __HAIKU__
    // B_USER_SETTINGS_DIRECTORY, where RSMB_volume.conf is too.
    return "/boot/home/config/settings/RSMB_servers";
#else
    const char* home = getenv("HOME");
    return std::string(home ? home : ".") + "/.rsmb_servers";
#endif
}
DiscoveryCache LoadDiscoveryCache(const std::string& path)
{
    DiscoveryCache cache;
    FILE* f = fopen(path.c_str(), "r");
    if (!f)
        return cache;
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        char kind[16], a[256], b[512];
        long long when = 0;
        uint32_t ip;
        if (sscanf(line, "%15s %255s %511s %lld", kind, a, b, &when) == 4 && !strcmp(kind, "server")) {
            KnownServer s;
            s.address = a;
            s.seen = when;
            if (ParseIP(s.address, ip) && UnhexText(b, s.name) && (s.name.empty() || SafeName(s.name)))
                cache.servers.push_back(s);
        } else if (sscanf(line, "%15s %255s %lld", kind, a, &when) == 3 && !strcmp(kind, "swept"))
            cache.sweeps.push_back({ a, when });
    }
    fclose(f);
    return cache;
}
bool SaveDiscoveryCache(const std::string& path, const DiscoveryCache& cache)
{
    std::string tmp = path + ".XXXXXX";
    int fd = mkstemp(&tmp[0]);
    if (fd < 0)
        return false;
    FILE* f = fdopen(fd, "w");
    if (!f) {
        close(fd);
        unlink(tmp.c_str());
        return false;
    }
    fprintf(f, "# R SMB: SMB servers found on the networks of this computer (address, name, last seen)\n");
    for (auto& s : cache.servers)
        fprintf(f, "server %s %s %lld\n", s.address.c_str(), HexText(s.name).c_str(), (long long)s.seen);
    for (auto& s : cache.sweeps)
        fprintf(f, "swept %s %lld\n", s.first.c_str(), (long long)s.second);
    bool ok = fflush(f) == 0;
    if (fclose(f) != 0)
        ok = false;
    if (!ok || rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

// Calls each record of a DNS message (answers, authority, additional) with its
// owner, type and RDATA place. False on malformed data.
static bool Records(const uint8_t* m, size_t length,
    const std::function<void(const std::string& owner, unsigned type, size_t offset, size_t size)>& each)
{
    if (length < 12)
        return false;
    size_t offset = 12;
    unsigned questions = (m[4] << 8) | m[5];
    unsigned records = ((m[6] << 8) | m[7]) + ((m[8] << 8) | m[9]) + ((m[10] << 8) | m[11]);
    for (unsigned i = 0; i < questions; ++i) {
        std::string ignored;
        if (!ReadName(m, length, offset, ignored) || (offset += 4) > length)
            return false;
    }
    for (unsigned i = 0; i < records; ++i) {
        std::string owner;
        if (!ReadName(m, length, offset, owner) || offset + 10 > length)
            return false;
        unsigned type = (m[offset] << 8) | m[offset + 1];
        unsigned size = (m[offset + 8] << 8) | m[offset + 9];
        offset += 10;
        if (offset + size > length)
            return false;
        each(Lower(owner), type, offset, size);
        offset += size;
    }
    return true;
}
static const char* const kSMBService = "_smb._tcp.local";
std::vector<Announced> ParseServiceAnswer(const uint8_t* m, size_t length, const std::string& source)
{
    std::vector<Announced> result;
    if (length < 12 || !(m[2] & 0x80))
        return result;
    std::vector<std::string> instances;
    std::map<std::string, std::string> targets, addresses;
    bool ok = Records(m, length, [&](const std::string& owner, unsigned type, size_t offset, size_t size) {
        std::string name;
        size_t at = offset;
        if (type == 12 && owner == kSMBService && ReadName(m, length, at, name))
            instances.push_back(Lower(name));
        else if (type == 33 && size > 6) {
            at = offset + 6; // priority, weight, port
            if (ReadName(m, length, at, name))
                targets[owner] = name;
        } else if (type == 1 && size == 4) {
            char text[INET_ADDRSTRLEN];
            if (inet_ntop(AF_INET, m + offset, text, sizeof(text)))
                addresses[owner] = text;
        }
    });
    if (!ok)
        return result;
    for (auto& instance : instances) {
        Announced a;
        auto t = targets.find(instance);
        if (t != targets.end()) {
            a.name = t->second;
            while (!a.name.empty() && a.name.back() == '.')
                a.name.pop_back();
            auto i = addresses.find(Lower(a.name));
            if (i != addresses.end())
                a.address = i->second;
            std::string lower = Lower(a.name);
            if (!SafeName(a.name) || lower.size() <= 6 || lower.compare(lower.size() - 6, 6, ".local") != 0)
                a.name.clear();
        }
        if (a.address.empty())
            a.address = source;
        result.push_back(a);
    }
    return result;
}
std::vector<std::string> ParseNameQueryAnswer(const uint8_t* m, size_t length)
{
    std::vector<std::string> result;
    size_t offset = 12;
    std::string ignored;
    if (length < 12 || !(m[2] & 0x80) || (m[3] & 0x0f) || ((m[6] << 8) | m[7]) == 0
        || !ReadName(m, length, offset, ignored) || offset + 10 > length)
        return result;
    size_t size = (m[offset + 8] << 8) | m[offset + 9];
    offset += 10;
    for (size_t at = offset; at + 6 <= offset + size && at + 6 <= length; at += 6) {
        char text[INET_ADDRSTRLEN];
        if (inet_ntop(AF_INET, m + at + 2, text, sizeof(text)) && strcmp(text, "0.0.0.0"))
            result.push_back(text);
    }
    return result;
}

// Sends every packet at once from one socket, and again after a while, and
// passes every reply that arrives in time to each, with its sender.
static void Collect(const std::vector<std::pair<sockaddr_in, std::vector<uint8_t>>>& packets, int timeoutMs,
    const std::function<void(const uint8_t*, size_t, const std::string&)>& each)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
        return;
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));
    unsigned char ttl = 255;
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    auto start = std::chrono::steady_clock::now();
    auto deadline = start + std::chrono::milliseconds(timeoutMs);
    auto again = start + std::chrono::milliseconds(timeoutMs / 3);
    bool repeated = false;
    for (auto& p : packets)
        sendto(fd, p.second.data(), p.second.size(), 0, (const sockaddr*)&p.first, sizeof(p.first));
    for (;;) {
        auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
            break;
        if (!repeated && now >= again) {
            repeated = true; // one more time, for a datagram lost on Wi-Fi
            for (auto& p : packets)
                sendto(fd, p.second.data(), p.second.size(), 0, (const sockaddr*)&p.first, sizeof(p.first));
        }
        auto until = repeated ? deadline : std::min(deadline, again);
        int left = (int)std::chrono::duration_cast<std::chrono::milliseconds>(until - now).count();
        pollfd p { fd, POLLIN, 0 };
        if (poll(&p, 1, std::max(left, 1)) <= 0)
            continue;
        uint8_t m[4096];
        sockaddr_in from { };
        socklen_t size = sizeof(from);
        ssize_t got = recvfrom(fd, m, sizeof(m), 0, (sockaddr*)&from, &size);
        char text[INET_ADDRSTRLEN];
        if (got > 0 && inet_ntop(AF_INET, &from.sin_addr, text, sizeof(text)))
            each(m, got, text);
    }
    close(fd);
}
static sockaddr_in Destination(uint32_t ip, uint16_t port)
{
    sockaddr_in a { };
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(ip);
    return a;
}
static std::vector<uint8_t> Question(const std::string& name, uint16_t type)
{
    std::vector<uint8_t> query { 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0 };
    size_t start = 0;
    while (start < name.size()) {
        size_t dot = name.find('.', start);
        if (dot == std::string::npos)
            dot = name.size();
        query.push_back((uint8_t)(dot - start));
        query.insert(query.end(), name.begin() + start, name.begin() + dot);
        start = dot + 1;
    }
    query.insert(query.end(), { 0, (uint8_t)(type >> 8), (uint8_t)type, 0x80, 1 }); // QU: answer unicast
    return query;
}
// DNS-SD browse for SMB services (Macs, Linux and NAS with Avahi or Bonjour).
static std::vector<Announced> BrowseMulticastDNS(int timeoutMs)
{
    std::vector<Announced> found;
    Collect({ { Destination(0xe00000fb, 5353), Question(kSMBService, 12) } }, timeoutMs,
        [&](const uint8_t* m, size_t length, const std::string& from) {
            for (auto& a : ParseServiceAnswer(m, length, from))
                found.push_back(a);
        });
    return found;
}
// NetBIOS name queries broadcast on each network (Windows, Samba's nmbd): the
// wildcard name, the default workgroup and the browse masters' name.
static std::vector<std::string> BroadcastNetBIOS(const std::vector<Network>& networks, int timeoutMs)
{
    std::vector<std::pair<sockaddr_in, std::vector<uint8_t>>> packets;
    std::vector<std::vector<uint8_t>> questions {
        NetBIOSPacket(0x0110, NetBIOSName("*", 0x00, '\0'), 0x20),
        NetBIOSPacket(0x0110, NetBIOSName("WORKGROUP", 0x00, ' '), 0x20),
        NetBIOSPacket(0x0110, NetBIOSName("\x01\x02__MSBROWSE__\x02", 0x01, ' '), 0x20),
    };
    std::set<uint32_t> targets { INADDR_BROADCAST };
    for (auto& n : networks)
        if (uint32_t b = BroadcastAddress(n))
            targets.insert(b);
    uint16_t id = 0x5253;
    for (auto t : targets)
        for (auto q : questions) {
            q[0] = (uint8_t)(id >> 8);
            q[1] = (uint8_t)id++;
            packets.push_back({ Destination(t, 137), q });
        }
    std::vector<std::string> found;
    Collect(packets, timeoutMs, [&](const uint8_t* m, size_t length, const std::string& from) {
        auto answer = ParseNameQueryAnswer(m, length);
        if (answer.empty())
            return;
        found.push_back(from);
        for (auto& a : answer)
            found.push_back(a);
    });
    return found;
}
// WS-Discovery probe (Windows' network discovery, wsdd on Samba servers).
static std::vector<std::string> ProbeWSDiscovery(int timeoutMs)
{
    std::random_device random;
    char id[40];
    snprintf(id, sizeof(id), "%08x-%04x-4%03x-8%03x-%04x%08x", (unsigned)random(), (unsigned)random() & 0xffff,
        (unsigned)random() & 0xfff, (unsigned)random() & 0xfff, (unsigned)random() & 0xffff, (unsigned)random());
    std::string probe = std::string("<?xml version=\"1.0\" encoding=\"utf-8\"?>"
        "<soap:Envelope xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
        "xmlns:wsa=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\" "
        "xmlns:wsd=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\" "
        "xmlns:wsdp=\"http://schemas.xmlsoap.org/ws/2006/02/devprof\"><soap:Header>"
        "<wsa:To>urn:schemas-xmlsoap-org:ws:2005:04:discovery</wsa:To>"
        "<wsa:Action>http://schemas.xmlsoap.org/ws/2005/04/discovery/Probe</wsa:Action>"
        "<wsa:MessageID>urn:uuid:") + id + "</wsa:MessageID></soap:Header><soap:Body><wsd:Probe>"
        "<wsd:Types>wsdp:Device</wsd:Types></wsd:Probe></soap:Body></soap:Envelope>";
    std::vector<std::string> found;
    Collect({ { Destination(0xeffffffa, 3702), std::vector<uint8_t>(probe.begin(), probe.end()) } }, timeoutMs,
        [&](const uint8_t* m, size_t length, const std::string& from) {
            std::string reply((const char*)m, length);
            if (reply.find("ProbeMatches") != std::string::npos)
                found.push_back(from);
        });
    return found;
}

std::string DiscoveryReport::Summary() const
{
    char text[256];
    snprintf(text, sizeof(text), "cache %d, saved %d, mDNS %d, NetBIOS %d, WS-Discovery %d, ARP table %d, %s %d",
        cached, saved, mdns, netbios, wsd, neighbors, sweepRan ? "sweep" : "no sweep", swept);
    return text;
}

DiscoveryReport Discover(const std::vector<Network>& networks, const std::vector<std::string>& extra, Sweep sweep,
    int64_t sweepEvery, std::atomic<bool>& cancel, const FoundServer& found, const Progress& progress)
{
    DiscoveryReport report;
    std::string path = DiscoveryCachePath();
    DiscoveryCache cache = LoadDiscoveryCache(path);
    std::mutex lock;
    std::map<std::string, std::string> servers; // address -> name, all found in this pass
    std::set<std::string> tried;
    auto Learn = [&](const std::string& address, const std::string& name) {
        if (name.empty())
            return;
        std::string lower = Lower(name);
        std::lock_guard<std::mutex> l(namesLock);
        addresses[lower] = address;
        // Pinned like HostName pins it: only a name announced over mDNS.
        if (lower.size() > 6 && lower.compare(lower.size() - 6, 6, ".local") == 0)
            names[address] = name;
    };
    auto add = [&](const std::string& address, const std::string& name, const char* how, int& count) {
        // Called one at a time (ProbeAll serializes).
        if (servers.count(address)) {
            if (servers[address].empty())
                servers[address] = name;
            return;
        }
        servers[address] = name;
        ++count;
        Learn(address, name);
        try {
            found(address, name, how);
        } catch (...) {
        }
    };
    // 1. Servers seen before on these networks, and saved servers: one probe each.
    std::map<std::string, std::string> cachedNames;
    std::vector<std::string> first;
    for (auto& s : cache.servers) {
        uint32_t ip;
        if (ParseIP(s.address, ip) && OnNetworks(networks, ip) && tried.insert(s.address).second) {
            first.push_back(s.address);
            cachedNames[s.address] = s.name;
        }
    }
    for (auto& host : extra) {
        if (cancel)
            break;
        std::string address = ResolveHost(host);
        uint32_t ip;
        if (ParseIP(address, ip)) {
            if (tried.insert(address).second)
                first.push_back(address);
        }
    }
    try {
        ProbeAll(first, 4, cancel, [&](const std::string& a) {
            if (cachedNames.count(a))
                add(a, cachedNames[a], "cache", report.cached);
            else
                add(a, "", "saved", report.saved);
        });
    } catch (...) {
    }
    // 2. Asked of the network at once, about two seconds in all.
    std::vector<Announced> mdns;
    std::vector<std::string> netbios, wsd;
    std::set<uint32_t> neighbors;
    if (!cancel && !networks.empty()) {
        std::vector<std::thread> asks;
        auto ask = [&](std::function<void()> f) {
            try {
                asks.emplace_back(f);
            } catch (...) {
                f();
            }
        };
        ask([&] { mdns = BrowseMulticastDNS(2000); });
        ask([&] { netbios = BroadcastNetBIOS(networks, 2000); });
        ask([&] { wsd = ProbeWSDiscovery(2000); });
        for (auto& t : asks)
            t.join();
        ArpTable(&neighbors, nullptr);
    }
    std::map<std::string, std::pair<std::string, const char*>> candidates; // address -> name, method
    auto candidate = [&](const std::string& address, const std::string& name, const char* how) {
        uint32_t ip;
        if (!ParseIP(address, ip) || !OnNetworks(networks, ip))
            return;
        if (servers.count(address)) {
            if (servers[address].empty() && !name.empty()) {
                servers[address] = name; // a name for a server found above
                Learn(address, name);
            }
            return;
        }
        if (!candidates.count(address))
            candidates[address] = { name, how };
        else if (candidates[address].first.empty())
            candidates[address].first = name;
    };
    for (auto& a : mdns)
        candidate(a.address, a.name, "mdns");
    for (auto& a : netbios)
        candidate(a, "", "netbios");
    for (auto& a : wsd)
        candidate(a, "", "wsd");
    for (auto a : neighbors)
        candidate(IP(a), "", "arp");
    std::vector<std::string> second;
    for (auto& c : candidates)
        if (tried.insert(c.first).second) // else probed above, and it did not answer
            second.push_back(c.first);
    try {
        ProbeAll(second, 4, cancel, [&](const std::string& a) {
            auto& c = candidates[a];
            std::string how = c.second;
            int& count = how == "mdns" ? report.mdns
                : how == "netbios"     ? report.netbios
                : how == "wsd"         ? report.wsd
                                       : report.neighbors;
            add(a, c.first, c.second, count);
        });
    } catch (...) {
    }
    // 3. The whole network: when asked, or when nothing at all was found and
    // the network was not swept lately.
    int64_t now = Now();
    bool run = sweep == Sweep::Always;
    if (sweep == Sweep::IfNothing && servers.empty() && !networks.empty()) {
        run = true;
        if (sweepEvery > 0)
            for (auto& n : networks)
                for (auto& s : cache.sweeps)
                    if (s.first == n.label && now - s.second >= 0 && now - s.second < sweepEvery)
                        run = false;
    }
    if (run && !cancel && !networks.empty()) {
        report.sweepRan = true;
        try {
            Scan(networks, cancel, [&](const std::string& a) {
                std::string name = cachedNames.count(a) ? cachedNames[a] : std::string();
                add(a, name, "sweep", report.swept);
            }, progress ? progress : Progress([](uint64_t, uint64_t) { }));
        } catch (...) {
        }
    }
    // Names for the cache: those the methods gave, else what HostName finds.
    for (auto& s : servers)
        if (s.second.empty() && !cancel) {
            std::string name = HostName(s.first);
            if (name != s.first)
                s.second = name;
        }
    // Saved again, merged with what another R SMB program may have written meanwhile.
    DiscoveryCache fresh = LoadDiscoveryCache(path);
    std::map<std::string, KnownServer> merged;
    for (auto& s : fresh.servers)
        merged[s.address] = s;
    for (auto& s : servers) {
        auto& k = merged[s.first];
        k.address = s.first;
        if (!s.second.empty())
            k.name = s.second;
        k.seen = now;
    }
    DiscoveryCache out;
    for (auto& m : merged)
        if (now - m.second.seen < 60 * 24 * 3600) // forgotten after 60 days unseen
            out.servers.push_back(m.second);
    std::sort(out.servers.begin(), out.servers.end(),
        [](const KnownServer& a, const KnownServer& b) { return a.seen > b.seen; });
    if (out.servers.size() > 64)
        out.servers.resize(64);
    for (auto& s : fresh.sweeps) {
        bool again = false;
        if (report.sweepRan)
            for (auto& n : networks)
                again |= n.label == s.first;
        if (!again && now - s.second < 60 * 24 * 3600)
            out.sweeps.push_back(s);
    }
    if (report.sweepRan && !cancel)
        for (auto& n : networks)
            out.sweeps.push_back({ n.label, now });
    SaveDiscoveryCache(path, out);
    return report;
}
}
