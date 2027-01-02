/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Runtime dispatch for the Blood kernels that dominate video work.
//
// Release builds keep the portable x86-64-v2 library so old CPUs remain
// supported, and an additional x86-64-v3 copy that is used only when the CPU
// (and the OS, for AVX state) reports AVX2. Other architectures call the
// ordinary kernels directly.

#ifndef __RFB_LIONCOREFAST_H__
#define __RFB_LIONCOREFAST_H__

#include <stddef.h>
#include <stdint.h>

namespace rfb {
  namespace fast {

    // True when the vectorized AVX2 copy is actually in use.
    bool avx2();

    int32_t bgrx_to_i420(const uint8_t* src, size_t srcLen, uint64_t srcStride,
                         uint8_t* y, size_t yLen, uint64_t yStride,
                         uint8_t* u, size_t uLen, uint8_t* v, size_t vLen,
                         uint64_t uvStride, uint64_t w, uint64_t h);

    int32_t bgrx_to_nv12(const uint8_t* src, size_t srcLen, uint64_t srcStride,
                         uint8_t* y, size_t yLen, uint64_t yStride,
                         uint8_t* uv, size_t uvLen, uint64_t uvStride,
                         uint64_t w, uint64_t h);

    int32_t i420_to_bgrx(const uint8_t* y, size_t yLen, uint64_t yStride,
                         const uint8_t* u, size_t uLen,
                         const uint8_t* v, size_t vLen, uint64_t uvStride,
                         uint8_t* dst, size_t dstLen, uint64_t dstStride,
                         uint64_t w, uint64_t h);

    int32_t nv12_to_bgrx(const uint8_t* y, size_t yLen, uint64_t yStride,
                         const uint8_t* uv, size_t uvLen, uint64_t uvStride,
                         uint8_t* dst, size_t dstLen, uint64_t dstStride,
                         uint64_t w, uint64_t h);

    int64_t lcevc_encode_frame(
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
      const uint8_t* mvs, size_t mvsLen);

    int32_t lcevc_decode_frame(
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
      const uint8_t* mvs, size_t mvsLen);

    int32_t lcevc_decode_frame_prepare(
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
      const uint8_t* mvs, size_t mvsLen);

    int64_t lcevc_encode_frame_residuals(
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
      const uint8_t* mvs, size_t mvsLen);

    int64_t lcevc_encode_plane_residuals(
      const uint8_t* resPlane, size_t resPlaneLen,
      const uint8_t* prev, size_t prevLen, uint64_t prevStride,
      uint8_t* cur, size_t curLen, uint64_t curStride,
      uint64_t w, uint64_t h, uint32_t qshift, int64_t lambda,
      int64_t modeCost2, bool temporal,
      const uint8_t* mvs, size_t mvsLen, uint64_t gw, uint64_t gh,
      bool mc, bool chroma, uint8_t* dirty, size_t dirtyLen,
      uint8_t* out, size_t outLen);

    int32_t lcevc_decode_plane_residuals(
      const uint8_t* inp, size_t inpLen,
      const uint8_t* prev, size_t prevLen, uint64_t prevStride,
      uint8_t* cur, size_t curLen, uint64_t curStride,
      uint64_t w, uint64_t h, uint32_t qshift, bool temporal,
      const uint8_t* mvs, size_t mvsLen, uint64_t gw, uint64_t gh,
      bool mc, bool chroma, uint8_t* dirty, size_t dirtyLen);

    int32_t enhance_2d_rows(
      uint8_t* dst, size_t dstLen, uint64_t dstStride,
      const uint8_t* base, size_t baseLen, uint64_t baseStride,
      const uint8_t* res, size_t resLen, uint64_t resStride,
      uint64_t w, uint64_t h,
      int16_t k0, int16_t k1, int16_t k2, int16_t k3, bool pa,
      uint64_t rowStart, uint64_t rowEnd);

    int32_t upscale_u8_residual_s16_pa_rows(
      uint8_t* dst, size_t dstLen, uint64_t dstStride,
      const uint8_t* base, size_t baseLen, uint64_t baseStride,
      const uint8_t* target, size_t targetLen, uint64_t targetStride,
      uint64_t w, uint64_t h,
      int16_t k0, int16_t k1, int16_t k2, int16_t k3,
      uint64_t rowStart, uint64_t rowEnd);

  }
}

#endif
