#pragma once
#include "Core.h"
#include "Paths.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>
#include <stdexcept>
#include <cerrno>
#include <spawn.h>
#include <sys/wait.h>
#ifndef RSMB_FUSE
#include <KeyStore.h>
#else
#include <OS.h>
#include <fcntl.h>
#include <image.h>
#include <poll.h>
#include <signal.h>
#endif
namespace rsmb {
constexpr const char* Signature = "application/x-vnd.R-SMB";
constexpr const char* MountPoint = "/R SMB Network";
struct Server {
    std::string host, user, domain, share;
    // Connected at login and again after the network changes (RSMB --watch).
    bool autoConnect = true;
};
// A share or server opened often, opened in Tracker with one double-click.
// It logs in with its server's login (one per server, password in KeyStore);
// opening a favorite saved with another user switches the server to that user.
struct Favorite {
    std::string name, host, share, user, domain;
};
struct Settings {
    bool enabled = false;
    std::vector<Server> servers;
    std::vector<Favorite> favorites;
};
inline std::string ConfigPath()
{
    return "/boot/home/config/settings/RSMB_volume.conf";
}
inline std::string Hex(const std::string& s)
{
    const char* d = "0123456789abcdef";
    std::string o;
    for (unsigned char c : s) {
        o += d[c >> 4];
        o += d[c & 15];
    }
    return o.empty() ? "-" : o;
}
// No exceptions here or in Load() and Auth(): on RenkuOS arm64 a thrown
// exception is never caught and ends the program, and in the volume a request
// that never returns.
inline bool Unhex(const std::string& s, std::string& o)
{
    o.clear();
    if (s == "-")
        return true;
    if (s.size() % 2)
        return false;
    for (size_t i = 0; i < s.size(); i += 2) {
        auto a = std::string("0123456789abcdef").find(s[i]),
             b = std::string("0123456789abcdef").find(s[i + 1]);
        if (a > 15 || b > 15)
            return false;
        o += char(a * 16 + b);
    }
    return true;
}
inline Settings Load()
{
    Settings s;
    std::ifstream f(ConfigPath());
    std::string line;
    while (std::getline(f, line)) {
        std::istringstream r(line);
        std::string k, a, b, c, d, e;
        r >> k;
        if (k == "enabled") {
            r >> a;
            s.enabled = a == "1";
        } else if (k == "server" && r >> a >> b >> c >> d) {
            Server v;
            if (!Unhex(a, v.host) || !Unhex(b, v.user) || !Unhex(c, v.domain) || !Unhex(d, v.share))
                continue;
            // A fifth field, which 0.4 ignores: 0 = do not reconnect by itself.
            if (r >> e)
                v.autoConnect = e != "0";
            if (smb::SafeName(v.host))
                s.servers.push_back(v);
        } else if (k == "favorite" && r >> a >> b >> c >> d >> e) {
            // Added in 0.6; earlier versions skip the line.
            Favorite v;
            if (!Unhex(a, v.name) || !Unhex(b, v.host) || !Unhex(c, v.share) || !Unhex(d, v.user)
                || !Unhex(e, v.domain))
                continue;
            if (!v.name.empty() && smb::SafeName(v.host) && (v.share.empty() || smb::SafeName(v.share)))
                s.favorites.push_back(v);
        }
    }
    return s;
}
inline int Save(const Settings& s)
{
    std::string tmp = ConfigPath() + ".XXXXXX";
    int fd = mkstemp(&tmp[0]);
    if (fd < 0)
        return -1;
    FILE* f = fdopen(fd, "w");
    if (!f) {
        close(fd);
        unlink(tmp.c_str());
        return -1;
    }
    fprintf(f, "enabled %d\n", s.enabled);
    for (auto& r : s.servers)
        fprintf(f, "server %s %s %s %s %d\n", Hex(r.host).c_str(), Hex(r.user).c_str(), Hex(r.domain).c_str(),
            Hex(r.share).c_str(), r.autoConnect ? 1 : 0);
    for (auto& v : s.favorites)
        fprintf(f, "favorite %s %s %s %s %s\n", Hex(v.name).c_str(), Hex(v.host).c_str(), Hex(v.share).c_str(),
            Hex(v.user).c_str(), Hex(v.domain).c_str());
    bool ok = fflush(f) == 0;
    if (ok)
        ok = fsync(fileno(f)) == 0;
    if (fclose(f) != 0)
        ok = false;
    int result = ok ? rename(tmp.c_str(), ConfigPath().c_str()) : -1;
    if (result)
        unlink(tmp.c_str());
    return result;
}
#ifndef RSMB_FUSE
inline smb::Credentials Auth(const std::string& host)
{
    smb::Credentials a;
    for (auto& r : Load().servers)
        if (r.host == host) {
            a.user = r.user;
            a.domain = r.domain;
            break;
        }
    if (!a.user.empty()) {
        BPasswordKey key;
        BKeyStore store;
        std::string id = "RSMB:" + host;
        if (store.GetKey(B_KEY_TYPE_PASSWORD, id.c_str(), a.user.c_str(), key) == B_OK && key.Password())
            a.password = key.Password();
    }
    return a;
}
inline status_t Password(const Server& r, const char* password)
{
    BKeyStore store;
    std::string id = "RSMB:" + r.host;
    BPasswordKey old;
    if (store.GetKey(B_KEY_TYPE_PASSWORD, id.c_str(), r.user.c_str(), old) == B_OK) {
        auto e = store.RemoveKey(old);
        if (e != B_OK)
            return e;
    }
    BPasswordKey key(password, B_KEY_PURPOSE_NETWORK, id.c_str(), r.user.c_str());
    return store.AddKey(key);
}
#else
// Credential helper has the native Interface Kit ABI. No password in argv or files.
// The helper uses the Interface Kit; the volume stays in its own process.
// failure, when given: 0, -EACCES when the KeyStore refused, or -ETIMEDOUT when
// the helper did not answer (early at login it sometimes does not) - then the
// caller should not log in without the password, which the server would take
// for a wrong one.
inline smb::Credentials Auth(const std::string& host, int* failure = nullptr)
{
    if (failure)
        *failure = 0;
    smb::Credentials a;
    for (auto& r : Load().servers)
        if (r.host == host) {
            a.user = r.user;
            a.domain = r.domain;
            break;
        }
    if (a.user.empty())
        return a;
    // Any failure: the user without a password, which the server refuses -
    // the request fails with EACCES instead of never returning.
    auto fail = [&](const char* why, int code = -ETIMEDOUT) {
        fprintf(stderr, "R SMB credentials for %s: %s\n", host.c_str(), why);
        fflush(stderr);
        if (failure)
            *failure = code;
        return a;
    };
    // Started with load_image, not posix_spawn: Haiku's posix_spawn forks, and
    // a fork of this many-threaded server could hang in the child before the
    // helper ran (spinning on a lock another thread held), and this request
    // with it. The helper writes to the pipe whose number it is given.
    int fd[2];
    if (pipe(fd))
        return fail("no pipe");
    fcntl(fd[0], F_SETFD, FD_CLOEXEC);
    std::string out = std::to_string(fd[1]);
    const char* program = ProgramPath();
    const char* args[] = { program, "--auth", host.c_str(), out.c_str(), nullptr };
    thread_id helper = load_image(4, args, const_cast<const char**>(environ));
    close(fd[1]);
    if (helper < 0) {
        close(fd[0]);
        return fail("helper not started");
    }
    team_id team = -1;
    thread_info info;
    if (get_thread_info(helper, &info) == B_OK)
        team = info.team;
    resume_thread(helper);
    // A KeyStore question waits for the user; past 25 s the request fails and
    // is tried again later (the watcher probes for 30 s).
    std::string output;
    char buf[256];
    bigtime_t deadline = system_time() + 25000000;
    bool timedOut = false;
    for (;;) {
        pollfd waiting { fd[0], POLLIN, 0 };
        int ready = poll(&waiting, 1, 1000);
        if (ready < 0 && errno != EINTR)
            break;
        if (ready > 0) {
            ssize_t n = read(fd[0], buf, sizeof(buf));
            if (n <= 0)
                break;
            if (output.size() < 65536)
                output.append(buf, n);
        }
        if (system_time() > deadline) {
            timedOut = true;
            break;
        }
    }
    close(fd[0]);
    if (timedOut) {
        if (team >= 0)
            kill_team(team);
        return fail("no answer from the helper in time");
    }
    status_t status = B_OK;
    if (wait_for_thread(helper, &status) != B_OK || status != 0)
        return fail("access denied", -EACCES);
    std::istringstream lines(output);
    std::string line, tag, u, p, d;
    bool found = false;
    while (!found && std::getline(lines, line)) {
        std::istringstream r(line);
        found = r >> tag >> u >> p >> d && tag == "auth";
    }
    smb::Credentials got;
    if (!found || !Unhex(u, got.user) || !Unhex(p, got.password) || !Unhex(d, got.domain))
        return fail("no answer from the helper");
    return got;
}
#endif
}
