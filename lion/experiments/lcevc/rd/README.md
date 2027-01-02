# Fair RD / encode / decode measurements with the LTM reference encoder

This directory records a fair comparison on the **original uncompressed source**, now possible
because the open LTM reference encoder was built and driven directly. Earlier end-to-end numbers
in `../e2e-results.txt` used the LCEVCdecJS conformance model as a quality proxy; that was biased
because the "model" is LTM's own reconstruction. These numbers do not use the conformance asset.

## Content and geometry

- Source: first 10 frames of the official Cactus sequence (`1920x1080`, 50 fps, 8-bit 420),
  padded to `1920x1088` because LTM's geometry requires multiples of 8. All PSNR values were
  measured on the active `1920x1080` area, global MSE over all 10 frames (Y/U/V and YUV).
- Base source: LTM's own `--downsample_only=true` output (`960x544`), so the base layer is aligned
  with LTM's upsampler. (Using ffmpeg's Lanczos downscale gave slightly worse RD because the
  phase did not match LTM's filter.)
- LTM commit: `452a9869b66c72a187b77d51cb7e5c3e9f86d38d`, built from `Jamaika1/LTM-master`.
- Decoder: LCEVCdec 3.3.9 (the version matching FFmpeg 7.1) built from source.

## LTM configuration that actually works for RD

The stock LTM defaults are not a sane RD configuration on this content:

- The default `priority_mode=mode_2_0` enables the sub-layer-2 priority map, which removes most
  luma residual detail: in tests luma PSNR saturated near base-layer quality even at 18 Mbps.
  `--priority_mode=mode_0_0` disables the priority map.
- The default `parameter_config` auto-selects the transform and maps `cq_step_width_loq_0` through
  a quadratic; `--encoding_transform_type=dds` uses the 4x4 transform and treats the argument as
  the actual `SW2`.
- `--temporal_enabled=false` was used because LCEVCdec 3.3.9 rejects some temporal-on LTM streams
  with `invalid temporal_run value 0` (for example SW2=1100). This is a real decoder/stream
  compatibility limitation; temporal prediction would likely improve LTM RD further, so the LCEVC
  curve below is conservative.
- `--num_processed_planes=3` was forced so chroma is enhanced too.

Encode command used for each RD point:

```sh
ModelEncoder -i cactus1088_10.yuv -o out.lvc -w 1920 -h 1088 -r 50 -l 10 -f yuv420p \
  --base_encoder=avc --base=base.264 --base_recon=base_rec.yuv --output_recon=out.yuv \
  --encapsulation=sei_reg --num_processed_planes=3 --priority_mode=mode_0_0 \
  --encoding_transform_type=dds --temporal_enabled=false \
  --cq_step_width_loq_1=32767 --cq_step_width_loq_0=<SW2>
```

Base streams for the LCEVC grid were x264 `-preset medium` (default B-frames, single slice,
`scenecut=0:repeat-headers=1`) at targets 1.0/1.5/2.2/3.2/5/8/12 Mbps, each decoded losslessly
to the recon YUV LTM consumes. SW2 was swept over 32767 (base only), 3000, 2200, 1700, 1300,
1000, 800, 650, 550. `rd_lcevc.csv` has all 63 points.

H.264-only anchors were encoded on the same `1920x1088` source:

- **lion**: `-preset superfast -tune zerolatency -forced-idr 1`
  `-x264-params scenecut=0:repeat-headers=1:bframes=0:ref=1:slices=4`, both 2-pass target-bitrate
  and CRF (30..12) sweeps.
- **medium**: `-preset medium -x264-params scenecut=0:repeat-headers=1`, 2-pass target-bitrate
  and CRF (30..12) sweeps.

`rd_anchor.csv` and `rd_anchor_crf.csv` contain those measurements.

## Results

LCEVC Pareto frontier (63 points; quality on active 1080p, global MSE):

| Total Mbps | PSNR Y | PSNR YUV | Point |
| ---: | ---: | ---: | :--- |
| 1.04 | 27.75 | 29.16 | base 1.0 Mbps, base only |
| 1.51 | 28.92 | 30.29 | base 1.5, base only |
| 2.15 | 30.00 | 31.33 | base 2.2, base only |
| 3.08 | 30.98 | 32.27 | base 3.2, base only |
| 3.69 | 31.24 | 32.51 | base 3.2, SW2=1300 |
| 4.75 | 32.04 | 33.31 | base 5.0, base only |
| 6.02 | 32.55 | 33.76 | base 5.0, SW2=1000 |
| 7.37 | 32.84 | 34.09 | base 8.0, base only |
| 9.55 | 33.63 | 34.80 | base 8.0, SW2=800 |
| 11.40 | 33.82 | 35.02 | base 12.0, SW2=1000 |
| 14.05 | 34.41 | 35.55 | base 12.0, SW2=650 |
| 16.17 | 34.72 | 35.83 | base 12.0, SW2=550 |

Matched-quality total bitrates (Mbps, piecewise-linear interpolation in log rate vs PSNR YUV):

| YUV PSNR | LCEVC+LTM | H.264 lion-like | H.264 medium |
| ---: | ---: | ---: | ---: |
| 30.0 | 1.41 | 2.49 | 1.92 |
| 31.0 | 2.03 | 3.08 | 2.39 |
| 32.0 | 3.04 | 3.86 | 3.03 |
| 33.0 | 4.31 | 4.91 | 3.85 |
| 34.0 | 6.97 | 6.56 | 4.98 |
| 35.0 | 11.25 | 8.96 | 6.55 |

BD-rate of LCEVC+LTM relative to each anchor (`(R_LCEVC/R_anchor - 1)`, negative is better):

| PSNR range | vs lion-like | vs medium |
| :--- | ---: | ---: |
| full overlap, YUV 29.16..35.83 | **-17.0%** | +9.1% |
| low range, YUV 29.16..32.00 | **-35.9%** | **-17.2%** |
| high range, YUV 32.00..35.83 | +0.4% | +33.9% |

So with the open LTM encoder on this noisy 1080p50 clip:

- LCEVC+LTM is clearly better than the **existing Lion-like superfast x264** at low/mid quality
  (the half-resolution base hides film grain, and the enhancement restores detail), and roughly
  ties it above YUV 32 dB. LCEVC's base in the RD grid used x264 medium, i.e. a stronger base
  encoder than Lion's superfast settings, so this is generous to LCEVC.
- Against a full-resolution x264 **medium** anchor with the same source, LCEVC+LTM wins below
  ~32 dB but loses badly at higher rates (+34% bitrate above 32 dB). The LTM reference encoder is
  not a competitive production encoder at the high end.

## Server encode CPU

Single-thread, 10-frame clip, `/usr/bin/time`:

- LTM enhancement encode (base supplied), SW2=1000, with 0.2 s of video: wall 1.69 s,
  user 1.54 s, sys 0.13 s = **~167 ms CPU/frame**.
- x264 1080p Lion settings CRF 23 (30-frame repeat, x264 `threads=1`): ~0.53 s CPU / 30 =
  **~17.7 ms CPU/frame**.
- x264 960x544 Lion settings CRF 23 (30 frames, `threads=1`): ~0.15 s CPU / 30 =
  **~5.0 ms CPU/frame**.
- x264 1080p medium CRF 23 (30 frames, `threads=1`): ~2.28 s / 30 = **~76 ms CPU/frame**.

The base layer is ~3.5x cheaper to encode, but the LTM enhancement cost dominates
(~167 ms/frame, single-threaded; baseline `clock()` delta `Enh. delta` also reports 1.66 s for
10 frames). Total LCEVC+LTM server CPU is therefore ~172 ms/frame, roughly **9.7x** the existing
1080p H.264 encode cost on this machine. This is the reference test-model encoder, not V-Nova's
proprietary encoder, so it measures the only open implementation rather than a production cost.

## Viewer decode CPU and quality, matched bitrate

Stream: `base bds5000` (Lion-like x264 superfast 960x544, 4.30 Mbps) + LTM enhancement (SW2=1100,
1.44 Mbps), total **5.733 Mbps**, decoded by LCEVCdec 3.3.9 single-threaded through
`lcevc_e2e` (H.264 by system FFmpeg 6.1). Decoded output vs LTM reconstruction is 55 dB (rounding
only); decoded output vs source matches the encoder's recon PSNR within 0.002 dB.

| Path | Total Mbps | PSNR Y | PSNR YUV | Decode ms/frame (avg of 20) | Decode best |
| :--- | ---: | ---: | ---: | ---: | ---: |
| LCEVC+H.264 (LTM stream) | 5.733 | 31.82 | 32.97 | 5.02 (base 1.50 + enhancement 2.93) | 4.69 |
| H.264-only 1080p lion-like | 5.67 | 32.40 | 33.58 | 4.43 (base 3.38) | 4.29 |
| H.264-only 1080p medium | 5.95 | 33.50 | 34.65 | 6.10 (base 4.86) | 5.83 |

At this operating point the LCEVC stream is lower quality than both H.264-only anchors and is
slightly slower to decode than Lion's 1080p stream (reference LCEVCdec enhancement + base decode
is 4.43 ms vs 3.38 ms H.264 decode; demux/write adds the same cost). It is faster to decode than
the medium anchor. Substituting Blood's pixel kernels (1.56 ms/frame for the full 1080p 420
enhancement pipeline) for LCEVCdec's pixel stage would add roughly +0.5–0.7 ms/frame, making the
viewer a little slower still (~5.6 ms/frame estimated).

## Bottom line

Using the only open LCEVC encoder (LTM reference model) and LCEVCdec 3.3.9:

- **Compression** is content/rate dependent: LCEVC wins clearly at low/mid rates, especially
  against Lion-like superfast x264, but loses above YUV ~32 dB; overall it uses ~17% less bitrate
  than lion-like on this clip and ~9% more than x264 medium (and ~34% more above 32 dB).
- **Viewer decode** is roughly a wash against lion-like at matched bitrate (slightly slower here:
  5.0 vs 4.4 ms/frame) and faster than medium (6.1 ms/frame), with Blood's pixel kernels adding
  ~0.5–0.7 ms/frame if integrated in place of LCEVCdec's AVX2 pixel path.
- **Server encode** is far worse with the reference LTM encoder (~172 vs ~17.7 ms/frame), driven
  by LTM's unoptimized enhancement search; the base saving (~3.5x) is small compared to that.
- **Compatibility**: LTM temporal streams hit an LCEVCdec 3.3.9 `invalid temporal_run` error in
  some configurations; temporal was disabled for the fair sweeps.

Raw data: `rd_lcevc.csv`, `rd_anchor.csv`, `rd_anchor_crf.csv`.
