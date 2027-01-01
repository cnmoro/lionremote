/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef __MACDESKTOP_H__
#define __MACDESKTOP_H__

#include <memory>
#include <string>
#include <vector>

#include <core/Configuration.h>
#include <core/Timer.h>

#include <rfb/PixelBuffer.h>
#include <rfb/AudioSource.h>
#include <rfb/SDesktop.h>

#include "MacInput.h"
#include "ScreenCapture.h"

// Comes along with the picture, so there is nothing to start
class MacSound : public rfb::AudioSource {
public:
  void put(const int16_t* samples, size_t frames)
    { captured(samples, frames); }
protected:
  void start() override {}
  void stop() override {}
};

class MacDesktop : public rfb::SDesktop, public core::Timer::Callback {
public:
  // wakeFd gets a byte whenever processEvents() should be called
  MacDesktop(int wakeFd);
  ~MacDesktop();

  void processEvents();

  void init(rfb::VNCServer* vs) override;
  void start() override;
  void stop() override;
  void queryConnection(rfb::SConnection* conn) override;
  void terminate() override;
  void keyEvent(uint32_t keysym, uint32_t keycode, bool down) override;
  void pointerEvent(const core::Point& pos, uint16_t buttonMask) override;
  void handleClipboardRequest() override;
  void handleClipboardAnnounce(bool available) override;
  void handleClipboardData(const char* data) override;
  rfb::AudioSource* audioSource() override { return &sound; }

  void handleTimeout(core::Timer* t) override;

  static core::BoolParameter retina;
  static core::IntParameter displayNumber;

private:
  void open();
  void updateCursor();

  int wakeFd;
  rfb::VNCServer* server;
  CGDirectDisplayID display;
  CGRect bounds;
  int width, height;

  std::unique_ptr<rfb::ManagedPixelBuffer> pb;
  MacSound sound;
  std::unique_ptr<ScreenCapture> capture;
  std::unique_ptr<MacInput> input;

  core::Timer cursorTimer, slowTimer;
  std::vector<uint8_t> cursorPixels;
  long clipboardCount;
  uint32_t awake;                 // keeps the screen on
};

#endif
