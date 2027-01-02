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

#include <string.h>

#include <memory>
#include <stdexcept>
#include <vector>

#include <gtest/gtest.h>

#include <core/Rect.h>

#include <rfb/CConnection.h>
#include <rfb/LcevcCommon.h>
#include <rfb/LcevcVideoEncoder.h>
#include <rfb/LionVideoDecoder.h>
#include <rfb/PixelBuffer.h>
#include <rfb/ServerParams.h>
#include <rfb/VideoProtocol.h>

namespace {

  static void putU16(std::vector<uint8_t>* out, int v)
  {
    out->push_back((uint8_t)((v >> 8) & 255));
    out->push_back((uint8_t)(v & 255));
  }

  static void putU32(std::vector<uint8_t>* out, uint32_t v)
  {
    for (int i = 3; i >= 0; i--)
      out->push_back((uint8_t)((v >> (8 * i)) & 255));
  }

  class RecordingBuffer : public rfb::ManagedPixelBuffer {
  public:
    RecordingBuffer(int width, int height)
      : ManagedPixelBuffer(rfb::PixelFormat(32, 24, false, true,
                                            255, 255, 255, 16, 8, 0),
                           width, height),
        acceptYuv(true), yuvCalls(0), cpuCommits(0), readyCalls(0), lastCount(0)
    {
    }

    bool presentVideoYuv(const uint8_t* y, int yStride,
                         const uint8_t* u, int uStride,
                         const uint8_t* v, int vStride,
                         int width, int height,
                         const core::Rect* rects, int count) override
    {
      yuvCalls++;
      lastWidth = width;
      lastHeight = height;
      lastCount = count;
      lastRects.assign(rects, rects + count);
      lastY = y;
      lastYStride = yStride;
      lastU = u;
      lastV = v;
      if (!acceptYuv)
        return false;
      if (!y || !u || !v || yStride < width || uStride < width / 2 ||
          vStride < width / 2)
        return false;
      return true;
    }

    void commitBufferRW(const core::Rect& r) override
    {
      cpuCommits++;
      lastCpuRect = r;
    }

    bool supportsPresentVideoYuv() const override
    {
      return acceptYuv;
    }

    void videoFrameReady() override
    {
      readyCalls++;
    }

    bool acceptYuv;
    int yuvCalls;
    int cpuCommits;
    int readyCalls;
    int lastCount;
    int lastWidth, lastHeight;
    std::vector<core::Rect> lastRects;
    core::Rect lastCpuRect;
    const uint8_t* lastY;
    const uint8_t* lastU;
    const uint8_t* lastV;
    int lastYStride;
  };

  static core::Rect rect(int x, int y, int w, int h)
  {
    return core::Rect(x, y, x + w, y + h);
  }

  struct Pattern {
    bool screen;
    std::vector<core::Rect> rects;
  };

  static std::vector<uint8_t> wrapAccessUnit(const std::vector<uint8_t>& au,
                                             bool key, uint32_t number,
                                             const std::vector<core::Rect>& rects)
  {
    std::vector<uint8_t> out;
    out.push_back(rfb::videoCodecLCEVC);
    out.push_back(key ? rfb::videoFlagKey : 0);
    putU16(&out, (int)rects.size());
    putU32(&out, number);
    putU32(&out, (uint32_t)au.size());
    for (const core::Rect& r : rects) {
      putU16(&out, r.tl.x);
      putU16(&out, r.tl.y);
      putU16(&out, r.width());
      putU16(&out, r.height());
    }
    out.insert(out.end(), au.begin(), au.end());
    return out;
  }

  static void fillFrame(int w, int h, int number, bool screen,
                        std::vector<uint8_t>* y,
                        std::vector<uint8_t>* u,
                        std::vector<uint8_t>* v)
  {
    y->resize((size_t)w * h);
    u->resize((size_t)(w / 2) * (h / 2));
    v->resize((size_t)(w / 2) * (h / 2));
    if (screen) {
      uint8_t val = (uint8_t)(80 + (number % 5) * 20);
      memset(y->data(), val, y->size());
      memset(u->data(), 128, u->size());
      memset(v->data(), 128, v->size());
      return;
    }
    for (int row = 0; row < h; row++) {
      for (int x = 0; x < w; x++) {
        (*y)[(size_t)row * w + x] =
          (uint8_t)(x * 3 + row * 5 + number * 17 +
                    (((x / 16) ^ (row / 16)) * 37));
      }
    }
    for (int row = 0; row < h / 2; row++) {
      for (int x = 0; x < w / 2; x++) {
        (*u)[(size_t)row * (w / 2) + x] =
          (uint8_t)(90 + ((x + number * 2) % 37));
        (*v)[(size_t)row * (w / 2) + x] =
          (uint8_t)(160 - ((row + number) % 29));
      }
    }
  }

  static void runContinuousStream(int width, int height)
  {
    std::unique_ptr<rfb::VideoEncoder> encoder =
      rfb::createLcevcVideoEncoder((width + 1) & ~1, (height + 1) & ~1, 25);
    ASSERT_TRUE(encoder != nullptr);

    rfb::LionVideoDecoder decoder;
    rfb::ServerParams server;
    server.setDimensions(width, height);

    RecordingBuffer pb(width, height);
    const rfb::PixelFormat pf = pb.getPF();
    server.setPF(pf);

    const std::vector<Pattern> patterns = {
      { true,  { rect(0, 0, width, height) } },
      { true,  { rect(20, 10, 140, 90) } },
      { false, { rect(0, 0, width, height) } },
      { false, { rect(33, 21, 157, 111) } },
      { false, { rect(10, 10, 80, 60),
                 rect(120, 80, 100, 70) } },
      { true,  { rect(33, 21, 157, 111) } },
      { true,  { rect(0, 0, width, height) } },
      { false, { rect(20, 10, 140, 90) } },
    };

    std::vector<uint8_t> y, u, v;
    for (size_t i = 0; i < patterns.size(); i++) {
      fillFrame(width, height, (int)i, patterns[i].screen, &y, &u, &v);

      rfb::VideoPicture picture;
      memset(&picture, 0, sizeof(picture));
      picture.width = width;
      picture.height = height;
      picture.planar = true;
      picture.planes[0] = y.data();
      picture.planes[1] = u.data();
      picture.planes[2] = v.data();
      picture.strides[0] = width;
      picture.strides[1] = width / 2;
      picture.strides[2] = width / 2;

      rfb::VideoSettings settings;
      settings.quality = 19.6;
      settings.bitrate = 20e6;
      settings.buffer = 2e6;

      std::vector<uint8_t> au;
      bool key = false;
      ASSERT_TRUE(encoder->encode(picture, settings, i == 0, &au, &key))
        << "frame " << i;

      std::vector<uint8_t> buffer =
        wrapAccessUnit(au, key, (uint32_t)(i + 1), patterns[i].rects);

      int yuvBefore = pb.yuvCalls;
      int cpuBefore = pb.cpuCommits;
      ASSERT_NO_THROW(decoder.decodeRect(rect(0, 0, width, height),
                                         buffer.data(), buffer.size(),
                                         server, &pb))
        << "frame " << i;

      EXPECT_EQ(pb.yuvCalls, yuvBefore + 1) << "frame " << i;
      EXPECT_EQ(pb.cpuCommits, cpuBefore) << "frame " << i;
      EXPECT_EQ(pb.lastWidth, (width + 63) & ~63);
      EXPECT_EQ(pb.lastHeight, (height + 7) & ~7);
      ASSERT_EQ(pb.lastCount, (int)patterns[i].rects.size());
      for (size_t r = 0; r < patterns[i].rects.size(); r++)
        EXPECT_EQ(pb.lastRects[r], patterns[i].rects[r]);
    }

    // A device without the GPU path refuses the I420 picture. The decoder
    // must still draw it through the framebuffer, including a partial rect.
    pb.acceptYuv = false;
    int cpuBefore = pb.cpuCommits;
    fillFrame(width, height, 42, false, &y, &u, &v);
    rfb::VideoPicture picture;
    memset(&picture, 0, sizeof(picture));
    picture.width = width;
    picture.height = height;
    picture.planar = true;
    picture.planes[0] = y.data();
    picture.planes[1] = u.data();
    picture.planes[2] = v.data();
    picture.strides[0] = width;
    picture.strides[1] = width / 2;
    picture.strides[2] = width / 2;
    rfb::VideoSettings settings;
    settings.quality = 19.6;
    settings.bitrate = 20e6;
    settings.buffer = 2e6;
    std::vector<uint8_t> au;
    bool key = false;
    ASSERT_TRUE(encoder->encode(picture, settings, false, &au, &key));
    const core::Rect partial = rect(20, 10, 160, 100);
    std::vector<uint8_t> buffer =
      wrapAccessUnit(au, key, (uint32_t)(patterns.size() + 1), { partial });
    int yuvBefore = pb.yuvCalls;
    ASSERT_NO_THROW(decoder.decodeRect(rect(0, 0, width, height),
                                       buffer.data(), buffer.size(),
                                       server, &pb));
    EXPECT_EQ(pb.yuvCalls, yuvBefore + 1);
    EXPECT_GT(pb.cpuCommits, cpuBefore);
    EXPECT_FALSE(pb.lastCpuRect.is_empty());
    EXPECT_EQ(pb.readyCalls, 1);
  }

  TEST(LcevcVideo, ContinuousPartialRectsAndCpuFallback)
  {
    runContinuousStream(300, 190);
  }

  TEST(LcevcVideo, DirectTargetPartialRectsAndCpuFallback)
  {
    runContinuousStream(320, 192);
  }

  class TestConnection : public rfb::CConnection {
  public:
    bool asyncVideo(int codec) const { return asynchronousVideo(codec); }
    void setVideo(int codec) { setVideoCodec(codec); }

  protected:
    void initDone() override {}
    void getUserPasswd(std::string*, std::string*) override {}
    bool verifyCertificate(unsigned, const uint8_t*, size_t) override
    {
      return false;
    }
    bool verifyHostKey(const uint8_t*, size_t, const char*) override
    {
      return false;
    }
    void bell() override {}
  };

  static void runParallelComparison(int width, int height)
  {
    std::unique_ptr<rfb::VideoEncoder> serial =
      rfb::createLcevcVideoEncoder(width, height, 25, false);
    std::unique_ptr<rfb::VideoEncoder> parallel =
      rfb::createLcevcVideoEncoder(width, height, 25, true);
    ASSERT_TRUE(serial != nullptr);
    ASSERT_TRUE(parallel != nullptr);

    rfb::LionVideoDecoder serialDecoder;
    rfb::LionVideoDecoder parallelDecoder;
    rfb::ServerParams server;
    server.setDimensions(width, height);
    rfb::PixelFormat pf(32, 24, false, true, 255, 255, 255, 16, 8, 0);
    rfb::ManagedPixelBuffer serialPb(pf, width, height);
    rfb::ManagedPixelBuffer parallelPb(pf, width, height);
    server.setPF(pf);

    std::vector<uint8_t> y, u, v;
    for (int i = 0; i < 6; i++) {
      fillFrame(width, height, i, false, &y, &u, &v);
      rfb::VideoPicture picture;
      memset(&picture, 0, sizeof(picture));
      picture.width = width;
      picture.height = height;
      picture.planar = true;
      picture.planes[0] = y.data();
      picture.planes[1] = u.data();
      picture.planes[2] = v.data();
      picture.strides[0] = width;
      picture.strides[1] = width / 2;
      picture.strides[2] = width / 2;
      rfb::VideoSettings settings;
      settings.quality = 19.6;
      settings.bitrate = 20e6;
      settings.buffer = 2e6;

      std::vector<uint8_t> serialAu, parallelAu;
      bool serialKey = false, parallelKey = false;
      ASSERT_TRUE(serial->encode(picture, settings, i == 0,
                                 &serialAu, &serialKey));
      ASSERT_TRUE(parallel->encode(picture, settings, i == 0,
                                   &parallelAu, &parallelKey));
      ASSERT_EQ(serialKey, parallelKey);

      const uint8_t *base, *enh;
      size_t baseLen, enhLen;
      ASSERT_TRUE(rfb::lcevcParseAccessUnit(serialAu.data(), serialAu.size(),
                                            &base, &baseLen, &enh, &enhLen));
      ASSERT_GE(enhLen, 8u);
      EXPECT_EQ(enh[4] & rfb::lcevcFlagParallelPlanes, 0u) << "frame " << i;
      ASSERT_TRUE(rfb::lcevcParseAccessUnit(parallelAu.data(), parallelAu.size(),
                                            &base, &baseLen, &enh, &enhLen));
      ASSERT_GE(enhLen, rfb::lcevcParallelHeaderSize);
      EXPECT_NE(enh[4] & rfb::lcevcFlagParallelPlanes, 0u) << "frame " << i;

      const core::Rect full = rect(0, 0, width, height);
      std::vector<uint8_t> serialRect =
        wrapAccessUnit(serialAu, serialKey, (uint32_t)(i + 1), { full });
      std::vector<uint8_t> parallelRect =
        wrapAccessUnit(parallelAu, parallelKey, (uint32_t)(i + 1), { full });
      ASSERT_NO_THROW(serialDecoder.decodeRect(full, serialRect.data(),
                                               serialRect.size(), server,
                                               &serialPb));
      ASSERT_NO_THROW(parallelDecoder.decodeRect(full, parallelRect.data(),
                                                 parallelRect.size(), server,
                                                 &parallelPb));

      int stride1, stride2;
      const uint8_t* p1 = serialPb.getBuffer(full, &stride1);
      const uint8_t* p2 = parallelPb.getBuffer(full, &stride2);
      ASSERT_NE(p1, nullptr);
      ASSERT_NE(p2, nullptr);
      EXPECT_EQ(stride1, stride2);
      for (int row = 0; row < height; row++) {
        ASSERT_EQ(memcmp(p1 + (size_t)row * stride1 * 4,
                         p2 + (size_t)row * stride2 * 4,
                         (size_t)width * 4), 0)
          << "frame " << i << " row " << row;
      }
    }
  }

  TEST(LcevcVideo, ParallelPlaneStreamMatchesInterleaved)
  {
    runParallelComparison(320, 192);
  }

  TEST(LcevcVideo, StandardH264IsNeverPresentedAsynchronously)
  {
    TestConnection conn;
    RecordingBuffer* fb = new RecordingBuffer(64, 64);
    conn.server.setDimensions(64, 64);
    conn.setFramebuffer(fb);

    // A GPU-YUV-capable framebuffer must not make standard H.264 skip the
    // decode flush on the connection thread.
    fb->acceptYuv = true;
    conn.setVideo(rfb::videoCodecH264);
    EXPECT_FALSE(conn.asyncVideo(rfb::videoCodecH264));
    conn.setVideo(rfb::videoCodecHEVC);
    EXPECT_FALSE(conn.asyncVideo(rfb::videoCodecHEVC));
    conn.setVideo(-1);
    EXPECT_FALSE(conn.asyncVideo(rfb::videoCodecH264));

    // Only explicit LCEVC on the GPU path may stay off that thread.
    conn.setVideo(rfb::videoCodecLCEVC);
    EXPECT_TRUE(conn.asyncVideo(rfb::videoCodecLCEVC));
    fb->acceptYuv = false;
    EXPECT_FALSE(conn.asyncVideo(rfb::videoCodecLCEVC));
  }
}
