/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef __RFB_VIDEOTOOLBOXENCODER_H__
#define __RFB_VIDEOTOOLBOXENCODER_H__

#include <rfb/VideoEncoder.h>

namespace rfb {

  // createVideoToolboxEncoder() returns nullptr if this Mac has no
  // hardware encoder for the codec
  std::unique_ptr<VideoEncoder> createVideoToolboxEncoder(VideoCodec codec,
                                                          int width,
                                                          int height,
                                                          int fps);

}

#endif
