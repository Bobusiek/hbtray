#!/bin/sh
# hbtray installer: builds, installs, adds autostart and SteelSeries dongle access.
set -e
cd "$(dirname "$0")"
make install
make install-udev
pkill -x hbtray 2>/dev/null || true
setsid "$HOME/.local/bin/hbtray" >/dev/null 2>&1 &
echo "Done - the headphone battery icon is in your system tray."
