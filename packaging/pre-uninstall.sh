#!/bin/sh
# Stop the watcher and unmount before the files go away. A busy volume stays
# mounted until reboot.
/boot/system/apps/RSMB/RSMB --stop-watch || true
/boot/system/apps/RSMB/RSMB --unmount || true
