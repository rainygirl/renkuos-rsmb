// When to check the saved shares again, and when to give up on one; and
// telling a wake from sleep from an ordinary pass of the watcher's loop. No Haiku
// calls and no clock of its own: the watcher (Watch.cpp) feeds it the time,
// the network signature and each probe's outcome, so tests/ReconnectTest.cpp
// can replay network changes on any host.
#pragma once
#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace rsmb {
struct ReconnectPolicy {
    int64_t settleMs = 3000; // after the network changes, before the first probe
    int64_t firstRetryMs = 10000; // then twice as long each time
    int64_t maxRetryMs = 160000;
    int maxAttempts = 5; // then only every idleRetryMs, quietly
    int64_t idleRetryMs = 600000; // a share given up on: a server that was off may be back
    int64_t keepAliveMs = 300000; // a connected share: replaces a session the server dropped before anyone waits on it
};

enum class Outcome { Ok, Unreachable, Denied };

class ReconnectPlanner {
public:
    explicit ReconnectPlanner(ReconnectPolicy policy = ReconnectPolicy())
        : policy(policy)
    {
    }

    // The shares to keep connected, by key. New ones are checked once the
    // network is up; ones no longer listed are forgotten.
    void SetShares(const std::vector<std::string>& keys, int64_t now)
    {
        std::map<std::string, Share> next;
        for (auto& k : keys) {
            auto i = shares.find(k);
            if (i != shares.end())
                next[k] = i->second;
            else {
                Share s;
                s.next = now + policy.settleMs;
                next[k] = s;
            }
        }
        shares.swap(next);
    }

    // The current network signature; "" means there is no network, and then
    // nothing is probed and no failure is counted.
    void SetNetwork(const std::string& signature, int64_t now)
    {
        if (signature == network)
            return;
        network = signature;
        ++changes;
        Arm(now);
    }

    // The machine woke from sleep, or the watcher did not run for a long
    // time: every session may be gone even if the network looks the same.
    void Wake(int64_t now)
    {
        ++wakes;
        Arm(now);
    }

    // A login was saved: try again the shares given up on or refused, quietly.
    void RetryFailed(int64_t now)
    {
        for (auto& s : shares)
            if (s.second.gaveUp || s.second.denied) {
                s.second.attempts = 0;
                s.second.gaveUp = s.second.denied = s.second.inFlight = false;
                s.second.event = false;
                s.second.next = now + policy.settleMs;
            }
    }

    bool Online() const { return !network.empty(); }
    int Changes() const { return changes; }
    int Wakes() const { return wakes; }

    // Shares whose probe is due now.
    std::vector<std::string> Due(int64_t now)
    {
        std::vector<std::string> due;
        if (!Online())
            return due;
        for (auto& s : shares)
            if (!s.second.inFlight && !s.second.denied && s.second.next <= now) {
                s.second.inFlight = true;
                due.push_back(s.first);
            }
        return due;
    }

    // The outcome of one probe. True when this is a lasting failure worth a
    // notification: a share that was connected earlier and could not be
    // reconnected after every retry that followed a network change or a wake,
    // or a login the server refused. A server that simply is not on this
    // network (a laptop away from home), or one that went away while nothing
    // changed here, stays quiet.
    bool Report(const std::string& key, Outcome outcome, int64_t now)
    {
        auto i = shares.find(key);
        if (i == shares.end())
            return false;
        Share& s = i->second;
        s.inFlight = false;
        if (outcome == Outcome::Ok) {
            s.attempts = 0;
            s.ok = s.wasOk = true;
            s.gaveUp = s.denied = s.notified = s.event = false;
            s.next = now + policy.keepAliveMs;
            return false;
        }
        s.ok = false;
        ++s.attempts;
        // A refused login is not retried: the password will not get better, and
        // repeated attempts can lock a domain account.
        if (outcome == Outcome::Denied) {
            s.denied = true;
            bool lasting = !s.notified;
            s.notified = true;
            return lasting;
        }
        if (s.gaveUp || s.attempts >= policy.maxAttempts) {
            bool lasting = !s.gaveUp && !s.notified && s.wasOk && s.event;
            if (lasting)
                s.notified = true;
            s.gaveUp = true;
            s.next = now + policy.idleRetryMs;
            return lasting;
        }
        int64_t wait = policy.firstRetryMs;
        for (int n = 1; n < s.attempts && wait < policy.maxRetryMs; ++n)
            wait *= 2;
        s.next = now + std::min(wait, policy.maxRetryMs);
        return false;
    }

    bool Connected(const std::string& key) const
    {
        auto i = shares.find(key);
        return i != shares.end() && i->second.ok;
    }
    // Given up after every retry (tried again only now and then), or refused.
    bool GaveUp(const std::string& key) const
    {
        auto i = shares.find(key);
        return i != shares.end() && (i->second.gaveUp || i->second.denied);
    }
    int Attempts(const std::string& key) const
    {
        auto i = shares.find(key);
        return i == shares.end() ? 0 : i->second.attempts;
    }
    // When the next probe is due, for sleeping until then (max when none is).
    int64_t NextDue() const
    {
        int64_t next = std::numeric_limits<int64_t>::max();
        if (Online())
            for (auto& s : shares)
                if (!s.second.inFlight && !s.second.denied)
                    next = std::min(next, s.second.next);
        return next;
    }

private:
    struct Share {
        int attempts = 0;
        int64_t next = 0;
        bool inFlight = false;
        bool ok = false; // connected at the last probe
        bool wasOk = false; // connected at some point in this session
        bool gaveUp = false; // every retry failed: tried again every idleRetryMs
        bool denied = false; // login refused: not tried until something changes
        bool event = true; // failing since a network change or a wake: may notify
        bool notified = false; // one notification until it connects again
    };
    void Arm(int64_t now)
    {
        for (auto& s : shares) {
            s.second.attempts = 0;
            s.second.ok = s.second.gaveUp = s.second.denied = s.second.inFlight = false;
            s.second.event = true;
            s.second.next = now + policy.settleMs;
        }
    }
    ReconnectPolicy policy;
    std::map<std::string, Share> shares;
    std::string network;
    int changes = 0;
    int wakes = 0;
};

// Tells a sleep, or a long stall, from an ordinary pass: fed the monotonic and
// the wall clock (ms) at each pass, it reports a wake when the monotonic clock
// jumped well past the pass's expected length (the loop did not run), or when
// the wall clock moved away from the monotonic one (the monotonic clock stood
// still while the machine slept). A large clock change by hand looks the same,
// which costs one round of checks and nothing else.
class WakeDetector {
public:
    explicit WakeDetector(int64_t thresholdMs = 30000)
        : threshold(thresholdMs)
    {
    }
    // expectedMs < 0: the caller runs at no regular pace; only the drift counts.
    bool Sample(int64_t monotonicMs, int64_t wallMs, int64_t expectedMs = -1)
    {
        int64_t offset = wallMs - monotonicMs;
        bool woke = false;
        if (started) {
            int64_t drift = offset - lastOffset;
            if (drift > threshold || drift < -threshold)
                woke = true;
            if (expectedMs >= 0 && monotonicMs - lastMonotonic > expectedMs + threshold)
                woke = true;
        }
        started = true;
        lastOffset = offset;
        lastMonotonic = monotonicMs;
        return woke;
    }

private:
    int64_t threshold;
    bool started = false;
    int64_t lastOffset = 0;
    int64_t lastMonotonic = 0;
};
} // namespace rsmb
