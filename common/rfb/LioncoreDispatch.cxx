/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <mutex>

#include <core/LogWriter.h>

#include <lioncore.h>
#include <rfb/LioncoreFast.h>

#if defined(_M_X64) || defined(__x86_64__)
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#define LIONCORE_X86_64 1
#endif

#if defined(LIONCORE_X86_64) && !defined(WIN32) && defined(LIONCORE_AVX2_STATIC)
#include "lioncore_avx2.h"
#endif

#if defined(LIONCORE_X86_64) && defined(WIN32)
#include <windows.h>
#endif

static core::LogWriter vlog("Lioncore");

namespace {

#if defined(LIONCORE_X86_64)

  bool cpuHasAvx2()
  {
#if defined(_MSC_VER)
    int regs[4];
    __cpuid(regs, 1);
    bool osxsave = (regs[2] & (1u << 27)) != 0;
    bool avx = (regs[2] & (1u << 28)) != 0;
    if (!osxsave || !avx)
      return false;
    unsigned long long xcr0 = _xgetbv(0);
    if ((xcr0 & 0x6) != 0x6)
      return false;
    __cpuidex(regs, 7, 0);
    return (regs[1] & (1u << 5)) != 0;
#else
    unsigned int eax, ebx, ecx, edx;
    if (!__get_cpuid(1, &eax, &ebx, &ecx, &edx))
      return false;
    bool osxsave = (ecx & (1u << 27)) != 0;
    bool avx = (ecx & (1u << 28)) != 0;
    if (!osxsave || !avx)
      return false;
    unsigned int xcr0Lo, xcr0Hi;
    __asm__ volatile("xgetbv" : "=a"(xcr0Lo), "=d"(xcr0Hi) : "c"(0));
    if ((xcr0Lo & 0x6) != 0x6)
      return false;
    if (!__get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx))
      return false;
    return (ebx & (1u << 5)) != 0;
#endif
  }

#endif

  struct Kernels {
    int32_t (*bgrx_to_i420)(const uint8_t*, size_t, uint64_t,
                            uint8_t*, size_t, uint64_t,
                            uint8_t*, size_t, uint8_t*, size_t,
                            uint64_t, uint64_t, uint64_t);
    int32_t (*bgrx_to_nv12)(const uint8_t*, size_t, uint64_t,
                            uint8_t*, size_t, uint64_t,
                            uint8_t*, size_t, uint64_t,
                            uint64_t, uint64_t);
    int32_t (*i420_to_bgrx)(const uint8_t*, size_t, uint64_t,
                            const uint8_t*, size_t, const uint8_t*, size_t,
                            uint64_t, uint8_t*, size_t, uint64_t,
                            uint64_t, uint64_t);
    int32_t (*nv12_to_bgrx)(const uint8_t*, size_t, uint64_t,
                            const uint8_t*, size_t, uint64_t,
                            uint8_t*, size_t, uint64_t,
                            uint64_t, uint64_t);
    int64_t (*lcevc_encode_frame)(
      const uint8_t*, size_t, uint64_t, const uint8_t*, size_t, uint64_t,
      const uint8_t*, size_t, uint64_t, const uint8_t*, size_t, uint64_t,
      const uint8_t*, size_t, uint64_t, const uint8_t*, size_t, uint64_t,
      const uint8_t*, size_t, uint64_t, const uint8_t*, size_t, uint64_t,
      const uint8_t*, size_t, uint64_t, uint8_t*, size_t, uint64_t,
      uint8_t*, size_t, uint64_t, uint8_t*, size_t, uint64_t,
      uint8_t*, size_t, uint8_t*, size_t, uint8_t*, size_t,
      uint8_t*, size_t, uint8_t*, size_t, uint8_t*, size_t,
      uint64_t, uint64_t, uint32_t, int64_t, int64_t, bool,
      const uint8_t*, size_t);
    int32_t (*lcevc_decode_frame)(
      const uint8_t*, size_t, uint64_t, const uint8_t*, size_t, uint64_t,
      const uint8_t*, size_t, uint64_t, const uint8_t*, size_t, uint64_t,
      const uint8_t*, size_t, uint64_t, const uint8_t*, size_t, uint64_t,
      uint8_t*, size_t, uint64_t, uint8_t*, size_t, uint64_t,
      uint8_t*, size_t, uint64_t, uint8_t*, size_t,
      uint8_t*, size_t, uint8_t*, size_t,
      uint8_t*, size_t, uint64_t, uint8_t*, size_t, uint64_t,
      uint8_t*, size_t, uint64_t, const uint8_t*, size_t,
      uint64_t, uint64_t, const uint8_t*, size_t);
    int32_t (*lcevc_decode_frame_prepare)(
      const uint8_t*, size_t, uint64_t, const uint8_t*, size_t, uint64_t,
      const uint8_t*, size_t, uint64_t, const uint8_t*, size_t, uint64_t,
      const uint8_t*, size_t, uint64_t, const uint8_t*, size_t, uint64_t,
      uint8_t*, size_t, uint64_t, uint8_t*, size_t, uint64_t,
      uint8_t*, size_t, uint64_t, uint8_t*, size_t,
      uint8_t*, size_t, uint8_t*, size_t,
      uint8_t*, size_t, uint64_t, uint8_t*, size_t, uint64_t,
      uint8_t*, size_t, uint64_t, const uint8_t*, size_t,
      uint64_t, uint64_t, const uint8_t*, size_t);
    int64_t (*lcevc_encode_frame_residuals)(
      const uint8_t*, size_t, const uint8_t*, size_t, const uint8_t*, size_t,
      const uint8_t*, size_t, uint64_t, const uint8_t*, size_t, uint64_t,
      const uint8_t*, size_t, uint64_t, uint8_t*, size_t, uint64_t,
      uint8_t*, size_t, uint64_t, uint8_t*, size_t, uint64_t,
      uint8_t*, size_t, uint8_t*, size_t, uint8_t*, size_t,
      uint8_t*, size_t, uint64_t, uint64_t, uint32_t, int64_t, int64_t,
      bool, const uint8_t*, size_t);
    int64_t (*lcevc_encode_plane_residuals)(
      const uint8_t*, size_t, const uint8_t*, size_t, uint64_t,
      uint8_t*, size_t, uint64_t, uint64_t, uint64_t, uint32_t, int64_t,
      int64_t, bool, const uint8_t*, size_t, uint64_t, uint64_t,
      bool, bool, uint8_t*, size_t, uint8_t*, size_t);
    int32_t (*lcevc_decode_plane_residuals)(
      const uint8_t*, size_t, const uint8_t*, size_t, uint64_t,
      uint8_t*, size_t, uint64_t, uint64_t, uint64_t, uint32_t, bool,
      const uint8_t*, size_t, uint64_t, uint64_t, bool, bool,
      uint8_t*, size_t);
    int32_t (*enhance_2d_rows)(
      uint8_t*, size_t, uint64_t, const uint8_t*, size_t, uint64_t,
      const uint8_t*, size_t, uint64_t, uint64_t, uint64_t,
      int16_t, int16_t, int16_t, int16_t, bool, uint64_t, uint64_t);
    int32_t (*upscale_u8_residual_s16_pa_rows)(
      uint8_t*, size_t, uint64_t, const uint8_t*, size_t, uint64_t,
      const uint8_t*, size_t, uint64_t, uint64_t, uint64_t,
      int16_t, int16_t, int16_t, int16_t, uint64_t, uint64_t);
    bool avx2;
  };

  Kernels fallbackKernels()
  {
    Kernels k;
    k.bgrx_to_i420 = lc_bgrx_to_i420;
    k.bgrx_to_nv12 = lc_bgrx_to_nv12;
    k.i420_to_bgrx = lc_i420_to_bgrx;
    k.nv12_to_bgrx = lc_nv12_to_bgrx;
    k.lcevc_encode_frame = lc_lcevc_encode_frame;
    k.lcevc_decode_frame = lc_lcevc_decode_frame;
    k.lcevc_decode_frame_prepare = lc_lcevc_decode_frame_prepare;
    k.lcevc_encode_frame_residuals = lc_lcevc_encode_frame_residuals;
    k.lcevc_encode_plane_residuals = lc_lcevc_encode_plane_residuals;
    k.lcevc_decode_plane_residuals = lc_lcevc_decode_plane_residuals;
    k.enhance_2d_rows = lc_lcevc_enhance_2d_rows;
    k.upscale_u8_residual_s16_pa_rows =
      lc_lcevc_upscale_u8_residual_s16_pa_rows;
    k.avx2 = false;
    return k;
  }

#if defined(LIONCORE_X86_64) && defined(WIN32)
  template<typename T>
  T loadSymbol(HMODULE module, const char* name)
  {
    if (!module)
      return nullptr;
    return (T)(void*)GetProcAddress(module, name);
  }

  Kernels loadKernels()
  {
    Kernels k = fallbackKernels();
    if (!cpuHasAvx2())
      return k;
    HMODULE module = LoadLibraryA("lioncore_avx2.dll");
    if (!module)
      return k;

    Kernels v;
    v.bgrx_to_i420 = loadSymbol<decltype(v.bgrx_to_i420)>(
      module, "lc_avx2_bgrx_to_i420");
    v.bgrx_to_nv12 = loadSymbol<decltype(v.bgrx_to_nv12)>(
      module, "lc_avx2_bgrx_to_nv12");
    v.i420_to_bgrx = loadSymbol<decltype(v.i420_to_bgrx)>(
      module, "lc_avx2_i420_to_bgrx");
    v.nv12_to_bgrx = loadSymbol<decltype(v.nv12_to_bgrx)>(
      module, "lc_avx2_nv12_to_bgrx");
    v.lcevc_encode_frame = loadSymbol<decltype(v.lcevc_encode_frame)>(
      module, "lc_avx2_lcevc_encode_frame");
    v.lcevc_decode_frame = loadSymbol<decltype(v.lcevc_decode_frame)>(
      module, "lc_avx2_lcevc_decode_frame");
    v.lcevc_decode_frame_prepare =
      loadSymbol<decltype(v.lcevc_decode_frame_prepare)>(
        module, "lc_avx2_lcevc_decode_frame_prepare");
    v.lcevc_encode_frame_residuals =
      loadSymbol<decltype(v.lcevc_encode_frame_residuals)>(
        module, "lc_avx2_lcevc_encode_frame_residuals");
    v.lcevc_encode_plane_residuals =
      loadSymbol<decltype(v.lcevc_encode_plane_residuals)>(
        module, "lc_avx2_lcevc_encode_plane_residuals");
    v.lcevc_decode_plane_residuals =
      loadSymbol<decltype(v.lcevc_decode_plane_residuals)>(
        module, "lc_avx2_lcevc_decode_plane_residuals");
    v.enhance_2d_rows = loadSymbol<decltype(v.enhance_2d_rows)>(
      module, "lc_avx2_lcevc_enhance_2d_rows");
    v.upscale_u8_residual_s16_pa_rows =
      loadSymbol<decltype(v.upscale_u8_residual_s16_pa_rows)>(
        module, "lc_avx2_lcevc_upscale_u8_residual_s16_pa_rows");
    if (!v.bgrx_to_i420 || !v.bgrx_to_nv12 || !v.i420_to_bgrx ||
        !v.nv12_to_bgrx || !v.lcevc_encode_frame ||
        !v.lcevc_decode_frame || !v.lcevc_decode_frame_prepare ||
        !v.lcevc_encode_frame_residuals ||
        !v.lcevc_encode_plane_residuals ||
        !v.lcevc_decode_plane_residuals || !v.enhance_2d_rows ||
        !v.upscale_u8_residual_s16_pa_rows) {
      FreeLibrary(module);
      return k;
    }
    v.avx2 = true;
    return v;
  }
#elif defined(LIONCORE_X86_64) && !defined(WIN32) && defined(LIONCORE_AVX2_STATIC)
  Kernels loadKernels()
  {
    Kernels k = fallbackKernels();
    if (!cpuHasAvx2())
      return k;
    k.bgrx_to_i420 = lc_avx2_bgrx_to_i420;
    k.bgrx_to_nv12 = lc_avx2_bgrx_to_nv12;
    k.i420_to_bgrx = lc_avx2_i420_to_bgrx;
    k.nv12_to_bgrx = lc_avx2_nv12_to_bgrx;
    k.lcevc_encode_frame = lc_avx2_lcevc_encode_frame;
    k.lcevc_decode_frame = lc_avx2_lcevc_decode_frame;
    k.lcevc_decode_frame_prepare = lc_avx2_lcevc_decode_frame_prepare;
    k.lcevc_encode_frame_residuals = lc_avx2_lcevc_encode_frame_residuals;
    k.lcevc_encode_plane_residuals = lc_avx2_lcevc_encode_plane_residuals;
    k.lcevc_decode_plane_residuals = lc_avx2_lcevc_decode_plane_residuals;
    k.enhance_2d_rows = lc_avx2_lcevc_enhance_2d_rows;
    k.upscale_u8_residual_s16_pa_rows =
      lc_avx2_lcevc_upscale_u8_residual_s16_pa_rows;
    k.avx2 = true;
    return k;
  }
#else
  Kernels loadKernels()
  {
    return fallbackKernels();
  }
#endif

  const Kernels& kernels()
  {
    static const Kernels k = [] {
      Kernels selected = loadKernels();
      if (selected.avx2)
        vlog.info("Using AVX2 Blood kernels");
      return selected;
    }();
    return k;
  }

}

bool rfb::fast::avx2()
{
  return kernels().avx2;
}

int32_t rfb::fast::bgrx_to_i420(
  const uint8_t* src, size_t srcLen, uint64_t srcStride,
  uint8_t* y, size_t yLen, uint64_t yStride,
  uint8_t* u, size_t uLen, uint8_t* v, size_t vLen,
  uint64_t uvStride, uint64_t w, uint64_t h)
{
  return kernels().bgrx_to_i420(src, srcLen, srcStride, y, yLen, yStride,
                                u, uLen, v, vLen, uvStride, w, h);
}

int32_t rfb::fast::bgrx_to_nv12(
  const uint8_t* src, size_t srcLen, uint64_t srcStride,
  uint8_t* y, size_t yLen, uint64_t yStride,
  uint8_t* uv, size_t uvLen, uint64_t uvStride,
  uint64_t w, uint64_t h)
{
  return kernels().bgrx_to_nv12(src, srcLen, srcStride, y, yLen, yStride,
                                uv, uvLen, uvStride, w, h);
}

int32_t rfb::fast::i420_to_bgrx(
  const uint8_t* y, size_t yLen, uint64_t yStride,
  const uint8_t* u, size_t uLen, const uint8_t* v, size_t vLen,
  uint64_t uvStride, uint8_t* dst, size_t dstLen, uint64_t dstStride,
  uint64_t w, uint64_t h)
{
  return kernels().i420_to_bgrx(y, yLen, yStride, u, uLen, v, vLen, uvStride,
                                dst, dstLen, dstStride, w, h);
}

int32_t rfb::fast::nv12_to_bgrx(
  const uint8_t* y, size_t yLen, uint64_t yStride,
  const uint8_t* uv, size_t uvLen, uint64_t uvStride,
  uint8_t* dst, size_t dstLen, uint64_t dstStride, uint64_t w, uint64_t h)
{
  return kernels().nv12_to_bgrx(y, yLen, yStride, uv, uvLen, uvStride,
                                dst, dstLen, dstStride, w, h);
}

int64_t rfb::fast::lcevc_encode_frame(
  const uint8_t* targetY, size_t targetYLen, uint64_t targetYStride,
  const uint8_t* targetU, size_t targetULen, uint64_t targetUStride,
  const uint8_t* targetV, size_t targetVLen, uint64_t targetVStride,
  const uint8_t* baseY, size_t baseYLen, uint64_t baseYStride,
  const uint8_t* baseU, size_t baseULen, uint64_t baseUStride,
  const uint8_t* baseV, size_t baseVLen, uint64_t baseVStride,
  const uint8_t* prevY, size_t prevYLen, uint64_t prevYStride,
  const uint8_t* prevU, size_t prevULen, uint64_t prevUStride,
  const uint8_t* prevV, size_t prevVLen, uint64_t prevVStride,
  uint8_t* curY, size_t curYLen, uint64_t curYStride,
  uint8_t* curU, size_t curULen, uint64_t curUStride,
  uint8_t* curV, size_t curVLen, uint64_t curVStride,
  uint8_t* dirtyY, size_t dirtyYLen,
  uint8_t* dirtyU, size_t dirtyULen,
  uint8_t* dirtyV, size_t dirtyVLen,
  uint8_t* pred, size_t predLen, uint8_t* tmp, size_t tmpLen,
  uint8_t* bs, size_t bsLen, uint64_t w, uint64_t h,
  uint32_t qshift, int64_t lambda, int64_t modeCost2, bool temporal,
  const uint8_t* mvs, size_t mvsLen)
{
  return kernels().lcevc_encode_frame(
    targetY, targetYLen, targetYStride,
    targetU, targetULen, targetUStride,
    targetV, targetVLen, targetVStride,
    baseY, baseYLen, baseYStride,
    baseU, baseULen, baseUStride,
    baseV, baseVLen, baseVStride,
    prevY, prevYLen, prevYStride,
    prevU, prevULen, prevUStride,
    prevV, prevVLen, prevVStride,
    curY, curYLen, curYStride, curU, curULen, curUStride,
    curV, curVLen, curVStride,
    dirtyY, dirtyYLen, dirtyU, dirtyULen, dirtyV, dirtyVLen,
    pred, predLen, tmp, tmpLen, bs, bsLen, w, h,
    qshift, lambda, modeCost2, temporal, mvs, mvsLen);
}

int32_t rfb::fast::lcevc_decode_frame(
  const uint8_t* baseY, size_t baseYLen, uint64_t baseYStride,
  const uint8_t* baseU, size_t baseULen, uint64_t baseUStride,
  const uint8_t* baseV, size_t baseVLen, uint64_t baseVStride,
  const uint8_t* prevY, size_t prevYLen, uint64_t prevYStride,
  const uint8_t* prevU, size_t prevULen, uint64_t prevUStride,
  const uint8_t* prevV, size_t prevVLen, uint64_t prevVStride,
  uint8_t* curY, size_t curYLen, uint64_t curYStride,
  uint8_t* curU, size_t curULen, uint64_t curUStride,
  uint8_t* curV, size_t curVLen, uint64_t curVStride,
  uint8_t* dirtyY, size_t dirtyYLen,
  uint8_t* dirtyU, size_t dirtyULen,
  uint8_t* dirtyV, size_t dirtyVLen,
  uint8_t* dstY, size_t dstYLen, uint64_t dstYStride,
  uint8_t* dstU, size_t dstULen, uint64_t dstUStride,
  uint8_t* dstV, size_t dstVLen, uint64_t dstVStride,
  const uint8_t* bs, size_t bsLen, uint64_t w, uint64_t h,
  const uint8_t* mvs, size_t mvsLen)
{
  return kernels().lcevc_decode_frame(
    baseY, baseYLen, baseYStride, baseU, baseULen, baseUStride,
    baseV, baseVLen, baseVStride,
    prevY, prevYLen, prevYStride, prevU, prevULen, prevUStride,
    prevV, prevVLen, prevVStride,
    curY, curYLen, curYStride, curU, curULen, curUStride,
    curV, curVLen, curVStride,
    dirtyY, dirtyYLen, dirtyU, dirtyULen, dirtyV, dirtyVLen,
    dstY, dstYLen, dstYStride, dstU, dstULen, dstUStride,
    dstV, dstVLen, dstVStride, bs, bsLen, w, h, mvs, mvsLen);
}

int32_t rfb::fast::lcevc_decode_frame_prepare(
  const uint8_t* baseY, size_t baseYLen, uint64_t baseYStride,
  const uint8_t* baseU, size_t baseULen, uint64_t baseUStride,
  const uint8_t* baseV, size_t baseVLen, uint64_t baseVStride,
  const uint8_t* prevY, size_t prevYLen, uint64_t prevYStride,
  const uint8_t* prevU, size_t prevULen, uint64_t prevUStride,
  const uint8_t* prevV, size_t prevVLen, uint64_t prevVStride,
  uint8_t* curY, size_t curYLen, uint64_t curYStride,
  uint8_t* curU, size_t curULen, uint64_t curUStride,
  uint8_t* curV, size_t curVLen, uint64_t curVStride,
  uint8_t* dirtyY, size_t dirtyYLen,
  uint8_t* dirtyU, size_t dirtyULen,
  uint8_t* dirtyV, size_t dirtyVLen,
  uint8_t* dstY, size_t dstYLen, uint64_t dstYStride,
  uint8_t* dstU, size_t dstULen, uint64_t dstUStride,
  uint8_t* dstV, size_t dstVLen, uint64_t dstVStride,
  const uint8_t* bs, size_t bsLen, uint64_t w, uint64_t h,
  const uint8_t* mvs, size_t mvsLen)
{
  return kernels().lcevc_decode_frame_prepare(
    baseY, baseYLen, baseYStride, baseU, baseULen, baseUStride,
    baseV, baseVLen, baseVStride,
    prevY, prevYLen, prevYStride, prevU, prevULen, prevUStride,
    prevV, prevVLen, prevVStride,
    curY, curYLen, curYStride, curU, curULen, curUStride,
    curV, curVLen, curVStride,
    dirtyY, dirtyYLen, dirtyU, dirtyULen, dirtyV, dirtyVLen,
    dstY, dstYLen, dstYStride, dstU, dstULen, dstUStride,
    dstV, dstVLen, dstVStride, bs, bsLen, w, h, mvs, mvsLen);
}

int64_t rfb::fast::lcevc_encode_frame_residuals(
  const uint8_t* resY, size_t resYLen,
  const uint8_t* resU, size_t resULen,
  const uint8_t* resV, size_t resVLen,
  const uint8_t* prevY, size_t prevYLen, uint64_t prevYStride,
  const uint8_t* prevU, size_t prevULen, uint64_t prevUStride,
  const uint8_t* prevV, size_t prevVLen, uint64_t prevVStride,
  uint8_t* curY, size_t curYLen, uint64_t curYStride,
  uint8_t* curU, size_t curULen, uint64_t curUStride,
  uint8_t* curV, size_t curVLen, uint64_t curVStride,
  uint8_t* dirtyY, size_t dirtyYLen,
  uint8_t* dirtyU, size_t dirtyULen,
  uint8_t* dirtyV, size_t dirtyVLen,
  uint8_t* bs, size_t bsLen, uint64_t w, uint64_t h,
  uint32_t qshift, int64_t lambda, int64_t modeCost2, bool temporal,
  const uint8_t* mvs, size_t mvsLen)
{
  return kernels().lcevc_encode_frame_residuals(
    resY, resYLen, resU, resULen, resV, resVLen,
    prevY, prevYLen, prevYStride, prevU, prevULen, prevUStride,
    prevV, prevVLen, prevVStride,
    curY, curYLen, curYStride, curU, curULen, curUStride,
    curV, curVLen, curVStride,
    dirtyY, dirtyYLen, dirtyU, dirtyULen, dirtyV, dirtyVLen,
    bs, bsLen, w, h, qshift, lambda, modeCost2, temporal, mvs, mvsLen);
}

int64_t rfb::fast::lcevc_encode_plane_residuals(
  const uint8_t* resPlane, size_t resPlaneLen,
  const uint8_t* prev, size_t prevLen, uint64_t prevStride,
  uint8_t* cur, size_t curLen, uint64_t curStride,
  uint64_t w, uint64_t h, uint32_t qshift, int64_t lambda,
  int64_t modeCost2, bool temporal,
  const uint8_t* mvs, size_t mvsLen, uint64_t gw, uint64_t gh,
  bool mc, bool chroma, uint8_t* dirty, size_t dirtyLen,
  uint8_t* out, size_t outLen)
{
  return kernels().lcevc_encode_plane_residuals(
    resPlane, resPlaneLen, prev, prevLen, prevStride,
    cur, curLen, curStride, w, h, qshift, lambda, modeCost2,
    temporal, mvs, mvsLen, gw, gh, mc, chroma, dirty, dirtyLen,
    out, outLen);
}

int32_t rfb::fast::lcevc_decode_plane_residuals(
  const uint8_t* inp, size_t inpLen,
  const uint8_t* prev, size_t prevLen, uint64_t prevStride,
  uint8_t* cur, size_t curLen, uint64_t curStride,
  uint64_t w, uint64_t h, uint32_t qshift, bool temporal,
  const uint8_t* mvs, size_t mvsLen, uint64_t gw, uint64_t gh,
  bool mc, bool chroma, uint8_t* dirty, size_t dirtyLen)
{
  return kernels().lcevc_decode_plane_residuals(
    inp, inpLen, prev, prevLen, prevStride,
    cur, curLen, curStride, w, h, qshift, temporal,
    mvs, mvsLen, gw, gh, mc, chroma, dirty, dirtyLen);
}

int32_t rfb::fast::enhance_2d_rows(
  uint8_t* dst, size_t dstLen, uint64_t dstStride,
  const uint8_t* base, size_t baseLen, uint64_t baseStride,
  const uint8_t* res, size_t resLen, uint64_t resStride,
  uint64_t w, uint64_t h,
  int16_t k0, int16_t k1, int16_t k2, int16_t k3, bool pa,
  uint64_t rowStart, uint64_t rowEnd)
{
  return kernels().enhance_2d_rows(
    dst, dstLen, dstStride, base, baseLen, baseStride,
    res, resLen, resStride, w, h, k0, k1, k2, k3, pa,
    rowStart, rowEnd);
}

int32_t rfb::fast::upscale_u8_residual_s16_pa_rows(
  uint8_t* dst, size_t dstLen, uint64_t dstStride,
  const uint8_t* base, size_t baseLen, uint64_t baseStride,
  const uint8_t* target, size_t targetLen, uint64_t targetStride,
  uint64_t w, uint64_t h,
  int16_t k0, int16_t k1, int16_t k2, int16_t k3,
  uint64_t rowStart, uint64_t rowEnd)
{
  return kernels().upscale_u8_residual_s16_pa_rows(
    dst, dstLen, dstStride, base, baseLen, baseStride,
    target, targetLen, targetStride, w, h, k0, k1, k2, k3,
    rowStart, rowEnd);
}
