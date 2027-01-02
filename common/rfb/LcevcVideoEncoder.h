/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef __RFB_LCEVCVIDEOENCODER_H__
#define __RFB_LCEVCVIDEOENCODER_H__

#include <rfb/VideoEncoder.h>

namespace rfb {

  // Experimental codec: a half-resolution H.264 base layer followed by the
  // Blood LCEVC enhancement stream. The access unit is a small container that
  // holds both streams, see LcevcCommon.h.
  std::unique_ptr<VideoEncoder> createLcevcVideoEncoder(int width, int height,
                                                        int fps,
                                                        bool parallelPlanes = false);

}

#endif
