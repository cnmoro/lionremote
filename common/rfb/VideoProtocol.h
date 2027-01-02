/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// The LionVideo encoding: the whole framebuffer as one video stream.
//
// A LionVideo rect covers the full framebuffer. Its payload is:
//
//   u8  codec        VideoCodec
//   u8  flags        videoFlagKey
//   u16 rects        number of changed rectangles that follow the header
//   u32 frame        frame number, one more than the previous frame
//   u32 length       bytes of video after the rectangles
//   rects * (u16 x, u16 y, u16 width, u16 height)
//   length * u8      one access unit: Annex B (H.264, HEVC), OBUs (AV1), or
//                    for videoCodecLCEVC the two-part container from
//                    LcevcCommon.h (base H.264 + enhancement)
//
// The video always shows the whole desktop, but the client only copies the
// listed rectangles to the screen. Everything else keeps the exact pixels it
// already has from lossless updates.

#ifndef __RFB_VIDEOPROTOCOL_H__
#define __RFB_VIDEOPROTOCOL_H__

#include <stdint.h>

namespace rfb {

  enum VideoCodec {
    videoCodecH264 = 0,
    videoCodecHEVC = 1,
    videoCodecAV1 = 2,
    // Experimental: half-resolution H.264 base plus the Blood LCEVC
    // enhancement stream. Only used when the viewer asks for it.
    videoCodecLCEVC = 3,
    videoCodecMax = 4,
  };

  const uint8_t videoFlagKey = 0x01;

  // More rectangles than this are merged into their bounding box
  const int videoMaxRects = 64;
  const uint32_t videoMaxFrameBytes = 32 * 1024 * 1024;

  inline const char* videoCodecName(int codec) {
    switch (codec) {
    case videoCodecH264: return "H.264";
    case videoCodecHEVC: return "HEVC";
    case videoCodecAV1:  return "AV1";
    case videoCodecLCEVC: return "H.264 + LCEVC (Experimental)";
    }
    return "unknown";
  }

}

#endif
