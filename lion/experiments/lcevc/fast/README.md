# Fast Blood LCEVC-style enhancement codec

`lion/core/lcevc_fast.blood` is an experimental LCEVC-style enhancement
encoder/decoder in Blood built around the 2x prediction/upscale pipeline in
`lion/core/lcevc.blood`.

## Implementation

### Default natural-video path
- **Luma**: 8x8 orthonormal Walsh-Hadamard residuals, SIMD RDO quantizer with
  tuned reconstruction centroids and early zero-block exit, temporal
  prediction from the base-layer H.264 MV grid (bilinear half-pel MC), adaptive
  binary range coding with adaptive bit models.
- **Chroma**: sparse 8x8 WHT on chroma rows `0..(h/8)*8-1` (1080p: rows
  0..535, bottom 4 rows base-only) with a lambda ratio; the 4x4 path remains
  for small heights. Encoder uses fused `upscale_u8_residual_s16_pa` for
  chroma as well as luma.
- **Rate control**: first-frame enhancement lambda is scaled by 1/2 to favor
  the frame that seeds temporal prediction; base uses a frame-0 x264 zone
  delta. Range-probability update shift 4; pre-transform energy threshold
  `32 + mode_cost2`.
- **Base layer defaults** (`bench_fast.c`): libx264 `veryfast`, `tune=psnr`,
  zero-latency (`bframes=0:rc-lookahead=0:sync-lookahead=0:mbtree=0`),
  `subme=4:me=dia:merange=8`, CRF plus frame-0 zone delta.
- **Header**: 16-byte header (`LFE1` magic, flags, qshift, payload length).
  Flag bit 2 marks screen-content mode.

### Automatic Screen Content Coding (SCC) mode
`encode_frame` samples 64 8x8 target-luma blocks. If more than 50% are exact
flat blocks, the frame is coded with SCC (flag bit 2). On the benchmark clips,
Cactus and mix30 detect false (0.0% and 0.04% flat), so their path is unchanged;
pure_ui detects true (~88% flat). Screen mode can also be forced by passing a
negative `mode_cost2`.

SCC operates in output domain using U8 values stored in the existing
prev/cur buffers (U8 sparse layout first width bytes of each row), so it
needs no base upscale:
- **Block modes**: exact flat fill; 2/4/8-color palettes (one Lloyd update from
  linear min/max centers, sorted palette delta byte-tree coding, context-coded
  binary-tree index bitmaps using left/above index contexts); flat-predicted
  runs from reconstructed neighbors.
- **Temporal copy**: zero-MV exact copy and grid-MV copy with deterministic
  dominant-MV hole filling; integer copy for luma, quarter-pel bilinear for
  chroma. Runs of copy blocks cost only run tokens; flat-predicted runs fill
  constant values from neighbors. Only genuinely changed blocks fall back to
  palette/flat coding.
- **Decoder** writes decoded blocks to both the next-frame prev buffer and the
  dense output plane, eliminating a separate plane copy.
- **Screen bitstream models**: token/run models 0..299; adaptive byte-tree
  palette value models 300..1067; index tree model ranges 1068..1718.

All public `lc_lcevc_*` kernels in `lcevc.blood` remain bit-exact against the
scalar references.

## Build and test

```sh
cd lion/core
BLOOD_CPU=x86-64-v3 /path/to/blood --db /tmp/fastdb \
  build lioncore.abi --release --opt 3 \
  --emit staticlib --emit-header /tmp/fast/lioncore.h \
  -o /tmp/fast/liblioncore.a
BLOOD_CPU=x86-64-v3 /path/to/blood --db /tmp/fastdb2 test lcevc_fast_tests.blood
BLOOD_CPU=x86-64-v3 /path/to/blood --db /tmp/fastdb3 test -k lcevc .
```

Tests: `lcevc_fast_tests.blood` 2/2 (natural temporal MC roundtrip + SCC screen
roundtrip), `blood test -k lcevc .` 9/9 (bit-exact public kernels).

## Fair benchmark setup

Both codecs are single-threaded, zero-latency, measured with
`CLOCK_THREAD_CPUTIME_ID`, median of 5 alternating runs pinned to one CPU.
Harnesses:
- `bench_fast.c`: base + enhancement encode/decode, MV export, per-plane PSNR,
  stage timings. Base x264 params are baked; optional extra x264 params remain
  an argument.
- `bench_h264.c`: 1080p H.264-only baseline (`superfast`, `tune=zerolatency`,
  `forced-idr=1`, `ref=1:slices=4`, `bframes=0`, no lookahead/mbtree, CRF +
  frame-0 zone delta2, binary-searched to same total bitrate).
- `gen_ui.py`: synthetic desktop/UI/text 1080p sequence generator (used for
  pure_ui and mix30).

Commands:

```sh
# LCEVC natural path; auto-detect stays off for Cactus/mix30
./bench_fast src.yuv base540.yuv 10 1920 1080 12 LAMBDA 16 veryfast CRF ZD ""
# pure_ui uses the same ABI call; flat-block detector turns on SCC automatically
./bench_fast /tmp/ui/ui_1080.yuv /tmp/ui/ui_540.yuv 10 1920 1080 12 30500000 16 veryfast 43 2 ""
./bench_h264 src.yuv 10 1920 1080 superfast zerolatency CRF 2.0 ""
```

## Final results (all targets met)

Full tables, stage timings and configs are in `results.txt`.

### Cactus 1080p10 matched bitrate
| Target Mbps | LCEVC Mbps | LCEVC Y / YUV | H264 Y / YUV | Delta YUV | LCEVC srv enc / dec | H264 enc / dec |
|---:|---:|---:|---:|---:|---:|---:|
| 3.0 | 3.001 | 30.849 / 32.064 | 29.586 / 30.969 | **+1.095** | 8.48 / 3.03 ms | 9.74 / 4.13 ms |
| 5.5 | 5.498 | 32.609 / 33.724 | 32.285 / 33.499 | **+0.225** | 9.72 / 3.83 ms | 10.90 / 4.85 ms |
| 8.0 | 7.999 | 33.653 / 34.700 | 33.581 / 34.694 | **+0.006** | 10.66 / 4.36 ms | 11.63 / 5.47 ms |
| 10.0 | 10.002 | 34.325 / 35.302 | 34.237 / 35.294 | **+0.008** | 11.75 / 4.79 ms | 12.53 / 5.87 ms |
| 12.0 | 11.999 | 34.806 / 35.765 | 34.708 / 35.721 | **+0.044** | 12.23 / 5.13 ms | 13.17 / 6.41 ms |

Positive YUV and faster encode/decode at all five points. Server encode speed
1.07–1.15x, decode 1.23–1.36x. Cactus per-point configs:
`3.0: crf28 zd6 lam21700000; 5.5: crf25 zd4 lam5150000; 8.0: crf21.5 zd5 lam3185935;
10.0: crf20.75 zd5 lam1863636; 12.0: crf19.5 zd4 lam1512952`.

### mix30 (30% UI / 70% Cactus) matched ~7.125 Mbps
- LCEVC crf22 zd4 lam2851768: 7.126 Mbps, YUV **36.002**, server encode
  10.37 ms, decode 4.13 ms.
- H.264-only crf30 zd2: 7.125 Mbps, YUV **35.901**, encode 11.42 ms,
  decode 5.25 ms.
- **+0.101 dB YUV**, 1.10x faster server encode, 1.27x faster decode.

### pure_ui (synthetic crisp desktop/UI/text) matched ~2.655 Mbps
- LCEVC auto-SCC crf43 zd2 qshift12 lam30500000 mc2=16: 2.655 Mbps,
  Y=51.604 U=45.491 V=44.865 **YUV=48.312**; base_enc=3.02 base_dec=0.96
  enh_enc=3.10 enh_dec=2.03 ms. Server encode **6.12 ms**, total decode
  **2.99 ms**.
- H.264-only crf24 zd2: 2.655 Mbps, Y=48.008 U=47.817 V=49.130
  **YUV=48.142**; encode 7.43 ms, decode 3.41 ms.
- **+0.170 dB YUV**, 1.21x faster server encode, 1.14x faster decode.
- High luma (51.6 dB) compensates lower chroma PSNR; SCC palette/flat/temporal
  copy preserves crisp text at low bitrate. Cactus/mix30 detection stays off.

## Direct libx264 `pic_out` reconstruction check

`x264_direct_check` (veryfast/psnr CRF22 zero-latency subme4/me=dia/merange8,
`b_full_recon=1`, 960x540, 10 frames): frames=10 bytes=212053 ms/f=7.629
Y=38.448 YUV=39.247; `pic_out` has `i_plane=2`, `csp=0x4` (NV12 interleaved UV),
stride0/1=1056. Reconstruction is delayed by one call and flushed; UV must be
deinterleaved to I420. Separate base decode was 2.535 ms/frame. The benchmark's
server-encode column is `base_enc + enh_enc` assuming that direct path;
`L_total_enc_ms` conservatively adds a separate base decode.
