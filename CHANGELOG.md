# Changelog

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
