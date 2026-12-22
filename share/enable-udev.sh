#!/bin/sh
set -eu

RULE=/etc/udev/rules.d/99-weact-console.rules
DISABLED=${RULE}.disabled

if [ "$(id -u)" -ne 0 ]; then
    echo "Run this script as root (sudo $0)." >&2
    exit 1
fi

if [ -e "$RULE" ]; then
    echo "WeAct Console udev autostart is already enabled."
elif [ -e "$DISABLED" ]; then
    mv -- "$DISABLED" "$RULE"
else
    echo "WeAct Console udev rule not found; reinstall the package first." >&2
    exit 1
fi

udevadm control --reload-rules
echo "WeAct Console udev autostart enabled. Reconnect the display to start it."
