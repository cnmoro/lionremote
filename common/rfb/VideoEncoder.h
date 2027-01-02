/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// A low latency video encoder: one picture in, one access unit out.

#ifndef __RFB_VIDEOENCODER_H__
#define __RFB_VIDEOENCODER_H__

#include <stdint.h>

#include <memory>
#include <string>
#include <vector>

#include <rfb/VideoProtocol.h>

namespace rfb {

  // The picture every encoder reads from. Either NV12 (planes[1] holds
  // interleaved UV and planes[2] is unused) or I420.
  struct VideoPicture {
    int width, height;    // always even
    bool planar;
    uint8_t* planes[3];
    int strides[3];
  };

  struct VideoSettings {
    double quality;       // H.264 style constant quality, lower is better
    double bitrate;       // upper limit, bits per second
    double buffer;        // bits one frame may use on top of its share
  };

  class VideoEncoder {
  public:
    virtual ~VideoEncoder() {}

    virtual VideoCodec codec() const = 0;
    virtual const char* name() const = 0;
    virtual bool hardware() const = 0;
    virtual bool planar() const = 0;

    // encode() compresses the picture at once. Returns false when the
    // encoder is broken and has to be replaced. *key tells if the result
    // can be decoded on its own, which may be true without asking.
    virtual bool encode(const VideoPicture& picture,
                        const VideoSettings& settings, bool forceKey,
                        std::vector<uint8_t>* out, bool* key) = 0;

    // create() tries every encoder on this machine for the codecs in
    // the bit mask (1 << VideoCodec), hardware first, and returns the
    // first one that works. wanted is a name such as "libx264" or "auto".
    static std::unique_ptr<VideoEncoder> create(unsigned codecs,
                                                const std::string& wanted,
                                                int width, int height,
                                                int fps,
                                                bool lcevcPlanes = false);
  };

}

#endif
