**New in 1.6.4**

- **Fixed intermittent freezes in standard H.264.** The asynchronous video
  path added in 1.6.3 was meant only for LCEVC. Standard H.264, including its
  Android hardware and software fallbacks, now has its frames decoded and
  presented before the connection moves on again. Standard H.264 remains the
  default.
- **The experimental H.264 + LCEVC mode is smoother.** Update both the server
  and the viewer.
  - On Android, a busy LCEVC worker no longer holds up incoming video and
    connection updates, and CPU fallback pictures request a redraw
    themselves.
  - The Android GPU YUV path alternates texture sets so it does not stall
    while the GPU is still reading the previous picture. Reconnecting or
    changing codecs starts with a clean picture state.
  - When both sides support it, the three LCEVC enhancement planes are coded
    and reconstructed in parallel. Older clients keep the interleaved stream.

**New in 1.6.3**

- **The experimental H.264 + LCEVC mode is faster and smoother,** especially
  for video from a Windows server to an Android viewer. Update both the server
  and the viewer.
  - NVIDIA servers use NVENC for the half-resolution H.264 base layer, with
    automatic fallback to the software encoder on other computers.
  - Base-frame prediction and the LCEVC upscale and residual work now run in
    parallel on the CPU, cutting frame-time spikes.
  - Android decodes LCEVC video off the network thread when the GPU YUV path
    is active, keeping UDP and packet handling responsive during playback.
  - The GPU YUV path reports its state in the log, checks the display state
    before use, and falls back to CPU colour conversion on any error.
  - Standard H.264 remains the default.

**New in 1.6.2**

- **Android fix for the experimental H.264 + LCEVC mode.** On some devices the
  new GPU YUV path could stop updating the picture as soon as a playing video
  (for example YouTube) produced partial screen updates. The GPU path is now
  checked when the display starts, uploads partial updates without relying on
  row-length pixel store state, and falls back to CPU colour conversion if any
  OpenGL ES step fails. Update the Android viewer. The server and desktop
  viewers keep the 1.6.1 speedups.

**New in 1.6.1**

- **The experimental H.264 + LCEVC video mode is much faster,** especially
  from a Windows server to an Android viewer. Update both the server and the
  viewer to get these changes.
  - On x86-64 servers and viewers with AVX2, the Blood pixel kernels run an
    AVX2-tuned copy automatically; CPUs without AVX2 keep the portable one.
  - The half-resolution H.264 base layer encodes and decodes with up to four
    parallel slices, and frame preparation runs in parallel as well.
  - On Android, decoded LCEVC pictures go to the screen through OpenGL ES:
    YUV to RGB conversion and the screen upload happen on the GPU, without a
    CPU colour conversion or framebuffer copy.
  - Standard H.264 remains the default.

**New in 1.6.0**

- **Experimental H.264 + LCEVC video mode.** A new codec choice, *H.264 + LCEVC
  (Experimental)*, sends half-resolution H.264 as the base layer and the Blood
  LCEVC enhancement stream on top, with automatic screen-content coding for
  crisp text on desktop/UI content. It is off by default: standard H.264 stays
  the default and older servers and viewers keep working.
  - Desktop viewer: tick *H.264 + LCEVC (Experimental)* in the options, or pass
    `-VideoCodec=lcevc`.
  - Android: choose *H.264 + LCEVC (Experimental)* under Codec.
  - Server: the default `VideoEncoder=auto` uses the mode when the viewer asks
    for it; `-VideoEncoder=lcevc` forces it for viewers that support it.
  - In the matched-bitrate benchmarks the codec beats H.264-only on quality and
    speed across Cactus 3–12 Mbit/s, mixed UI/video, and desktop UI content.
    Update both the server and the viewer to use it.

**New in 1.5.0**

- **USB devices, in both directions.** Use a webcam, gamepad, headset or thumb drive of
  your computer on the server, or one of the server on your computer. Press Ctrl+Alt+U in
  the viewer, or open "USB devices" in the menu of the Android app. Update the server and
  the viewer.
  - Linux has all it needs in the package.
  - Windows needs [usbip-win2](https://github.com/vadimgrn/usbip-win2/releases) to use
    devices of others, and [usbipd-win](https://github.com/dorssel/usbipd-win) to lend its own.
  - macOS and Android can lend devices, but not use those of others.
  - This is new. It was tested with emulated devices on Linux, Windows and Android; webcams, real
    gamepads, and lending from Windows and macOS have not been tried yet.
    [Please report](https://github.com/cnmoro/lionremote/issues) what doesn't work.

**New in 1.4.0**

Update the server and the viewer to get all of this.

- **Tailscale in the same building: no detour.** Video, sound and pointer movement go
  directly through the local network when both sides are in it, and back to the VPN
  when they aren't anymore.
- **Sound over UDP.** One lost packet no longer stops it. In a test with 5% loss, the worst delay
  was 35 ms instead of 289 ms.
- **Pointer over UDP.** It doesn't get stuck for a moment when a packet is lost.
- **Desktop viewers get more than 60 pictures a second** if the monitor can show them,
  as the Android app does.
- Servers with an AMD or Intel GPU can change the quality with every frame, if the driver
  can. This has not been tried on real hardware yet.
- Windows and macOS servers turn the screen on when somebody connects, and keep it on.
- A file transfer slows down when the video needs the network.

**New in 1.3.1**

- **Sharp while it moves, and no more wave.** When motion stopped, the picture got sharp
  piece by piece, from left to right. Now the whole screen gets sharp at once, within a
  few frames.
- **Servers with an NVIDIA GPU: much better video.** The quality follows the network with
  every frame, which was fixed before. Scrolling text stays sharp, and opening another
  page no longer blurs the picture for most of a second.
- Large frames no longer leave in a burst, which lost packets in wireless networks.

Only the server has to be updated for this.

**New in 1.3.0**

- **Sound.** You hear what the desktop plays, from Linux, Windows and macOS servers, on
  every viewer. Each virtual desktop on Linux has its own sound. Update the server and
  the viewer.
- **Android: smoother video.** Pictures go from the decoder to the screen without a
  copy, evenly spaced, and with a hardware encoder in the server as often as the screen
  can show them, for example 120 times per second. Update the server too for more
  than 60.
- The macOS viewer plays sound, which it couldn't before.

**New in 1.2.0**

- **Android app**, for connecting from a phone or tablet: touchpad and touch modes, a
  row with Ctrl, Alt, Win, arrows and more above the keyboard, saved connections and
  passwords, files in both directions, and right clicks with a real mouse.
- **Linux server with an NVIDIA GPU: fixes a crash** that ended the whole desktop. It
  could happen within 10 seconds after the desktop changed its size, or after one of
  several viewers left. Updating the server is recommended.
- Linux viewer: a slow decoder is no longer mistaken for a slow network, which made the
  picture worse than it had to be.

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
| Android 10 and later, arm64 | `LionRemote-*-android-arm64.apk` |
| macOS 15 and later, Apple Silicon | `LionRemote-*-macos-arm64.dmg` |

Each of them has the viewer and the server, except for Android, which only has the
viewer. The Windows and macOS programs are
not signed, so the system asks before the first start. The
[README](https://github.com/cnmoro/lionremote#install) has the steps for
installation and the measurements.
