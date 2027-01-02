# LCEVC (+ H.264) in Blood: experiment

This branch rebuilds the pixel-processing stage of an MPEG-5 Part 2 **LCEVC** enhancement
decoder in Blood and benchmarks it against:

1. the reference **LCEVCdec** CPU kernels (scalar, SSE4.1, AVX2), and
2. LionRemote's existing Blood kernels (`lioncore.color`: `bgrx_to_i420`, `i420_to_bgrx`,
   `bgrx_to_nv12`, `nv12_to_bgrx`).

It is an educational experiment, not a production decoder integration. Everything is on the
`experimental_tests` branch.

## What LCEVC (+ H.264) is

LCEVC is an enhancement layer that wraps a conventional base codec. For "LCEVC (+ H.264)", an
H.264 stream encodes a lower-resolution/lower-bitrate base picture (for example 960x540 for a
1920x1080 output), and a small enhancement layer carries corrections:

1. **Base decode**: H.264 decodes the base YUV 4:2:0 picture.
2. **Convert**: base 8-bit samples become signed S8_7 fixed point (`(x << 7) - 16384`).
3. **Upscale**: each plane is upscaled 2x with a 4-tap Q14 filter. Standard kernels are
   nearest, linear, cubic (`a = -0.6`) and modified cubic; adaptive cubic signals its four
   coefficients in the bitstream. Filters are separable (vertical then horizontal) in 1D or
   2D mode, with edges replicated, and optional **predicted average (PA)** adjusts the 2x2
   output block so its mean matches the base sample.
4. **Residual add**: the enhancement layer's residuals (decoded from entropy-coded transform
   coefficients into S16 command buffers) are added, saturated to 16 bits, at two levels of
   quality (LOQ1/LOQ0), with an optional temporal prediction buffer.
5. **Convert back** to 8 bits: `((v + 64) >> 7) + 128`, clamped to `[0, 255]`.

Optional stages such as sharpening and dithering sit around this core. The reference
LCEVCdec documentation says this pixel processing is where the majority of frame time is
spent; that is why this experiment rebuilds it first.

The two reference projects differ in how they run the algorithm:

- **LCEVCdec** (`v-novaltd/LCEVCdec`) is the C/C++ SDK with scalar fallbacks and hand-tuned
  SSE4.1, AVX2 and NEON kernels for upscale, convert, add, sharpen and dither.
- **LCEVCdecJS** (`v-novaltd/LCEVCdecJS`) is the web decoder: H.264 is decoded by the
  browser, enhancement bitstream/residual decoding runs in WebAssembly (`liblcevc_dpi.wasm`),
  and upscaling/merging/colour conversion run as WebGL shaders.

## What was rebuilt in Blood

`lion/core/lcevc.blood` implements the 8-bit 4:2:0 reconstruction pipeline:

- fixed-point conversions `u8_to_s16_plane` and `s16_to_u8_plane`;
- `upscale_2d_u8` (direct U8 path) and `upscale_2d_s16` (internal S8_7 path) with all standard
  kernels, optional PA, and 1D variants `upscale_1d_u8` / `upscale_1d_s16`;
- residual operations `add_s16_inplace` (saturating S16 add, the command-buffer ADD),
  `add_s16_to_u8` (add + convert), and fused `enhance_plane_2d` (upscale + PA + residual add
  + convert in one pass);
- SIMD uses Blood `std.simd` (`i16x16.madd`, `u8x32.swizzle`, saturating adds, etc.), which
  lowers to `vpmaddwd`/`vpshufb` on AVX2 targets.

`lion/core/lcevc_abi.blood` exposes the kernels with `lc_lcevc_*` C ABI wrappers, and
`lion/core/lcevc_tests.blood` checks them. Not rebuilt: the entropy/bitstream decoder, inverse
quantisation, inverse transform, temporal buffer, high bit depth, NV12-interleaved chroma,
sharpening/dithering, and H.264 base decoding (still FFmpeg in LionRemote). Those are the
natural next steps.

No LCEVCdec code was copied into the repository; the Blood implementation is written from the
algorithm and the documented fixed-point behaviour. The benchmark builds the reference decoder
from its own checkout (BSD-3-Clause-Clear) for comparison only.

## Correctness

The Blood tests (`blood test lion/core`) include:

- reference-generated checksums for 2D/1D U8 and S16 upscaling across all four kernels, PA
  on/off, small and non-multiple-of-16 widths;
- reference checksums for conversions and `add_s16_to_u8`;
- randomized comparisons against an independent scalar oracle;
- a check that fused `enhance_plane_2d` equals convert + upscale + add + convert.

`lion/experiments/lcevc/bench.c` additionally verifies **296 configurations** (four
directions × four kernels × PA on/off × eleven sizes, plus conversions/add) byte-for-byte
against the reference C kernels: **0 failures**.

## Performance

Machine: AMD Ryzen 7 3700X (Zen 2, AVX2), Linux, single-threaded, best of 5 adaptive runs.
Blood 0.0.30, GCC 13.3.0. Times are **ms per call** for one plane.

- **Blood v3** is the default Blood target (`x86-64-v3`, AVX2 available).
- **Blood v2** is `BLOOD_CPU=x86-64-v2`, the target LionRemote's CMake uses for release builds.
- Reference kernels are from LCEVCdec built with `-O3`, scalar / SSE4.1 / AVX2 dispatch.

### What changed in `lcevc.blood` (optimization pass)

The first version was correct but 1.5–2.3x slower than the reference AVX2 kernels. Disassembly
of the Blood static library showed why:

1. `@inline` is only a hint. The compiler left `vertical16` and `horizontal_filter16`
   out-of-line and the coefficient vectors were rebuilt with a chain of `vpinsrw` on
   **every** 16-column block (28 `vpinsrw` per vertical call).
2. Each loop iteration re-created row slices and bounds checks were not eliminated, so the
   hot paths had 10–20 compare/branch trap checks per block.
3. A large scalar-tail loop was auto-vectorized into 64-bit code, bloating the row function and
   increasing register spills.

The changes were:

- `@inline(always)` on the SIMD helpers, and coefficient vectors
  `p32=(k3,k2)`, `p10=(k1,k0)`, `k01=(k0,k1)`, `k23=(k2,k3)` built once per call outside the
  row loops. The odd vertical phase reuses `p32`/`p10` with swapped `zip` inputs, so only two
  coefficient registers are needed for both output rows.
- Row loops are `for i in 0..blocks` over exact row slices (`p[0..w+4]`, source rows, output
  rows); the two destination rows are passed as one mutable slice with a constant stride offset
  (satisfies the borrow checker and avoids per-store slice creation). This removed the bounds
  checks from the vertical loops and most conversion/add loops.
- `build_padded_u8`, `convert_base_row_u8`, `u8_to_s16_row`, `s16_to_u8_row`,
  `add_s16_inplace_row` and the horizontal loops were factored into `@inline(always)` helpers
  with exact-length slice arguments. Remaining checks are mostly in the horizontal loop's
  padded-row loads and destination stores.
- Result: 2D U8 is now at parity with reference AVX2 PA-on (0.785 vs 0.760 ms) and 1.12x
  slower PA-off (0.631 vs 0.564 ms); all upscaling cases are faster than reference SSE4.1.
  The full 1080p LCEVC frame dropped from 2.254 to 1.564 ms (v3) and 2.985 to 2.399 ms (v2).

### Upscaling (cubic kernel)

| Kernel | PA | Blood v3 | Blood v2 | Ref scalar | Ref SSE | Ref AVX2 |
| :--- | :---: | ---: | ---: | ---: | ---: | ---: |
| 2D U8 Y 960x540→1080p | off | **0.631** | 1.105 | 9.95 | 0.838 | 0.564 |
| 2D U8 Y 960x540→1080p | on | **0.785** | 1.362 | 12.01 | 0.936 | 0.760 |
| 2D U8 chroma 480x270→540p | off | **0.168** | 0.288 | 2.53 | 0.208 | 0.139 |
| 2D U8 chroma 480x270→540p | on | **0.211** | 0.355 | 3.02 | 0.233 | 0.190 |
| 2D S16 Y 960x540→1080p | off | **0.475** | 0.860 | 8.36 | 0.632 | 0.389 |
| 2D S16 Y 960x540→1080p | on | **0.588** | 1.040 | 10.54 | 0.748 | 0.548 |
| 2D S16 chroma 480x270→540p | off | **0.137** | 0.226 | 2.15 | 0.162 | 0.099 |
| 2D S16 chroma 480x270→540p | on | **0.160** | 0.277 | 2.66 | 0.189 | 0.137 |
| 1D U8 Y 960x540 | off | **0.252** | 0.432 | 3.20 | 0.276 | 0.217 |
| 1D U8 Y 960x540 | on | **0.344** | 0.586 | 4.05 | 0.411 | 0.312 |
| 1D S16 Y 960x540 | off | **0.203** | 0.329 | 2.32 | 0.228 | 0.138 |
| 1D S16 Y 960x540 | on | **0.251** | 0.452 | 3.18 | 0.313 | 0.201 |

### Conversion and residual add (1920x1080 packed)

| Operation | Blood v3 | Blood v2 | Ref scalar | Ref SSE |
| :--- | ---: | ---: | ---: | ---: |
| `u8_to_s16_plane` | **0.108** | 0.136 | 0.128 | 0.130 |
| `s16_to_u8_plane` | 0.125 | 0.178 | 0.366 | **0.101** |
| `add_s16_to_u8` | 0.158 | 0.232 | 0.610 | **0.156** |
| `add_s16_inplace` | 0.097 | 0.112 | — | — |

### Fused `enhance_plane_2d` and whole-frame sequences (Blood, single thread)

| Operation | Blood v3 | Blood v2 |
| :--- | ---: | ---: |
| `enhance_plane_2d` Y 960x540→1080p (cubic, PA off / on) | 0.659 / 0.850 | 1.152 / 1.413 |
| `enhance_plane_2d` chroma 480x270→540p (cubic, PA off / on) | 0.187 / 0.232 | 0.303 / 0.373 |
| Fused Y + 2×chroma equivalent (PA on) | 1.314 | 2.159 |
| Full 1080p LCEVC frame: base→S16, 2D upscale Y/U/V, add residuals, →U8 (PA on) | **1.564** | **2.399** |

Existing LionRemote color kernels are unchanged by this work; in the latest raw run they
measured ~4.1 ms (`bgrx_to_i420`) and ~0.8 ms (`i420_to_bgrx`) while the same kernels
measured 1.95/0.83 ms in the previous run, because they stream more memory than the LCEVC
tile-sized buffers and the shared host was under memory-bandwidth pressure during the last
run. The raw outputs are in `results-x86-64-v3.txt` and `results-x86-64-v2.txt`.

### Reading the results

- Blood v3 is within **1.03–1.12x of reference AVX2 on 2D U8**, **1.07–1.38x on 2D S16**,
  **1.10–1.48x on 1D**, and beats reference SSE4.1 on every upscaling case (previously it
  was 1.2–1.45x slower than SSE on 2D and 1.5–2.3x slower than AVX2).
- The remaining gap is structural: the reference AVX2 2D kernel keeps the vertical filter
  output in registers across iterations and forms horizontal windows with lane permutes and
  carry-forward `alignr`; Blood still stores the two vertical rows to padded `p0`/`p1` buffers
  and reloads overlapping windows, and its horizontal loop retains a few bounds checks and
  uses i32 min/max instead of saturating packs. Closing that last 10–30% needs a fused
  register carry-forward path with cross-lane 128-bit lane ops (not currently exposed as
  first-class `std.simd` i16 primitives).
- The default `x86-64-v3` build is about 1.5x faster than `x86-64-v2` (LionRemote's CMake
  release target), because `std.simd<…, 16>` only becomes 256-bit with AVX2.
- Adding LCEVC enhancement to a 1080p stream costs about **1.56 ms/frame** single-threaded
  with the separate Blood stages (about 9% of one core at 60 fps), or about **1.31 ms/frame**
  with the fused API. H.264 base decode is not included.

Raw outputs are in `results-x86-64-v3.txt` and `results-x86-64-v2.txt`.

## End-to-end: LCEVC+H.264 vs H.264 alone

### Fair source-based result with the real LTM encoder

The original question could not be answered from the conformance asset because its
"model" output is LTM's own reconstruction. We built the open **LTM reference encoder**
(`Jamaika1/LTM-master`, commit `452a9869`) and ran it on the official 1920x1080@50 Cactus
sequence (first 10 frames, padded to 1920x1088 for LTM), then decoded with LCEVCdec 3.3.9.
All details, commands, 63 LCEVC points and anchor curves are in `rd/README.md` and
`rd/*.csv`.

Fair RD on the original source (active 1080p, global MSE; LCEVC base used x264 medium,
which is a stronger base than Lion's superfast settings):

| YUV PSNR | LCEVC+LTM Mbps | H.264 lion-like Mbps | H.264 medium Mbps |
| ---: | ---: | ---: | ---: |
| 30.0 | 1.41 | 2.49 | 1.92 |
| 31.0 | 2.03 | 3.08 | 2.39 |
| 32.0 | 3.04 | 3.86 | 3.03 |
| 33.0 | 4.31 | 4.91 | 3.85 |
| 34.0 | 6.97 | 6.56 | 4.98 |
| 35.0 | 11.25 | 8.96 | 6.55 |

BD-rate relative to each anchor (negative = LCEVC uses fewer bits): **-17.0% vs lion-like**
and **+9.1% vs x264 medium** over YUV 29.16–35.83 dB; split around 32 dB: below 32 dB LCEVC
wins (-35.9% vs lion-like, -17.2% vs medium), above 32 dB it ties lion-like (+0.4%) and loses
badly to medium (+33.9%). LTM's reference encoder is not V-Nova's production encoder, and
temporal prediction had to be disabled because LCEVCdec 3.3.9 rejected some temporal streams
with `invalid temporal_run value 0`; LTM's default priority map was also disabled because it
removed luma detail (see `rd/README.md`).

Matched ~5.7 Mbps stream quality and viewer decode CPU (LCEVCdec 3.3.9, system FFmpeg 6.1,
single thread, avg of 20 runs on 10 frames):

| Path | Mbps | PSNR Y | PSNR YUV | decode ms/frame | best |
| :--- | ---: | ---: | ---: | ---: | ---: |
| LCEVC+H.264 (LTM stream, 960x544 base) | 5.733 | 31.82 | 32.97 | 5.02 (base 1.50 + enh 2.93) | 4.69 |
| H.264-only 1080p lion-like | 5.67 | 32.40 | 33.58 | 4.43 (base 3.38) | 4.29 |
| H.264-only 1080p x264 medium | 5.95 | 33.50 | 34.65 | 6.10 (base 4.86) | 5.83 |

Decoded LCEVC output matches LTM's reconstruction at 55 dB (rounding only) and matches the
encoder's source PSNR within 0.002 dB.

Server encode CPU (single-thread, measured with `/usr/bin/time`):

- LTM enhancement encoder: **~167 ms CPU/frame** (1.69 s wall / 1.67 s CPU for 10 frames,
  base supplied, SW2=1000) — the dominant cost, because LTM is an unoptimized reference model.
- x264 1080p lion-like CRF 23: ~17.7 ms CPU/frame; x264 960x544 lion-like: ~5.0 ms/frame
  (~3.5x cheaper base); x264 1080p medium CRF 23: ~76 ms CPU/frame.
- Total LCEVC+LTM encode ~172 ms/frame = **~9.7x** the 1080p H.264-only encode cost.

Blood substitution estimate: the reference LCEVCdec pixel stage is ~0.8–1.0 ms/frame for
1080p 420; Blood's measured full frame is 1.56 ms, so integrating Blood would add roughly
+0.6 ms/frame to the viewer path (~5.6 ms/frame for the LTM stream).

### Earlier conformance-asset check (kept for comparison)

The conformance stream from LCEVCdecJS (`cactus-1920x1080.mp4`: 10 frames, 1920x1080@30fps,
960x540 H.264 base) was measured with `e2e/lcevc_e2e.c` (built by `e2e/run_e2e.sh`). Full
numbers are in `e2e-results.txt`.

**Stream**: 280,917 bytes total = **6.74 Mbps** over 0.333 s; about 4.54 Mbps base H.264
(960x540) + 2.18 Mbps LCEVC enhancement.

**Viewer decode CPU (single thread, ms/frame, 10-frame clip, avg of 20 runs)**:

| Path | Total | H.264 base decode | Enhancement |
| :--- | ---: | ---: | ---: |
| LCEVC+H.264 (reference LCEVCdec 3.3.9) | **5.44** | 2.30 | 2.30 |
| H.264-only 1080p (same FFmpeg, 5.85 Mbps x264) | 5.65 | 4.37 | — |
| H.264-only 1080p (slow x264, 6.55 Mbps) | 7.78 | 6.21 | — |

The conformance decode matches the model at 62.75 dB (U/V bit-exact), but that is a
conformance check, not fair RD: the "model" is LTM's own output, which is why the fair
source-based LTM experiment in `rd/` was needed. The old server encode estimate (24 vs
4.4 ms/frame, ~5x) included thread/startup overhead on a 10-frame clip; the 30-frame
single-thread numbers above (17.7 vs 5.0 ms/frame) are the accurate base-layer comparison,
and the LCEVC encoder cost is now measured (~167 ms/frame with LTM).

Reproduce the conformance e2e numbers with:

```sh
lion/experiments/lcevc/e2e/run_e2e.sh
```

## Reproduce

```sh
# from the lionremote repository root on branch experimental_tests
lion/experiments/lcevc/run.sh
# optionally build Blood for the shipping CPU target:
BLOOD_CPU=x86-64-v2 lion/experiments/lcevc/run.sh
```

The script clones `https://github.com/v-novaltd/LCEVCdec` into a scratch directory if
`LCEVC_SRC` is not set, builds its static pixel-processing libraries, builds `lioncore` as a
static library with `blood build lioncore.abi --release --opt 3`, compiles `bench.c`, runs the
296-configuration bit-exact verification, and prints the timing tables. Override `BLOOD`,
`LCEVC_SRC`, `WORK`, or `BLOOD_CPU` as needed.

Unit tests: `cd lion/core && blood test -k lcevc .` (all `lioncore` tests also pass).

## Reference links

- <https://github.com/v-novaltd/LCEVCdec>
- <https://github.com/v-novaltd/LCEVCdecJS>
- LCEVCdec `docs/sphinx/pixel_processing.rst` and `docs/sphinx/enhancement.rst`

## Fast Blood enhancement codec

`fast/` contains the experimental fast Blood LCEVC-style enhancement
encoder/decoder (`lion/core/lcevc_fast.blood`, APIs `lc_lcevc_encode_frame` /
`lc_lcevc_decode_frame`), its unit test, an in-process libavcodec benchmark
harness and measurements.  See `fast/README.md`.
