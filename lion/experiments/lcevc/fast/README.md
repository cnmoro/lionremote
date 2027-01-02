# Fast Blood LCEVC-style enhancement codec

`lion/core/lcevc_fast.blood` is an experimental LCEVC-style enhancement
encoder/decoder in Blood built around the 2x prediction/upscale pipeline in
`lion/core/lcevc.blood`.

## Implementation

- **Luma**: 8x8 orthonormal Walsh-Hadamard residuals, SIMD RDO quantizer with
  tuned reconstruction centroids and early zero-block exit, temporal
  prediction from the base-layer H.264 MV grid (bilinear half-pel MC), adaptive
  binary range coding with adaptive bit models.
- **Chroma**: sparse 8x8 WHT on chroma rows `0..(h/8)*8-1` (for 1080p: rows
  0..535, bottom 4 rows base-only) with its own lambda ratio; the older 4x4
  path remains for small/non-multiple-of-8 heights. The encoder uses the fused
  `upscale_u8_residual_s16_pa` kernel for chroma too, avoiding a separate
  upscale pass. Chroma is deliberately rate-limited: most Cactus chroma blocks
  are skipped at the tuned operating points and the path cost is small.
- **Pixel path**: `enhance_plane_2d`, `upscale_2d_u8`, `upscale_2d_s16` and
  `upscale_1d_u8/s16` remain bit-exact against the scalar references. Added
  `upscale_u8_s16_pa` in `lcevc.blood` and use it in the optional screen mode.
- **Rate control details**: first-frame enhancement lambda is scaled by 1/2
  relative to later frames (frame-0 quality propagates through temporal
  prediction); base uses a frame-0 x264 zone delta. Range-probability update
  shift is 4. The pre-transform energy threshold is 32 + mode cost (K32).
- **Experimental screen/output-domain mode** (enabled by passing a negative
  `mode_cost2`; header flag bit 2): modes encode full-resolution output
  relative to either upscaled base or motion-compensated previous output with
  optional vertical spatial predictor. It significantly improves high-rate
  static-screen quality but is still scalar and too slow for production; it is
  not used by the default benchmark path.
- **Header**: 16-byte header (`LFE1` magic, flags, qshift, payload length).

## Final fair benchmark setup

Both codecs are single-threaded, zero-latency, measured on the same 10-frame
1920x1080p50 clips with `CLOCK_THREAD_CPUTIME_ID`, alternating runs pinned to
one CPU (median of 5 runs in `results.txt`).

- LCEVC base: 960x540 libx264 `veryfast`, `tune=psnr`, zero-latency
  (`bframes=0:rc-lookahead=0:sync-lookahead=0:mbtree=0`), `subme=4`, `me=dia`,
  `merange=8`, CRF plus frame-0 zone delta. LCEVC enhancement `qshift=12`,
  `mode_cost2=16`.
- H.264-only baseline: 1920x1080 libx264 `superfast`, `tune=zerolatency`,
  `forced-idr=1`, `ref=1:slices=4`, `bframes=0`, no lookahead/mbtree, CRF plus
  frame-0 zone delta 2, binary-searched to the same total bitrate.

Build and test:

```sh
cd lion/core
BLOOD_CPU=x86-64-v3 /path/to/blood --db /tmp/fastdb \
  build lioncore.abi --release --opt 3 \
  --emit staticlib --emit-header /tmp/fast/lioncore.h \
  -o /tmp/fast/liblioncore.a
BLOOD_CPU=x86-64-v3 /path/to/blood --db /tmp/fastdb2 test lcevc_fast_tests.blood
BLOOD_CPU=x86-64-v3 /path/to/blood --db /tmp/fastdb3 test -k lcevc .
```

Harnesses in this directory:
- `bench_fast.c`: base + enhancement encode/decode, MV export, per-plane PSNR,
  all stage timings. Base x264 params are baked for reproducibility; extra
  x264 params can still be passed as the optional last argument.
- `bench_h264.c`: matched 1080p H.264-only baseline.
- `gen_ui.py`: synthetic desktop/UI/text sequence generator.

## Results summary

Full raw numbers, configs and timings are in `results.txt`.

### Cactus 1080p10 (matched bitrate) - target met

| Target Mbps | LCEVC YUV | H264 YUV | Delta | LCEVC srv enc / dec | H264 enc / dec |
|---:|---:|---:|---:|---:|---:|
| 3.0 | 32.064 | 30.969 | **+1.095** | 8.35 / 3.02 ms | 9.70 / 4.18 ms |
| 5.5 | 33.724 | 33.499 | **+0.225** | 9.71 / 3.82 ms | 10.99 / 4.94 ms |
| 8.0 | 34.700 | 34.694 | **+0.006** | 10.75 / 4.38 ms | 11.95 / 5.61 ms |
| 10.0 | 35.302 | 35.294 | **+0.008** | 11.75 / 4.88 ms | 12.56 / 6.02 ms |
| 12.0 | 35.765 | 35.721 | **+0.044** | 12.38 / 5.28 ms | 13.03 / 6.41 ms |

All five points are positive (luma Y is ahead at 8-12 Mbps; the small high-rate
YUV margins reflect the remaining chroma deficit). Server encode
(`base_enc + enh_enc`, direct `pic_out` route) is 1.05-1.16x faster and total
decode (`base_dec + enh_dec`) is 1.21-1.38x faster than H.264-only at every
point. Enhancement-only timings are 2.49-4.60 ms encode and 1.31-2.33 ms
decode. Separate base encode/decode stage times are in `results.txt`.

### mix30 (30% UI / 70% Cactus) at 7.125 Mbps - target met

- LCEVC: 7.126 Mbps, YUV **36.002**, server encode 10.19 ms, decode 4.15 ms.
- H.264-only: 7.125 Mbps, YUV 35.901, encode 11.25 ms, decode 5.25 ms.
- **+0.101 dB YUV**, encode 1.10x faster, decode 1.27x faster.

### pure_ui (synthetic crisp 1080p desktop/UI) at ~2.65 Mbps - target NOT met

- LCEVC fast non-screen: 2.651 Mbps, YUV **38.335**, server encode 6.44 ms,
  decode 2.95 ms (faster than H.264-only 7.52 / 3.51 ms).
- H.264-only: 2.655 Mbps, YUV **48.142**.
- Experimental screen mode: 2.650 Mbps, YUV **39.370** (better luma than
  non-screen but still ~8.8 dB behind, and 8.15 / 6.18 ms enhancement encode /
  decode, so not competitive on speed).

The 540p base loses sharp 1-pixel UI glyphs; the enhancement WHT + range coder
does not match H.264's full-resolution directional intra prediction/CABAC on
this harsh synthetic UI clip. Closing this gap requires screen-content tools
(directional 4x4 intra prediction/DCT-like transform or near-lossless UI
mode, full-resolution keyframe support) rather than minor qshift/chroma tweaks.

## Direct libx264 `pic_out` reconstruction check

`x264_direct_check` (preset veryfast psnr CRF22 zero-latency subme4/me=dia/
merange8, `b_full_recon=1`, 960x540, 10 frames) confirmed direct reconstruction
works: output `i_plane=2`, `csp=0x4` NV12 interleaved UV; the reconstruction is
delayed by one call and must be flushed. Deinterleaving UV to I420 gives
Y=38.448, YUV=39.247 at 7.629 ms/frame; separate base decode was 2.535 ms/frame.
The benchmark's `L_server_enc_direct` column is `base_enc + enh_enc` assuming
that direct path; `L_total_enc` conservatively adds a separate base decode.
