/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// SDisplayCore implementation that gets its pixels and the list of changes
// straight from the GPU (DXGI Desktop Duplication, Windows 8 and later).

#ifndef __RFB_SDISPLAY_CORE_DXGI_H__
#define __RFB_SDISPLAY_CORE_DXGI_H__

#include <memory>
#include <mutex>
#include <vector>

#include <core/Region.h>

#include <rfb_win32/SDisplay.h>

namespace rfb {
  namespace win32 {

    class SDisplayCoreDXGI : public SDisplayCore, public FrameSource {
    public:
      SDisplayCoreDXGI(SDisplay* display, UpdateTracker* ut,
                       const core::Rect& screenRect);
      ~SDisplayCoreDXGI();

      // - SDisplayCore
      void setScreenRect(const core::Rect& screenRect_) override;
      void flushUpdates() override;
      const char* methodName() const override { return "DXGI"; }

      // - FrameSource
      bool grab(const core::Rect& screen, uint8_t* dst,
                int stride) override;

    private:
      class Output;

      void open(const core::Rect& rect);
      void close();

      SDisplay* display;
      UpdateTracker* updateTracker;
      core::Rect screenRect;
      std::vector<std::unique_ptr<Output>> outputs;
    };

  };
};

#endif
