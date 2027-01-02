#!/bin/bash
# Builds LCEVCdec 3.3.9 + the end-to-end decode/benchmark tool and measures the LCEVC+H.264
# conformance stream against H.264-only 1080p encode/decode.
#
#   lion/experiments/lcevc/e2e/run_e2e.sh
#
# Environment: BLOOD/LCEVC_SRC not needed here; CC (default gcc), WORK, LCEVCJS_SRC.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=${WORK:-${TMPDIR:-/tmp}/lionremote-lcevc-e2e}
mkdir -p "$work"
LCEVC_SRC=${LCEVC_SRC:-$work/LCEVCdec-3.3.9}
LCEVCJS_SRC=${LCEVCJS_SRC:-$work/LCEVCdecJS}
CC=${CC:-gcc}

if [ ! -f "$LCEVC_SRC/CMakeLists.txt" ]; then
  git clone -q --depth 1 -b 3.3.9 https://github.com/v-novaltd/LCEVCdec.git "$LCEVC_SRC"
fi
if [ ! -f "$LCEVCJS_SRC/test/assets/conformance/cactus-1920x1080.mp4" ]; then
  git clone -q --depth 1 https://github.com/v-novaltd/LCEVCdecJS.git "$LCEVCJS_SRC"
fi

if [ ! -f "$work/lcevc-build/lib/liblcevc_dec_core.a" ]; then
  cmake -S "$LCEVC_SRC" -B "$work/lcevc-build" -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_SHARED_LIBS=OFF -DVN_SDK_TRACING=OFF -DVN_SDK_METRICS=OFF \
    -DVN_SDK_DIAGNOSTICS_ASYNC=OFF > "$work/cmake.log"
  cmake --build "$work/lcevc-build" -j"$(nproc)" > "$work/build.log"
  cmake --install "$work/lcevc-build" --prefix "$work/lcevc-install" > /dev/null
fi

gcc -O2 \
  -I"$work/lcevc-install/include" -I"$LCEVC_SRC/src/utility/include" \
  "$here/lcevc_e2e.c" "$LCEVC_SRC/src/utility/src/extract.c" \
  -L"$work/lcevc-install/lib" -llcevc_dec_api -llcevc_dec_api_utility \
  -llcevc_dec_core -llcevc_dec_core_sequencing -lstdc++ -lm -lpthread \
  $(pkg-config --cflags --libs libavformat libavcodec libavutil) \
  -o "$work/lcevc_e2e"

mp4="$LCEVCJS_SRC/test/assets/conformance/cactus-1920x1080.mp4"
model="$LCEVCJS_SRC/test/assets/conformance/cactus-1920x1080-model.yuv"
"$work/lcevc_e2e" "$mp4" "$work/lcevc_dec.yuv"
ls -l "$work/lcevc_dec.yuv" "$model"
echo "--- decode CPU (ms/frame, single-thread, 10-frame clip, avg of 20) ---"
"$work/lcevc_e2e" "$mp4" - --repeat 20 --threads 1
"$work/lcevc_e2e" "$mp4" - --repeat 20 --base-only
echo "--- H.264-only 1080p encodes at ~same total bitrate ---"
ffmpeg -y -v error -f rawvideo -pix_fmt yuv420p -s 1920x1080 -r 30 -i "$model" \
  -c:v libx264 -preset superfast -tune zerolatency -forced-idr 1 \
  -x264-params "scenecut=0:repeat-headers=1:bframes=0:ref=1:slices=4" \
  -b:v 6742k -maxrate 6742k -bufsize 6742k -pass 1 -passlogfile "$work/pass_lion" \
  -pix_fmt yuv420p -f mp4 /dev/null
ffmpeg -y -v error -f rawvideo -pix_fmt yuv420p -s 1920x1080 -r 30 -i "$model" \
  -c:v libx264 -preset superfast -tune zerolatency -forced-idr 1 \
  -x264-params "scenecut=0:repeat-headers=1:bframes=0:ref=1:slices=4" \
  -b:v 6742k -maxrate 6742k -bufsize 6742k -pass 2 -passlogfile "$work/pass_lion" \
  -pix_fmt yuv420p "$work/h264_1080_lion.mp4"
echo "--- decode CPU H.264-only 1080p ---"
"$work/lcevc_e2e" "$work/h264_1080_lion.mp4" - --repeat 20 --base-only
echo "--- quality proxy vs conformance model (model is LCEVC LTM output, see README caveat) ---"
python3 - "$work/lcevc_dec.yuv" "$model" "$mp4" "$work/h264_1080_lion.mp4" <<'PY'
import numpy as np, math, os, sys, subprocess
W,H=1920,1080; fs=W*H*3//2; dur=10/30
model=np.fromfile(sys.argv[2],dtype=np.uint8)
def psnr(a,b):
    d=a.astype(np.int32)-b.astype(np.int32); return 10*math.log10(255*255/max(np.mean(d*d),1e-9))
lcevc=np.fromfile(sys.argv[1],dtype=np.uint8)
raw=subprocess.check_output(['ffmpeg','-v','error','-i',sys.argv[4],'-f','rawvideo','-pix_fmt','yuv420p','-'])
h264=np.frombuffer(raw,dtype=np.uint8)
print('LCEVC decoded vs model PSNR %.2f dB (stream %.3f Mbps)' % (psnr(lcevc,model), os.path.getsize(sys.argv[3])*8/dur/1e6))
print('H.264-only vs model PSNR %.2f dB (stream %.3f Mbps)' % (psnr(h264,model), os.path.getsize(sys.argv[4])*8/dur/1e6))
PY
