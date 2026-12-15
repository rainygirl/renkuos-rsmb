// When to check the saved shares again, and when to give up on one. No Haiku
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
    int maxAttempts = 5; // then give up until the network changes again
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
        for (auto& s : shares) {
            s.second.attempts = 0;
            s.second.done = false;
            s.second.ok = false;
            s.second.next = now + policy.settleMs;
        }
    }

    bool Online() const { return !network.empty(); }
    int Changes() const { return changes; }

    // Shares whose probe is due now.
    std::vector<std::string> Due(int64_t now)
    {
        std::vector<std::string> due;
        if (!Online())
            return due;
        for (auto& s : shares)
            if (!s.second.done && s.second.next <= now) {
                s.second.next = std::numeric_limits<int64_t>::max(); // in flight
                due.push_back(s.first);
            }
        return due;
    }

    // The outcome of one probe. True when this is a lasting failure worth a
    // notification: a share that was connected earlier and could not be
    // reconnected after every retry, or a login the server refused. A server
    // that simply is not on this network (a laptop away from home) stays quiet.
    bool Report(const std::string& key, Outcome outcome, int64_t now)
    {
        auto i = shares.find(key);
        if (i == shares.end())
            return false;
        Share& s = i->second;
        if (outcome == Outcome::Ok) {
            s = Share();
            s.ok = s.wasOk = s.done = true;
            return false;
        }
        ++s.attempts;
        // A refused login is not retried: the password will not get better, and
        // repeated attempts can lock a domain account.
        if (outcome == Outcome::Denied || s.attempts >= policy.maxAttempts) {
            s.done = true;
            s.ok = false;
            bool lasting = !s.notified && (s.wasOk || outcome == Outcome::Denied);
            if (lasting)
                s.notified = true;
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
    bool GaveUp(const std::string& key) const
    {
        auto i = shares.find(key);
        return i != shares.end() && i->second.done && !i->second.ok;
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
                if (!s.second.done)
                    next = std::min(next, s.second.next);
        return next;
    }

private:
    struct Share {
        int attempts = 0;
        int64_t next = 0;
        bool ok = false; // connected since the last network change
        bool wasOk = false; // connected at some point in this session
        bool done = false; // connected, or given up until the network changes
        bool notified = false; // one notification until it connects again
    };
    ReconnectPolicy policy;
    std::map<std::string, Share> shares;
    std::string network;
    int changes = 0;
};
} // namespace rsmb
