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

### Upscaling (cubic kernel)

| Kernel | PA | Blood v3 | Blood v2 | Ref scalar | Ref SSE | Ref AVX2 |
| :--- | :---: | ---: | ---: | ---: | ---: | ---: |
| 2D U8 Y 960x540→1080p | off | **0.986** | 1.482 | 10.16 | 0.846 | 0.566 |
| 2D U8 Y 960x540→1080p | on | **1.161** | 1.742 | 12.25 | 0.941 | 0.771 |
| 2D U8 chroma 480x270→540p | off | **0.260** | 0.381 | 2.58 | 0.212 | 0.141 |
| 2D U8 chroma 480x270→540p | on | **0.309** | 0.454 | 3.09 | 0.235 | 0.194 |
| 2D S16 Y 960x540→1080p | off | **0.861** | 1.206 | 8.37 | 0.636 | 0.392 |
| 2D S16 Y 960x540→1080p | on | **0.948** | 1.402 | 10.52 | 0.759 | 0.543 |
| 2D S16 chroma 480x270→540p | off | **0.229** | 0.314 | 2.10 | 0.160 | 0.099 |
| 2D S16 chroma 480x270→540p | on | **0.256** | 0.360 | 2.61 | 0.188 | 0.135 |
| 1D U8 Y 960x540 | off | **0.259** | 0.447 | 3.20 | 0.273 | 0.212 |
| 1D U8 Y 960x540 | on | **0.379** | 0.593 | 4.06 | 0.403 | 0.313 |
| 1D S16 Y 960x540 | off | **0.187** | 0.323 | 2.29 | 0.228 | 0.138 |
| 1D S16 Y 960x540 | on | **0.245** | 0.442 | 3.17 | 0.311 | 0.201 |

### Conversion and residual add (1920x1080 packed)

| Operation | Blood v3 | Blood v2 | Ref scalar | Ref SSE |
| :--- | ---: | ---: | ---: | ---: |
| `u8_to_s16_plane` | **0.106** | 0.136 | 0.127 | 0.128 |
| `s16_to_u8_plane` | 0.148 | 0.192 | 0.374 | **0.104** |
| `add_s16_to_u8` | 0.161 | 0.226 | 0.611 | **0.153** |
| `add_s16_inplace` | 0.102 | 0.134 | — | — |

### Fused `enhance_plane_2d` and existing LionRemote Blood color kernels (Blood v3)

| Operation | ms |
| :--- | ---: |
| `enhance_plane_2d` Y 960x540→1080p (cubic, PA off / on) | 1.002 / 1.198 |
| `enhance_plane_2d` chroma 480x270→540p (cubic, PA off / on) | 0.269 / 0.316 |
| `bgrx_to_i420` 1080p (existing) | 1.949 |
| `i420_to_bgrx` 1080p (existing) | 0.827 |
| `bgrx_to_nv12` 1080p (existing) | 1.859 |
| `nv12_to_bgrx` 1080p (existing) | 0.808 |

### Whole-frame sequences (Blood, single thread)

| Sequence | Blood v3 | Blood v2 |
| :--- | ---: | ---: |
| Full 1080p LCEVC frame: base→S16, 2D upscale Y/U/V, add residuals, →U8 (PA on) | 2.254 | 2.985 |
| Fused Y + 2×chroma `enhance_plane_2d` equivalent (PA on) | 1.831 | 2.741 |

### Reading the results

- Blood reaches roughly **10x the reference scalar speed** on 2D upscaling and is within
  about **1.2–1.45x of the reference SSE4.1 kernels** on 2D cases; on 1D it is slightly
  faster than reference SSE4.1. Against the hand-tuned AVX2 kernels it is **1.5–2.3x slower**
  on 2D upscaling and **1.2–1.4x slower** on 1D, which is a fair result for a compact
  high-level SIMD implementation.
- The default `x86-64-v3` Blood build is about 1.5x faster than the `x86-64-v2` build
  LionRemote ships in release CMake, because `std.simd<…, 16>` only becomes 256-bit with AVX2.
- Adding LCEVC enhancement to a 1080p stream costs about **2.25 ms/frame** single-threaded
  with the separate Blood stages (about 13.5% of one core at 60 fps), or about **1.8 ms/frame**
  with the fused API. For comparison, LionRemote's existing 1080p `i420_to_bgrx` colour
  conversion is 0.83 ms and `bgrx_to_i420` is 1.95 ms on the same machine. H.264 base decode
  is not included in these numbers.

Raw outputs are in `results-x86-64-v3.txt` and `results-x86-64-v2.txt`.

## End-to-end: LCEVC+H.264 vs H.264 alone

I also measured the full pipeline on the real LCEVC+H.264 conformance stream from
LCEVCdecJS (`cactus-1920x1080.mp4`: 10 frames, 1920x1080@30fps, 960x540 H.264 base) with a
small decoder tool (`e2e/lcevc_e2e.c`, built by `e2e/run_e2e.sh`) that uses the system FFmpeg
for H.264 base decode and LCEVCdec 3.3.9 for the enhancement layer. Full numbers are in
`e2e-results.txt`.

**Stream**: 280,917 bytes total = **6.74 Mbps** over 0.333 s; about 4.54 Mbps base H.264
(960x540) + 2.18 Mbps LCEVC enhancement.

**Viewer decode CPU (single thread, ms/frame, 10-frame clip, avg of 20 runs)**:

| Path | Total | H.264 base decode | Enhancement |
| :--- | ---: | ---: | ---: |
| LCEVC+H.264 (reference LCEVCdec 3.3.9) | **5.44** | 2.30 | 2.30 |
| H.264-only 1080p (same FFmpeg, 5.85 Mbps x264) | 5.65 | 4.37 | — |
| H.264-only 1080p (slow x264, 6.55 Mbps) | 7.78 | 6.21 | — |

So in the viewer, LCEVC is roughly a wash in CPU: the half-resolution H.264 base decode saves
about 2.1 ms/frame, and the enhancement decode costs about 2.3 ms/frame — a net **~4% less
viewer time** with the reference decoder on this clip. Using our Blood pixel kernels instead
of LCEVCdec's AVX2 pixel stage would cost roughly +0.8 ms/frame more (our fused 1080p
`enhance_plane_2d` is 1.83 ms/frame, vs ~1.0 ms estimated for the reference pixel kernels),
giving an estimated ~6.2 ms/frame total, about 10% slower than H.264-only but still well
inside a 16.7 ms 60 fps budget.

**Server encode CPU**: with LionRemote's libx264 settings, encoding the 960x540 base costs
about 4.4 ms CPU/frame vs 24 ms CPU/frame for 1080p — a **~5x saving on the base layer**.
The LCEVC enhancement encoder cost could not be measured because no open-source LCEVC
encoder exists in these repos (the V-Nova `lcevc_h264` FFmpeg plugin that made the test
assets is proprietary). Without it, end-to-end encode CPU cannot be closed.

**Compression / quality caveat**: the LCEVC decode matches the conformance model at 62.75 dB
(U/V bit-exact, Y within ±1/2 from rounding/dither). H.264-only 1080p at a similar bitrate
(6.55 Mbps 2-pass slow, 5.85 Mbps Lion-like) scores only 42.49 / 40.62 dB against that same
model. **This is biased**: `cactus-1920x1080-model.yuv` is the LTM ideal output, not the
original uncompressed source, so the LCEVC figure is a conformance check rather than a fair
RD measurement. I could not obtain the original source (the conformance clip does not match
the standard Cactus sequence) and cannot encode new LCEVC streams without the proprietary
encoder, so a fair BD-rate claim is not established here. The measured facts are:
LCEVC+H.264 delivers full-1080p detail at 6.74 Mbps with ~same viewer CPU; H.264-only needs
more bits for equivalent detail but we cannot quantify the exact gap without the source.

Reproduce the end-to-end numbers with:

```sh
lion/experiments/lcevc/e2e/run_e2e.sh
```

It clones LCEVCdec 3.3.9 and LCEVCdecJS into a scratch directory, builds the decoder tool and
runs verification, timing and quality checks.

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
