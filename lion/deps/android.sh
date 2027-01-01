#!/bin/bash
# Builds the libraries that the Android app needs, as static libraries.
#
#   ANDROID_NDK=<dir> lion/deps/android.sh <prefix>
#
# Needs a Linux host with make, cmake, ninja, meson, m4 and pkg-config.
set -euo pipefail

prefix=$(mkdir -p "$1" && cd "$1" && pwd)
work=$prefix/src
jobs=$(nproc)
api=26
host=aarch64-linux-android
tools=$ANDROID_NDK/toolchains/llvm/prebuilt/linux-x86_64/bin

GMP=6.3.0
NETTLE=3.10.1
GNUTLS=3.8.9
PIXMAN=0.44.2
JPEG=3.1.0
FFMPEG=n7.1.1
LIBUSB=1.0.28

export CC=$tools/$host$api-clang CXX=$tools/$host$api-clang++
export AR=$tools/llvm-ar RANLIB=$tools/llvm-ranlib STRIP=$tools/llvm-strip NM=$tools/llvm-nm
export CFLAGS="-O2 -fPIC" CXXFLAGS="-O2 -fPIC"
export CPPFLAGS="-I$prefix/include" LDFLAGS="-L$prefix/lib"
export PKG_CONFIG_LIBDIR=$prefix/lib/pkgconfig PKG_CONFIG_PATH=

mkdir -p "$work"
cd "$work"

fetch() { # <file> <sha256> <url>...
  local file=$1 sum=$2 url
  shift 2
  for url in "$@"; do
    [ -e "$file" ] || curl -fsSL --retry 3 -o "$file" "$url" || rm -f "$file"
  done
  echo "$sum  $file" | sha256sum -c
  tar xf "$file"
}

autotools() { # <dir> <configure options>
  (cd "$1" && shift && ./configure --host=$host --prefix="$prefix" \
     --enable-static --disable-shared "$@" > configure.out 2>&1 ||
     { tail -30 configure.out; exit 1; }
   make -j"$jobs" > make.out 2>&1 || { tail -30 make.out; exit 1; }
   make install > /dev/null)
}

fetch gmp.tar.xz a3c2b80201b89e68616f4ad30bc66aee4927c3ce50e33929ca819d5c43538898 \
  https://ftp.gnu.org/gnu/gmp/gmp-$GMP.tar.xz https://gmplib.org/download/gmp/gmp-$GMP.tar.xz
CC_FOR_BUILD=gcc autotools gmp-$GMP

fetch nettle.tar.gz b0fcdd7fc0cdea6e80dcf1dd85ba794af0d5b4a57e26397eee3bc193272d9132 https://ftp.gnu.org/gnu/nettle/nettle-$NETTLE.tar.gz
CC_FOR_BUILD=gcc autotools nettle-$NETTLE --disable-documentation --disable-openssl \
  --libdir="$prefix/lib" --enable-arm64-crypto=no --enable-fat

fetch gnutls.tar.xz 69e113d802d1670c4d5ac1b99040b1f2d5c7c05daec5003813c049b5184820ed https://www.gnupg.org/ftp/gcrypt/gnutls/v3.8/gnutls-$GNUTLS.tar.xz
autotools gnutls-$GNUTLS --with-included-libtasn1 --with-included-unistring \
  --without-p11-kit --without-idn --without-brotli --without-zstd --without-zlib \
  --without-tpm --without-tpm2 --disable-doc --disable-tools --disable-tests \
  --disable-cxx --disable-nls --disable-libdane \
  --with-default-trust-store-dir=/system/etc/security/cacerts

fetch pixman.tar.gz 6349061ce1a338ab6952b92194d1b0377472244208d47ff25bef86fc71973466 https://www.cairographics.org/releases/pixman-$PIXMAN.tar.gz
cat > cross.ini <<EOF
[binaries]
c = '$CC'
ar = '$AR'
strip = '$STRIP'
[host_machine]
system = 'android'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
EOF
# Only the regions are used, so there is nothing for NEON to do
(cd pixman-$PIXMAN && rm -rf build && env -u CC -u CXX -u CFLAGS -u LDFLAGS -u CPPFLAGS \
  meson setup build --cross-file ../cross.ini --prefix="$prefix" --libdir=lib \
  --buildtype=release -Ddefault_library=static -Da64-neon=disabled -Dtests=disabled \
  -Ddemos=disabled > /dev/null && ninja -C build install > /dev/null)

fetch jpeg.tar.gz 9564c72b1dfd1d6fe6274c5f95a8d989b59854575d4bbee44ade7bc17aa9bc93 https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/$JPEG/libjpeg-turbo-$JPEG.tar.gz
env -u CC -u CXX -u CFLAGS -u CXXFLAGS -u LDFLAGS -u CPPFLAGS cmake -S libjpeg-turbo-$JPEG -B jpeg -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-$api -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$prefix" -DENABLE_SHARED=OFF -DWITH_TURBOJPEG=OFF > /dev/null
ninja -C jpeg install > /dev/null

# The app gets its devices from Android, and only hands them over
fetch libusb.tar.bz2 966bb0d231f94a474eaae2e67da5ec844d3527a1f386456394ff432580634b29 https://github.com/libusb/libusb/releases/download/v$LIBUSB/libusb-$LIBUSB.tar.bz2
autotools libusb-$LIBUSB --disable-udev

# For phones without a usable decoder in hardware
[ -d ffmpeg ] || git -c advice.detachedHead=false clone -q --depth 1 -b $FFMPEG \
  https://github.com/FFmpeg/FFmpeg.git ffmpeg
(cd ffmpeg && ./configure --prefix="$prefix" --enable-cross-compile --target-os=android \
  --arch=aarch64 --cc="$CC" --ar="$AR" --ranlib="$RANLIB" --strip="$STRIP" --nm="$NM" \
  --enable-static --disable-shared --enable-pic --disable-programs --disable-doc \
  --disable-everything --disable-autodetect --disable-network --disable-avformat \
  --disable-avfilter --disable-avdevice --disable-swresample --disable-swscale \
  --disable-postproc --disable-debug --enable-avcodec --enable-pthreads \
  --enable-decoder=h264,hevc --enable-parser=h264,hevc > configure.out ||
  { tail -30 ffbuild/config.log; exit 1; }
 make -j"$jobs" > make.out 2>&1 || { tail -30 make.out; exit 1; }
 make install > /dev/null)

ls "$prefix"/lib/*.a
