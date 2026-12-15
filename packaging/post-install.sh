#!/bin/sh
# Mount right after "pkgman install"; an upgrade keeps an earlier Disable.
/boot/system/apps/RSMB/RSMB --installed || true
# Keep the shares connected from now on; at each login the launch job starts it.
/boot/system/apps/RSMB/RSMB --watch < /dev/null > /dev/null 2>&1 &
