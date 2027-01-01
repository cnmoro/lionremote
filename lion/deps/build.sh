#!/bin/bash
# Builds a small static FFmpeg with just the codecs that LionRemote uses, so
# that the programs don't depend on the FFmpeg of the system.
#
#   lion/deps/build.sh <prefix>
#
# Works on Linux, macOS and in MSYS2 (UCRT64 and CLANGARM64).
set -euo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
prefix=$(mkdir -p "$1" && cd "$1" && pwd)
work=${WORK:-$prefix/src}
jobs=$(getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.ncpu)
case "$(uname -s)" in
  Linux) os=linux ;;
  Darwin) os=macos ;;
  *) os=windows ;;
esac
cc=${CC:-$([ $os = linux ] && echo gcc || echo cc)}
if [ $os = windows ] && ! command -v cc >/dev/null; then cc=clang; fi
# MSYS2 itself runs emulated on arm64, so uname would say x86_64 there
machine=${MSYSTEM_CARCH:-$(uname -m)}
x264_host=()
threads=--enable-pthreads
if [ $os = windows ]; then
  x264_host=(--host="$machine-w64-mingw32")
  threads="--enable-w32threads --disable-pthreads"
fi

FFMPEG=n7.1.1
X264=master
DAV1D=1.5.1
NVENC=n12.1.14.0
AMF=v1.4.36

mkdir -p "$work"
cd "$work"
export PKG_CONFIG_PATH=$prefix/lib/pkgconfig:${PKG_CONFIG_PATH:-}

fetch() { # <dir> <url> <tag>
  [ -d "$1" ] || git -c advice.detachedHead=false clone -q --depth 1 -b "$3" "$2" "$1"
}

fetch x264 https://github.com/mirror/x264.git $X264
(cd x264 && CC=$cc ./configure --prefix="$prefix" --enable-static \
  --enable-pic --disable-cli --disable-opencl --bit-depth=8 \
  --disable-avs --disable-swscale --disable-lavf --disable-ffms \
  --disable-gpac --disable-lsmash ${x264_host[@]+"${x264_host[@]}"} &&
  make -j"$jobs" && make install)

fetch dav1d https://github.com/videolan/dav1d.git $DAV1D
(cd dav1d && [ -d build ] || CC=$cc meson setup build --prefix="$prefix" \
  --libdir=lib --buildtype=release -Ddefault_library=static \
  -Denable_tools=false -Denable_tests=false -Dbitdepths=8 &&
  ninja -C build install)

hw=()
if [ $os != macos ]; then
  if [ "$machine" = x86_64 ]; then
    fetch nvenc https://github.com/FFmpeg/nv-codec-headers.git $NVENC
    make -C nvenc PREFIX="$prefix" install
    hw+=(--enable-ffnvcodec --enable-nvenc
         --enable-encoder=h264_nvenc,hevc_nvenc,av1_nvenc)
    fetch amf https://github.com/GPUOpen-LibrariesAndSDKs/AMF.git $AMF
    mkdir -p "$prefix/include/AMF"
    cp -R amf/amf/public/include/* "$prefix/include/AMF/"
    hw+=(--enable-amf --enable-encoder=h264_amf,hevc_amf,av1_amf)
  fi
fi
case $os in
  linux)
    hw+=(--enable-vaapi
         --enable-encoder=h264_vaapi,hevc_vaapi,av1_vaapi) ;;
  windows)
    hw+=(--target-os=mingw32 --enable-mediafoundation
         --enable-encoder=h264_mf,hevc_mf --enable-d3d11va
         --enable-hwaccel=h264_d3d11va,h264_d3d11va2
         --enable-hwaccel=hevc_d3d11va,hevc_d3d11va2)
    [ "$machine" = x86_64 ] || hw+=(--arch=aarch64) ;;
  macos)
    hw+=(--enable-videotoolbox
         --enable-hwaccel=h264_videotoolbox,hevc_videotoolbox) ;;
esac

fetch ffmpeg https://github.com/FFmpeg/FFmpeg.git $FFMPEG
cd ffmpeg
# Git on Windows may have given it other line endings
grep -q live_quality libavcodec/nvenc.c ||
  tr -d '\r' < "$here/live-quality.patch" | git apply --ignore-whitespace -
./configure --prefix="$prefix" --cc="$cc" --enable-gpl --enable-static \
  --disable-shared --enable-pic --disable-programs --disable-doc \
  --disable-everything --disable-autodetect --disable-network \
  --disable-avformat --disable-avfilter --disable-avdevice \
  --disable-swresample --disable-postproc --disable-debug \
  --enable-avcodec --enable-swscale $threads \
  --pkg-config-flags=--static --enable-libx264 --enable-libdav1d \
  --extra-cflags="-I$prefix/include" --extra-ldflags="-L$prefix/lib" \
  --enable-encoder=libx264 --enable-decoder=h264,hevc,libdav1d \
  --enable-parser=h264,hevc,av1 ${hw[@]+"${hw[@]}"} ||
  { tail -30 ffbuild/config.log; exit 1; }
make -j"$jobs"
make install
grep -E "^Libs|^Requires" "$prefix"/lib/pkgconfig/libav*.pc
