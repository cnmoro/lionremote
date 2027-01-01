/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// The video decoder in Android phones

#ifndef __RFB_MEDIACODECDECODER_H__
#define __RFB_MEDIACODECDECODER_H__

#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>

struct AMediaCodec;
struct ANativeWindow;

namespace rfb {

  class MediaCodecDecoder {
  public:
    struct Picture {
      int width, height;
      const uint8_t* y;
      const uint8_t* u;
      // null if u has both, as in NV12
      const uint8_t* v;
      size_t yStride, uvStride;
    };

    MediaCodecDecoder();
    ~MediaCodecDecoder();

    // setHardware() says which decoder to use for a codec. Only Java can
    // find out. Without it there is none.
    static void setHardware(int codec, const char* name);
    static bool available(int codec);
    // giveUp() is for decoders that turned out not to work
    static void giveUp(int codec);
    // start() makes a decoder that begins with this key frame, and puts its
    // pictures in a window if there is one. Returns null if it can't.
    static AMediaCodec* start(int codec, int width, int height,
                              const uint8_t* data, size_t len,
                              ANativeWindow* window);

    // open() needs a key frame, and decode() has to be called with it next
    bool open(int codec, int width, int height,
              const uint8_t* data, size_t len);
    void close();
    bool isOpen() const { return mc != nullptr; }
    int width() const { return codedWidth; }
    int height() const { return codedHeight; }

    // decode() returns false if the decoder doesn't work. A picture that
    // takes too long is skipped, the next one will replace it.
    bool decode(const uint8_t* data, size_t len);
    const Picture& picture() const { return current; }

  private:
    bool output(int64_t timeoutUs, bool* got);
    bool readFormat();

    AMediaCodec* mc;
    int codec, codedWidth, codedHeight;
    // Where the planes are in a buffer
    struct Plane { size_t offset, stride, step; };
    Plane planes[3];
    bool haveFormat;
    int cropLeft, cropTop, cropRight, cropBottom;
    long held;
    unsigned inputs, late;
    Picture current;
    // For decoders with the chroma the other way around
    std::vector<uint8_t> swapped;
  };

}

#endif
