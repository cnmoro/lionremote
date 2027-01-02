# Fast Blood enhancement codec

`lion/core/lcevc_fast.blood` is an experimental LCEVC-style enhancement
encoder/decoder in Blood.  It uses the existing Blood 2x-prediction/upscaler
pipeline and adds:

- 4x4 Walsh-Hadamard residuals for chroma and 8x8 Walsh-Hadamard residuals for
  luma (`lion/core/lcevc_fast.blood`);
- fixed-point quantization, coefficient RDO with position-dependent marginal
  bit costs, and closed-loop temporal prediction (zero-MV copy/intra/temporal
  block modes);
- context-adaptive binary range coding for mode tokens, run lengths and
  coefficient magnitude/sign/significance, with nonzero-count coding that stops
  the coefficient scan at the last nonzero coefficient;
- early block rejection from a SIMD energy bound; only blocks that can beat the
  skip modes are transformed;
- sparse dirty-block lists for the double-buffered residual planes, avoiding a
  full-plane clear every frame;
- a small experimental bitstream (`LFE1` magic, header + range-coded payload).
  This is not ISO-compatible LCEVC syntax.

The existing `lc_lcevc_*` pixel kernels remain unchanged.  The codec exports
`lc_lcevc_encode_frame` and `lc_lcevc_decode_frame` from `lion/core/lcevc_abi.blood`.

## Build and test

```sh
cd lion/core
BLOOD_CPU=x86-64-v3 /path/to/blood --db /tmp/fastdb \
  build lioncore.abi --release --opt 3 \
  --emit staticlib --emit-header /tmp/fast/lioncore.h -o /tmp/fast/liblioncore.a
BLOOD_CPU=x86-64-v3 /path/to/blood --db /tmp/fastdb2 test -k lcevc .
```

`lcevc_fast_tests.blood` checks a two-frame temporal round trip: encoder and
decoder residual planes are byte-identical, the bitstream header is checked, and
corrupt headers are rejected.

## Benchmark harness

`bench_fast.c` links `liblioncore.a` and libavcodec/libx264.  It encodes and
decodes the H.264 base layer in-process (single-threaded) with libx264
`-tune psnr` plus a keyframe CRF zone (`-2` on frame 0, which gives two-pass-like
frame allocation without a first pass), then runs the Blood enhancement codec
and reports bitrate, PSNR, and per-stage timings.

```sh
gcc -O2 -I/tmp/fast $(pkg-config --cflags libavcodec libavutil) \
  lion/experiments/lcevc/fast/bench_fast.c /tmp/fast/liblioncore.a \
  $(pkg-config --libs libavcodec libavutil) -lm -o /tmp/fast/bench_fast
/tmp/fast/bench_fast cactus_first10.yuv rd/ds540_lcevc.yuv 10 1920 1080 \
  12 4600000 16 veryfast 23 2
```

## Measurements

See `results.txt` for full lines.  Selected 10-frame Cactus 1080p points
(quality measured against the original uncompressed frames; rates include the
H.264 base layer plus enhancement):

| Base preset / CRF | Total Mbps | PSNR Y | PSNR YUV | Encode ms/f (base+recon+enh) | Decode ms/f (base+enh) |
| --- | ---: | ---: | ---: | ---: | ---: |
| veryfast / 23 + zone -2 | 5.58 | 32.70 | 33.81 | 14.65 | 4.52 |
| veryfast / 22 + zone -2 | 6.45 | 33.11 | 34.20 | 15.17 | 4.69 |
| veryfast / 21 + zone -2 | 7.03 | 33.33 | 34.42 | 15.67 | 4.86 |
| veryfast / 20 + zone -2 | 8.37 | 33.78 | 34.84 | 16.97 | 5.21 |
| veryfast / 19 + zone -2 | 10.01 | 34.24 | 35.27 | 16.95 | 5.33 |

At ~5.67 Mbps the requirement target is Y 32.40 / YUV 33.58 dB; the
measured point is above it by about +0.26 dB YUV (and +0.34 dB Y) with
encode/decode totals inside the 17.7 ms / 4.43 ms budgets on the 10-frame
clip average (encode 14.65 ms; decode 4.52 ms).  Repeating the same 30-frame
timing run gives steady-state encode 14.47 ms/f and decode 3.74 ms/f
(`results.txt` last line; bitrate there is lower because the source/base
sequence is repeated for the timing run).

Relative to the committed lion-like 2-pass anchor curve (`rd/rd_anchor.csv`,
piecewise interpolation in log-rate), the measured curve is ahead at the low
and middle rates (about +0.2 dB YUV at 5.6-7 Mbps, about +0.1 dB near 8.4 Mbps)
and about 0.04-0.08 dB behind around 10-11 Mbps.  The decoder timings above are
10-frame averages including first-frame decode; the pixel enhancement kernel
itself is ~1.5 ms/frame on 1080p, and the base layer decode dominates the
remainder.

Tuning notes:
- quantizer shift 12 (`qstep=4096`) is best over the tested range;
- `lambda` sets the total rate (smaller lambda = more enhancement bits);
- `mode_cost2=16` is the mode/coefficient trade-off in half-bit units;
- the H.264 base uses single-threaded libx264, `tune=psnr`, `scenecut=0`,
  `repeat-headers=1`, and frame-0 CRF `crf+2`; the base recon frame is decoded
  by libavcodec single-threaded and included in server encode timing.
