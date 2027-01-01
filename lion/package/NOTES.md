**New in 1.1.2**

- **Dragging windows is smooth.** The viewer sent only about 41 mouse positions per
  second with a normal mouse, so a dragged window moved at 41 frames per second. It
  is 59 now, in the same measurement. Only the viewer has to be updated for this.

**New in 1.1.1**

- **New icon**, in every program, the tray, the dialogs and the macOS apps. On Linux
  the windows have it without installation too.
- The programs, the Windows service and the manual pages call themselves LionRemote
  everywhere. Connections are saved as `.lionremote` files; `.tigervnc` files still
  open. Settings and passwords stay where they were.
- Windows: run `winvnc4.exe -register` again to rename a service that is installed
  already.

**New in 1.1.0**

- **Windows server: the desktop gets the size of the viewer's window.** Run
  `virtual-display-setup.exe` once on the server to install the virtual display that
  this needs. The real monitors are off while a viewer uses it.
- **Saved passwords.** Tick "Save password" and the next connection doesn't ask.
- **File transfer** in both directions, in a window of the viewer (Ctrl+Alt+F).
  Server and viewer both have to be 1.1.0 or later.
- **Buttons** for options, files, full screen and more at the middle of the upper edge
  of the session. Ctrl+Alt+O opens the options.
- Windows server: updates could wait until something else happened on the desktop.

| | |
| :--- | :--- |
| Ubuntu 24.04, Linux Mint 22 and later | `lionremote_*_amd64.deb`, `lionremote_*_arm64.deb` |
| Other Linux | `lionremote-*-linux-*.tar.gz` |
| Windows 10 and 11 | `LionRemote-*-windows-x64.zip`, `LionRemote-*-windows-arm64.zip` |
| macOS 15 and later, Apple Silicon | `LionRemote-*-macos-arm64.dmg` |

Each of them has the viewer and the server. The Windows and macOS programs are
not signed, so the system asks before the first start. The
[README](https://github.com/cnmoro/lionremote#install) has the steps for
installation and the measurements.
