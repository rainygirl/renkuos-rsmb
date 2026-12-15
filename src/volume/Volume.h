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
// Stops a running RSMB --watch (before the package is removed or upgraded).
void StopWatch();
} // namespace rsmb
