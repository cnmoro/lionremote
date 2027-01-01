#!/bin/bash
# Builds the viewer, the servers and Xvnc on Linux.
#
#   lion/build-linux.sh <build dir> [cmake options]
#
# Needs the packages from lion/docker/Dockerfile.linux and blood in PATH.
set -euo pipefail

src=$(cd "$(dirname "$0")/.." && pwd)
build=$1
shift
xorg=${XORG_SOURCE:-/usr/src/xorg-server.tar.xz}

mkdir -p "$build"
build=$(cd "$build" && pwd)

cmake -S "$src" -B "$build" -G "Unix Makefiles" \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr "$@"
make -C "$build" -j"$(nproc)"

# Xvnc is a normal X server with our own display driver
xserver=$build/unix/xserver
if [ ! -e "$xserver/configure.ac" ]; then
  mkdir -p "$xserver"
  tar xf "$xorg" --strip-components=1 -C "$xserver"
  (cd "$xserver" && patch -p1 < "$src/unix/xserver21.patch")
fi
cp -R "$src/unix/xserver/hw/vnc" "$xserver/hw/"

if [ ! -e "$xserver/config.status" ]; then
  cd "$xserver"
  autoreconf -fiv
  ./configure --prefix=/usr --disable-silent-rules \
    --with-pic --without-dtrace --disable-static \
    --disable-xorg --disable-xnest --disable-xvfb --disable-dmx \
    --disable-xwin --disable-xephyr --disable-kdrive --disable-xwayland \
    --disable-config-hal --disable-config-udev --disable-devel-docs \
    --disable-unit-tests --disable-selective-werror --disable-xinerama \
    --enable-dri --enable-dri2 --enable-dri3 --enable-glx --enable-glamor \
    --with-default-font-path="/usr/share/fonts/X11/misc,/usr/share/fonts/X11/Type1,built-ins" \
    --with-xkb-path=/usr/share/X11/xkb --with-xkb-output=/var/lib/xkb \
    --with-xkb-bin-directory=/usr/bin \
    --with-serverconfig-path=/usr/lib/xorg \
    CFLAGS="-O2 -g1" CXXFLAGS="-O2 -g1"
fi
make -C "$xserver" TIGERVNC_SRCDIR="$src" TIGERVNC_BUILDDIR="$build" \
  -j"$(nproc)"
