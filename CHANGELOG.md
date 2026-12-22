# Changelog

## 1.3.2

- Added configurable startup text through `--issue`, including literal `\n` line breaks and an empty value to suppress it.
- Restored the Ctrl+Home/Ctrl+End shortcut hint in the default startup message.
- Fixed inherited keyboard device descriptors in the PAM login child so releasing keyboard grabs also returns input to the desktop.
- Explicitly issue `EVIOCGRAB(0)` when releasing captured keyboards.
- Aggregated permission-denied warnings during automatic keyboard discovery.
- Reorganized source files under `src/` and support resources under `share/`; kept `screen.jpg` and the existing config example in the project root.
- Added `enable-udev.sh` and `disable-udev.sh` helpers for toggling automatic startup.

## 1.3.0

- Added `--login` with PAM authentication and session handling.
- Simplified command-line options: `--rotate` is a one-way flag; removed boolean rotate forms and keyboard compatibility aliases.
- Keyboard capture is optional without root. Permission failures are warnings and do not prevent the console from starting.
- `--keyboard=none` skips evdev initialization entirely.
- Updated installation dependencies, PAM service configuration and documentation.


## 1.2.0

- Added recursive `--config PATH` parsing directly to the executable; removed the external wrapper concept.
- Added `--keyboard PATH` selection, repeatable for multiple devices, plus `auto` and `none` modes.
- Added `Ctrl+Shift+End` to release all grabbed keyboards without stopping the console.
- Added serial-device disappearance checks independent of udev and init-system stop handling.
- Removed the systemd device binding as a required shutdown mechanism.
- Added SysVinit udev startup integration alongside systemd integration; installer detects PID 1.
- Enabled PTY output processing with `OPOST | ONLCR` so LF-only output advances to the next line and returns to column zero.
- Added the included Bash resource monitor to the install layout.
- Added a default configuration template and preserved local configuration on reinstall/uninstall.
- Added the MIT license.

## 1.1.0

- Added child-process privilege dropping with `--user` while the main process retains device access and keyboard grabs.
- Added `-c COMMAND` for running a command through the selected user's shell.
- Added 180-degree display rotation.
- Added configurable font size, brightness, scrollback capacity and RGB foreground/background colours.
- PTY dimensions now follow the selected font size.
- Added an on-display startup guide stored in the initial scrollback history.
- Translated project documentation and command-line help to English.
