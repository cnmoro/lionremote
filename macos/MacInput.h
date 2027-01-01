/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Turns RFB input into events for macOS.

#ifndef __MACINPUT_H__
#define __MACINPUT_H__

#include <stdint.h>

#include <CoreGraphics/CoreGraphics.h>

#include <map>

class MacInput {
public:
  MacInput();
  ~MacInput();

  // The position is in the global coordinates of macOS
  void pointer(double x, double y, uint16_t buttons);
  void key(uint32_t keysym, uint32_t keycode, bool down);
  void releaseKeys();

private:
  void post(CGEventRef event);
  void button(CGMouseButton button, bool down);

  CGEventSourceRef source;
  CGPoint position;
  uint16_t lastButtons;
  CGEventFlags flags;

  int clicks;
  double clickTime;
  CGPoint clickPosition;
  CGMouseButton clickButton;

  std::map<uint32_t, CGKeyCode> codes;    // RFB key code to macOS
  std::map<CGKeyCode, bool> pressed;
};

#endif
