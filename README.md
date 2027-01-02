<div align="center">

<img src="media/icons/lionremote.svg" width="180" alt="LionRemote: the open mouth of a lion, with blood on its teeth">

# LionRemote

**TigerVNC, with the desktop streamed as low-latency video.**

[![Build](https://github.com/cnmoro/lionremote/actions/workflows/build.yml/badge.svg)](https://github.com/cnmoro/lionremote/actions/workflows/build.yml)
[Download](https://github.com/cnmoro/lionremote/releases/latest) ·
[How it works](#how-it-works) ·
[Measurements](#measurements) ·
[Settings](#settings)

</div>

LionRemote is a remote desktop for Linux, Windows and macOS, with a viewer for
Android as well. It is a fork of
[TigerVNC](https://github.com/TigerVNC/tigervnc) and keeps what TigerVNC does:
virtual desktops that start on the server without a monitor, a session that
resizes along with the viewer's window, clipboard, TLS and password
authentication, and compatibility with every other VNC program.

What it changes is how moving pictures travel. Classic VNC compresses each
changed rectangle as a separate image, which takes a lot of bandwidth as soon as
something scrolls or plays. LionRemote encodes the desktop as one H.264, HEVC or
AV1 stream, on the GPU where there is one, and sends it over UDP. An optional
experimental H.264 + LCEVC mode is also available. Once the picture stands
still, it is replaced with a sharp copy, so text stays as crisp as in VNC.

The idea of treating a desktop as a real-time video call comes from
[TailRemote](https://github.com/LewisOrton/tailremote). No code was taken from it.

Measured on a 20 Mbit/s link with 30 ms round trip, 1920x1080
([details](#measurements)):

| | TigerVNC | LionRemote (NVENC) |
| :--- | ---: | ---: |
| Full-screen video | 8 fps, 185 ms | **60 fps, 44 ms** |
| Scrolling text | 29 fps, 74 ms | **59 fps, 38 ms** |
| Bandwidth for scrolling | 15.9 Mbit/s | **7.2 Mbit/s** |
| Typing | 20 ms | **18 ms** |

## What you get

| | LionRemote | TigerVNC | TailRemote |
| :--- | :---: | :---: | :---: |
| Video stream for motion (H.264, HEVC) | yes | no¹ | yes |
| Experimental H.264 + LCEVC mode | yes | no | no |
| AV1 | yes | no | no |
| Exact text once the picture is still | yes | yes | no² |
| UDP with loss recovery | yes | no | yes |
| Hardware encoding | NVENC, AMF, VA-API, Media Foundation, VideoToolbox | no | NVENC, AMF, QuickSync, VA-API, VideoToolbox |
| Virtual desktop on a Linux server | yes (Xvnc) | yes (Xvnc) | yes (Wayland compositors) |
| Session follows the viewer's window size | Linux, Windows | Linux | yes |
| Sound of the desktop | yes | no³ | yes |
| File transfer in both directions | yes | no | yes |
| USB devices in both directions | yes | no | no |
| Viewer keeps the password in the system's store | yes | no | — |
| Shares an existing X11 session | yes | yes | no |
| macOS server | yes | no | yes |
| Android app | yes | no | yes |
| Desktop viewer | native | native | browser and native |
| Works with other VNC viewers and servers | yes | yes | no |
| Licence | GPL-2.0-or-later | GPL-2.0-or-later | AGPL-3.0 |

¹ TigerVNC's viewer can decode H.264 from other servers. Its own servers don't send it.
² It refines the video after motion instead.
³ Its viewer plays the sound of servers that send it, such as QEMU.
The TailRemote column is from its documentation, as of commit `322f71e`.

| | Viewer | Server | Processors |
| :--- | :---: | :--- | :--- |
| **Linux** | yes | `Xvnc` (virtual desktops), `x0vncserver` (existing X11 session), `w0vncserver` (Wayland) | amd64, arm64 |
| **Windows** 10, 11 | yes | `winvnc4`, captures with DXGI Desktop Duplication | x64, arm64 |
| **macOS** 15 or later | yes | LionRemote Server, captures with ScreenCaptureKit | Apple Silicon |
| **Android** 10 or later | yes | no | arm64 |

## Install

Get the files from the [latest release](https://github.com/cnmoro/lionremote/releases/latest).
`SHA256SUMS` has their checksums.

### Linux

The package is for Ubuntu 24.04, Linux Mint 22 and later. It replaces the
`tigervnc-*` packages and uses the same configuration files.

```sh
sudo apt install ./lionremote_1.6.2_amd64.deb    # or _arm64.deb
```

To give a user a virtual desktop that runs as a service:

```sh
vncpasswd                                        # as that user
echo ':1=alice' | sudo tee -a /etc/tigervnc/vncserver.users
sudo systemctl enable --now vncserver@:1         # port 5901
```

To try it without a service, start `Xvnc` and then your desktop in it:

```sh
Xvnc :1 -geometry 1920x1080 -SecurityTypes VncAuth -PasswordFile ~/.config/tigervnc/passwd &
DISPLAY=:1 startxfce4
```

`x0vncserver` shares the X11 session that is already on the screen. The
`.tar.gz` has the same files for other distributions.

### Windows

Unpack the zip. `vncviewer.exe` is the viewer and `winvnc4.exe` is the server.
Set a password with `vncconfig.exe` first. To run the server as a service, which
also covers the login screen, use an administrator prompt:

```bat
winvnc4.exe -register
winvnc4.exe -start
```

The programs are not signed, so SmartScreen asks before the first start.

#### A desktop with the size of the viewer's window

Windows only accepts the sizes that the driver of a monitor offers. For any other
size it needs a virtual monitor, so run `virtual-display-setup.exe` from the same
directory once. It asks for administrator rights and installs the
[Virtual Display Driver](https://github.com/VirtualDrivers/Virtual-Display-Driver)
(MIT licence, signed by the SignPath Foundation), which is in the zip, and a small
service that controls it.

From then on the desktop gets the size of the viewer's window, to the pixel, and
changes along with it. While that is so, **the real monitors are off** and all
windows are on the virtual one. They come back when the last viewer disconnects. To
keep them on, start the viewer with `-RemoteResize=0`. A new size takes about a
second, as the driver has to start again with it.

Run the program again to remove everything.

### macOS

Copy the two apps from the disk image to Applications. They are not signed with
an Apple certificate, so the first start has to be allowed in System Settings →
Privacy & Security.

The server also needs **Screen Recording** and **Accessibility** in the same
place. Without the first there is no picture, and without the second it ignores
the keyboard and mouse.

```sh
cd "/Applications/LionRemote Server.app/Contents/MacOS"
./vncpasswd
./macvncserver -rfbport 5900
```

It shares the existing screen. It does not make virtual ones.

### Android

Open `LionRemote-*-android-arm64.apk` on the phone. Android asks once to allow
installations from the program it was opened with.

| | Touchpad mode | Touch mode |
| :--- | :--- | :--- |
| One finger | moves the pointer | drags, or scrolls if set that way |
| Tap | left click where the pointer is | left click where you tap |
| Hold, then let go | right click | right click |
| Hold or tap, then move | drag | drag |
| Two fingers | tap for a right click, move to scroll, pinch to zoom | the same |
| Three fingers | tap for a middle click, move the view when zoomed in | the same |

The lion at the edge of the screen has the menu: both modes, keyboard, full screen,
files and settings. It fades when it isn't used and can be dragged anywhere along
both edges. The back gesture opens the menu as well.

With the keyboard comes a row of keys that Android doesn't have, which scrolls
sideways: Esc, Tab, Ctrl, Alt, Shift, Win, arrows, F1 to F12 and others. Tap Ctrl, Alt
or Shift to use it for the next key, or hold it to lock it.

A real mouse works with all its buttons. The right one is a right click and doesn't
go back, also on phones that only report "back" for it. "Capture mouse" in the menu
leaves the whole mouse to the desktop, until Ctrl+Alt+Home.

The desktop takes the shape of the screen, also when it is turned. Passwords are
encrypted with a key from the Android Keystore. Downloads go to
`Download/LionRemote`. The connection stays for 90 seconds while you use another app,
and comes back on its own after that.

### Connect

```sh
vncviewer server.example.com:1                   # or start it and type the address
```

Video works when both sides are LionRemote. With anything else it is a normal VNC
connection. For UDP, allow the same port number in the firewall for UDP as for
TCP. If UDP is blocked, the video takes the TCP connection.

With Tailscale, connect to the Tailscale address as usual. When both computers are
in the same local network, video, sound and pointer movement go there directly.

### During a session

Rest the mouse at the middle of the upper edge of the window to see the buttons for
the options, files, devices, full screen, the menu and to disconnect. They can be turned off
in the options, under Miscellaneous.

| Shortcut | |
| :--- | :--- |
| Ctrl+Alt+O | Options of the connection |
| Ctrl+Alt+F | Files |
| Ctrl+Alt+U | USB devices |
| Ctrl+Alt+M | Menu |
| Ctrl+Alt+Enter | Full screen |

**Passwords.** Tick "Save password" when you are asked for it, and the next
connection to that server goes through without a question. It is saved once the
server has accepted it, and forgotten when the server refuses it. Windows keeps it
in the Credential Manager, macOS in the Keychain, and Linux in the keyring of the
desktop (Secret Service). Without a keyring it goes to a file that only your user can
read, but that is not encrypted. "Forget saved passwords" is in the options.

**Files.** The file window has the local computer on the left and the server on the
right, and a list of transfers below. Files and folders go in both directions, and
can be dropped on the server's side from a file manager. It uses the same connection,
so it needs no other port and is encrypted if the session is. A transfer slows down
when it starts to fill the link, to leave room for the picture: on the 20 Mbit/s link
of the [measurements](#measurements), moving colours in a window stayed at 60 fps and
went from 26 to 28 ms (median), and from 28 to 42 ms (95th percentile). It doesn't resume
after the connection is lost, but an incomplete file never replaces a complete one.

The viewer can do with files what the user who runs the server can do. A server
that only lets a viewer watch doesn't allow it, and `-FileTransfer=0` turns it
off for everybody.

### Sound

The viewer plays what the desktop plays. There is nothing to set up:

- **Linux**: needs PulseAudio, or PipeWire with `pipewire-pulse`, which desktops
  come with. Each virtual desktop has an output of its own, so viewers of one
  desktop don't hear another. `x0vncserver` and `w0vncserver` send what the
  speakers play.
- **Windows**: what the default output plays. The speakers go on playing it too.
- **macOS**: everything that programs play.

Nothing is sent while it is silent. `-Audio=0` turns it off, in the server for
everybody or in one viewer. Other viewers that support the audio messages of QEMU
can hear it as well.

### USB devices

A webcam, gamepad, headset or thumb drive that is plugged into one computer can be
used by the other, in both directions. Press Ctrl+Alt+U, or choose "USB devices" in the
menu of the Android app, and pick the device. While it is forwarded, the computer that
it is plugged into can't use it. It gets it back when you stop, or when the
connection ends.

The other computer sees the real device and uses its own driver for it, so this needs
help from the system:

| | Use devices of the other side | Lend its own devices |
| :--- | :--- | :--- |
| **Linux** | the package has all of it | the package has all of it |
| **Windows** 10, 11 | install [usbip-win2](https://github.com/vadimgrn/usbip-win2/releases) | install [usbipd-win](https://github.com/dorssel/usbipd-win): `winget install usbipd` |
| **macOS** | no, it has no driver for this | yes, but macOS keeps devices that it uses itself, such as drives |
| **Android** | no, it has no driver for this | yes, without root |

- **Linux**: the devices are handed out by a small service that runs as root,
  `lionremote-usb`. It only does so for root and the members of the group
  `lionremote`. The package adds the user who installs it with `sudo`. For others, use
  `sudo usermod -aG lionremote alice`, and let them log in again. The kernel needs the
  module `vhci-hcd`, which is in `linux-modules-extra` on some servers.
- **Windows** asks for administrator rights the first time a device is lent.
- **Android** asks for each device, and for the camera permission with webcams. It keeps
  keyboards and mice to itself. They work in the session anyway.
- Distance matters for some devices. Input, sound and webcams are read ahead at the side
  that has the device, and reach the other side after half a round trip. A thumb drive
  waits for a whole round trip with each block, so it is slow over long distances;
  sending files is faster there.

Only the person at the viewer decides what is forwarded. Nothing is connected until
they open the list. `-Devices=0` turns it off in the server. A viewer that may only
watch can't use it.

## How it works

```mermaid
flowchart LR
  subgraph Server
    A[Xvnc, X11, Wayland,<br>DXGI, ScreenCaptureKit] --> B{What changed?}
    B -->|small change| C[Tight, lossless]
    B -->|motion| D[BGRX to NV12<br>Blood] --> E[NVENC, AMF, VA-API,<br>VideoToolbox, x264]
    E --> F[Parity packets, pacing<br>Blood]
    B -->|still again| C
  end
  subgraph Viewer
    G[Repair] --> H[Decode] --> I[YUV to BGRX<br>Blood] --> J[Window]
    K[Tight] --> J
  end
  F -->|"UDP, AES-128-GCM"| G
  C -->|TCP| K
  G -.->|"loss, arrival times"| F
```

**Each change takes the cheaper way.** Typing and blinking cursors, up to 2% of
the screen, go as lossless rectangles, which is faster than any video encoder.
Larger changes go into the video. The viewer only draws the parts of a video
frame that changed, so the rest of the screen stays lossless.

**No queues.** At most one frame waits for the encoder. If the network is slower
than the desktop, old frames are skipped before they are encoded, not delivered
late. Encoders run without B-frames or lookahead.

**Quality follows the link.** The server estimates bandwidth from the arrival
times of packets and changes the quality frame by frame. Before a frame is encoded,
it tells content that only moved from content that is new. Scrolling costs little
and stays sharp, and a page that opens doesn't hold up the frames after it.

**Lost packets are repaired.** Every frame carries Reed-Solomon parity, more of
it when the link loses more. What parity can't repair is sent again, and a key
frame follows only if that fails as well.

**Sharp when still.** When motion stops, the next few video frames show the same
picture in a better quality, so the whole screen gets sharp at once. Video stores
colours at half the resolution. After a second without motion, the area is sent
again with TigerVNC's Tight encoding, which makes text and user interfaces exact, but
only if the network can take it in one go.

**Pictures keep their pace.** A wireless network delivers them unevenly. The Android
app shows each one a fixed time after it was made, no longer than the network
needs, and sends them from the decoder to the screen without a copy. With a hardware
encoder in the server, it gets as many frames per second as its screen can show.

**Sound waits as little as possible.** It is sent every 5 ms. The Android and macOS
viewers learn how much of a reserve the network needs, and keep to it by playing up
to half a percent faster or slower. Over UDP it doesn't wait for lost packets. Where
packets get lost, everything is sent twice, 10 ms apart.

**The pointer doesn't get stuck.** Its positions go over TCP and UDP, and whichever
is there first counts. Buttons and keys stay on TCP, in order.

**Around the VPN.** A server that is reached through Tailscale tells the viewer its
addresses in the local network. The viewer takes one if it answers sooner, and goes
back within a second when it stops to. The packets are encrypted either way. A server
with `-interface` stays on that interface.

**Order is kept between TCP and UDP.** Both carry a counter, so a late video
frame never covers a newer lossless update.

**Devices have a connection of their own.** It goes to the same port, so a slow thumb
drive doesn't hold up the picture. The side with the device keeps reading from it, and
sends what comes without being asked. That way a gamepad isn't limited to one
answer per round trip: a mouse with 125 reports per second kept its 8 ms between
them over a link with a 41 ms round trip (median 8.0 ms, 95th percentile 8.5 ms).

### Security

Everything starts on the normal RFB connection, with TigerVNC's security types.
The keys for the UDP packets and for the connection of the USB devices, which use
AES-128-GCM, are sent over that connection. They are only secret if the connection is encrypted, so use a `TLS` or
`X509` type, or a VPN such as WireGuard or Tailscale. `VncAuth` and `None` do
not encrypt anything.

### Blood

The parts that do arithmetic for each pixel or packet are written in
[Blood](https://github.com/anomalyco/blood): colour conversion, Reed-Solomon
coding, bandwidth estimation, pacing, quality control, the timing of pictures on
the screen, and the buffering and resampling of sound. They are in
[`lion/core`](lion/core) and compile to a library with a C interface. The rest is
C++, like TigerVNC.

| 1920x1080, Ryzen 7 3700X | Blood | swscale |
| :--- | ---: | ---: |
| BGRX to NV12 | 3.0 ms | 5.3 ms |
| YUV 4:2:0 to BGRX | 1.8 ms | 1.0 ms |
| Parity for 100 + 16 packets | 0.1 ms | |
| Recovery of 4 lost packets | 0.03 ms | |

## Measurements

These numbers compare LionRemote with TigerVNC built from commit `79a35c58` with
the same compiler and options, both with default settings. They are the median of
three runs of 8 seconds.

*Latency* is the time from drawing something on the server's display until
that change is visible on the viewer's display. It covers capture, encoding,
network, decoding and drawing, but not the monitor or the keyboard. Server and
viewer ran on the same computer (Ryzen 7 3700X, GeForce RTX 2060 SUPER), and
`tc netem` shaped the network between them. The desktop was 1920x1080 and changed
60 times per second. Decoding was in software.

- **Video**: smooth moving colours that fill the screen
- **Scrolling**: a page of text that scrolls across the whole screen
- **Window**: the same colours in an area of 640x360
- **Typing**: a strip of 256x16 pixels that changes, like a line being typed

Each cell has the median / 95th percentile latency in ms, the frames per second that
arrived, and the bandwidth in Mbit/s.

#### No limits (loopback)

| | TigerVNC | LionRemote, x264 | LionRemote, NVENC |
| :--- | ---: | ---: | ---: |
| Video | 20.5 / 25.1 ms<br>60 fps, 143.7 | 19.1 / 21.8 ms<br>60 fps, 14.3 | 20.2 / 22.6 ms<br>60 fps, 12.1 |
| Scrolling | 21.7 / 26.7 ms<br>60 fps, 34.3 | 18.4 / 21.7 ms<br>60 fps, 4.9 | 19.4 / 20.7 ms<br>60 fps, 6.0 |
| Window | 7.3 / 11.3 ms<br>60 fps, 14.6 | 8.6 / 10.0 ms<br>60 fps, 3.2 | 8.6 / 9.1 ms<br>60 fps, 2.1 |
| Typing | 4.6 / 8.6 ms<br>60 fps, 0.09 | 2.5 / 2.7 ms<br>60 fps, 0.14 | 2.5 / 2.8 ms<br>60 fps, 0.14 |

#### 100 Mbit/s, 10 ms round trip

| | TigerVNC | LionRemote, x264 | LionRemote, NVENC |
| :--- | ---: | ---: | ---: |
| Video | 47.9 / 55.9 ms<br>37 fps, 88.8 | 27.4 / 30.2 ms<br>60 fps, 14.9 | 27.3 / 29.1 ms<br>60 fps, 12.7 |
| Scrolling | 31.2 / 36.7 ms<br>59 fps, 33.9 | 24.5 / 28.7 ms<br>60 fps, 5.5 | 24.5 / 27.1 ms<br>59 fps, 6.6 |
| Window | 14.8 / 18.6 ms<br>60 fps, 14.6 | 14.3 / 15.8 ms<br>60 fps, 3.8 | 14.1 / 14.9 ms<br>60 fps, 2.7 |
| Typing | 9.7 / 13.5 ms<br>60 fps, 0.09 | 7.5 / 7.8 ms<br>60 fps, 0.17 | 7.6 / 7.8 ms<br>60 fps, 0.17 |

#### 20 Mbit/s, 30 ms round trip

| | TigerVNC | LionRemote, x264 | LionRemote, NVENC |
| :--- | ---: | ---: | ---: |
| Video | 184.8 / 255.9 ms<br>8 fps, 20.2 | 45.9 / 48.6 ms<br>60 fps, 15.0 | 44.2 / 46.0 ms<br>60 fps, 12.9 |
| Scrolling | 74.0 / 94.7 ms<br>29 fps, 15.9 | 37.0 / 51.9 ms<br>60 fps, 5.6 | 38.0 / 46.5 ms<br>59 fps, 7.2 |
| Window | 34.4 / 38.3 ms<br>59 fps, 14.4 | 26.0 / 27.7 ms<br>60 fps, 3.9 | 25.1 / 25.7 ms<br>60 fps, 2.8 |
| Typing | 19.8 / 23.7 ms<br>60 fps, 0.09 | 17.6 / 17.9 ms<br>60 fps, 0.32 | 17.6 / 17.9 ms<br>60 fps, 0.32 |

#### 20 Mbit/s, 30 ms round trip, 1% loss

| | TigerVNC | LionRemote, x264 | LionRemote, NVENC |
| :--- | ---: | ---: | ---: |
| Video | 183.1 / 301.8 ms<br>8 fps, 20.2 | 45.9 / 48.7 ms<br>60 fps, 15.0 | 44.3 / 46.2 ms<br>59 fps, 12.2 |
| Scrolling | 74.0 / 105.7 ms<br>26 fps, 14.4 | 37.1 / 51.6 ms<br>59 fps, 5.6 | 37.7 / 52.9 ms<br>57 fps, 7.1 |
| Window | 35.1 / 49.5 ms<br>56 fps, 13.7 | 26.1 / 28.1 ms<br>60 fps, 4.2 | 25.1 / 26.1 ms<br>60 fps, 3.2 |
| Typing | 19.8 / 23.7 ms<br>59 fps, 0.09 | 18.0 / 37.0 ms<br>60 fps, 0.62 | 18.5 / 40.0 ms<br>60 fps, 0.67 |

#### 20 Mbit/s, 80 ms round trip, 1% loss

| | TigerVNC | LionRemote, x264 | LionRemote, NVENC |
| :--- | ---: | ---: | ---: |
| Video | 181.2 / 418.3 ms<br>6 fps, 15.4 | 69.5 / 72.7 ms<br>59 fps, 13.9 | 69.1 / 71.6 ms<br>56 fps, 11.8 |
| Scrolling | 102.7 / 197.7 ms<br>17 fps, 9.3 | 63.0 / 73.0 ms<br>59 fps, 5.6 | 62.2 / 76.7 ms<br>59 fps, 6.9 |
| Window | 61.0 / 70.1 ms<br>37 fps, 9.2 | 51.2 / 53.2 ms<br>59 fps, 3.9 | 50.2 / 51.6 ms<br>59 fps, 2.8 |
| Typing | 45.5 / 54.0 ms<br>58 fps, 0.09 | 48.5 / 104.5 ms<br>57 fps, 0.42 | 46.2 / 106.4 ms<br>57 fps, 0.43 |

#### Processor use without limits, in % of one core

| | TigerVNC<br>server / viewer | x264<br>server / viewer | NVENC<br>server / viewer |
| :--- | ---: | ---: | ---: |
| Video | 74 / 82 | 244 / 71 | 54 / 72 |
| Scrolling | 77 / 41 | 176 / 50 | 43 / 41 |
| Window | 12 / 11 | 138 / 35 | 12 / 25 |
| Typing | 1 / 1 | 1 / 2 | 1 / 2 |

TigerVNC is still better at some things:

- On a fast local network a small moving window arrives about a millisecond sooner.
- Encoding in software costs processor time, up to 2.5 cores here. Use a GPU where
  there is one.
- With packet loss, one in twenty typed changes takes longer than with TigerVNC
  (37 instead of 24 ms at 30 ms round trip, 105 instead of 54 ms at 80 ms).
  These changes go over TCP in both programs.
- The longest pause while scrolling without limits was 41 to 65 ms, instead of 27 ms.

To repeat them: `lion/bench/run.sh <build> video|scroll|window|type 8`, with for
example `NETEM="delay 15ms rate 20mbit loss 1%"`.

## Settings

The defaults are meant to be right. These can be given to any server, on the
command line or in its configuration:

| Server | Default | |
| :--- | :--- | :--- |
| `Video` | on | Send motion as video |
| `VideoUdp` | on | Use UDP where it gets through |
| `VideoEncoder` | `auto` | For example `h264_nvenc`, `hevc_vaapi`, `libx264` or `lcevc` (experimental, used by `auto` when a viewer asks for it) |
| `VideoBitrate` | 100 | Upper limit in Mbit/s |
| `VideoSmallUpdates` | on | Send small changes losslessly instead of as video |
| `FrameRate` | 144 | Most updates per second. A viewer gets as many as its screen can show, up to this |
| `Audio` | on | Let viewers hear the desktop |
| `FileTransfer` | on | Let viewers send, fetch and delete files. Off when `x0vncserver` or `w0vncserver` run as root |
| `Devices` | on | Let viewers forward USB devices in both directions |

| Viewer | Default | |
| :--- | :--- | :--- |
| `Video` | on | Ask for video. Also in the options, as "Stream motion as video" |
| `VideoUdp` | on | Accept video over UDP |
| `VideoCodec` | `auto` | `h264`, `hevc`, `av1`, or `lcevc` (experimental; also in the options, as "H.264 + LCEVC (Experimental)") |
| `Audio` | on | Play the sound of the server |
| `SavePasswords` | on | Offer to remember passwords |
| `Toolbar` | on | Show the buttons at the upper edge |

All other parameters are TigerVNC's and are described in the manual pages.
`-Log '*:stderr:30'` shows which encoder is used and whether UDP works.

## Build

Every push is built and tested for all platforms in
[`build.yml`](.github/workflows/build.yml), which is also the reference for the
packages that are needed. For Linux, with Docker and Blood 0.0.30:

```sh
docker build -t lionremote-build -f lion/docker/Dockerfile.linux lion/docker
docker run --rm -v "$PWD:$PWD" -v "$(dirname "$(command -v blood)"):/blood" -w "$PWD" \
  lionremote-build bash -c 'export PATH=/blood:$PATH
    lion/deps/build.sh deps
    lion/build-linux.sh build -DFFMPEG_DIR=$PWD/deps
    lion/package/linux.sh build dist'
```

The Android app needs JDK 17, the Android SDK and NDK 27.2.12479018:

```sh
ANDROID_NDK=$ANDROID_HOME/ndk/27.2.12479018 lion/deps/android.sh deps
cd android && LIONREMOTE_ANDROID_DEPS=$PWD/../deps ./gradlew assembleRelease
```

## Limits

- Video is 8 bit with 4:2:0 colour. Coloured text looks softer while it moves.
- Everybody connected to the same server gets their own encoder.
- Hardware encoding was tested on NVIDIA (Linux and Windows) and Apple Silicon.
  The AMD, Intel and VA-API encoders are built in, but have not been tried on real
  hardware. The server checks whether they can change the quality with every frame,
  and uses a fixed one otherwise.
- The Android app was tested in the emulator with Android 15, not yet on many phones. It
  sends single files, not folders, and has no SSH tunnel of its own, no AV1 and no
  listening mode. Android keeps some shortcuts of a real keyboard for itself, such as
  Alt+Tab; the key row has them.
- Forwarding of USB devices was tested between Linux computers, with a thumb drive, a
  sound card, a mouse and a tablet, with a thumb drive from Android to Linux, and with a
  gamepad that Linux and Windows used. All of them were emulated. Webcams and real
  gamepads have not been tried yet, and neither has lending devices from Windows and macOS.
- Problems in LionRemote belong in [this repository](https://github.com/cnmoro/lionremote/issues),
  not with the TigerVNC project.

## Licence and credits

GPL-2.0-or-later, see [LICENCE.TXT](LICENCE.TXT). LionRemote is almost entirely
the work of the [TigerVNC](https://tigervnc.org) authors and those before them, who
are listed in [doc/README.rst](doc/README.rst). Releases include
[FFmpeg](https://ffmpeg.org), [x264](https://www.videolan.org/developers/x264.html) and
[dav1d](https://code.videolan.org/videolan/dav1d).
