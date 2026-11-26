#!/bin/sh
# Removes hbtray (binary, autostart entry, udev rule).
cd "$(dirname "$0")"
pkill -x hbtray 2>/dev/null
make uninstall
sudo rm -f /etc/udev/rules.d/70-hbtray-steelseries.rules
echo "hbtray removed."
