/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Helpers shared by the experimental H.264 + LCEVC encoder and decoder.
//
// One LCEVC access unit carries two independent byte streams:
//
//   u8  magic[4]      "LCE1"
//   u32 base_length   bytes of Annex B H.264 base layer
//   u32 enh_length    bytes of Blood LCEVC enhancement (LFE1 header included)
//   base_length * u8  base access unit
//   enh_length * u8   enhancement access unit

#ifndef __RFB_LCEVCCOMMON_H__
#define __RFB_LCEVCCOMMON_H__

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/motion_vector.h>
}

namespace rfb {

  static const size_t lcevcHeaderSize = 12;
  // Natural enhancement frames can carry three independently range-coded
  // planes. The bit marks that layout in the LFE1 header.
  static const uint8_t lcevcFlagParallelPlanes = 0x08;
  static const size_t lcevcPlaneCount = 3;
  static const size_t lcevcParallelHeaderSize = 28;

  inline bool lcevcIsMagic(const uint8_t* data)
  {
    return data[0] == 'L' && data[1] == 'C' && data[2] == 'E' &&
           data[3] == '1';
  }

  inline uint32_t lcevcGetU32(const uint8_t* data)
  {
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
  }

  inline void lcevcPutU32(uint8_t* data, uint32_t value)
  {
    data[0] = (uint8_t)value;
    data[1] = (uint8_t)(value >> 8);
    data[2] = (uint8_t)(value >> 16);
    data[3] = (uint8_t)(value >> 24);
  }

  inline bool lcevcParseAccessUnit(const uint8_t* data, size_t len,
                                   const uint8_t** base, size_t* baseLen,
                                   const uint8_t** enh, size_t* enhLen)
  {
    uint32_t bl, el;

    if (len < lcevcHeaderSize || !lcevcIsMagic(data))
      return false;
    bl = lcevcGetU32(data + 4);
    el = lcevcGetU32(data + 8);
    if ((size_t)bl > len - lcevcHeaderSize ||
        (size_t)el > len - lcevcHeaderSize - bl)
      return false;
    *base = data + lcevcHeaderSize;
    *baseLen = bl;
    *enh = data + lcevcHeaderSize + bl;
    *enhLen = el;
    return true;
  }

  inline void lcevcBuildAccessUnit(const uint8_t* base, size_t baseLen,
                                   const uint8_t* enh, size_t enhLen,
                                   std::vector<uint8_t>* out)
  {
    out->resize(lcevcHeaderSize + baseLen + enhLen);
    (*out)[0] = 'L';
    (*out)[1] = 'C';
    (*out)[2] = 'E';
    (*out)[3] = '1';
    lcevcPutU32(out->data() + 4, (uint32_t)baseLen);
    lcevcPutU32(out->data() + 8, (uint32_t)enhLen);
    if (baseLen)
      memcpy(out->data() + lcevcHeaderSize, base, baseLen);
    if (enhLen)
      memcpy(out->data() + lcevcHeaderSize + baseLen, enh, enhLen);
  }

  // Turns the decoder's exported H.264 motion vectors into the same 8x8 pixel
  // grid on both sides of the connection. This has to stay identical in the
  // server encoder and the client decoder.
  inline void lcevcExtractMvs(const AVFrame* frame, uint8_t* grid,
                              int gw, int gh)
  {
    memset(grid, 0, (size_t)gw * gh * 4);
    if (gw <= 0 || gh <= 0)
      return;

    const AVFrameSideData* sd =
      av_frame_get_side_data(frame, AV_FRAME_DATA_MOTION_VECTORS);
    if (!sd)
      return;

    int nmv = sd->size / (int)sizeof(AVMotionVector);
    const AVMotionVector* mv = (const AVMotionVector*)sd->data;
    std::vector<uint16_t> bestdist((size_t)gw * gh, 0xFFFF);

    for (int k = 0; k < nmv; k++) {
      int hw, hh, gx0, gx1, gy0, gy1;

      if (mv[k].source >= 0)
        continue;
      hw = mv[k].w / 2;
      if (hw < 4) hw = 4;
      hh = mv[k].h / 2;
      if (hh < 4) hh = 4;
      gx0 = (mv[k].dst_x - hw) / 8 - 1;
      gx1 = (mv[k].dst_x + hw) / 8 + 1;
      gy0 = (mv[k].dst_y - hh) / 8 - 1;
      gy1 = (mv[k].dst_y + hh) / 8 + 1;
      if (gx0 < 0) gx0 = 0;
      if (gy0 < 0) gy0 = 0;
      if (gx1 >= gw) gx1 = gw - 1;
      if (gy1 >= gh) gy1 = gh - 1;
      for (int gy = gy0; gy <= gy1; gy++) {
        for (int gx = gx0; gx <= gx1; gx++) {
          int cx = gx * 8 + 4, cy = gy * 8 + 4;
          int dx = cx - mv[k].dst_x, dy = cy - mv[k].dst_y;
          if (dx < -hw || dx > hw || dy < -hh || dy > hh)
            continue;
          int d = dx * dx + dy * dy;
          int idx = gy * gw + gx;
          if (d < bestdist[idx]) {
            bestdist[idx] = (uint16_t)d;
            int16_t mx = (int16_t)mv[k].motion_x;
            int16_t my = (int16_t)mv[k].motion_y;
            grid[idx * 4] = (uint8_t)(mx & 255);
            grid[idx * 4 + 1] = (uint8_t)((mx >> 8) & 255);
            grid[idx * 4 + 2] = (uint8_t)(my & 255);
            grid[idx * 4 + 3] = (uint8_t)((my >> 8) & 255);
          }
        }
      }
    }
  }

}

#endif
