// Mounting the R SMB volume (Manager.cpp) and keeping it connected (Watch.cpp).
#pragma once
#include <OS.h>
#include <string>
#include <vector>

namespace rsmb {
bool Mounted();
// Runs a program and returns its exit status; with a timeout, kills it and
// returns ETIMEDOUT when it has not finished by then.
int RunCommand(const std::vector<std::string>& args, int timeoutMs = -1);
// The team serving the volume (its userlandfs_server), or -1.
team_id VolumeServer();
int MountVolume(int timeoutMs = -1);
int StopVolume();
// RSMB --watch: mounts the volume at login and keeps the saved shares
// connected across network changes. Runs until stopped.
int Watch();
// Checks a path in the volume - stat(), or reading a folder through when list
// is set - in a child process, so a server or a volume that does not answer
// never blocks the caller.
enum { kProbeOk = 0, kProbeFailed = 1, kProbeDenied = 2, kProbeTimedOut = 100 };
int ProbePath(const std::string& path, bool list, int timeoutMs);
// The team of the running RSMB --watch, or -1.
team_id WatchTeam();
// Stops a running RSMB --watch (before the package is removed or upgraded).
void StopWatch();
} // namespace rsmb
