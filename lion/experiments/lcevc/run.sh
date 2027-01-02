#!/bin/bash
# Builds the experimental LCEVC Blood kernels, the reference LCEVCdec pixel-processing
# library, and runs lion/experiments/lcevc/bench.c against both.
#
#   lion/experiments/lcevc/run.sh
#
# Environment:
#   BLOOD        blood compiler (default: blood in PATH)
#   LCEVC_SRC    LCEVCdec checkout (default: clones into $WORK/LCEVCdec)
#   WORK         scratch build dir (default: $TMPDIR/lionremote-lcevc)
#   BLOOD_CPU    target CPU for the Blood build (default: compiler default, x86-64-v3)
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/../../.." && pwd)
work=${WORK:-${TMPDIR:-/tmp}/lionremote-lcevc}
LCEVC_SRC=${LCEVC_SRC:-$work/LCEVCdec}
BLOOD=${BLOOD:-$(command -v blood || true)}
if [ -z "$BLOOD" ] || [ ! -x "$BLOOD" ]; then
  for cand in "$src/../toolchain/blood/blood" "$HOME/.local/blood/blood" "$HOME/.blood/bin/blood"; do
    if [ -x "$cand" ]; then BLOOD=$cand; break; fi
  done
fi
if [ -z "$BLOOD" ] || [ ! -x "$BLOOD" ]; then
  echo "blood compiler not found (set BLOOD=...)" >&2
  exit 1
fi

mkdir -p "$work"

if [ ! -f "$LCEVC_SRC/CMakeLists.txt" ]; then
  git clone -q --depth 1 https://github.com/v-novaltd/LCEVCdec.git "$LCEVC_SRC"
fi

if [ ! -f "$work/lcevc-build/lib/liblcevc_dec_pixel_processing.a" ]; then
  cmake -S "$LCEVC_SRC" -B "$work/lcevc-build" -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_SHARED_LIBS=OFF -DVN_SDK_TRACING=OFF -DVN_SDK_METRICS=OFF \
    -DVN_SDK_DIAGNOSTICS_ASYNC=OFF > "$work/lcevc-cmake.log"
  cmake --build "$work/lcevc-build" -j"$(nproc)" > "$work/lcevc-build.log"
fi

mkdir -p "$work/blood"
blood_build() {
  if [ -n "${BLOOD_CPU:-}" ]; then
    BLOOD_CPU="$BLOOD_CPU" "$BLOOD" "$@"
  else
    "$BLOOD" "$@"
  fi
}
(cd "$src/lion/core" && blood_build build lioncore.abi \
  --release --opt 3 --emit staticlib \
  --emit-header "$work/blood/lioncore.h" -o "$work/blood/liblioncore.a" \
  > "$work/blood-build.log")

inc=(
  -I"$work/blood"
  -I"$LCEVC_SRC/src/pixel_processing/src"
  -I"$LCEVC_SRC/src/pixel_processing/include"
  -I"$LCEVC_SRC/src/common/include"
  -I"$LCEVC_SRC/src/enhancement/include"
  -I"$LCEVC_SRC/src/pipeline/include"
  -I"$work/lcevc-build/generated"
  -I"$LCEVC_SRC/include"
)
cc=${CC:-gcc}
"$cc" -O2 -march=native "${inc[@]}" "$here/bench.c" \
  "$work/blood/liblioncore.a" \
  "$work/lcevc-build/lib/liblcevc_dec_pixel_processing.a" \
  "$work/lcevc-build/lib/liblcevc_dec_common.a" \
  -lm -lpthread -o "$work/lcevc_bench"

"$work/lcevc_bench"
