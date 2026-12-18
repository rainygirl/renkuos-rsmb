#include "Core.h"
#include <arpa/inet.h>
#include <cassert>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>
static void Invalid(const std::string& text)
{
    bool rejected = false;
    try {
        smb::Location::Parse(text);
    } catch (...) {
        rejected = true;
    }
    assert(rejected);
    // TryParse agrees, without throwing.
    smb::Location l;
    std::string error;
    assert(!smb::Location::TryParse(text, l, error) && !error.empty());
}
static void ProbeTest(bool valid, bool fragmented, bool shortReply)
{
    int server = socket(AF_INET, SOCK_STREAM, 0);
    assert(server >= 0);
    sockaddr_in addr { };
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(bind(server, (sockaddr*)&addr, sizeof(addr)) == 0);
    assert(listen(server, 1) == 0);
    socklen_t len = sizeof(addr);
    assert(getsockname(server, (sockaddr*)&addr, &len) == 0);
    std::thread peer([&] {
        int fd = accept(server, nullptr, nullptr);
        assert(fd >= 0);
        unsigned char request[112];
        size_t got = 0;
        while (got < sizeof(request)) {
            ssize_t n = recv(fd, request + got, sizeof(request) - got, 0);
            assert(n > 0);
            got += n;
        }
        assert(!memcmp(request + 4, "\xfeSMB", 4));
        assert(request[3] == 108);
        assert(request[68] == 36 && request[70] == 4);
        // Dialects follow the 36-byte request body: 0x0202 first, 0x0302 last.
        assert(request[104] == 2 && request[105] == 2 && request[110] == 2 && request[111] == 3);
        unsigned char response[68] { };
        response[3] = 64;
        memcpy(response + 4, valid ? "\xfeSMB" : "HTTP", 4);
        response[8] = 64;
        response[20] = 1;
        size_t count = shortReply ? 20 : sizeof(response);
        if (fragmented)
            for (size_t i = 0; i < count; ++i) {
                send(fd, response + i, 1, 0);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        else
            send(fd, response, count, 0);
        close(fd);
    });
    bool result = smb::ProbeSMB("127.0.0.1", ntohs(addr.sin_port), 500);
    assert(result == (valid && !shortReply));
    peer.join();
    close(server);
}
// A DNS name in wire format.
static void Name(std::vector<uint8_t>& m, const std::string& name)
{
    size_t start = 0;
    while (start < name.size()) {
        size_t dot = name.find('.', start);
        if (dot == std::string::npos)
            dot = name.size();
        m.push_back((uint8_t)(dot - start));
        m.insert(m.end(), name.begin() + start, name.begin() + dot);
        start = dot + 1;
    }
    m.push_back(0);
}
static void Record(std::vector<uint8_t>& m, const std::string& owner, uint16_t type, const std::vector<uint8_t>& data)
{
    Name(m, owner);
    m.insert(m.end(), { (uint8_t)(type >> 8), (uint8_t)type, 0x80, 1, 0, 0, 0x11, 0x94,
                          (uint8_t)(data.size() >> 8), (uint8_t)data.size() });
    m.insert(m.end(), data.begin(), data.end());
}
static void DiscoveryParsers()
{
    // mDNS answer: PTR to the instance, SRV to the host, A of the host.
    std::vector<uint8_t> m { 0, 0, 0x84, 0, 0, 0, 0, 1, 0, 0, 0, 2 };
    std::vector<uint8_t> instance, srv { 0, 0, 0, 0, 1, 0xbd }, a { 192, 0, 2, 20 };
    Name(instance, "Shelf._smb._tcp.local");
    Name(srv, "shelf.local");
    Record(m, "_smb._tcp.local", 12, instance);
    Record(m, "Shelf._smb._tcp.local", 33, srv);
    Record(m, "shelf.local", 1, a);
    auto found = smb::ParseServiceAnswer(m.data(), m.size(), "192.0.2.99");
    assert(found.size() == 1 && found[0].address == "192.0.2.20" && found[0].name == "shelf.local");
    // Without SRV and A records: the sender's address, no name.
    std::vector<uint8_t> bare { 0, 0, 0x84, 0, 0, 0, 0, 1, 0, 0, 0, 0 };
    Record(bare, "_smb._tcp.local", 12, instance);
    found = smb::ParseServiceAnswer(bare.data(), bare.size(), "192.0.2.21");
    assert(found.size() == 1 && found[0].address == "192.0.2.21" && found[0].name.empty());
    for (size_t n = 0; n < m.size(); ++n)
        smb::ParseServiceAnswer(m.data(), n, "192.0.2.99"); // truncated: no crash
    assert(smb::ParseServiceAnswer(bare.data(), bare.size() - 1, "x").empty());
    // NetBIOS positive name query response with two addresses.
    std::vector<uint8_t> nb { 0x52, 0x53, 0x85, 0x00, 0, 0, 0, 1, 0, 0, 0, 0, 32 };
    for (int i = 0; i < 32; ++i)
        nb.push_back('A');
    nb.insert(nb.end(), { 0, 0, 0x20, 0, 1, 0, 0, 0, 0, 0, 12, 0, 0, 192, 0, 2, 30, 0x80, 0, 192, 0, 2, 31 });
    auto addresses = smb::ParseNameQueryAnswer(nb.data(), nb.size());
    assert(addresses.size() == 2 && addresses[0] == "192.0.2.30" && addresses[1] == "192.0.2.31");
    nb[3] = 3; // name error
    assert(smb::ParseNameQueryAnswer(nb.data(), nb.size()).empty());
    for (size_t n = 0; n < nb.size(); ++n)
        smb::ParseNameQueryAnswer(nb.data(), n);
    // Broadcast addresses.
    assert(smb::BroadcastAddress(smb::ParseNetwork("198.51.100.77/24")) == 0xc63364ff);
    assert(smb::BroadcastAddress(smb::ParseNetwork("203.0.113.1/32")) == 0);
    // The cache: written and read back, names hex-encoded, junk skipped.
    std::string path = "/tmp/rsmb-core-test-cache." + std::to_string(getpid());
    smb::DiscoveryCache cache;
    cache.servers.push_back({ "192.0.2.20", "shelf.local", 1700000000 });
    cache.servers.push_back({ "192.0.2.30", "", 1700000001 });
    cache.sweeps.push_back({ "192.0.2.0/24", 1700000002 });
    assert(smb::SaveDiscoveryCache(path, cache));
    FILE* f = fopen(path.c_str(), "a");
    fputs("server not-an-address - 1\nserver 1.2.3.4 zz 1\ngarbage\n", f);
    fclose(f);
    auto back = smb::LoadDiscoveryCache(path);
    assert(back.servers.size() == 2 && back.servers[0].name == "shelf.local" && back.servers[1].name.empty());
    assert(back.servers[1].seen == 1700000001);
    assert(back.sweeps.size() == 1 && back.sweeps[0].first == "192.0.2.0/24" && back.sweeps[0].second == 1700000002);
    unlink(path.c_str());
    assert(smb::LoadDiscoveryCache(path).servers.empty());
}
int main(int argc, char** argv)
{
    signal(SIGPIPE, SIG_IGN);
    auto p = smb::Location::Parse("smb://nas/Shared%20Files/한글/a%23b.txt");
    assert(p.host == "nas" && p.share == "Shared Files" && p.path == "한글/a#b.txt");
    assert(smb::Location::Parse(p.URL()).path == p.path);
    assert(p.Parent().path == "한글");
    assert(p.Parent().Parent().path.empty());
    assert(p.Parent().Parent().Parent().share.empty());
    assert(smb::Location::Parse("nas").Child("Share").Child("A B").URL() == "smb://nas/Share/A%20B");
    for (auto text : { "", "smb://", "smb://user:secret@nas/share", "nas/share/..", "nas/share/%2fetc",
             "nas/share/%00", "nas/share/%", "nas/share/%5cfoo" })
        Invalid(text);
    auto n = smb::ParseNetwork("192.168.8.77/24");
    assert(n.first == 0xc0a80801 && n.last == 0xc0a808fe);
    auto one = smb::ParseNetwork("127.0.0.1/32");
    assert(one.first == one.last);
    auto two = smb::ParseNetwork("192.168.0.0/31");
    assert(two.last - two.first == 1);
    for (auto text : { "1.2.3.4/0", "1.2.3.4/33", "1.2.3.4/24oops", "bad/24" }) {
        bool rejected = false;
        try {
            smb::ParseNetwork(text);
        } catch (...) {
            rejected = true;
        }
        assert(rejected);
    }
    uint8_t response[68] { };
    response[3] = 64;
    memcpy(response + 4, "\xfeSMB", 4);
    response[8] = 64;
    response[20] = 1;
    assert(smb::IsSMBNegotiateResponse(response, sizeof(response)));
    for (size_t n = 0; n < 68; ++n)
        assert(!smb::IsSMBNegotiateResponse(response, n));
    response[12] = 1;
    assert(!smb::IsSMBNegotiateResponse(response, 68));
    response[12] = 0;
    response[20] = 0;
    assert(!smb::IsSMBNegotiateResponse(response, 68));
    response[20] = 1;
    response[16] = 3;
    assert(!smb::IsSMBNegotiateResponse(response, 68));
    response[16] = 0;
    response[3] = 10;
    assert(!smb::IsSMBNegotiateResponse(response, 68));
    if (argc > 1 && std::string(argv[1]) == "--network") {
        ProbeTest(true, false, false);
        ProbeTest(true, true, false);
        ProbeTest(false, false, false);
        ProbeTest(true, false, true);
        std::cout << "PASS: loopback negotiation, fragmented and truncated responses\n";
    }
    DiscoveryParsers();
    std::atomic<bool> cancel { true };
    int found = 0;
    smb::Scan({ one }, cancel, [&](const std::string&) { ++found; }, [](uint64_t, uint64_t) { });
    assert(found == 0);
    // Discover with nothing to ask and a cancelled pass: no servers, no sweep, no exception.
    setenv("RSMB_DISCOVERY_CACHE", ("/tmp/rsmb-core-test-discover." + std::to_string(getpid())).c_str(), 1);
    auto report = smb::Discover({}, {}, smb::Sweep::IfNothing, 0, cancel,
        [&](const std::string&, const std::string&, const char*) { ++found; }, nullptr);
    assert(found == 0 && !report.sweepRan);
    unlink(getenv("RSMB_DISCOVERY_CACHE"));
    std::cout << "PASS: URL validation, Unicode, traversal rejection, subnet bounds, SMB response "
                 "validation, cancellation, discovery parsers and cache\n";
}
