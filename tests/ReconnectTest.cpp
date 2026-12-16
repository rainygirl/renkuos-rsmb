// Replays network changes through the reconnect planner (src/volume/Reconnect.h)
// without a network or Haiku:  make reconnect-test && ./reconnect-test
#include "NetworkSignature.h"
#include "volume/Reconnect.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace {
int failures = 0;
#define CHECK(x)                                                                                                  \
    do {                                                                                                          \
        if (!(x)) {                                                                                               \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #x);                                 \
            ++failures;                                                                                           \
        }                                                                                                         \
    } while (0)

using rsmb::Outcome;
using rsmb::ReconnectPlanner;

bool Has(const std::vector<std::string>& v, const std::string& s)
{
    for (auto& x : v)
        if (x == s)
            return true;
    return false;
}

void OfflineAtLogin()
{
    ReconnectPlanner p;
    p.SetShares({ "nas/media", "mac" }, 0);
    p.SetNetwork("", 0);
    CHECK(p.Due(10000).empty()); // nothing is probed without a network
    p.SetNetwork("wifi=192.0.2.5;", 20000);
    CHECK(p.Due(20000).empty()); // waits for the network to settle
    auto due = p.Due(23000);
    CHECK(due.size() == 2 && Has(due, "nas/media") && Has(due, "mac"));
    CHECK(p.Due(23000).empty()); // in flight until reported
    CHECK(!p.Report("nas/media", Outcome::Ok, 24000));
    CHECK(p.Connected("nas/media"));
}

void BackoffAndQuietGiveUp()
{
    ReconnectPlanner p;
    p.SetShares({ "away" }, 0);
    p.SetNetwork("wifi=192.0.2.2;", 0);
    int64_t t = 3000;
    int64_t expected[] = { 10000, 20000, 40000, 80000 };
    for (int i = 0; i < 4; ++i) {
        CHECK(p.Due(t).size() == 1);
        CHECK(!p.Report("away", Outcome::Unreachable, t));
        CHECK(p.Due(t + expected[i] - 1).empty());
        t += expected[i];
    }
    CHECK(p.Due(t).size() == 1);
    // Never connected in this session: given up without a notification.
    CHECK(!p.Report("away", Outcome::Unreachable, t));
    CHECK(p.GaveUp("away"));
    // Then only every ten minutes, quietly: a server that was off may be back.
    CHECK(p.Due(t + 600000 - 1).empty());
    t += 600000;
    CHECK(p.Due(t).size() == 1);
    CHECK(!p.Report("away", Outcome::Unreachable, t));
    CHECK(p.GaveUp("away"));
    CHECK(p.NextDue() == t + 600000);
    // The next network change tries again from the start.
    p.SetNetwork("eth=198.51.100.2;", t + 1);
    CHECK(p.Due(t + 1 + 3000).size() == 1);
    CHECK(p.Attempts("away") == 0);
}

void LostAfterNetworkChangeNotifiesOnce()
{
    ReconnectPlanner p;
    p.SetShares({ "nas/media" }, 0);
    p.SetNetwork("wifi=192.0.2.2;", 0);
    CHECK(p.Due(3000).size() == 1);
    p.Report("nas/media", Outcome::Ok, 3000);
    // Wi-Fi drops and comes back with another address.
    p.SetNetwork("", 5000);
    CHECK(p.Due(9000).empty());
    p.SetNetwork("wifi=192.0.2.9;", 10000);
    int64_t t = 13000;
    bool notified = false;
    for (int i = 0; i < 5; ++i) {
        auto due = p.Due(t);
        CHECK(due.size() == 1);
        notified = p.Report("nas/media", Outcome::Unreachable, t);
        CHECK(notified == (i == 4)); // only once every retry failed
        t += 200000;
    }
    // Another change, failing again: no second notification.
    p.SetNetwork("wifi=192.0.2.10;", t);
    t += 3000;
    for (int i = 0; i < 5; ++i) {
        CHECK(p.Due(t).size() == 1);
        CHECK(!p.Report("nas/media", Outcome::Unreachable, t));
        t += 200000;
    }
    // Once it connects, a later loss may notify again.
    p.SetNetwork("wifi=192.0.2.11;", t);
    t += 3000;
    CHECK(p.Due(t).size() == 1);
    p.Report("nas/media", Outcome::Ok, t);
    p.SetNetwork("wifi=192.0.2.12;", t);
    t += 3000;
    for (int i = 0; i < 5; ++i) {
        CHECK(p.Due(t).size() == 1);
        notified = p.Report("nas/media", Outcome::Unreachable, t);
        t += 200000;
    }
    CHECK(notified);
}

void RefusedLoginIsNotRetried()
{
    ReconnectPlanner p;
    p.SetShares({ "server/home" }, 0);
    p.SetNetwork("eth=192.0.2.2;", 0);
    CHECK(p.Due(3000).size() == 1);
    CHECK(p.Report("server/home", Outcome::Denied, 3000)); // notified at once
    CHECK(p.GaveUp("server/home"));
    CHECK(p.Due(10000000).empty());
}

void OptOutAndSettingsChanges()
{
    ReconnectPlanner p;
    p.SetShares({ "a", "b" }, 0);
    p.SetNetwork("eth=192.0.2.2;", 0);
    p.Due(3000);
    p.Report("a", Outcome::Ok, 3000);
    p.Report("b", Outcome::Ok, 3000);
    // "b" turned off in R SMB settings: forgotten; "c" added: checked soon.
    p.SetShares({ "a", "c" }, 4000);
    CHECK(p.Connected("a"));
    CHECK(!p.Connected("b"));
    auto due = p.Due(7000);
    CHECK(due.size() == 1 && due[0] == "c");
    p.SetNetwork("eth=192.0.2.3;", 8000);
    due = p.Due(11000);
    CHECK(due.size() == 2 && !Has(due, "b"));
}

void SameNetworkIsNoChange()
{
    ReconnectPlanner p;
    p.SetShares({ "a" }, 0);
    p.SetNetwork("eth=192.0.2.2;", 0);
    p.Due(3000);
    p.Report("a", Outcome::Ok, 3000);
    p.SetNetwork("eth=192.0.2.2;", 5000);
    CHECK(p.Due(100000).empty());
    CHECK(p.Changes() == 1);
}
void SleepAndWake()
{
    ReconnectPlanner p;
    p.SetShares({ "nas/media", "pc/docs" }, 0);
    p.SetNetwork("wifi=192.0.2.2;", 0);
    p.Due(3000);
    p.Report("nas/media", Outcome::Ok, 3000);
    p.Report("pc/docs", Outcome::Denied, 3000);
    // Asleep for an hour; Wi-Fi comes back with the same address, so the
    // signature never changes. The wake alone checks everything again,
    // the refused login included.
    p.Wake(3600000);
    CHECK(p.Wakes() == 1 && p.Changes() == 1);
    CHECK(!p.Connected("nas/media") && !p.GaveUp("pc/docs"));
    CHECK(p.Due(3600000).empty());
    auto due = p.Due(3603000);
    CHECK(due.size() == 2);
    // The server is still asleep itself: retried, then a notification, since
    // it was connected before the machine slept.
    int64_t t = 3603000;
    bool notified = false;
    for (int i = 0; i < 5; ++i) {
        if (i)
            CHECK(p.Due(t).size() == 1);
        notified = p.Report("nas/media", Outcome::Unreachable, t);
        t += 200000;
    }
    CHECK(notified);
}

void KeepAliveIsQuiet()
{
    ReconnectPlanner p;
    p.SetShares({ "nas/media" }, 0);
    p.SetNetwork("eth=192.0.2.2;", 0);
    p.Due(3000);
    p.Report("nas/media", Outcome::Ok, 3000);
    CHECK(p.NextDue() == 303000);
    CHECK(p.Due(302999).empty());
    // Checked every five minutes; the NAS was switched off meanwhile. Nothing
    // changed on this side, so giving up stays quiet...
    int64_t t = 303000;
    for (int i = 0; i < 5; ++i) {
        CHECK(p.Due(t).size() == 1);
        CHECK(!p.Report("nas/media", Outcome::Unreachable, t));
        t += 200000;
    }
    CHECK(p.GaveUp("nas/media"));
    // ...and when it is switched on again, the next idle retry finds it.
    t += 600000;
    CHECK(p.Due(t).size() == 1);
    p.Report("nas/media", Outcome::Ok, t);
    CHECK(p.Connected("nas/media") && !p.GaveUp("nas/media"));
}

void SavedLoginRetriesRefused()
{
    ReconnectPlanner p;
    p.SetShares({ "server/home", "other" }, 0);
    p.SetNetwork("eth=192.0.2.2;", 0);
    p.Due(3000);
    CHECK(p.Report("server/home", Outcome::Denied, 3000));
    p.Report("other", Outcome::Ok, 3000);
    p.RetryFailed(10000);
    auto due = p.Due(13000);
    CHECK(due.size() == 1 && due[0] == "server/home");
    // Refused again with the new password: no second notification.
    CHECK(!p.Report("server/home", Outcome::Denied, 13000));
}

void WakeDetection()
{
    rsmb::WakeDetector w(30000);
    int64_t mono = 1000, wall = 1700000000000LL;
    CHECK(!w.Sample(mono, wall, 2000));
    for (int i = 0; i < 100; ++i) { // ordinary passes, a little late at times
        mono += 2000 + (i % 7) * 300;
        wall += 2000 + (i % 7) * 300 + (i % 3);
        CHECK(!w.Sample(mono, wall, 2000));
    }
    // Monotonic clock stood still for an hour while asleep; the wall clock went on.
    mono += 2000;
    wall += 3600000;
    CHECK(w.Sample(mono, wall, 2000));
    CHECK(!w.Sample(mono + 2000, wall + 2000, 2000));
    // Monotonic clock kept counting through the sleep: the pass took an hour.
    mono += 3600000;
    wall += 3600000 + 2000;
    CHECK(w.Sample(mono, wall, 2000));
    // The volume samples at no regular pace: a long quiet spell is no wake...
    rsmb::WakeDetector v(30000);
    CHECK(!v.Sample(0, 5000));
    CHECK(!v.Sample(7200000, 7205000));
    // ...but a jump between the clocks is.
    CHECK(v.Sample(7300000, 7305000 + 600000));
}
} // namespace

int main()
{
    OfflineAtLogin();
    BackoffAndQuietGiveUp();
    LostAfterNetworkChangeNotifiesOnce();
    RefusedLoginIsNotRetried();
    OptOutAndSettingsChanges();
    SameNetworkIsNoChange();
    SleepAndWake();
    KeepAliveIsQuiet();
    SavedLoginRetriesRefused();
    WakeDetection();
    // The real signature of this machine: stable between two reads.
    std::string a = rsmb::NetworkSignature(), b = rsmb::NetworkSignature();
    CHECK(a == b);
    printf("network signature: %zu interface(s)\n", size_t(std::count(a.begin(), a.end(), ';')));
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    puts("reconnect-test: all passed");
    return 0;
}
