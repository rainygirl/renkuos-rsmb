// R SMB virtual volume: /server/share/path -> SMB2/3. No local file mirroring.
//
// Failures are returned, never thrown: on RenkuOS arm64 an exception is not
// caught (it ends the thread that serves the request), and the program that
// made the request would wait for an answer forever.
#define FUSE_USE_VERSION 26
#include <fuse.h>
#include "Settings.h"
#include "NetworkSignature.h"
#include "Reconnect.h"
#include <smb2/smb2.h>
#include <smb2/libsmb2.h>
#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <sys/statvfs.h>
#include <fs_info.h>

namespace {
struct Path {
    std::vector<std::string> parts;
    bool ok = true; // false: a name the volume does not accept (EINVAL)
    explicit Path(const char* s)
    {
        std::string p = s ? s : "";
        size_t i = 0;
        while (i < p.size()) {
            if (p[i] == '/') {
                ++i;
                continue;
            }
            auto j = p.find('/', i);
            auto part = p.substr(i, j - i);
            if (!smb::SafeName(part) || part.find('\\') != std::string::npos) {
                ok = false;
                parts.clear();
                break;
            }
            parts.push_back(part);
            if (j == std::string::npos)
                break;
            i = j + 1;
        }
    }
    std::string remote() const
    {
        std::string r;
        for (size_t i = 2; i < parts.size(); ++i) {
            if (!r.empty())
                r += '/';
            r += parts[i];
        }
        return r;
    }
    std::string host() const
    {
        return parts.empty() ? std::string() : parts[0];
    }
    std::string share() const
    {
        return parts.size() < 2 ? std::string() : parts[1];
    }
};
// Bumped when the network changes or the machine wakes: every session made
// before is dead, including those still held by open files.
std::atomic<int> generation(0);
const bigtime_t kIdle = 30000000; // a session unused this long is checked before use
const int kEchoTimeout = 5; // s
const int kRequestTimeout = 12; // s, as smb::Connect sets it
struct Connection {
    smb2_context* c = nullptr;
    std::mutex lock; // libsmb2 contexts are not thread-safe
    std::atomic<bool> broken { false };
    int made = generation;
    bigtime_t used = system_time(); // under lock
    std::string key;
    bool Dead() const { return broken || made != generation; }
    // Under lock, before a request. A session left idle may have been dropped
    // by the server, a NAT or a sleep that the clocks did not show: one echo,
    // with a short time limit, tells before a real request waits out the long one.
    bool Alive()
    {
        if (Dead())
            return false;
        bigtime_t now = system_time();
        if (now - used > kIdle) {
            smb2_set_timeout(c, kEchoTimeout);
            int e = smb2_echo(c);
            smb2_set_timeout(c, kRequestTimeout);
            if (e) {
                fprintf(stderr, "R SMB %s: idle session did not answer (%d); a new one\n", key.c_str(), e);
                fflush(stderr);
                broken = true;
                return false;
            }
        }
        used = now;
        return true;
    }
    int status = 0; // of the login, when c is null
    Connection(const Path& p)
        : key(p.host() + "/" + p.share())
    {
        std::string error;
        bigtime_t started = system_time();
        int failure;
        auto auth = rsmb::Auth(p.host(), &failure);
        bigtime_t authorized = system_time();
        if (failure) {
            status = failure;
            return;
        }
        c = (smb2_context*)smb::Connect(p.host(), p.share(), auth, status, error);
        bigtime_t done = system_time();
        if (done - started > 3000000) {
            fprintf(stderr, "R SMB connect %s: slow, login %d ms, session %d ms\n", key.c_str(),
                int((authorized - started) / 1000), int((done - authorized) / 1000));
            fflush(stderr);
        }
        if (!c) {
            fprintf(stderr, "R SMB connect %s/%s failed (%d): %s\n", p.host().c_str(), p.share().c_str(), status,
                error.c_str());
            fflush(stderr);
            if (status >= 0 || status == -1)
                status = -EIO;
        }
    }
    ~Connection()
    {
        if (c)
            smb2_destroy_context(c);
    }
};
struct Handle {
    std::mutex lock; // taken before its session's lock, never after
    std::shared_ptr<Connection> connection;
    smb2fh* file;
    int flags;
    struct stat directory {};
    std::string path;
    Handle(std::shared_ptr<Connection> c, smb2fh* f, int flags, const char* path)
        : connection(std::move(c)), file(f), flags(flags), path(path ? path : "")
    {
    }
};
// state guards the maps only. Network I/O holds a per-connection lock, so a slow
// share or directory never blocks cached lookups from Tracker's window thread.
std::mutex state, hostsLock;
std::map<std::string, std::string> discovered; // shown name -> IPv4 address
std::set<std::string> covered; // addresses of saved servers: those are listed once, under the saved name
std::atomic<bool> stopping(false);
std::atomic<bool> rescan(false);
std::thread scanner;
std::mutex sleepLock;
std::condition_variable wake;
std::map<std::string, std::shared_ptr<Connection>> connections;
struct CachedStat { struct stat value; bigtime_t until; };
// Short-lived directory metadata prevents Tracker's per-entry paint/lookup from
// repeating SMB round trips. All access is under io; mutations clear the cache.
std::map<std::string, CachedStat> attributes;
void Remember(const std::string& path, const struct stat& st)
{
    std::lock_guard<std::mutex> l(state);
    if (attributes.size() >= 4096) attributes.clear();
    attributes[path] = { st, system_time() + 2000000 };
}
bool Cached(const std::string& path, struct stat* st)
{
    std::lock_guard<std::mutex> l(state);
    auto i = attributes.find(path);
    if (i == attributes.end() || i->second.until <= system_time())
        return false;
    *st = i->second.value;
    return true;
}
void Forget()
{
    std::lock_guard<std::mutex> l(state);
    attributes.clear();
}
ino_t settingsNode = 0;
// After a network change, or a wake from sleep, every session is dead or soon
// will be: drop them all at once - open files' too - rather than let each one
// fail on libsmb2's timeout, and look for servers on the new network. Checked
// at most once a second, from Connect.
void CheckNetwork()
{
    static std::mutex lock;
    static bigtime_t checked = 0;
    static std::string last;
    static bool known = false;
    static rsmb::WakeDetector clocks;
    bool woke;
    {
        std::lock_guard<std::mutex> l(lock);
        bigtime_t now = system_time();
        if (checked && now - checked < 1000000)
            return;
        checked = now;
        woke = clocks.Sample(now / 1000, real_time_clock_usecs() / 1000);
    }
    std::string now = rsmb::NetworkSignature();
    bool changed;
    {
        std::lock_guard<std::mutex> l(lock);
        changed = known && now != last;
        known = true;
        last = now;
    }
    if (!changed && !woke)
        return;
    fprintf(stderr, "R SMB: %s; new sessions from here on\n",
        changed ? "the network changed" : "woke from sleep");
    fflush(stderr);
    {
        std::lock_guard<std::mutex> l(state);
        ++generation;
        connections.clear();
        attributes.clear();
    }
    {
        std::lock_guard<std::mutex> l(sleepLock);
        rescan = true;
    }
    wake.notify_all();
}
// The session for p's share, made when there is none; null with the error set
// when the server cannot be reached or refuses the login.
std::shared_ptr<Connection> Connect(const Path& p, int& error)
{
    if (!p.ok || p.parts.size() < 2) {
        error = -EINVAL;
        return nullptr;
    }
    CheckNetwork();
    std::string key = p.host() + "/" + p.share();
    struct stat config { };
    stat(rsmb::ConfigPath().c_str(), &config); // Save() renames a new file: new inode
    {
        std::lock_guard<std::mutex> l(state);
        if (config.st_ino != settingsNode) {
            settingsNode = config.st_ino; // saved login: new sessions use it; open files keep theirs
            connections.clear();
        }
        auto i = connections.find(key);
        if (i != connections.end() && !i->second->Dead())
            return i->second;
    }
    auto c = std::make_shared<Connection>(p); // may take seconds; keep state free
    if (!c->c) {
        error = c->status;
        return nullptr;
    }
    std::lock_guard<std::mutex> l(state);
    auto i = connections.find(key);
    if (i != connections.end() && !i->second->Dead())
        return i->second;
    if (connections.size() > 64)
        connections.clear();
    connections[key] = c;
    return c;
}
int Error(int e)
{
    // On Haiku, POSIX-positive errno values are not Linux's small integers.
    if (e == 0)
        return 0;
    return e < 0 && e != -1 ? e : -EIO;
}
// Forgets a session that is dead, so the next call makes a new one.
void Drop(const std::shared_ptr<Connection>& c)
{
    c->broken = true;
    std::lock_guard<std::mutex> l(state);
    auto i = connections.find(c->key);
    if (i != connections.end() && i->second == c)
        connections.erase(i);
}
// The error of a request on c. Never reuse a broken session; mutations are not
// retried.
int Error(int e, const std::shared_ptr<Connection>& c)
{
    if (e == -1 || e == -EIO || e == -ECONNRESET || e == -ETIMEDOUT || e == -EPIPE || e == -ENOTCONN)
        Drop(c);
    return Error(e);
}
// A live session for p, locked. One found dead once its lock is free - a
// request on it failed meanwhile, or the network changed - is replaced before
// anything is sent on it, so calls queued behind a stuck request carry on, or
// fail, at once instead of each waiting out libsmb2's time limit in turn.
// On failure c is null and error says why.
struct Session {
    std::shared_ptr<Connection> c;
    std::unique_lock<std::mutex> l;
    int error = 0;
};
Session Open(const Path& p)
{
    Session s;
    for (int i = 0; i < 3; ++i) {
        auto c = Connect(p, s.error);
        if (!c)
            return s;
        std::unique_lock<std::mutex> l(c->lock);
        if (c->Alive()) {
            s.c = c;
            s.l = std::move(l);
            return s;
        }
        l.unlock();
        Drop(c);
    }
    s.error = -ENOTCONN;
    return s;
}
// The session of an open file, locked, with the file's own lock. When that
// session has died, a file only read is opened again on a new one, so a reader
// carries on once the server is back. A file open for writing fails at once
// with EIO instead of waiting: what it wrote before was acknowledged by the
// server, and the program can save again.
// On failure error is set and nothing is locked.
struct FileSession {
    std::unique_lock<std::mutex> file, session;
    int error = 0;
};
FileSession Lock(Handle* h)
{
    FileSession s;
    s.file = std::unique_lock<std::mutex>(h->lock);
    s.session = std::unique_lock<std::mutex>(h->connection->lock);
    if (h->connection->Alive())
        return s;
    s.session.unlock();
    Drop(h->connection);
    if ((h->flags & O_ACCMODE) != O_RDONLY) {
        s.file.unlock();
        s.error = -EIO;
        return s;
    }
    Path p(h->path.c_str());
    auto fresh = Open(p);
    smb2fh* f = nullptr;
    if (fresh.c) {
        f = smb2_open(fresh.c->c, p.remote().c_str(), O_RDONLY);
        if (!f)
            fresh.error = Error(errno > 0 ? -errno : -EIO, fresh.c);
    }
    if (!f) {
        s.file.unlock();
        s.error = fresh.error ? fresh.error : -EIO;
        return s;
    }
    fprintf(stderr, "R SMB %s: opened %s again on a new session\n", fresh.c->key.c_str(), p.remote().c_str());
    fflush(stderr);
    // The old smb2fh belongs to the dead context and goes with it.
    h->connection = fresh.c;
    h->file = f;
    s.session = std::move(fresh.l);
    return s;
}
template <class F> int Guard(F f)
{
    try {
        return f();
    } catch (int e) {
        return Error(e);
    } catch (const std::invalid_argument&) {
        return -EINVAL;
    } catch (const std::bad_alloc&) {
        return -ENOMEM;
    } catch (...) {
        return -EIO;
    }
}
void Directory(struct stat* st)
{
    memset(st, 0, sizeof(*st));
    st->st_mode = S_IFDIR | 0755;
    st->st_nlink = 2;
    st->st_uid = getuid();
    st->st_gid = getgid();
    st->st_blksize = 65536;
}
void Stat(const smb2_stat_64& s, struct stat* st)
{
    memset(st, 0, sizeof(*st));
    st->st_mode = (s.smb2_type == SMB2_TYPE_DIRECTORY ? S_IFDIR | 0755 : S_IFREG | 0644);
    st->st_nlink = s.smb2_nlink ? s.smb2_nlink : 1;
    st->st_size = s.smb2_size;
    st->st_ino = s.smb2_ino;
    st->st_atime = s.smb2_atime;
    st->st_mtime = s.smb2_mtime;
    st->st_ctime = s.smb2_ctime;
    st->st_uid = getuid();
    st->st_gid = getgid();
    st->st_blksize = 65536;
    st->st_blocks = (st->st_size + 511) / 512;
}
// Looks for servers to list at the top of the volume: at mount, after a
// network change or a wake, and every five minutes. Lightest first (see
// smb::Discover): the servers seen before and the saved ones, probed
// directly; mDNS, NetBIOS and WS-Discovery; the whole-network sweep only when
// none of those found anything and that network was not swept in the last
// day. (Until 0.6 every pass swept the whole network, every minute: on Wi-Fi
// that was hundreds of ARP questions each time.)
const int kPassEvery = 300; // s
const int64_t kSweepEvery = 24 * 3600; // s
void DiscoveryPass()
{
    auto settings = rsmb::Load();
    std::vector<smb::Network> nets;
    if (!smb::TryLocalNetworks(nets))
        nets.clear();
    std::vector<std::string> saved, found;
    for (auto& s : settings.servers)
        saved.push_back(s.host);
    bigtime_t started = system_time();
    auto report = smb::Discover(nets, saved, smb::Sweep::IfNothing, kSweepEvery, stopping,
        [&](const std::string& h, const std::string& name, const char*) {
            found.push_back(h); // Discover serializes this callback
            std::lock_guard<std::mutex> l(hostsLock);
            if (!name.empty()) {
                for (auto i = discovered.begin(); i != discovered.end();)
                    i = i->second == h && i->first != name ? discovered.erase(i) : std::next(i);
                discovered[name] = h;
                return;
            }
            bool named = false;
            for (auto& d : discovered)
                named |= d.second == h;
            if (!named)
                discovered[h] = h; // shown by address until its name is known
        },
        [](uint64_t, uint64_t) { });
    std::string networks;
    for (auto& n : nets)
        networks += (networks.empty() ? "" : " ") + n.label;
    fprintf(stderr, "R SMB discovery on %s: %d server(s) in %d ms (%s)\n",
        networks.empty() ? "no network" : networks.c_str(), int(found.size()),
        int((system_time() - started) / 1000), report.Summary().c_str());
    fflush(stderr);
    // Finder shows names, not addresses: mDNS for Macs and Linux, NetBIOS for Windows.
    for (auto& address : found) {
        if (stopping)
            break;
        auto name = smb::HostName(address);
        if (name == address)
            continue;
        std::lock_guard<std::mutex> l(hostsLock);
        for (auto i = discovered.begin(); i != discovered.end();)
            i = i->second == address && i->first != name ? discovered.erase(i) : std::next(i);
        discovered[name] = address;
    }
    std::set<std::string> covering;
    for (auto& s : settings.servers) {
        covering.insert(s.host);
        covering.insert(smb::ResolveHost(s.host));
    }
    std::lock_guard<std::mutex> l(hostsLock);
    covered = covering;
}
time_t CacheChanged()
{
    struct stat st { };
    return stat(smb::DiscoveryCachePath().c_str(), &st) == 0 ? st.st_mtime : 0;
}
void ScanLoop()
{
    bigtime_t last = 0;
    time_t cache = 0;
    bool first = true;
    while (!stopping) {
        // Servers another R SMB program found (the settings window, RSMB
        // --scan-network) are in the cache: a pass picks them up.
        bool due = first || rescan.exchange(false) || system_time() - last >= bigtime_t(kPassEvery) * 1000000
            || CacheChanged() != cache;
        if (due) {
            first = false;
            last = system_time();
            try {
                DiscoveryPass();
            } catch (...) {
            }
            cache = CacheChanged();
        }
        std::unique_lock<std::mutex> l(sleepLock);
        wake.wait_for(l, std::chrono::seconds(60), [] { return stopping.load() || rescan.load(); });
    }
}
int GetAttr(const char* path, struct stat* st)
{
    return Guard([&] {
        Path p(path);
        if (!p.ok)
            return -EINVAL;
        if (p.parts.size() < 2) {
            if (p.parts.size() == 1) {
                bool known;
                {
                    std::lock_guard<std::mutex> l(hostsLock);
                    known = discovered.count(p.host()) != 0;
                    for (auto& d : discovered)
                        known |= d.second == p.host(); // a discovered machine opened by address
                }
                auto saved = rsmb::Load();
                for (const auto& server : saved.servers)
                    if (server.host == p.host())
                        known = true;
                for (const auto& favorite : saved.favorites)
                    if (favorite.host == p.host())
                        known = true;
                if (!known)
                    return -ENOENT;
            }
            Directory(st);
            return 0;
        }
        if (Cached(path, st))
            return 0;
        auto session = Open(p);
        if (!session.c)
            return session.error;
        auto& c = session.c;
        smb2_stat_64 s { };
        int e = smb2_stat(c->c, p.remote().c_str(), &s);
        if (e) {
            fprintf(stderr, "R SMB stat failed (%d): %s\n", e, smb2_get_error(c->c));
            fflush(stderr);
            return Error(e, c);
        }
        Stat(s, st);
        Remember(path, *st);
        return 0;
    });
}
int FGetAttr(const char*, struct stat* st, fuse_file_info* fi)
{
    return Guard([&] {
        auto* h = (Handle*)fi->fh;
        if (!h->file) {
            *st = h->directory;
            return 0;
        }
        auto l = Lock(h);
        if (l.error)
            return l.error;
        smb2_stat_64 s { };
        int e = smb2_fstat(h->connection->c, h->file, &s);
        if (e)
            return Error(e, h->connection);
        Stat(s, st);
        return 0;
    });
}
struct Dir {
    std::mutex lock;
    std::string path;
    bool loaded = false;
    std::vector<std::pair<std::string, struct stat>> entries;
};
int LoadDirectory(Dir* d)
{
    Path p(d->path.c_str());
    if (!p.ok)
        return -EINVAL;
    const char* path = d->path.c_str();
    d->entries.clear();
        struct stat st;
        Directory(&st);
        d->entries.emplace_back(".", st);
        d->entries.emplace_back("..", st);
        if (p.parts.empty()) {
            std::set<std::string> names;
            {
                std::lock_guard<std::mutex> l(hostsLock);
                for (auto& d : discovered)
                    if (!covered.count(d.first) && !covered.count(d.second))
                        names.insert(d.first);
            }
            auto saved = rsmb::Load();
            for (auto& s : saved.servers)
                names.insert(s.host);
            for (auto& f : saved.favorites)
                names.insert(f.host);
            for (auto& n : names)
                d->entries.emplace_back(n, st);
        } else if (p.parts.size() == 1) {
            std::set<std::string> names;
            auto saved = rsmb::Load();
            for (auto& s : saved.servers)
                if (s.host == p.host() && !s.share.empty())
                    names.insert(s.share);
            for (auto& f : saved.favorites)
                if (f.host == p.host() && !f.share.empty())
                    names.insert(f.share);
            std::vector<std::string> listed;
            std::string error;
            int failure;
            auto auth = rsmb::Auth(p.host(), &failure);
            int e = failure ? failure : smb::ListShares(p.host(), auth, listed, error);
            for (auto& n : listed)
                if (n != "IPC$")
                    names.insert(n);
            if (e) {
                fprintf(stderr, "R SMB share list %s failed (%d): %s\n", p.host().c_str(), e, error.c_str());
                fflush(stderr);
                if (names.empty())
                    return e == -EACCES ? -EACCES : e == -ETIMEDOUT ? -ETIMEDOUT : -EIO;
            }
            for (auto& n : names)
                d->entries.emplace_back(n, st);
        } else {
            auto session = Open(p);
            if (!session.c)
                return session.error;
            auto& c = session.c;
            auto* dir = smb2_opendir(c->c, p.remote().c_str());
            if (!dir)
                return Error(-EIO, c);
            while (auto* e = smb2_readdir(c->c, dir))
                if (smb::SafeName(e->name)) {
                    Stat(e->st, &st);
                    std::string child(path);
                    if (child.back() != '/') child += '/';
                    Remember(child + e->name, st);
                    d->entries.emplace_back(e->name, st);
                }
            smb2_closedir(c->c, dir);
        }
    d->loaded = true;
    return 0;
}
int OpenDir(const char* path, fuse_file_info* fi)
{
    // Tracker initializes the iterator while holding its window lock. Defer SMB
    // enumeration to readdir, which its population worker calls without that lock.
    Path validate(path);
    if (!validate.ok)
        return -EINVAL;
    auto* d = new (std::nothrow) Dir;
    if (!d)
        return -ENOMEM;
    d->path = path;
    fi->fh = (uint64_t)d;
    return 0;
}

int ReadDir(const char*, void* buf, fuse_fill_dir_t fill, off_t offset, fuse_file_info* fi)
{
    return Guard([&] {
        auto* d = (Dir*)fi->fh;
        std::lock_guard<std::mutex> l(d->lock);
        if (offset < 0)
            return -EINVAL;
        if (!d->loaded) {
            int error = LoadDirectory(d);
            if (error) return error;
        }
        for (size_t i = offset; i < d->entries.size(); ++i)
            if (fill(buf, d->entries[i].first.c_str(), &d->entries[i].second, i + 1))
                break;
        return 0;
    });
}
int ReleaseDir(const char*, fuse_file_info* fi)
{
    delete (Dir*)fi->fh;
    fi->fh = 0;
    return 0;
}
int OpenFile(const char* path, fuse_file_info* fi)
{
    return Guard([&] {
        Path p(path);
        if (!p.ok)
            return -EINVAL;
        struct stat known;
        bool directory = p.parts.size() < 2;
        if (directory)
            Directory(&known);
        else if (Cached(path, &known) && S_ISDIR(known.st_mode))
            directory = true; // Tracker opens folders it just listed: no round trip
        if (directory) {
            if ((fi->flags & O_ACCMODE) != O_RDONLY || (fi->flags & (O_TRUNC | O_CREAT)))
                return -EISDIR;
            auto* h = new Handle(nullptr, nullptr, fi->flags, path);
            h->directory = known;
            fi->fh = (uint64_t)h;
            return 0;
        }
        auto session = Open(p);
        if (!session.c)
            return session.error;
        auto& c = session.c;
        smb2_stat_64 info {};
        int e = smb2_stat(c->c, p.remote().c_str(), &info);
        if (e && e != -ENOENT)
            return Error(e, c);
        if (!e && info.smb2_type == SMB2_TYPE_DIRECTORY) {
            if ((fi->flags & O_ACCMODE) != O_RDONLY || (fi->flags & (O_TRUNC | O_CREAT)))
                return -EISDIR;
            auto* h = new Handle(nullptr, nullptr, fi->flags, path);
            Stat(info, &h->directory);
            fi->fh = (uint64_t)h;
            return 0;
        }
        if (fi->flags & (O_CREAT | O_TRUNC)) Forget();
        auto* f = smb2_open(c->c, p.remote().c_str(), fi->flags);
        if (!f) {
            int failure = errno;
            fprintf(stderr, "R SMB open failed (flags=%x, errno=%d): %s\n", fi->flags, failure,
                smb2_get_error(c->c));
            fflush(stderr);
            return Error(failure > 0 ? -failure : -EIO, c);
        }
        fi->fh = (uint64_t)new Handle(c, f, fi->flags, path);
        fi->direct_io = 1;
        return 0;
    });
}
int Create(const char* p, mode_t, fuse_file_info* fi)
{
    fi->flags |= O_CREAT;
    return OpenFile(p, fi);
}
int Release(const char*, fuse_file_info* fi)
{
    return Guard([&] {
        std::unique_ptr<Handle> h((Handle*)fi->fh);
        fi->fh = 0;
        if (!h->file)
            return 0;
        std::lock_guard<std::mutex> file(h->lock);
        std::lock_guard<std::mutex> session(h->connection->lock);
        if (!h->connection->Alive())
            return 0; // the server closed it with its session
        return Error(smb2_close(h->connection->c, h->file), h->connection);
    });
}
int Read(const char*, char* data, size_t size, off_t offset, fuse_file_info* fi)
{
    return Guard([&] {
        if (offset < 0)
            return -EINVAL;
        auto* h = (Handle*)fi->fh;
        if (!h->file) return -EISDIR;
        size_t want = std::min<size_t>(size, 65536);
        bigtime_t started = system_time();
        int n;
        bool dropped;
        {
            auto l = Lock(h);
            if (l.error)
                return l.error;
            n = smb2_pread(h->connection->c, h->file, (uint8_t*)data, want, offset);
            if (n >= 0)
                return n;
            n = Error(n, h->connection);
            dropped = h->connection->Dead();
        }
        // A read that failed at once on a session the server dropped (it
        // restarted, or the machine slept) is tried once more on a new one; one
        // that took the full time limit is not, so a missing server costs one wait.
        if (!dropped || (h->flags & O_ACCMODE) != O_RDONLY || system_time() - started > 2000000)
            return n;
        auto l = Lock(h);
        if (l.error)
            return l.error;
        n = smb2_pread(h->connection->c, h->file, (uint8_t*)data, want, offset);
        return n < 0 ? Error(n, h->connection) : n;
    });
}
int Write(const char*, const char* data, size_t size, off_t offset, fuse_file_info* fi)
{
    return Guard([&] {
        Forget();
        if (offset < 0)
            return -EINVAL;
        auto* h = (Handle*)fi->fh;
        if (!h->file) return -EISDIR;
        auto l = Lock(h);
        if (l.error)
            return l.error;
        if (h->flags & O_APPEND) {
            smb2_stat_64 info { };
            int e = smb2_fstat(h->connection->c, h->file, &info);
            if (e)
                return Error(e, h->connection);
            offset = info.smb2_size;
        }
        size_t done = 0;
        while (done < size) {
            int n = smb2_pwrite(h->connection->c, h->file, (const uint8_t*)data + done,
                std::min<size_t>(size - done, 65536), offset + done);
            if (n <= 0)
                return done ? (int)done : (n ? Error(n, h->connection) : -EIO);
            done += n;
        }
        return (int)done;
    });
}
int Sync(const char*, int, fuse_file_info* fi)
{
    return Guard([&] {
        auto* h = (Handle*)fi->fh;
        if (!h->file)
            return 0;
        auto l = Lock(h);
        if (l.error)
            return l.error;
        return Error(smb2_fsync(h->connection->c, h->file), h->connection);
    });
}
int Flush(const char* p, fuse_file_info* fi)
{
    return Sync(p, 0, fi);
}
int Truncate(const char* path, off_t size)
{
    return Guard([&] {
        Forget();
        Path p(path);
        if (!p.ok)
            return -EINVAL;
        if (p.parts.size() < 3)
            return -EROFS;
        if (size < 0)
            return -EINVAL;
        auto session = Open(p);
        if (!session.c)
            return session.error;
        auto& c = session.c;
        return Error(smb2_truncate(c->c, p.remote().c_str(), size), c);
    });
}
int FTruncate(const char*, off_t size, fuse_file_info* fi)
{
    return Guard([&] {
        Forget();
        if (size < 0)
            return -EINVAL;
        auto* h = (Handle*)fi->fh;
        if (!h->file)
            return -EISDIR;
        auto l = Lock(h);
        if (l.error)
            return l.error;
        return Error(smb2_ftruncate(h->connection->c, h->file, size), h->connection);
    });
}
int Mkdir(const char* path, mode_t)
{
    return Guard([&] {
        Forget();
        Path p(path);
        if (!p.ok)
            return -EINVAL;
        if (p.parts.size() < 3)
            return -EROFS;
        auto session = Open(p);
        if (!session.c)
            return session.error;
        auto& c = session.c;
        return Error(smb2_mkdir(c->c, p.remote().c_str()), c);
    });
}
int Unlink(const char* path)
{
    return Guard([&] {
        Forget();
        Path p(path);
        if (!p.ok)
            return -EINVAL;
        if (p.parts.size() < 3)
            return -EROFS;
        auto session = Open(p);
        if (!session.c)
            return session.error;
        auto& c = session.c;
        return Error(smb2_unlink(c->c, p.remote().c_str()), c);
    });
}
int Rmdir(const char* path)
{
    return Guard([&] {
        Forget();
        Path p(path);
        if (!p.ok)
            return -EINVAL;
        if (p.parts.size() < 3)
            return -EROFS;
        auto session = Open(p);
        if (!session.c)
            return session.error;
        auto& c = session.c;
        auto* dir = smb2_opendir(c->c, p.remote().c_str());
        if (!dir)
            return -EIO;
        bool nonempty = false;
        while (auto* entry = smb2_readdir(c->c, dir))
            if (smb::SafeName(entry->name)) {
                nonempty = true;
                break;
            }
        smb2_closedir(c->c, dir);
        if (nonempty)
            return -ENOTEMPTY;
        return Error(smb2_rmdir(c->c, p.remote().c_str()), c);
    });
}
int Rename(const char* from, const char* to)
{
    return Guard([&] {
        Forget();
        Path a(from), b(to);
        if (!a.ok || !b.ok)
            return -EINVAL;
        if (a.parts.size() < 3 || b.parts.size() < 3)
            return -EROFS;
        if (a.host() != b.host() || a.share() != b.share())
            return -EXDEV;
        auto session = Open(a);
        if (!session.c)
            return session.error;
        auto& c = session.c;
        return Error(smb2_rename(c->c, a.remote().c_str(), b.remote().c_str()), c);
    });
}
int StatFS(const char* path, struct statvfs* st)
{
    return Guard([&] {
        memset(st, 0, sizeof(*st));
        st->f_bsize = st->f_frsize = 4096;
        st->f_namemax = 255;
        Path p(path);
        if (!p.ok)
            return -EINVAL;
        // Virtual network root spans servers: no meaningful aggregate free-space figure.
        if (p.parts.size() < 2) {
            st->f_blocks = st->f_bfree = st->f_bavail = UINT32_MAX;
            return 0;
        }
        auto session = Open(p);
        if (!session.c)
            return session.error;
        auto& c = session.c;
        struct smb2_statvfs s { };
        int e = smb2_statvfs(c->c, p.remote().c_str(), &s);
        if (e)
            return Error(e, c);
        st->f_bsize = s.f_bsize;
        st->f_frsize = s.f_frsize;
        st->f_blocks = s.f_blocks;
        st->f_bfree = s.f_bfree;
        st->f_bavail = s.f_bavail;
        return 0;
    });
}
int DriveInfo(const char*, int command, void* arg, fuse_file_info*, unsigned int, void*)
{
    if (command != FUSE_HAIKU_GET_DRIVE_INFO)
        return -ENOTTY;
    auto* info = static_cast<fs_info*>(arg);
    if (!info)
        return -EINVAL;
    memset(info, 0, sizeof(*info));
    info->flags = B_FS_IS_PERSISTENT | B_FS_IS_SHARED;
    info->block_size = 4096;
    info->io_size = 65536;
    // Tracker requires a positive free-space estimate before copying to a virtual volume.
    // The server's real per-share quota is enforced by each SMB write.
    info->total_blocks = info->free_blocks = UINT32_MAX;
    strcpy(info->volume_name, "R SMB");
    strcpy(info->fsh_name, "rsmb");
    return 0;
}
void* Init(fuse_conn_info* connection)
{
    if (connection->capable & FUSE_CAP_HAIKU_FUSE_EXTENSIONS)
        connection->want |= FUSE_CAP_HAIKU_FUSE_EXTENSIONS;
    stopping = false;
    scanner = std::thread(ScanLoop);
    return nullptr;
}
void Destroy(void*)
{
    stopping = true;
    wake.notify_all();
    if (scanner.joinable())
        scanner.join();
    std::lock_guard<std::mutex> l(state);
    connections.clear();
    attributes.clear();
}
}
int main(int argc, char** argv)
{
    fuse_operations op { };
    op.getattr = GetAttr;
    op.fgetattr = FGetAttr;
    op.opendir = OpenDir;
    op.readdir = ReadDir;
    op.releasedir = ReleaseDir;
    op.open = OpenFile;
    op.create = Create;
    op.release = Release;
    op.read = Read;
    op.write = Write;
    op.flush = Flush;
    op.fsync = Sync;
    op.truncate = Truncate;
    op.ftruncate = FTruncate;
    op.mkdir = Mkdir;
    op.unlink = Unlink;
    op.rmdir = Rmdir;
    op.rename = Rename;
    op.statfs = StatFS;
    op.ioctl = DriveInfo;
    op.init = Init;
    op.destroy = Destroy;
    return fuse_main(argc, argv, &op, nullptr);
}
