// RSMB --watch: started at login by the package's launch job.
//
// Mounts the R SMB volume (what --restore did), then stays in the background
// and keeps the saved shares connected:
//
//  - It reads the network signature (NetworkSignature.h, one getifaddrs call)
//    every two seconds. When it changes - Wi-Fi or a cable back, a new
//    address - each saved share is opened through the volume again, which
//    makes the volume drop its dead sessions and log in anew.
//  - Every check runs in a child process with a time limit, so a server that
//    does not answer, or a volume that has stopped answering, never blocks
//    this loop. Tracker is never involved.
//  - A share that cannot be reached is retried a few times with growing waits
//    (Reconnect.h), then left alone until the network changes again. Only a
//    lasting failure is notified, once: a share that was connected earlier
//    and could not be reconnected, or a login the server refused.
//  - If the volume itself stops answering twice in a row, its userlandfs
//    server is stopped and the volume mounted again.
//  - A wake from sleep, or a long stall, counts like a network change even
//    when the network looks the same afterwards (Reconnect.h's WakeDetector:
//    the clocks drift apart, or a two-second pause lasted much longer).
//  - A connected share is checked again every five minutes, which replaces a
//    session the server or a NAT dropped before anyone has to wait on it; one
//    given up on is tried again every ten minutes, quietly.
//  - Favorites (R SMB settings) are kept connected like their server.
//
// It does nothing while the volume is turned off in Preferences > Network >
// R SMB, and skips each server whose "Connect at login and after network
// changes" is off in R SMB settings. Its log is ~/config/settings/RSMB-watch.log.
#include "Volume.h"
#include "NetworkSignature.h"
#include "Reconnect.h"
#include "Settings.h"
#include "Strings.h"
#include <OS.h>
#include <algorithm>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace rsmb {
namespace {
const char* const kWatchPort = "R SMB watch";
const char* const kLogPath = "/boot/home/config/settings/RSMB-watch.log";
const int kTick = 2000; // ms
const int kVolumeCheck = 30000;
const int kVolumeTimeout = 5000;
const int kShareTimeout = 30000; // a login can take a while; libsmb2 itself gives up after 12 s
const int kMountAttempts = 5;

FILE* logFile = nullptr;

void Log(const char* format, ...)
{
    if (!logFile)
        return;
    if (ftell(logFile) > 256 * 1024) {
        fclose(logFile);
        logFile = fopen(kLogPath, "w");
        if (!logFile)
            return;
    }
    char when[32];
    time_t now = time(nullptr);
    strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", localtime(&now));
    fprintf(logFile, "%s ", when);
    va_list args;
    va_start(args, format);
    vfprintf(logFile, format, args);
    va_end(args);
    fputc('\n', logFile);
    fflush(logFile);
}

enum { kOk = kProbeOk, kFailed = kProbeFailed, kDenied = kProbeDenied, kNotMounted = 3, kTimedOut = kProbeTimedOut };

// Probes that ran out of time. They are killed, and reaped here later, so
// none is left as a zombie; one stuck in the kernel goes when its call ends.
std::vector<pid_t> orphans;

void Reap()
{
    for (size_t i = 0; i < orphans.size();) {
        int status;
        pid_t r = waitpid(orphans[i], &status, WNOHANG);
        if (r == orphans[i] || (r < 0 && errno == ECHILD))
            orphans.erase(orphans.begin() + i);
        else
            ++i;
    }
}

int Classify(int e)
{
    return e == EACCES || e == EPERM ? kDenied : kFailed;
}

int StatBody(const std::string& path)
{
    struct stat st;
    return stat(path.c_str(), &st) == 0 ? kOk : Classify(errno);
}

int ListBody(const std::string& path)
{
    DIR* d = opendir(path.c_str());
    if (!d)
        return Classify(errno);
    errno = 0;
    while (readdir(d)) { }
    int e = errno;
    closedir(d);
    return e ? Classify(e) : kOk;
}

int MountedBody(const std::string& path)
{
    struct stat a, b;
    if (stat(path.c_str(), &a) != 0 || stat("/", &b) != 0)
        return kNotMounted;
    return a.st_dev != b.st_dev ? kOk : kNotMounted;
}

// Runs body(path) in a child process; kTimedOut when it does not finish in time.
int Probe(int (*body)(const std::string&), const std::string& path, int timeoutMs)
{
    pid_t pid = fork();
    if (pid < 0)
        return kFailed;
    if (pid == 0)
        _exit(body(path));
    bigtime_t deadline = system_time() + bigtime_t(timeoutMs) * 1000;
    for (;;) {
        int status;
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid)
            return WIFEXITED(status) ? WEXITSTATUS(status) : kFailed;
        if (r < 0 && errno != EINTR)
            return kFailed;
        if (system_time() >= deadline) {
            kill(pid, SIGKILL);
            orphans.push_back(pid);
            return kTimedOut;
        }
        snooze(50000);
    }
}

void Notify(const std::string& id, const BString& text)
{
    const char* args[] = { "/bin/notify", "--type", "error", "--group", "R SMB", "--title", "R SMB",
        "--messageID", id.c_str(), text.String(), nullptr };
    pid_t pid;
    int fd = open("/dev/null", O_RDWR);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (fd >= 0) {
        posix_spawn_file_actions_adddup2(&actions, fd, STDOUT_FILENO);
        posix_spawn_file_actions_adddup2(&actions, fd, STDERR_FILENO);
    }
    if (posix_spawn(&pid, args[0], &actions, nullptr, const_cast<char**>(args), environ) == 0)
        orphans.push_back(pid); // reaped by the loop; notify returns at once
    posix_spawn_file_actions_destroy(&actions);
    if (fd >= 0)
        close(fd);
}

std::string Key(const Server& s)
{
    return s.share.empty() ? s.host : s.host + "/" + s.share;
}

std::string Shown(const std::string& key)
{
    std::string s = "\\\\" + key;
    std::replace(s.begin(), s.end(), '/', '\\');
    return s;
}

int64_t Now()
{
    return system_time() / 1000;
}

// What the settings file looked like when it was last read.
struct Stamp {
    ino_t node = 0;
    time_t modified = 0;
    off_t size = -1;
    bool operator!=(const Stamp& o) const { return node != o.node || modified != o.modified || size != o.size; }
};

Stamp SettingsStamp()
{
    Stamp s;
    struct stat st;
    if (stat(ConfigPath().c_str(), &st) == 0) {
        s.node = st.st_ino;
        s.modified = st.st_mtime;
        s.size = st.st_size;
    }
    return s;
}

// Stops the volume's server so a volume that stopped answering can be mounted again.
void Recover()
{
    team_id team = VolumeServer();
    Log("the volume does not answer; restarting its server (team %d)", int(team));
    if (team >= 0) {
        kill_team(team);
        for (int i = 0; i < 50 && find_port("_userlandfs_rsmb_volume") >= 0; ++i)
            snooze(100000);
    }
    int e = RunCommand({ "/boot/system/bin/unmount", MountPoint }, 10000);
    if (e)
        Log("unmount after the restart: %d", e);
}
} // namespace

int ProbePath(const std::string& path, bool list, int timeoutMs)
{
    Reap();
    return Probe(list ? ListBody : StatBody, path, timeoutMs);
}

team_id WatchTeam()
{
    port_info info;
    return get_port_info(find_port(kWatchPort), &info) == B_OK ? info.team : -1;
}

void StopWatch()
{
    port_info info;
    if (get_port_info(find_port(kWatchPort), &info) == B_OK && info.team != getpid()) {
        kill_team(info.team);
        for (int i = 0; i < 20 && find_port(kWatchPort) >= 0; ++i)
            snooze(100000);
    }
}

int Watch()
{
    if (find_port(kWatchPort) >= 0)
        return 0; // one per session
    port_id port = create_port(1, kWatchPort);
    (void)port;
    logFile = fopen(kLogPath, "w");
    Log("R SMB watch started");

    ReconnectPlanner planner;
    WakeDetector clocks;
    auto sample = [&](int64_t expected) {
        return clocks.Sample(system_time() / 1000, real_time_clock_usecs() / 1000, expected);
    };
    sample(-1);
    int64_t waited = -1;
    Settings settings;
    Stamp stamp;
    stamp.size = -2; // read on the first pass
    std::string network = "?";
    int64_t nextVolumeCheck = 0;
    int64_t nextMount = 0;
    int mountFailures = 0;
    bool wantMount = true; // at login, and after the volume server went away
    bool everMounted = false;
    bool volumeUp = false;
    bool byHand = false; // unmounted from Tracker: not mounted again until the next login
    int hung = 0;

    for (;;) {
        Reap();
        bool woke = sample(waited);
        int64_t now = Now();

        Stamp current = SettingsStamp();
        if (current != stamp) {
            bool firstRead = stamp.size == -2;
            stamp = current;
            bool was = settings.enabled;
            settings = Load();
            std::vector<std::string> keys;
            if (settings.enabled) {
                for (auto& s : settings.servers)
                    if (s.autoConnect)
                        keys.push_back(Key(s));
                // A favorite share is kept connected along with its server.
                for (auto& f : settings.favorites)
                    for (auto& s : settings.servers)
                        if (s.host == f.host && s.autoConnect && !f.share.empty())
                            keys.push_back(f.host + "/" + f.share);
                std::sort(keys.begin(), keys.end());
                keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
            }
            bool first = firstRead || was != settings.enabled;
            planner.SetShares(keys, now);
            if (!first)
                planner.RetryFailed(now); // a login may have been saved
            Log("settings: volume %s, %d servers, %d favorites, %d kept connected", settings.enabled ? "on" : "off",
                int(settings.servers.size()), int(settings.favorites.size()), int(keys.size()));
            if (settings.enabled && !was) {
                wantMount = true; // turned on again: --enable mounts it, this covers a failure there
                mountFailures = 0;
                nextVolumeCheck = now;
            }
        }
        if (!settings.enabled) {
            sample(-1);
            snooze(bigtime_t(kTick) * 1000);
            waited = kTick;
            continue;
        }

        if (woke) {
            Log("woke from sleep, or the watcher was held up: checking every share again");
            planner.Wake(now);
            mountFailures = 0;
            nextMount = 0;
            nextVolumeCheck = now;
        }

        std::string signature = NetworkSignature();
        if (signature != network) {
            bool first = network == "?";
            network = signature;
            planner.SetNetwork(signature, now);
            int count = int(std::count(signature.begin(), signature.end(), ';'));
            Log(first ? "network: %d interfaces up" : "network changed: %d interfaces up", count);
            if (!first && !signature.empty()) {
                mountFailures = 0;
                nextMount = 0;
                nextVolumeCheck = now;
            }
        }

        if (now >= nextVolumeCheck) {
            nextVolumeCheck = now + kVolumeCheck;
            int r = Probe(MountedBody, MountPoint, kVolumeTimeout);
            if (r == kOk) {
                volumeUp = everMounted = true;
                wantMount = byHand = false;
                hung = mountFailures = 0;
            } else if (r == kTimedOut) {
                volumeUp = false;
                Log("the volume did not answer within %d s", kVolumeTimeout / 1000);
                if (++hung >= 2) {
                    hung = 0;
                    Recover();
                    wantMount = true;
                    nextMount = 0;
                    nextVolumeCheck = now; // mount again on the next pass
                }
            } else {
                volumeUp = false;
                hung = 0;
                // Unmounted from Tracker: its server is still running. Leave it
                // unmounted until the next login. Gone with its server: mount again.
                if (everMounted && !wantMount && !byHand) {
                    if (VolumeServer() < 0) {
                        Log("the volume's server went away");
                        wantMount = true;
                        nextMount = 0;
                    } else {
                        Log("the volume was unmounted by hand; leaving it so");
                        byHand = true;
                    }
                }
                if (wantMount && mountFailures < kMountAttempts && now >= nextMount) {
                    int e = MountVolume(20000);
                    if (e == 0) {
                        Log("mounted the volume");
                        volumeUp = everMounted = true;
                        wantMount = byHand = false;
                        mountFailures = 0;
                    } else {
                        ++mountFailures;
                        nextMount = now + (10000LL << std::min(mountFailures, 4));
                        nextVolumeCheck = std::min(nextVolumeCheck, nextMount);
                        Log("mount failed (%d), attempt %d of %d", e, mountFailures, kMountAttempts);
                        if (mountFailures == kMountAttempts)
                            Notify("rsmb-watch-mount",
                                T("The R SMB volume could not be mounted. See ~/config/settings/RSMB-mount.log."));
                    }
                }
            }
        }

        if (volumeUp) {
            for (auto& key : planner.Due(now)) {
                std::string path = std::string(MountPoint) + "/" + key;
                bool share = key.find('/') != std::string::npos;
                bool was = planner.Connected(key);
                int r = Probe(share ? StatBody : ListBody, path, kShareTimeout);
                Outcome outcome = r == kOk ? Outcome::Ok : r == kDenied ? Outcome::Denied : Outcome::Unreachable;
                bool lasting = planner.Report(key, outcome, Now());
                if (outcome == Outcome::Ok) {
                    if (!was)
                        Log("%s: connected", key.c_str());
                } else
                    Log("%s: %s (attempt %d)%s", key.c_str(),
                        r == kTimedOut ? "no answer" : r == kDenied ? "login refused" : "not reachable",
                        planner.Attempts(key), planner.GaveUp(key) ? ", trying again now and then" : "");
                if (lasting) {
                    BString text;
                    text.SetToFormat(T(outcome == Outcome::Denied
                            ? "%s refused the saved login. Check it in Preferences > Network > R SMB."
                            : "Could not reconnect to %s after the network changed. Open it in the R SMB volume "
                              "to try again."),
                        Shown(key).c_str());
                    Notify("rsmb-watch-" + key, text);
                }
            }
        }

        int64_t wait = kTick;
        int64_t due = planner.NextDue();
        if (volumeUp && due > now && due - now < wait)
            wait = due - now;
        waited = std::max<int64_t>(wait, 100);
        sample(-1); // the probes above may have taken a while: only the pause below counts
        snooze(bigtime_t(waited) * 1000);
    }
}
} // namespace rsmb
