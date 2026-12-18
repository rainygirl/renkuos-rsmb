#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace smb {
struct Location {
    std::string host, share, path;
    std::string URL() const;
    Location Parent() const;
    Location Child(const std::string& name) const;
    static Location Parse(const std::string& text);
    // Parse without exceptions: false with the reason in error. (Exceptions are
    // never caught on RenkuOS arm64 so far - they end the program - so the volume
    // and the settings window's own paths use only this.)
    static bool TryParse(const std::string& text, Location& result, std::string& error);
};
bool SafeName(const std::string& name);
struct Entry {
    std::string name;
    bool directory = false;
    uint64_t size = 0, modified = 0;
};
struct Credentials {
    std::string user, password, domain;
};
struct Network {
    std::string label;
    uint32_t first, last;
};
std::vector<Network> LocalNetworks();
// The directed broadcast address of a network (its last address + 1), or 0 for /31 and /32.
uint32_t BroadcastAddress(const Network& network);
Network ParseNetwork(const std::string& cidr);
// LocalNetworks without exceptions: false when the interfaces cannot be read.
bool TryLocalNetworks(std::vector<Network>& result);
using Found = std::function<void(const std::string&)>;
using Progress = std::function<void(uint64_t, uint64_t)>;
// The whole-network sweep: an SMB probe of every address of the networks, a
// few at a time. On Haiku each address is first sent one small datagram and
// only the addresses that answered ARP are probed. Throws only when the
// callbacks do.
void Scan(const std::vector<Network>& networks, std::atomic<bool>& cancel, const Found& found,
    const Progress& progress);

// Servers found before, kept between logins in R SMB's settings folder
// (RSMB_servers; RSMB_DISCOVERY_CACHE overrides the path): probed first and
// directly, before anything is asked of the network.
struct KnownServer {
    std::string address, name;
    int64_t seen = 0; // time(), when it last answered
};
struct DiscoveryCache {
    std::vector<KnownServer> servers;
    std::vector<std::pair<std::string, int64_t>> sweeps; // network label, when it was swept
};
std::string DiscoveryCachePath();
DiscoveryCache LoadDiscoveryCache(const std::string& path);
bool SaveDiscoveryCache(const std::string& path, const DiscoveryCache& cache);
enum class Sweep {
    Never, // the cache, the saved servers and the cheap methods only
    IfNothing, // and the whole network when none of those found a server
    Always, // and the whole network ("Scan whole network")
};
struct DiscoveryReport {
    int cached = 0, saved = 0, mdns = 0, netbios = 0, wsd = 0, neighbors = 0, swept = 0;
    bool sweepRan = false;
    std::string Summary() const;
};
// One discovery pass, lightest first:
//  1. the servers in the cache that are on these networks, and saved (extra)
//     servers, each probed directly;
//  2. mDNS/DNS-SD (_smb._tcp), a NetBIOS name query broadcast and a
//     WS-Discovery probe, at once, and the hosts already in the ARP table;
//     each new address that answered is probed;
//  3. the sweep (Scan), per sweep. With IfNothing, a network swept less than
//     sweepEvery seconds ago is not swept again (0: no limit).
// found gets each server once: its address, a name when the method gave one
// ("nas.local"), and the method ("cache", "saved", "mdns", "netbios", "wsd",
// "arp", "sweep"). The cache is updated. No exceptions.
using FoundServer = std::function<void(const std::string& address, const std::string& name, const char* how)>;
DiscoveryReport Discover(const std::vector<Network>& networks, const std::vector<std::string>& extra, Sweep sweep,
    int64_t sweepEvery, std::atomic<bool>& cancel, const FoundServer& found, const Progress& progress);
// Parsers of the cheap methods' answers (tests).
struct Announced {
    std::string address, name;
};
// An mDNS response to a _smb._tcp.local PTR question, from source: the servers
// in it (address from its A record, else source; name its SRV target).
std::vector<Announced> ParseServiceAnswer(const uint8_t* m, size_t length, const std::string& source);
// A NetBIOS name query response: the addresses in its answer.
std::vector<std::string> ParseNameQueryAnswer(const uint8_t* m, size_t length);
bool IsSMBNegotiateResponse(const uint8_t* bytes, size_t length);
bool ProbeSMB(const std::string& host, uint16_t port = 445, int timeoutMs = 650);
// Haiku has no mDNS resolver, so a Mac's "name.local" would go to unicast DNS.
// Returns the IPv4 address from an mDNS query, or the host unchanged.
std::string ResolveHost(const std::string& host, int timeoutMs = 1500);
// Name of a discovered IPv4 host, as Finder would show it: "name.local" from an mDNS
// reverse lookup (Macs, Linux), else the NetBIOS name (Windows). Returns the address
// itself when neither answers. Names found here also resolve through ResolveHost.
std::string HostName(const std::string& address);
// Opens an SMB2 session (a libsmb2 smb2_context*) on host/share. Tries NTLM, then
// Kerberos for Mac accounts without "Windows File Sharing". On failure returns
// nullptr with a negative errno in status and the server's message in error.
void* Connect(const std::string& host, const std::string& share, const Credentials& auth, int& status,
    std::string& error);
// The share names of a server, without exceptions: 0, or a negative errno
// (-EACCES for a refused login) with the server's message in error.
int ListShares(const std::string& host, const Credentials& auth, std::vector<std::string>& names,
    std::string& error);
class Client {
public:
    Client(const Location&, const Credentials&);
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    std::vector<Entry> List(const Location&, std::atomic<bool>& cancel);
    void Download(const std::string& remote, const std::string& local, std::atomic<bool>& cancel,
        const Progress& progress);
    void Upload(const std::string& local, const std::string& remote, std::atomic<bool>& cancel,
        const Progress& progress);

private:
    void* context = nullptr;
};
}
