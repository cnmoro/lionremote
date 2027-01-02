// Verifies and benchmarks the Blood LCEVC enhancement kernels against the reference
// LCEVCdec pixel-processing kernels (scalar, SSE4.1, AVX2) and LionRemote's existing
// Blood color kernels, on the same machine, in one process.
//
// Build and run through lion/experiments/lcevc/run.sh.

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "lioncore.h"

// LCEVCdec internal pixel-processing headers.
#include "upscale_common.h"
#include "fp_types.h"
#include "add_common.h"
#include "convert_common.h"
#include <LCEVC/pipeline/types.h>
#include <LCEVC/pipeline/picture_layout.h>

// Internal LCEVCdec entry points that are not in public headers.
PlaneAddFunction planeAddGetFunctionScalar(LdpFixedPoint dstFP);
PlaneAddFunction planeAddGetFunctionSSE(LdpFixedPoint dstFP);
PlaneConvertFunction planeConvertGetFunctionScalar(LdpFixedPoint srcFP, LdpFixedPoint dstFP,
                                                   uint32_t planeIndex, bool isNV12);
PlaneConvertFunction planeConvertGetFunctionSSE(LdpFixedPoint srcFP, LdpFixedPoint dstFP,
                                                bool isNV12);

static volatile uint64_t sink;

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

// Signed kernels (Q14). The stream magnitudes negate indices 0 and 3.
static const int16_t K[4][4] = {
    {0, 16384, 0, 0},         // nearest
    {0, 12288, 4096, 0},      // linear
    {-1382, 14285, 3942, -461},// cubic
    {-2360, 15855, 4165, -1276},// modified cubic
};
static const char* KNAME[4] = {"nearest", "linear", "cubic", "modified"};

static uint8_t u8_at(uint32_t x, uint32_t y) {
    uint32_t v = x * 73u + y * 151u + x * y * 7u + 19u;
    return (uint8_t)(v & 255u);
}

static int16_t s16_at(uint32_t x, uint32_t y) {
    int32_t base = ((int32_t)u8_at(x, y) << 7) - 16384;
    int32_t off = (int32_t)((x * 29u + y * 47u) % 65u) - 32;
    return (int16_t)(base + off);
}

static uint8_t* alloc_zero(size_t n) {
    uint8_t* p = (uint8_t*)aligned_alloc(64, ((n + 63) / 64) * 64 + 64);
    if (!p) { perror("alloc"); exit(1); }
    memset(p, 0, n);
    return p;
}

static void fill_u8(uint8_t* p, uint32_t w, uint32_t h, uint32_t stride) {
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
            p[(size_t)y * stride + x] = u8_at(x, y);
}

static void fill_s16(uint8_t* p, uint32_t w, uint32_t h, uint32_t stride) {
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
            ((int16_t*)(p + (size_t)y * stride))[x] = s16_at(x, y);
}

static uint64_t fnv_bytes(uint64_t h, const uint8_t* p, size_t n) {
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ULL; }
    return h;
}

static LdppUpscaleParams make_params(int k, bool pa) {
    LdppUpscaleParams p;
    memset(&p, 0, sizeof(p));
    p.kernel[0] = (uint16_t)K[k][0];
    p.kernel[1] = (uint16_t)K[k][1];
    p.kernel[2] = (uint16_t)K[k][2];
    p.kernel[3] = (uint16_t)K[k][3];
    p.kernelIsWide = false;
    p.applyPA = pa;
    p.shift = 7;
    p.offset = 64;
    p.midpoint = 128;
    return p;
}

static UpscaleFunction ref_fn(const char* kind, const char* impl, int k, bool pa) {
    bool is_s16 = strncmp(kind, "s16", 3) == 0;
    bool is_2d = strstr(kind, "2d") != NULL;
    LdpFixedPoint fp = is_s16 ? LdpFPS8 : LdpFPU8;
    if (strcmp(impl, "scalar") == 0)
        return upscaleGetFunctionScalar(fp, fp, ILNone, is_2d, pa, false);
    if (strcmp(impl, "sse") == 0)
        return upscaleGetFunctionSSE(fp, fp, ILNone, is_2d, pa, false);
    return upscaleGetFunctionAVX(fp, fp, ILNone, is_2d, pa, false);
}

static int call_blood_upscale(const char* kind, uint8_t* dst, uint32_t ds, const uint8_t* src,
                              uint32_t ss, uint32_t w, uint32_t h, int k, bool pa) {
    if (strcmp(kind, "u8_2d") == 0)
        return lc_lcevc_upscale_2d_u8(dst, (size_t)ds * h * 2, ds, src, (size_t)ss * h, ss,
                                      w, h, K[k][0], K[k][1], K[k][2], K[k][3], pa);
    if (strcmp(kind, "s16_2d") == 0)
        return lc_lcevc_upscale_2d_s16(dst, (size_t)ds * h * 2, ds, src, (size_t)ss * h, ss,
                                       w, h, K[k][0], K[k][1], K[k][2], K[k][3], pa);
    if (strcmp(kind, "u8_1d") == 0)
        return lc_lcevc_upscale_1d_u8(dst, (size_t)ds * h, ds, src, (size_t)ss * h, ss,
                                      w, h, K[k][0], K[k][1], K[k][2], K[k][3], pa);
    return lc_lcevc_upscale_1d_s16(dst, (size_t)ds * h, ds, src, (size_t)ss * h, ss,
                                   w, h, K[k][0], K[k][1], K[k][2], K[k][3], pa);
}

#define MAX_BAD_PRINT 4

static int verify_upscale(const char* kind, uint32_t w, uint32_t h, int k, bool pa, int compare_avx) {
    bool is_s16 = strncmp(kind, "s16", 3) == 0;
    bool is_2d = strstr(kind, "2d") != NULL;
    uint32_t dw = w * 2;
    uint32_t dh = is_2d ? h * 2 : h;
    uint32_t ss = w * (is_s16 ? 2 : 1);
    uint32_t ds = dw * (is_s16 ? 2 : 1);
    uint8_t* src = alloc_zero((size_t)ss * h);
    uint8_t* a = alloc_zero((size_t)ds * dh);
    uint8_t* b = alloc_zero((size_t)ds * dh);
    if (is_s16) fill_s16(src, w, h, ss); else fill_u8(src, w, h, ss);

    int rc = call_blood_upscale(kind, a, ds, src, ss, w, h, k, pa);
    UpscaleFunction fs = ref_fn(kind, "scalar", k, pa);
    LdppUpscaleParams p = make_params(k, pa);
    fs(src, b, ss, ds, w, h, 0, h, p, NULL);
    int bad = 0;
    if (rc != 0) bad++;
    if (memcmp(a, b, (size_t)ds * dh) != 0) bad++;
    if (compare_avx && w >= 16 && (w % 8) == 0) {
        uint8_t* c = alloc_zero((size_t)ds * dh);
        UpscaleFunction fa = ref_fn(kind, "avx", k, pa);
        UpscaleFunction fse = ref_fn(kind, "sse", k, pa);
        fa(src, c, ss, ds, w, h, 0, h, p, NULL);
        if (memcmp(b, c, (size_t)ds * dh) != 0) bad++;
        memset(c, 0, (size_t)ds * dh);
        fse(src, c, ss, ds, w, h, 0, h, p, NULL);
        if (memcmp(b, c, (size_t)ds * dh) != 0) bad++;
        free(c);
    }
    if (bad) {
        fprintf(stderr, "VERIFY FAIL %s k=%s pa=%d %ux%u bad=%d\n", kind, KNAME[k], (int)pa, w, h, bad);
    }
    free(src); free(a); free(b);
    return bad;
}

static int verify_convert_add(void) {
    int bad = 0;
    const uint32_t sizes[2][2] = {{33, 5}, {1920, 1080}};
    for (int si = 0; si < 2; si++) {
        uint32_t w = sizes[si][0], h = sizes[si][1];
        uint8_t* u8 = alloc_zero((size_t)w * h);
        uint8_t* s16a = alloc_zero((size_t)w * 2 * h);
        uint8_t* s16b = alloc_zero((size_t)w * 2 * h);
        uint8_t* res = alloc_zero((size_t)w * 2 * h);
        uint8_t* outa = alloc_zero((size_t)w * h);
        uint8_t* outb = alloc_zero((size_t)w * h);
        fill_u8(u8, w, h, w);
        fill_s16(res, w, h, 2 * w);

        // Blood u8 -> s16
        int rc = lc_lcevc_u8_to_s16(s16a, (size_t)2 * w * h, 2 * w, u8, (size_t)w * h, w, w, h);
        // Reference scalar convert U8 -> S8_7
        LdpPicturePlaneDesc sd = {u8, w}, dd = {s16b, 2 * w};
        LdppConvertArgs ca = {&sd, &dd, w, 0, h};
        PlaneConvertFunction cf = planeConvertGetFunctionScalar(LdpFPU8, LdpFPS8, 0, false);
        cf(&ca);
        if (rc != 0 || memcmp(s16a, s16b, (size_t)2 * w * h) != 0) { bad++; fprintf(stderr, "VERIFY FAIL u8_to_s16 %ux%u\n", w, h); }

        // Blood s16 -> u8 (on the converted plane, values in internal range)
        rc = lc_lcevc_s16_to_u8(outa, (size_t)w * h, w, s16a, (size_t)2 * w * h, 2 * w, w, h);
        LdpPicturePlaneDesc src16 = {s16a, 2 * w}, dst8 = {outb, w};
        LdppConvertArgs ca2 = {&src16, &dst8, w, 0, h};
        PlaneConvertFunction cf2 = planeConvertGetFunctionScalar(LdpFPS8, LdpFPU8, 0, false);
        cf2(&ca2);
        if (rc != 0 || memcmp(outa, outb, (size_t)w * h) != 0) { bad++; fprintf(stderr, "VERIFY FAIL s16_to_u8 %ux%u\n", w, h); }

        // Blood add s16 + res -> u8 vs reference planeAdd scalar (addU8)
        rc = lc_lcevc_add_s16_to_u8(outa, (size_t)w * h, w, s16a, (size_t)2 * w * h, 2 * w,
                                    res, (size_t)2 * w * h, 2 * w, w, h);
        LdpPicturePlaneDesc p1 = {s16a, 2 * w}, p2 = {res, 2 * w}, po = {outb, w};
        LdppAddArgs aa = {&p1, &p2, &po, w, 0, h};
        PlaneAddFunction af = planeAddGetFunctionScalar(LdpFPU8);
        af(&aa);
        if (rc != 0 || memcmp(outa, outb, (size_t)w * h) != 0) { bad++; fprintf(stderr, "VERIFY FAIL add_s16_to_u8 %ux%u\n", w, h); }

        free(u8); free(s16a); free(s16b); free(res); free(outa); free(outb);
    }
    return bad;
}

static int hash_golden_check(void) {
    // 960x540 cubic cases: compare Blood hashes to the reference-generated golden hashes.
    struct Case { const char* kind; int pa; uint64_t want; };
    static const struct Case cases[] = {
        {"u8_2d", 0, 0x8bd5f05d2d7d2894ULL}, {"u8_2d", 1, 0x6fdd21f448085498ULL},
        {"s16_2d", 0, 0x778f3d3cab326266ULL}, {"s16_2d", 1, 0x219ba2ad4336fed9ULL},
        {"u8_1d", 0, 0xafdc66e1333fd64fULL}, {"s16_1d", 1, 0x2a977ff29b252cb1ULL},
    };
    int bad = 0;
    uint32_t w = 960, h = 540;
    uint8_t* src8 = alloc_zero((size_t)w * h);
    uint8_t* src16 = alloc_zero((size_t)2 * w * h);
    uint8_t* dst = alloc_zero((size_t)4 * w * 2 * h);
    fill_u8(src8, w, h, w);
    fill_s16(src16, w, h, 2 * w);
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const char* kind = cases[i].kind;
        int pa = cases[i].pa;
        uint32_t dh = (strstr(kind, "2d") != NULL) ? h * 2 : h;
        uint32_t ds = (strncmp(kind, "s16", 3) == 0) ? 4 * w : 2 * w;
        const uint8_t* src = (strncmp(kind, "s16", 3) == 0) ? src16 : src8;
        uint32_t ss = (strncmp(kind, "s16", 3) == 0) ? 2 * w : w;
        int rc = call_blood_upscale(kind, dst, ds, src, ss, w, h, 2, pa != 0);
        uint64_t hh = 1469598103934665603ULL;
        for (uint32_t y = 0; y < dh; y++) hh = fnv_bytes(hh, dst + (size_t)y * ds, ds);
        if (rc != 0 || hh != cases[i].want) {
            bad++;
            fprintf(stderr, "GOLDEN FAIL %s pa=%d hash=%016llx want=%016llx\n", kind, pa,
                    (unsigned long long)hh, (unsigned long long)cases[i].want);
        }
    }
    free(src8); free(src16); free(dst);
    return bad;
}

#define BENCH(label, expr) do {                                                                     \
        double _t0 = now_s(); (void)(expr); double _t1 = now_s() - _t0;                             \
        int _iters = (int)(0.08 / (_t1 > 1e-6 ? _t1 : 1e-6));                                       \
        if (_iters < 8) _iters = 8;                                                                 \
        if (_iters > 5000) _iters = 5000;                                                           \
        double _best = 1e9;                                                                         \
        for (int _r = 0; _r < 5; _r++) {                                                            \
            double _a = now_s();                                                                    \
            for (int _i = 0; _i < _iters; _i++) { (void)(expr); }                                   \
            double _dt = (now_s() - _a) * 1000.0 / _iters;                                          \
            if (_dt < _best) _best = _dt;                                                           \
        }                                                                                           \
        printf("%-58s %9.4f ms\n", label, _best);                                                   \
    } while (0)

#define BENCH_SIG(sig) (sig), sink ^= dst[0]

static float* bench_upscale_section(const char* kind, uint32_t w, uint32_t h, int k, bool pa,
                                    int impls, const char* tag) {
    bool is_s16 = strncmp(kind, "s16", 3) == 0;
    bool is_2d = strstr(kind, "2d") != NULL;
    uint32_t dw = w * 2, dh = is_2d ? h * 2 : h;
    uint32_t ss = w * (is_s16 ? 2 : 1), ds = dw * (is_s16 ? 2 : 1);
    uint8_t* src = alloc_zero((size_t)ss * h);
    uint8_t* dst = alloc_zero((size_t)ds * dh);
    uint8_t* ref = alloc_zero((size_t)ds * dh);
    if (is_s16) fill_s16(src, w, h, ss); else fill_u8(src, w, h, ss);
    LdppUpscaleParams p = make_params(k, pa);
    UpscaleFunction fs = ref_fn(kind, "scalar", k, pa);
    UpscaleFunction fse = ref_fn(kind, "sse", k, pa);
    UpscaleFunction fa = ref_fn(kind, "avx", k, pa);

    char label[128];
    const char* names[4] = {"blood", "ref_scalar", "ref_sse", "ref_avx2"};
    float ms[4] = {-1, -1, -1, -1};
    // Blood
    snprintf(label, sizeof(label), "%s %s", tag, names[0]);
    { double t0 = now_s(); (void)call_blood_upscale(kind, dst, ds, src, ss, w, h, k, pa);
      double t1 = now_s() - t0; int it = (int)(0.08 / (t1 > 1e-6 ? t1 : 1e-6));
      if (it < 8) it = 8; if (it > 5000) it = 5000;
      double best = 1e9;
      for (int r = 0; r < 5; r++) {
          double a = now_s();
          for (int i = 0; i < it; i++) { (void)call_blood_upscale(kind, dst, ds, src, ss, w, h, k, pa); }
          double dt = (now_s() - a) * 1000.0 / it; if (dt < best) best = dt;
      }
      sink ^= dst[0]; ms[0] = (float)best; printf("%-58s %9.4f ms\n", label, best); }
    if (fs) { double t0 = now_s(); fs(src, ref, ss, ds, w, h, 0, h, p, NULL);
      double t1 = now_s() - t0; int it = (int)(0.08 / (t1 > 1e-6 ? t1 : 1e-6));
      if (it < 4) it = 4; if (it > 5000) it = 5000;
      double best = 1e9;
      for (int r = 0; r < 5; r++) {
          double a = now_s();
          for (int i = 0; i < it; i++) fs(src, ref, ss, ds, w, h, 0, h, p, NULL);
          double dt = (now_s() - a) * 1000.0 / it; if (dt < best) best = dt;
      }
      sink ^= ref[0]; ms[1] = (float)best; snprintf(label, sizeof(label), "%s %s", tag, names[1]);
      printf("%-58s %9.4f ms\n", label, best); }
    if (impls >= 2 && fse) { double t0 = now_s(); fse(src, ref, ss, ds, w, h, 0, h, p, NULL);
      double t1 = now_s() - t0; int it = (int)(0.08 / (t1 > 1e-6 ? t1 : 1e-6));
      if (it < 8) it = 8; if (it > 5000) it = 5000;
      double best = 1e9;
      for (int r = 0; r < 5; r++) {
          double a = now_s();
          for (int i = 0; i < it; i++) fse(src, ref, ss, ds, w, h, 0, h, p, NULL);
          double dt = (now_s() - a) * 1000.0 / it; if (dt < best) best = dt;
      }
      sink ^= ref[0]; ms[2] = (float)best; snprintf(label, sizeof(label), "%s %s", tag, names[2]);
      printf("%-58s %9.4f ms\n", label, best); }
    if (impls >= 3 && fa) { double t0 = now_s(); fa(src, ref, ss, ds, w, h, 0, h, p, NULL);
      double t1 = now_s() - t0; int it = (int)(0.08 / (t1 > 1e-6 ? t1 : 1e-6));
      if (it < 8) it = 8; if (it > 5000) it = 5000;
      double best = 1e9;
      for (int r = 0; r < 5; r++) {
          double a = now_s();
          for (int i = 0; i < it; i++) fa(src, ref, ss, ds, w, h, 0, h, p, NULL);
          double dt = (now_s() - a) * 1000.0 / it; if (dt < best) best = dt;
      }
      sink ^= ref[0]; ms[3] = (float)best; snprintf(label, sizeof(label), "%s %s", tag, names[3]);
      printf("%-58s %9.4f ms\n", label, best); }
    free(src); free(dst); free(ref);
    return NULL;
}

static void bench_convert_add_section(uint32_t w, uint32_t h) {
    uint8_t* u8 = alloc_zero((size_t)w * h);
    uint8_t* s16 = alloc_zero((size_t)2 * w * h);
    uint8_t* s16b = alloc_zero((size_t)2 * w * h);
    uint8_t* res = alloc_zero((size_t)2 * w * h);
    uint8_t* out = alloc_zero((size_t)w * h);
    fill_u8(u8, w, h, w);
    fill_s16(res, w, h, 2 * w);
    LdpPicturePlaneDesc d_u8 = {u8, w}, d_16 = {s16, 2 * w}, d_out = {out, w};
    PlaneConvertFunction cfs = planeConvertGetFunctionScalar(LdpFPU8, LdpFPS8, 0, false);
    PlaneConvertFunction cfss = planeConvertGetFunctionSSE(LdpFPU8, LdpFPS8, false);
    PlaneConvertFunction cbs = planeConvertGetFunctionScalar(LdpFPS8, LdpFPU8, 0, false);
    PlaneConvertFunction cbss = planeConvertGetFunctionSSE(LdpFPS8, LdpFPU8, false);
    PlaneAddFunction afs = planeAddGetFunctionScalar(LdpFPU8);
    PlaneAddFunction afss = planeAddGetFunctionSSE(LdpFPU8);

    printf("--- conversion U8 -> S8_7 (%ux%u) ---\n", w, h);
    BENCH("u8_to_s16 blood", lc_lcevc_u8_to_s16(s16, (size_t)2 * w * h, 2 * w, u8, (size_t)w * h, w, w, h));
    { LdppConvertArgs ca = {&d_u8, &d_16, w, 0, h};
      BENCH("u8_to_s16 ref_scalar", cfs(&ca));
      LdppConvertArgs ca2 = {&d_u8, &d_16, w, 0, h};
      if (cfss) {
          LdpPicturePlaneDesc src = {u8, w}, dst = {s16, 2 * w};
          LdppConvertArgs ca3 = {&src, &dst, w, 0, h};
          BENCH("u8_to_s16 ref_sse", cfss(&ca3));
          (void)ca2;
      } }
    printf("--- conversion S8_7 -> U8 (%ux%u) ---\n", w, h);
    // s16 is the converted plane.
    lc_lcevc_u8_to_s16(s16, (size_t)2 * w * h, 2 * w, u8, (size_t)w * h, w, w, h);
    BENCH("s16_to_u8 blood", lc_lcevc_s16_to_u8(out, (size_t)w * h, w, s16, (size_t)2 * w * h, 2 * w, w, h));
    { LdpPicturePlaneDesc src = {s16, 2 * w}, dst = {out, w};
      LdppConvertArgs ca = {&src, &dst, w, 0, h};
      BENCH("s16_to_u8 ref_scalar", cbs(&ca));
      if (cbss) {
          LdpPicturePlaneDesc src2 = {s16, 2 * w}, dst2 = {out, w};
          LdppConvertArgs ca2 = {&src2, &dst2, w, 0, h};
          BENCH("s16_to_u8 ref_sse", cbss(&ca2));
      } }
    printf("--- residual add S16 -> U8 (%ux%u) ---\n", w, h);
    BENCH("add_s16_to_u8 blood", lc_lcevc_add_s16_to_u8(out, (size_t)w * h, w, s16, (size_t)2 * w * h, 2 * w, res, (size_t)2 * w * h, 2 * w, w, h));
    { LdpPicturePlaneDesc p1 = {s16, 2 * w}, p2 = {res, 2 * w}, po = {out, w};
      LdppAddArgs aa = {&p1, &p2, &po, w, 0, h};
      if (afs) BENCH("add_s16_to_u8 ref_scalar", afs(&aa));
      if (afss) {
          LdpPicturePlaneDesc q1 = {s16, 2 * w}, q2 = {res, 2 * w}, qo = {out, w};
          LdppAddArgs aa2 = {&q1, &q2, &qo, w, 0, h};
          BENCH("add_s16_to_u8 ref_sse", afss(&aa2));
      } }
    printf("--- in-place S16 residual add (%ux%u) ---\n", w, h);
    fill_s16(s16, w, h, 2 * w);
    BENCH("add_s16_inplace blood", lc_lcevc_add_s16(s16, (size_t)2 * w * h, 2 * w, res, (size_t)2 * w * h, 2 * w, w, h));
    free(u8); free(s16); free(s16b); free(res); free(out);
}

static void bench_fused_and_existing(void) {
    // Fused enhance_plane_2d: base U8 + S16 residual -> U8.
    const char* kk = "cubic";
    int k = 2;
    for (int pa = 0; pa < 2; pa++) {
        uint32_t w = 960, h = 540;
        uint8_t* base = alloc_zero((size_t)w * h);
        uint8_t* res = alloc_zero((size_t)2 * w * 2 * h * 2);
        uint8_t* dst = alloc_zero((size_t)2 * w * 2 * h);
        fill_u8(base, w, h, w);
        fill_s16(res, 2 * w, 2 * h, 4 * w);
        char label[96];
        snprintf(label, sizeof(label), "enhance_plane_2d Y 1080p pa=%d", pa);
        BENCH(label, lc_lcevc_enhance_2d(dst, (size_t)2 * w * 2 * h, 2 * w, base, (size_t)w * h, w,
                                        res, (size_t)4 * w * 2 * h, 4 * w, w, h,
                                        K[k][0], K[k][1], K[k][2], K[k][3], pa != 0));
        free(base); free(res); free(dst);
        uint32_t cw = 480, ch = 270;
        uint8_t* cbase = alloc_zero((size_t)cw * ch);
        uint8_t* cres = alloc_zero((size_t)2 * cw * 2 * ch * 2);
        uint8_t* cdst = alloc_zero((size_t)2 * cw * 2 * ch);
        fill_u8(cbase, cw, ch, cw);
        fill_s16(cres, 2 * cw, 2 * ch, 4 * cw);
        snprintf(label, sizeof(label), "enhance_plane_2d C 540p pa=%d", pa);
        BENCH(label, lc_lcevc_enhance_2d(cdst, (size_t)2 * cw * 2 * ch, 2 * cw, cbase, (size_t)cw * ch, cw,
                                        cres, (size_t)4 * cw * 2 * ch, 4 * cw, cw, ch,
                                        K[k][0], K[k][1], K[k][2], K[k][3], pa != 0));
        free(cbase); free(cres); free(cdst);
    }
    // Existing LionRemote Blood color kernels at 1920x1080.
    uint32_t w = 1920, h = 1080;
    uint8_t* bgrx = alloc_zero((size_t)w * 4 * h);
    uint8_t* y = alloc_zero((size_t)w * h);
    uint8_t* u = alloc_zero((size_t)w * h / 4);
    uint8_t* v = alloc_zero((size_t)w * h / 4);
    uint8_t* uv = alloc_zero((size_t)w * h / 2);
    uint8_t* out = alloc_zero((size_t)w * 4 * h);
    fill_u8(bgrx, w * 4, h, w * 4);
    fill_u8(y, w, h, w);
    BENCH("color bgrx_to_i420 1080p (existing Blood)",
          lc_bgrx_to_i420(bgrx, (size_t)w * 4 * h, 4 * w, y, (size_t)w * h, w,
                          u, (size_t)w * h / 4, v, (size_t)w * h / 4, w / 2, w, h));
    BENCH("color i420_to_bgrx 1080p (existing Blood)",
          lc_i420_to_bgrx(y, (size_t)w * h, w, u, (size_t)w * h / 4, v, (size_t)w * h / 4,
                          w / 2, out, (size_t)w * 4 * h, 4 * w, w, h));
    BENCH("color bgrx_to_nv12 1080p (existing Blood)",
          lc_bgrx_to_nv12(bgrx, (size_t)w * 4 * h, 4 * w, y, (size_t)w * h, w,
                          uv, (size_t)w * h / 2, w, w, h));
    BENCH("color nv12_to_bgrx 1080p (existing Blood)",
          lc_nv12_to_bgrx(y, (size_t)w * h, w, uv, (size_t)w * h / 2, w,
                          out, (size_t)w * 4 * h, 4 * w, w, h));
    free(bgrx); free(y); free(u); free(v); free(uv); free(out);
}

// One full 1080p LCEVC enhancement frame, single-threaded, using the separate Blood stages:
// base 960x540 / chroma 480x270 (U8) -> internal S16 -> 2D upscale + PA -> add residual -> U8.
typedef struct FrameCtx {
    uint32_t k;
    int pa;
    uint8_t *yb, *ub, *vb;
    uint8_t *y16, *u16, *v16;
    uint8_t *yr, *ur, *vr;
    uint8_t *yo, *uo, *vo;
    uint8_t *yup, *uup, *vup;
} FrameCtx;

static int run_frame_enhance(FrameCtx* c) {
    int rc = 0;
    rc |= lc_lcevc_u8_to_s16(c->y16, (size_t)960 * 2 * 540, 2 * 960, c->yb, (size_t)960 * 540, 960, 960, 540);
    rc |= lc_lcevc_u8_to_s16(c->u16, (size_t)480 * 2 * 270, 2 * 480, c->ub, (size_t)480 * 270, 480, 480, 270);
    rc |= lc_lcevc_u8_to_s16(c->v16, (size_t)480 * 2 * 270, 2 * 480, c->vb, (size_t)480 * 270, 480, 480, 270);
    rc |= lc_lcevc_upscale_2d_s16(c->yup, (size_t)1920 * 2 * 1080, 2 * 1920, c->y16, (size_t)2 * 960 * 540, 2 * 960,
                                  960, 540, K[c->k][0], K[c->k][1], K[c->k][2], K[c->k][3], c->pa != 0);
    rc |= lc_lcevc_upscale_2d_s16(c->uup, (size_t)960 * 2 * 540, 2 * 960, c->u16, (size_t)2 * 480 * 270, 2 * 480,
                                  480, 270, K[c->k][0], K[c->k][1], K[c->k][2], K[c->k][3], c->pa != 0);
    rc |= lc_lcevc_upscale_2d_s16(c->vup, (size_t)960 * 2 * 540, 2 * 960, c->v16, (size_t)2 * 480 * 270, 2 * 480,
                                  480, 270, K[c->k][0], K[c->k][1], K[c->k][2], K[c->k][3], c->pa != 0);
    rc |= lc_lcevc_add_s16(c->yup, (size_t)1920 * 2 * 1080, 2 * 1920, c->yr, (size_t)1920 * 2 * 1080, 2 * 1920, 1920, 1080);
    rc |= lc_lcevc_add_s16(c->uup, (size_t)960 * 2 * 540, 2 * 960, c->ur, (size_t)960 * 2 * 540, 2 * 960, 960, 540);
    rc |= lc_lcevc_add_s16(c->vup, (size_t)960 * 2 * 540, 2 * 960, c->vr, (size_t)960 * 2 * 540, 2 * 960, 960, 540);
    rc |= lc_lcevc_s16_to_u8(c->yo, (size_t)1920 * 1080, 1920, c->yup, (size_t)1920 * 2 * 1080, 2 * 1920, 1920, 1080);
    rc |= lc_lcevc_s16_to_u8(c->uo, (size_t)960 * 540, 960, c->uup, (size_t)960 * 2 * 540, 2 * 960, 960, 540);
    rc |= lc_lcevc_s16_to_u8(c->vo, (size_t)960 * 540, 960, c->vup, (size_t)960 * 2 * 540, 2 * 960, 960, 540);
    return rc;
}

static void bench_full_frame(void) {
    FrameCtx c;
    memset(&c, 0, sizeof(c));
    c.k = 2; c.pa = 1;
    c.yb = alloc_zero((size_t)960 * 540); c.ub = alloc_zero((size_t)480 * 270); c.vb = alloc_zero((size_t)480 * 270);
    c.y16 = alloc_zero((size_t)960 * 2 * 540); c.u16 = alloc_zero((size_t)480 * 2 * 270); c.v16 = alloc_zero((size_t)480 * 2 * 270);
    c.yr = alloc_zero((size_t)1920 * 2 * 1080); c.ur = alloc_zero((size_t)960 * 2 * 540); c.vr = alloc_zero((size_t)960 * 2 * 540);
    c.yo = alloc_zero((size_t)1920 * 1080); c.uo = alloc_zero((size_t)960 * 540); c.vo = alloc_zero((size_t)960 * 540);
    c.yup = alloc_zero((size_t)1920 * 2 * 1080); c.uup = alloc_zero((size_t)960 * 2 * 540); c.vup = alloc_zero((size_t)960 * 2 * 540);
    fill_u8(c.yb, 960, 540, 960); fill_u8(c.ub, 480, 270, 480); fill_u8(c.vb, 480, 270, 480);
    fill_s16(c.yr, 1920, 1080, 2 * 1920); fill_s16(c.ur, 960, 540, 2 * 960); fill_s16(c.vr, 960, 540, 2 * 960);
    BENCH("full 1080p LCEVC frame, Blood S16 stages pa=1", run_frame_enhance(&c));
    sink ^= c.yo[0] ^ c.uo[0] ^ c.vo[0];
    free(c.yb); free(c.ub); free(c.vb); free(c.y16); free(c.u16); free(c.v16);
    free(c.yr); free(c.ur); free(c.vr); free(c.yo); free(c.uo); free(c.vo);
    free(c.yup); free(c.uup); free(c.vup);
}

int main(void) {
    printf("== verification ==\n");
    int bad = 0;
    const char* kinds[4] = {"u8_2d", "s16_2d", "u8_1d", "s16_1d"};
    const uint32_t small[][2] = {{4, 2}, {5, 3}, {6, 2}, {8, 4}, {10, 5}, {16, 8}, {24, 7}, {33, 5}, {64, 16}};
    int checks = 0;
    for (int ki = 0; ki < 4; ki++)
        for (int k = 0; k < 4; k++)
            for (int pa = 0; pa < 2; pa++)
                for (size_t s = 0; s < sizeof(small) / sizeof(small[0]); s++) {
                    bad += verify_upscale(kinds[ki], small[s][0], small[s][1], k, pa != 0, 1);
                    checks++;
                }
    // Large 960x540 for every kind and PA, cubic.
    for (int ki = 0; ki < 4; ki++)
        for (int pa = 0; pa < 2; pa++) {
            bad += verify_upscale(kinds[ki], 960, 540, 2, pa != 0, 1);
            checks++;
        }
    bad += hash_golden_check();
    bad += verify_convert_add();
    printf("verification: %d configs, %d failures\n", checks, bad);
    if (bad) return 1;

    printf("\n== benchmarks (ms per call, best of 5 adaptive runs) ==\n");
    const int k = 2;
    printf("--- 2D U8 upscale Y 960x540 -> 1920x1080 (cubic) ---\n");
    bench_upscale_section("u8_2d", 960, 540, k, false, 3, "Y U8 pa=0");
    bench_upscale_section("u8_2d", 960, 540, k, true, 3, "Y U8 pa=1");
    printf("--- 2D U8 upscale chroma 480x270 -> 960x540 (per plane, cubic) ---\n");
    bench_upscale_section("u8_2d", 480, 270, k, false, 3, "C U8 pa=0");
    bench_upscale_section("u8_2d", 480, 270, k, true, 3, "C U8 pa=1");
    printf("--- 2D S16 upscale Y 960x540 -> 1920x1080 (cubic) ---\n");
    bench_upscale_section("s16_2d", 960, 540, k, false, 3, "Y S16 pa=0");
    bench_upscale_section("s16_2d", 960, 540, k, true, 3, "Y S16 pa=1");
    printf("--- 2D S16 upscale chroma 480x270 -> 960x540 (per plane, cubic) ---\n");
    bench_upscale_section("s16_2d", 480, 270, k, false, 3, "C S16 pa=0");
    bench_upscale_section("s16_2d", 480, 270, k, true, 3, "C S16 pa=1");
    printf("--- 1D U8 upscale Y 960x540 (cubic) ---\n");
    bench_upscale_section("u8_1d", 960, 540, k, false, 3, "Y U8 1D pa=0");
    bench_upscale_section("u8_1d", 960, 540, k, true, 3, "Y U8 1D pa=1");
    printf("--- 1D S16 upscale Y 960x540 (cubic) ---\n");
    bench_upscale_section("s16_1d", 960, 540, k, false, 3, "Y S16 1D pa=0");
    bench_upscale_section("s16_1d", 960, 540, k, true, 3, "Y S16 1D pa=1");
    printf("--- conversion and residual add 1920x1080 ---\n");
    bench_convert_add_section(1920, 1080);
    printf("--- fused enhance and existing Blood color kernels ---\n");
    bench_fused_and_existing();
    printf("--- full frame ---\n");
    bench_full_frame();
    sink ^= 1;
    return 0;
}
