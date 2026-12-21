# WeAct Console

A tiny, keyboard-driven Linux terminal for the **WeAct Studio Display FS V1 0.96-inch USB display** (USB CDC ACM, VID:PID `1a86:fe0c`). It is a secondary console: plug in the display to get a shell without taking over the computer's main screen; unplug it to end the session.

The display runs in landscape mode at 160×80 pixels. The terminal emulator implements a deliberately small ANSI/VT subset. The project is a single C++ executable; configuration-file parsing is built into that executable.

## Features

- Passive USB discovery by VID:PID; unrelated serial devices are never probed.
- Detects display removal through serial hangup/error events and periodic checks of the open tty. The process exits on unplug; it does not depend on systemd, SysVinit or a udev remove event to stop.
- Captures all detected keyboards through Linux evdev by default, including built-in laptop keyboards and keyboards hot-plugged while running.
- Can capture only explicitly selected keyboard devices, or disable keyboard capture entirely.
- `Ctrl+Shift+End` releases every grabbed keyboard immediately while leaving the console and its child process running.
- Uses a real PTY, so shells and ordinary terminal applications can run.
- Keeps the main process privileged when needed for device access, while optionally dropping privileges for the child shell or command.
- Scrollback buffer with live output continuing in the background while older lines are being viewed.
- Optional 180-degree rotation; configurable font size, brightness, scrollback capacity and foreground/background colours.
- Includes a small Bash resource monitor at `/usr/local/share/weact-console/sysmon.sh` after installation.

## Build

On Debian, Ubuntu, Linux Mint and derivatives:

```sh
sudo apt install build-essential pkg-config libudev-dev libfreetype-dev fonts-dejavu-core
make
```

The executable is `./weact-console`.

## Run

The process normally needs root privileges to open and grab keyboard event devices and to access the display:

```sh
sudo ./weact-console
```

By default, the interactive shell is started using the invoking process's `$SHELL` (falling back to Bash or `/bin/sh`). To run the shell as an ordinary account:

```sh
sudo ./weact-console --user alice
```

The main process remains privileged. Only the child process is changed to the selected account: supplementary groups are initialized, then GID and UID are dropped before executing the user's shell. The PTY slave is assigned to that user, and the child starts in the user's home directory.

Run a command instead of an interactive shell with `-c`:

```sh
sudo ./weact-console --user alice -c 'ping -c 4 192.168.1.1'
```

The command is passed to the selected user's shell using its `-c` option. When the command exits, the console session exits too.

## Configuration file

Configuration is parsed by the executable itself; there is no launcher or wrapper. Use `--config PATH`:

```sh
sudo ./weact-console --config /etc/weact-console
```

The format is intentionally simple:

- One option (or option/value pair) per line.
- Everything from `#` to the end of that line is removed, even when the `#` appears inside quotes.
- Arguments are separated by whitespace. Single and double quotes preserve spaces in a value; backslash escapes the next character.
- There is no shell expansion, command substitution or `eval`.
- A config file may itself contain `--config PATH`; nested includes are processed recursively. Circular includes are not detected.
- If a config file cannot be opened, a warning is printed to stderr and parsing continues with other options.

The configuration is parsed at the position of `--config` in the argument list. Later options override earlier ones. This also means an option in the config file can override a command-line option placed before `--config`.

Example `/etc/weact-console`:

```text
# Display
--rotate=false
--fontsize 10
--brightness 35
--scrollback 512
--fg 00FF00
--bg 000000

# Leave keyboard capture enabled (the default).
# To capture a particular keyboard, repeat --keyboard:
# --keyboard /dev/input/by-id/usb-Example-event-kbd
# --keyboard /dev/input/by-id/another-keyboard-event-kbd
# To disable capture:
# --keyboard=none
```

The installer creates `/etc/weact-console` only when it does not already exist. Reinstalling does not overwrite local configuration; uninstalling preserves it.

## Command-line options

```text
--config PATH        Read additional options from PATH; nested includes are allowed
--user USER          Run the child shell/command as USER; main process stays privileged
-c COMMAND           Run COMMAND using the selected user's shell
--rotate[=true|false] Rotate the rendered image by 180 degrees (default: false)
--no-rotate          Disable 180-degree rotation
--fontsize PIXELS    Font pixel height, 5..24 (default: 10)
--brightness LEVEL   Display brightness, 0..100 (default: 35)
--scrollback LINES   Saved history lines, 0..100000 (default: 512)
--fg RRGGBB          Foreground colour (default: 00FF00)
--bg RRGGBB          Background colour (default: 000000)
--device PATH        Explicit tty path; USB VID:PID is still verified
--keyboard PATH      Grab this keyboard; repeat for more devices
--keyboard=auto      Grab all detected keyboards (default)
--keyboard=none      Do not capture any keyboard
--grab-keyboard=true  Compatibility alias for --keyboard=auto
--grab-keyboard=false Compatibility alias for --keyboard=none
-h, --help           Show help
--version            Show version
```

For permanent keyboard selection, prefer a stable path under `/dev/input/by-id/` or `/dev/input/by-path/` over a changing `/dev/input/eventN` name. Use either `--keyboard PATH` or `--keyboard=PATH`; repeat the option for multiple devices. Each selected path is checked at startup; a missing path or a device that cannot be grabbed produces an error. Selected by-id paths are resolved again when input devices are hot-plugged.

Colours are six-digit RGB values. An optional leading `#` is accepted on the command line; in a config file, `#` starts a comment, so omit the prefix there.

Examples:

```sh
sudo ./weact-console --user alice --rotate --fontsize 9 --brightness 20
sudo ./weact-console --config /etc/weact-console --user alice -c 'ping -c 3 router.local'
sudo ./weact-console --keyboard=/dev/input/by-id/usb-Example-event-kbd
sudo ./weact-console --keyboard=none --user alice -c '/usr/local/share/weact-console/sysmon.sh'
```

The font is DejaVu Sans Mono, loaded from the standard Debian/Ubuntu font path:

```text
/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf
```

The character cell is derived from the requested pixel size (approximately 0.6×font height wide). The resulting terminal dimensions are passed to the child through `TIOCSWINSZ`, `COLUMNS` and `LINES`.

## Keyboard controls

- `Shift+PageUp` / `Shift+PageDown`: scroll back and forward by almost one screen.
- `Ctrl+Home`: jump to the oldest saved output.
- `Ctrl+End`: return to live output.
- `Ctrl+Shift+End`: release all grabbed keyboards. The console and child process keep running; this shortcut is consumed and is not sent to the PTY.
- Standard character keys, Enter, Backspace, Tab, Escape, Ctrl+A–Z and Alt combinations are forwarded to the PTY.
- Arrow keys, Home/End, Insert/Delete, PageUp/PageDown and F1–F12 generate common terminal escape sequences.

By default, all detected keyboards are grabbed with `EVIOCGRAB`, including built-in laptop keyboards. While capture is active, key events are directed to the console rather than the desktop session; desktop shortcuts and virtual-console switching shortcuts will not work. `Ctrl+Shift+End` releases the grabs without terminating the shell or command. The normal way to end the session is to unplug the display.

With `--keyboard=none`, no evdev devices are opened or grabbed. This is useful for a display-only command such as the included resource monitor. Without `-c`, an interactive prompt is still started, but the host keyboard remains available to the desktop.

The key map uses Linux evdev key codes and assumes a US physical layout with Polish programmer's layout conventions for AltGr. It does not read the active XKB layout from the graphical session; other layouts may need changes in `keyboard.cpp`.

## Included resource monitor

The installer places `sysmon.sh` at `/usr/local/share/weact-console/sysmon.sh`. It displays CPU, RAM, swap, root filesystem usage, network throughput, load average, temperature and uptime.

Run it without capturing the host keyboard:

```sh
sudo ./weact-console --keyboard=none -c /usr/local/share/weact-console/sysmon.sh
```

The PTY explicitly enables `OPOST` and `ONLCR`, so ordinary programs that print `\n` get the expected carriage-return-plus-line-feed behavior. Full-screen terminal applications can change their own terminal modes when needed.

## Display and terminal details

- USB serial: 115200 baud, RTS/CTS, RGB565 little-endian.
- Landscape orientation is always sent to the display firmware; `--rotate` rotates the rendered framebuffer by 180 degrees.
- The bitmap transfer chunk size follows the reference driver's landscape geometry (160 × 4 = 640 bytes).
- The terminal emulator supports printable UTF-8 glyphs available in the selected font, CR/LF/BS/TAB, common cursor movement and positioning, erase-line/screen, inverse video, save/restore cursor, scrolling, basic insert/delete operations, cursor visibility, autowrap, OSC string ignoring and alternate-screen switching (`?1047` / `?1049`).
- It is not a full xterm implementation: extended SGR colours, mouse reporting, bracketed paste, terminal queries/replies, sixel graphics and many less common VT features are not implemented.

## Automatic hot-plug start

Run the installer as root:

```sh
sudo ./install.sh
```

The installer detects PID 1 and selects the matching integration:

- **systemd:** installs a udev rule and `weact-console@.service`. The unit starts the executable with `--device /dev/%I --config /etc/weact-console`. It intentionally does not use `BindsTo=` for shutdown; the executable detects that its serial device disappeared and exits itself.
- **SysVinit:** installs a udev rule and a short `start-stop-daemon` helper. The helper backgrounds the executable and returns immediately to udev. No SysV service is needed to stop the session because the executable exits when its tty disappears.

The disconnect check watches serial hangup/error notifications and periodically verifies that the original tty node still refers to the same character device and that its terminal settings remain accessible. A definite disconnect ends the process immediately; ambiguous probe failures are allowed up to five seconds.

Unplug and reconnect the display after installation. On systemd, follow logs with:

```sh
journalctl -u 'weact-console@*' -f
```

Remove installed files with:

```sh
sudo ./uninstall.sh
```

The uninstaller deliberately preserves `/etc/weact-console`.

## Project layout

- `main.cpp` — CLI/config parsing, USB discovery, serial presence checks and event loop.
- `lcd.cpp`, `lcd.h` — display transport, FreeType rendering, ANSI/VT subset and scrollback.
- `keyboard.cpp`, `keyboard.h` — evdev keyboard enumeration, selection, grabbing, release hotkey and key mapping.
- `pty.cpp`, `pty.h` — PTY creation, output line processing, child setup, privilege drop and lifecycle.
- `sysmon.sh` — compact Bash resource monitor.
- `udev/` — systemd and SysVinit hot-plug rules.
- `systemd/weact-console@.service` — systemd service template.
- `sysv/weact-console-udev-start` — short SysVinit-side udev launcher.

## Security notes

The main process deliberately remains privileged while it owns keyboard grabs and the display descriptor. Only the child shell or command is unprivileged when `--user` is supplied. The terminal parser and display code therefore still run in a privileged process; this is a deliberate first implementation trade-off, not a complete privilege sandbox. Physical access to the captured keyboard and display should be treated as access to the active console.
