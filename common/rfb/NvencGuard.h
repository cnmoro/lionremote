/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Keeps one NVENC session open until the last one is closed. NVIDIA's driver
// can crash when the oldest session is destroyed while others still exist.

#ifndef __RFB_NVENCGUARD_H__
#define __RFB_NVENCGUARD_H__

struct AVCodecContext;
struct AVCodec;
struct AVDictionary;

namespace rfb {

  int nvencOpen(AVCodecContext* ctx, const AVCodec* codec,
                AVDictionary** options);
  void nvencClose(AVCodecContext** ctx);

}

#endif
