#!/bin/bash
# Makes a .deb and a .tar.gz from a finished build.
#
#   lion/package/linux.sh <build dir> <output dir>
set -euo pipefail

src=$(cd "$(dirname "$0")/../.." && pwd)
build=$(cd "$1" && pwd)
out=$(mkdir -p "$2" && cd "$2" && pwd)
version=$(sed -n 's/^set(VERSION \(.*\))/\1/p' "$src/CMakeLists.txt")
arch=$(dpkg --print-architecture)
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
chmod 755 "$stage"

make -C "$build" install DESTDIR="$stage" >/dev/null
install -m 755 "$build/unix/xserver/hw/vnc/Xvnc" "$stage/usr/bin/Xvnc"
install -m 644 "$build/unix/xserver/hw/vnc/Xvnc.man" "$stage/usr/share/man/man1/Xvnc.1" 2>/dev/null ||
  install -m 644 "$src/unix/xserver/hw/vnc/Xvnc.man" "$stage/usr/share/man/man1/Xvnc.1"
ln -sf vncviewer "$stage/usr/bin/lionremote"
find "$stage" -type f -exec sh -c 'file -b "$1" | grep -q "^ELF"' _ {} \; -exec strip --strip-unneeded {} \;
find "$stage/usr/share/man" -type f -name '*.[1-8]' -exec gzip -9nf {} \;

tar czf "$out/lionremote-$version-linux-$arch.tar.gz" --owner=0 --group=0 \
  -C "$stage" .

# Ask dpkg which packages the libraries come from
work=$(mktemp -d)
mkdir -p "$work/debian"
echo "Source: lionremote" > "$work/debian/control"
programs=$(find "$stage/usr" -type f -perm -100 -exec sh -c 'file -b "$1" | grep -q "^ELF"' _ {} \; -print)
depends=$(cd "$work" && dpkg-shlibdeps -O --ignore-missing-info $programs 2>/dev/null |
          sed 's/^shlibs:Depends=//')
rm -rf "$work"

mkdir -p "$stage/DEBIAN"
cat > "$stage/DEBIAN/control" <<EOF
Package: lionremote
Version: $version
Architecture: $arch
Maintainer: The LionRemote authors <noreply@github.com>
Installed-Size: $(du -sk "$stage/usr" | cut -f1)
Depends: $depends, x11-xkb-utils, xkb-data, xauth, perl
Recommends: xfonts-base, x11-xserver-utils, libgl1-mesa-dri
Conflicts: tigervnc-viewer, tigervnc-standalone-server, tigervnc-common, tigervnc-scraping-server, tigervnc-tools, tigervnc-xorg-extension
Replaces: tigervnc-viewer, tigervnc-standalone-server, tigervnc-common, tigervnc-scraping-server, tigervnc-tools, tigervnc-xorg-extension
Provides: vnc-viewer, vnc-server
Section: x11
Priority: optional
Homepage: https://github.com/cnmoro/lionremote
Description: Low-latency remote desktop
 LionRemote is VNC with a video stream: what moves is sent as H.264, HEVC
 or AV1, and what stands still is exact to the pixel. It has a viewer, a
 server with virtual desktops (Xvnc) and servers for existing X11 and Wayland
 sessions.
EOF
cat > "$stage/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = configure ]; then
  # Members of the group can plug USB devices of another computer in here
  if ! getent group lionremote >/dev/null; then
    groupadd --system lionremote
    # Who installs it is an administrator already
    user=${SUDO_USER:-}
    if [ -z "$user" ] && [ -n "${PKEXEC_UID:-}" ]; then
      user=$(id -un "$PKEXEC_UID" 2>/dev/null || true)
    fi
    if [ -n "$user" ] && [ "$user" != root ]; then
      usermod -aG lionremote "$user" || true
    fi
  fi
  if [ -d /run/systemd/system ]; then
    systemctl daemon-reload || true
    systemctl enable lionremote-usb.socket || true
    systemctl restart lionremote-usb.socket || true
  fi
fi
EOF
cat > "$stage/DEBIAN/prerm" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = remove ] && [ -d /run/systemd/system ]; then
  systemctl disable --now lionremote-usb.socket || true
fi
EOF
cat > "$stage/DEBIAN/postrm" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = remove ] && [ -d /run/systemd/system ]; then
  systemctl daemon-reload || true
fi
EOF
chmod 755 "$stage/DEBIAN/postinst" "$stage/DEBIAN/prerm" "$stage/DEBIAN/postrm"
dpkg-deb --root-owner-group -b "$stage" "$out/lionremote_${version}_$arch.deb"
ls -l "$out"
