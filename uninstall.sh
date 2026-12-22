#!/bin/sh
set -eu

if [ "$(id -u)" -ne 0 ]; then
    echo "Run this script as root (sudo $0)." >&2
    exit 1
fi

if command -v systemctl >/dev/null 2>&1 && [ -d /run/systemd/system ]; then
    systemctl stop 'weact-console@*.service' 2>/dev/null || true
    systemctl daemon-reload
fi

if command -v start-stop-daemon >/dev/null 2>&1; then
    for pidfile in /run/weact-console-*.pid; do
        [ -f "$pidfile" ] || continue
        start-stop-daemon --stop --quiet --pidfile "$pidfile" \
            --exec /usr/local/bin/weact-console --retry=TERM/2/KILL 2>/dev/null || true
        rm -f "$pidfile"
    done
fi

rm -f /usr/local/bin/weact-console
rm -f /usr/local/libexec/weact-console-udev-start
rm -f /usr/local/share/weact-console/sysmon.sh
rm -f /usr/local/share/weact-console/enable-udev.sh
rm -f /usr/local/share/weact-console/disable-udev.sh
rmdir /usr/local/share/weact-console 2>/dev/null || true
rm -f /etc/udev/rules.d/99-weact-console.rules
rm -f /etc/udev/rules.d/99-weact-console.rules.disabled
rm -f /etc/systemd/system/weact-console@.service
rm -f /run/weact-console-*.pid

if command -v udevadm >/dev/null 2>&1; then
    udevadm control --reload-rules
fi

# /etc/weact-console is intentionally preserved.
echo "Uninstalled. Preserved /etc/weact-console."
