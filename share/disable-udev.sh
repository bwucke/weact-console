#!/bin/sh
set -eu

RULE=/etc/udev/rules.d/99-weact-console.rules
DISABLED=${RULE}.disabled

if [ "$(id -u)" -ne 0 ]; then
    echo "Run this script as root (sudo $0)." >&2
    exit 1
fi

if [ -e "$DISABLED" ]; then
    echo "WeAct Console udev autostart is already disabled."
elif [ -e "$RULE" ]; then
    mv -- "$RULE" "$DISABLED"
else
    echo "WeAct Console udev rule not found; reinstall the package first." >&2
    exit 1
fi

udevadm control --reload-rules
echo "WeAct Console udev autostart disabled. A running console is not stopped."
