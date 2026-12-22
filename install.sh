#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)

if [ "$(id -u)" -ne 0 ]; then
    echo "Run this script as root (sudo $0)." >&2
    exit 1
fi

command -v g++ >/dev/null 2>&1 || {
    echo "Missing g++; install build-essential." >&2
    exit 1
}
command -v pkg-config >/dev/null 2>&1 || {
    echo "Missing pkg-config." >&2
    exit 1
}
pkg-config --exists freetype2 libudev || {
    echo "Missing development packages; install libfreetype-dev and libudev-dev." >&2
    exit 1
}

PID1=$(ps -p 1 -o comm= 2>/dev/null | tr -d '[:space:]' || true)
if [ "$PID1" = "systemd" ] || [ -d /run/systemd/system ]; then
    INIT_SYSTEM=systemd
elif [ "$PID1" = "init" ] && [ -d /etc/init.d ]; then
    INIT_SYSTEM=sysvinit
    command -v start-stop-daemon >/dev/null 2>&1 || {
        echo "SysVinit integration requires start-stop-daemon." >&2
        exit 1
    }
else
    echo "Unsupported init system (PID 1 is '$PID1'). Supported: systemd and SysVinit." >&2
    exit 1
fi

if [ ! -f /usr/include/security/pam_appl.h ] && [ ! -f /usr/local/include/security/pam_appl.h ]; then
    echo "Missing PAM development headers; install libpam0g-dev." >&2
    exit 1
fi

echo "Detected init system: $INIT_SYSTEM"
make -C "$SCRIPT_DIR" clean all
install -D -m 0755 "$SCRIPT_DIR/weact-console" /usr/local/bin/weact-console
install -D -m 0755 "$SCRIPT_DIR/share/sysmon.sh" /usr/local/share/weact-console/sysmon.sh
install -D -m 0755 "$SCRIPT_DIR/share/enable-udev.sh" /usr/local/share/weact-console/enable-udev.sh
install -D -m 0755 "$SCRIPT_DIR/share/disable-udev.sh" /usr/local/share/weact-console/disable-udev.sh
if [ ! -e /etc/pam.d/weact-console ]; then
    install -D -m 0644 "$SCRIPT_DIR/share/pam/weact-console" /etc/pam.d/weact-console
else
    echo "Preserving existing /etc/pam.d/weact-console"
fi

if [ ! -e /etc/weact-console ]; then
    install -D -m 0644 "$SCRIPT_DIR/weact-console.conf.example" /etc/weact-console
    echo "Created /etc/weact-console"
else
    echo "Preserving existing /etc/weact-console"
fi

if [ "$INIT_SYSTEM" = systemd ]; then
    install -D -m 0644 "$SCRIPT_DIR/share/udev/99-weact-console-systemd.rules" \
        /etc/udev/rules.d/99-weact-console.rules
    install -D -m 0644 "$SCRIPT_DIR/share/systemd/weact-console@.service" \
        /etc/systemd/system/weact-console@.service
    rm -f /usr/local/libexec/weact-console-udev-start
    systemctl daemon-reload
else
    install -D -m 0644 "$SCRIPT_DIR/share/udev/99-weact-console-sysv.rules" \
        /etc/udev/rules.d/99-weact-console.rules
    install -D -m 0755 "$SCRIPT_DIR/share/sysv/weact-console-udev-start" \
        /usr/local/libexec/weact-console-udev-start
    rm -f /etc/systemd/system/weact-console@.service
fi

udevadm control --reload-rules

echo "Installed for $INIT_SYSTEM. Udev autostart is enabled by default."
echo "Disable it with: sudo /usr/local/share/weact-console/disable-udev.sh"
echo "Reconnect the WeAct display to start the console."
