# WeAct Console

A tiny, keyboard-driven Linux terminal for the **WeAct Studio Display FS V1 0.96-inch USB display** and its clones. (USB CDC ACM, VID:PID `1a86:fe0c`). Plug in to start, unplug to end.

- Main purpose: a quick troubleshooting console for headless and kiosk devices (Raspberry Pi, servers etc), especially when network access is broken. Plug in a pocket-sized USB keyboard and the tiny display, then fix the network.
- Secondary purpose: Your desktop session is frozen. Plug in the console and kill whatever caused the lock-up.
- Other uses: Run persistent diagnostics (sysmon, ping, display measurements), get shell without taking over main screen (e.g. while watching a movie), show-off / hacker cred.

![WeAct Console running on Linux Mint](screen.jpg)

The display runs in landscape mode at 160×80 pixels, by default 26x8 characters (in 10px font). The terminal emulator implements a deliberately small ANSI/VT subset. The project is a single C++ executable; configuration-file parsing is built into that executable.

The console attempts to grab all detected keyboards by default. Root is not a global requirement: if access to a keyboard is denied, it prints a warning and continues without that keyboard. When run as root, the default shell is root; `--user USER` selects another account without a password prompt, while `--login` provides PAM username/password authentication.

## Manual mode

`sudo weact-console`

Finds first attached screen, captures all keyboards, gives you console on said screen.

`weact-console -c 'ping 8.8.8.8' --keyboard=none`

Display ping output, don't grab keyboard.

`sudo weact-console --config network-monitor.conf`

Run with whatever options you put in the config file.

# Automatic mode

Enable:
```sh
sudo /usr/local/share/weact-console/enable-udev.sh
```

Disable:
```sh
sudo /usr/local/share/weact-console/disable-udev.sh
```

This hooks the console into the udev event system, and the system's init system (systemd or SysVinit).

From then on, weact-console starts up as soon as you plug it in, using whatever config you put in `/etc/weact-console` Unplug to stop it. This is what you'll want to install on the headless devices.

Installing through `./install.sh` enables automatic mode. Run the disable script after install if you want it disabled.

## Installation

On Debian, Ubuntu, Linux Mint and derivatives:

```sh
git clone https://github.com/bwucke/weact-console.git
cd weact-console
sudo apt install build-essential pkg-config libudev-dev libfreetype-dev libpam0g-dev fonts-dejavu-core
sudo ./install.sh
```

You can run `make` instead of `./install.sh` to build without installing the files.

## Keyboard controls

- `Shift+PageUp` / `Shift+PageDown`: scroll back and forward by almost one screen.
- `Ctrl+Home`: jump to the oldest saved output.
- `Ctrl+End`: return to live output.
- `Ctrl+Shift+End`: release all grabbed keyboards. The console and child process keep running; this shortcut is consumed and is not sent to the PTY.
- Standard character keys, Enter, Backspace, Tab, Escape, Ctrl+A–Z and Alt combinations are forwarded to the PTY.
- Arrow keys, Home/End, Insert/Delete, PageUp/PageDown and F1–F12 generate common terminal escape sequences.

End the shell session (`exit`, `logout`, `^D`) or unplug the screen to end.

By default, all detected keyboards are grabbed with `EVIOCGRAB`, including built-in laptop keyboards. While capture is active, key events are directed to the console rather than the desktop session; desktop shortcuts and virtual-console switching shortcuts will not work. `Ctrl+Shift+End` releases the grabs, returning the keyboards to whomever had them, without terminating the shell or command. That way you can start whatever one-off monitoring/diagnostic on the display, then resume normal work.
The normal way to end the session at that point is to unplug the display.

With `--keyboard=none`, no evdev devices are opened or grabbed. This mode does not require root for keyboard handling. This is useful for a display-only command such as the included resource monitor. Without `-c`, an interactive prompt is still started, but the host keyboard remains available to the desktop.

The key map uses Linux evdev key codes and assumes a US physical layout with Polish programmer's layout conventions for AltGr. It does not read the active XKB layout from the graphical session; other layouts may need changes in `src/keyboard.cpp`.


## Command-line options

```text
--config PATH        Read additional options from PATH; nested includes are allowed
--user USER          Run the shell/command as USER
--login              Authenticate a user with PAM
--issue TEXT         Startup message; \n inserts a line break, empty text disables it
-c COMMAND           Run COMMAND using the selected user's shell
--rotate             Rotate the rendered image by 180 degrees
--fontsize PIXELS    Font pixel height, 5..24 (default: 10)
--brightness LEVEL   Display brightness, 0..100 (default: 35)
--scrollback LINES   Saved history lines, 0..100000 (default: 512)
--fg RRGGBB          Foreground colour (default: 00FF00)
--bg RRGGBB          Background colour (default: 000000)
--device PATH        Explicit tty path; USB VID:PID is still verified
--keyboard PATH      Grab this keyboard; repeat for more devices
--keyboard=none      Do not capture any keyboard
-h, --help           Show help
--version            Show version
```

For permanent keyboard selection, prefer a stable path under `/dev/input/by-id/` or `/dev/input/by-path/` over a changing `/dev/input/eventN` name. Use either `--keyboard PATH` or `--keyboard=PATH`; repeat the option for multiple devices. Each selected path is checked at startup; a missing path or a device that cannot be grabbed produces a warning and the program continues. Selected by-id paths are resolved again when input devices are hot-plugged.

Colours are six-digit RGB values. An optional leading `#` is accepted on the command line; in a config file, `#` starts a comment, so omit the prefix there.

Examples:

```sh
sudo ./weact-console --user alice --rotate --fontsize 9 --brightness 20
sudo ./weact-console --login
sudo ./weact-console --config /etc/weact-console --user alice -c 'ping -c 3 router.local'
sudo ./weact-console --keyboard=/dev/input/by-id/usb-Example-event-kbd
sudo ./weact-console --keyboard=none --user alice -c '/usr/local/share/weact-console/sysmon.sh'
```

The default startup message lists the keyboard shortcuts (scrolling, Ctrl+Home/Ctrl+End navigation, and Ctrl+Shift+End keyboard release). Override it with `--issue TEXT`; literal `\n` sequences become line breaks. The supplied text is displayed exactly, without an automatically appended newline. Use `--issue ""` to suppress the message entirely. For example:

```sh
sudo ./weact-console --issue "Welcome!\nPlease log in!\n" --login
```

The font is DejaVu Sans Mono, loaded from the standard Debian/Ubuntu font path:

```text
/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf
```

The character cell is derived from the requested pixel size (approximately 0.6×font height wide). The resulting terminal dimensions are passed to the child through `TIOCSWINSZ`, `COLUMNS` and `LINES`.


## Configuration file

Configuration is parsed by the executable itself; there is no launcher or wrapper. Use `--config PATH`:

```sh
sudo ./weact-console --config /etc/weact-console
```

The format is intentionally simple:

- One option (or option/value pair) per line.
- Everything from `#` to the end of that line is removed, even when the `#` appears inside quotes.
- Arguments are separated by whitespace. Single and double quotes preserve spaces in a value; backslash escapes the next character, except `\n` is preserved for `--issue` and rendered as a line break.
- There is no shell expansion, command substitution or `eval`.
- A config file may itself contain `--config PATH`; nested includes are processed recursively. Circular includes are not detected and will cause a crash.
- If a config file cannot be opened, a warning is printed to stderr and parsing continues with other options.

The configuration is parsed at the position of `--config` in the argument list. Later options override earlier ones. This also means an option in the config file can override a command-line option placed before `--config`.

Example `/etc/weact-console`:

```text
# WeAct Console options. One option (or option/value pair) per line.
# Everything after '#' is a comment. Quote values containing spaces.
#
# Authenticate interactively with PAM instead of starting the default shell directly:
# --login
# Startup message; \n inserts a line break. Use "" to suppress the message:
# --issue "WeAct Console\n"
# Rotate 180 degrees
# --rotate

--fontsize 10
--brightness 35
--scrollback 512
--fg 00FF00
--bg 000000

# Capture every detected keyboard by default.
# To capture only one or more devices, repeat the option:
# --keyboard /dev/input/by-id/usb-Example-event-kbd
# --keyboard /dev/input/by-id/another-keyboard-event-kbd
# To keep all keyboards available to the desktop:
# --keyboard=none

# Example command for a permanent display-only monitor:
# -c '/usr/local/share/weact-console/sysmon.sh'
```

The installer creates `/etc/weact-console` only when it does not already exist. Reinstalling does not overwrite local configuration; uninstalling preserves it. It installs `/etc/pam.d/weact-console`; adapt this file to the host distribution's PAM policy if needed.


## Login

`--login` prompts for a username and password and authenticates through PAM using the `weact-console` service. The default PAM file installed by the project uses Debian/Ubuntu `common-auth`, `common-account` and `common-session` stacks. Other distributions may need a locally adapted `/etc/pam.d/weact-console`.

`--login` requires root and cannot be combined with `--user` or `-c`. Without `--login`, the shell runs as the invoking user unless `--user` selects another account (which requires sufficient privilege to change identity).


## Included resource monitor

The installer places `sysmon.sh` at `/usr/local/share/weact-console/sysmon.sh`. It displays CPU, RAM, swap, root filesystem usage, network throughput, load average, temperature and uptime.

Run it without capturing the host keyboard:

```sh
sudo ./weact-console --keyboard=none -c /usr/local/share/weact-console/sysmon.sh
```

## Display and terminal details

- USB serial: 115200 baud, RTS/CTS, RGB565 little-endian.
- Landscape orientation is always sent to the display firmware; `--rotate` rotates the rendered framebuffer by 180 degrees.
- The bitmap transfer chunk size follows the reference driver's landscape geometry (160 × 4 = 640 bytes).
- The terminal emulator supports printable UTF-8 glyphs available in the selected font, CR/LF/BS/TAB, common cursor movement and positioning, erase-line/screen, inverse video, save/restore cursor, scrolling, basic insert/delete operations, cursor visibility, autowrap, OSC string ignoring and alternate-screen switching (`?1047` / `?1049`).
- It is not a full xterm implementation: extended SGR colours, mouse reporting, bracketed paste, terminal queries/replies, sixel graphics and many less common VT features are not implemented.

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

## Automatic mode details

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

- `src/` — C++ source and header files (`main.cpp`, `lcd.cpp`, `keyboard.cpp`, `pty.cpp` and their headers).
- `share/sysmon.sh` — compact Bash resource monitor.
- `share/enable-udev.sh`, `share/disable-udev.sh` — toggle automatic udev startup.
- `share/udev/` — systemd and SysVinit hot-plug rules.
- `share/systemd/` — systemd service template.
- `share/sysv/` — short SysVinit-side udev launcher.
- `share/pam/` — default PAM service configuration.
- `weact-console.conf.example` — example configuration installed as `/etc/weact-console` only if that file does not exist.
- `screen.jpg` — project screenshot.

## Security notes

The program does not require root for ordinary use when the display device is accessible and keyboard capture is disabled or permitted by device ACLs. Keyboard grabs commonly require elevated privileges. When run as root, the default shell is root; use `--user` or `--login` to run a shell as a regular account. The display and terminal parser run in the main process, so treat the program as privileged when launched with elevated permissions. Physical access to the captured keyboard and display should be treated as access to the active console.

## License

MIT

## Author

Bartosz Wucke

Project mostly vibe coded with ChatGPT.

