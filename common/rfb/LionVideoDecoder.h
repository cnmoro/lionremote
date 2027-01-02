/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef __RFB_LIONVIDEODECODER_H__
#define __RFB_LIONVIDEODECODER_H__

#include <stdint.h>

#include <vector>

#include <rfb/Decoder.h>
#ifdef __ANDROID__
#include <rfb/MediaCodecDecoder.h>
#endif
#include <rfb/Stripes.h>
#include <rfb/VideoProtocol.h>

struct AVBufferRef;
struct AVCodecContext;
struct AVFrame;
struct AVPacket;

namespace rfb {

  struct LcevcDecoderState;

  // VideoDecoder turns access units into pictures and copies the changed
  // parts to a framebuffer. It doesn't care how the data got here.
  class VideoDecoder {
  public:
    VideoDecoder();
    ~VideoDecoder();

    static bool supported(int codec);
    // fast() tells if a codec can be decoded without holding up the
    // stream, which for anything but H.264 means in hardware
    static bool fast(int codec);

    // decode() returns false when the data can't be decoded, and the
    // stream needs a new key frame.
    bool decode(int codec, bool key, const uint8_t* data, size_t len);
    // draw() copies a part of the last picture
    void draw(const core::Rect& r, ModifiablePixelBuffer* pb);
    // presentYuv() gives a whole I420 picture to a pixel buffer that can
    // show it directly. Returns false when the caller has to use draw().
    bool presentYuv(ModifiablePixelBuffer* pb,
                    const std::vector<core::Rect>& rects);

  private:
    bool open(int codec);
    void close();
    bool decodeLcevc(bool key, const uint8_t* data, size_t len);
#ifdef __ANDROID__
  public:
    static bool pictureSize(int codec, const uint8_t* data, size_t len,
                            int* width, int* height);
  private:
    // hardware() returns false if this has to be decoded in software
    bool hardware(int codec, bool key, const uint8_t* data, size_t len,
                  bool* ok);

    MediaCodecDecoder media;
#endif

    int codec;
    AVCodecContext* ctx;
    AVBufferRef* device;
    AVPacket* packet;
    AVFrame* frame;
    AVFrame* incoming;
    AVFrame* software;
    const AVFrame* picture;
    LcevcDecoderState* lcevc;
    std::vector<uint8_t> line;
    Stripes stripes;
  };

  class LionVideoDecoder : public Decoder {
  public:
    LionVideoDecoder();
    virtual ~LionVideoDecoder();

    bool readRect(const core::Rect& r, rdr::InStream* is,
                  const ServerParams& server, rdr::OutStream* os) override;
    void getAffectedRegion(const core::Rect& rect, const uint8_t* buffer,
                           size_t buflen, const ServerParams& server,
                           core::Region* region) override;
    void decodeRect(const core::Rect& r, const uint8_t* buffer,
                    size_t buflen, const ServerParams& server,
                    ModifiablePixelBuffer* pb) override;

  private:
    VideoDecoder decoder;
    unsigned frames;
    double decodeMs, drawMs;
  };

}

#endif
