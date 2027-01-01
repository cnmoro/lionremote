/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#import <Foundation/Foundation.h>

#include <Carbon/Carbon.h>
#include <IOKit/hidsystem/IOLLEvent.h>

#include <math.h>

#include <core/LogWriter.h>

#define XK_LATIN1
#define XK_MISCELLANY
#include <rfb/keysymdef.h>

#include "MacInput.h"

extern "C" const unsigned short code_map_osx_to_qnum[256];

static core::LogWriter vlog("MacInput");

// For clients that only send symbols
static const struct { uint32_t keysym; CGKeyCode code; } special[] = {
  { XK_Return, kVK_Return }, { XK_KP_Enter, kVK_ANSI_KeypadEnter },
  { XK_Tab, kVK_Tab }, { XK_BackSpace, kVK_Delete },
  { XK_Escape, kVK_Escape }, { XK_Delete, kVK_ForwardDelete },
  { XK_Home, kVK_Home }, { XK_End, kVK_End },
  { XK_Page_Up, kVK_PageUp }, { XK_Page_Down, kVK_PageDown },
  { XK_Left, kVK_LeftArrow }, { XK_Right, kVK_RightArrow },
  { XK_Up, kVK_UpArrow }, { XK_Down, kVK_DownArrow },
  { XK_Insert, kVK_Help },
  { XK_F1, kVK_F1 }, { XK_F2, kVK_F2 }, { XK_F3, kVK_F3 },
  { XK_F4, kVK_F4 }, { XK_F5, kVK_F5 }, { XK_F6, kVK_F6 },
  { XK_F7, kVK_F7 }, { XK_F8, kVK_F8 }, { XK_F9, kVK_F9 },
  { XK_F10, kVK_F10 }, { XK_F11, kVK_F11 }, { XK_F12, kVK_F12 },
  { XK_Shift_L, kVK_Shift }, { XK_Shift_R, kVK_RightShift },
  { XK_Control_L, kVK_Control }, { XK_Control_R, kVK_RightControl },
  { XK_Alt_L, kVK_Option }, { XK_Alt_R, kVK_RightOption },
  { XK_Super_L, kVK_Command }, { XK_Super_R, kVK_RightCommand },
  { XK_Meta_L, kVK_Command }, { XK_Meta_R, kVK_RightCommand },
  { XK_space, kVK_Space },
};

static CGEventFlags flagFor(CGKeyCode code)
{
  switch (code) {
  case kVK_Shift:        return kCGEventFlagMaskShift | NX_DEVICELSHIFTKEYMASK;
  case kVK_RightShift:   return kCGEventFlagMaskShift | NX_DEVICERSHIFTKEYMASK;
  case kVK_Control:      return kCGEventFlagMaskControl | NX_DEVICELCTLKEYMASK;
  case kVK_RightControl: return kCGEventFlagMaskControl | NX_DEVICERCTLKEYMASK;
  case kVK_Option:       return kCGEventFlagMaskAlternate | NX_DEVICELALTKEYMASK;
  case kVK_RightOption:  return kCGEventFlagMaskAlternate | NX_DEVICERALTKEYMASK;
  case kVK_Command:      return kCGEventFlagMaskCommand | NX_DEVICELCMDKEYMASK;
  case kVK_RightCommand: return kCGEventFlagMaskCommand | NX_DEVICERCMDKEYMASK;
  }
  return 0;
}

MacInput::MacInput()
  : source(CGEventSourceCreate(kCGEventSourceStateHIDSystemState)),
    position(CGPointZero), lastButtons(0), flags(0), clicks(0),
    clickTime(0), clickPosition(CGPointZero),
    clickButton(kCGMouseButtonLeft)
{
  // Don't block the local keyboard and mouse after each event
  CGEventSourceSetLocalEventsSuppressionInterval(source, 0);

  for (int i = 0; i < 128; i++) {
    if (code_map_osx_to_qnum[i] != 0)
      codes[code_map_osx_to_qnum[i]] = i;
  }
}

MacInput::~MacInput()
{
  releaseKeys();
  CFRelease(source);
}

void MacInput::post(CGEventRef event)
{
  if (!event)
    return;
  CGEventSetFlags(event, flags);
  CGEventPost(kCGHIDEventTap, event);
  CFRelease(event);
}

void MacInput::button(CGMouseButton b, bool down)
{
  CGEventType type;
  CGEventRef event;

  if (b == kCGMouseButtonLeft)
    type = down ? kCGEventLeftMouseDown : kCGEventLeftMouseUp;
  else if (b == kCGMouseButtonRight)
    type = down ? kCGEventRightMouseDown : kCGEventRightMouseUp;
  else
    type = down ? kCGEventOtherMouseDown : kCGEventOtherMouseUp;

  if (down) {
    double now = CFAbsoluteTimeGetCurrent();
    // macOS leaves it to us to recognise double clicks
    if (b == clickButton && now - clickTime < 0.5 &&
        fabs(position.x - clickPosition.x) < 5 &&
        fabs(position.y - clickPosition.y) < 5)
      clicks++;
    else
      clicks = 1;
    clickTime = now;
    clickPosition = position;
    clickButton = b;
  }

  event = CGEventCreateMouseEvent(source, type, position, b);
  if (event)
    CGEventSetIntegerValueField(event, kCGMouseEventClickState, clicks);
  post(event);
}

void MacInput::pointer(double x, double y, uint16_t buttons)
{
  uint16_t down = buttons & ~lastButtons, up = lastButtons & ~buttons;
  // RFB order: left, middle, right, 4 for the wheel, back, forward
  static const int map[9] = { 0, 2, 1, -1, -1, -1, -1, 3, 4 };

  if (x != position.x || y != position.y) {
    CGEventType type = kCGEventMouseMoved;
    CGMouseButton b = kCGMouseButtonLeft;

    position = CGPointMake(x, y);
    if (lastButtons & 1) {
      type = kCGEventLeftMouseDragged;
    } else if (lastButtons & 4) {
      type = kCGEventRightMouseDragged;
      b = kCGMouseButtonRight;
    } else if (lastButtons & (2 | 128 | 256)) {
      type = kCGEventOtherMouseDragged;
      b = kCGMouseButtonCenter;
    }
    post(CGEventCreateMouseEvent(source, type, position, b));
  }

  for (int i = 0; i < 9; i++) {
    if (map[i] < 0)
      continue;
    if (down & (1 << i))
      button((CGMouseButton)map[i], true);
    if (up & (1 << i))
      button((CGMouseButton)map[i], false);
  }

  if (down & 0x78) {
    int vertical = (down & 8 ? 1 : 0) - (down & 16 ? 1 : 0);
    int horizontal = (down & 32 ? 1 : 0) - (down & 64 ? 1 : 0);
    post(CGEventCreateScrollWheelEvent(source, kCGScrollEventUnitLine, 2,
                                       vertical * 3, horizontal * 3));
  }

  lastButtons = buttons;
}

void MacInput::key(uint32_t keysym, uint32_t keycode, bool down)
{
  CGEventRef event;
  CGKeyCode code;
  CGEventFlags flag;
  bool known = false;

  code = 0;
  if (codes.count(keycode)) {
    code = codes[keycode];
    known = true;
  } else {
    for (const auto& s : special) {
      if (s.keysym == keysym) {
        code = s.code;
        known = true;
      }
    }
  }

  if (!known) {
    // No such key on a Mac, but it can still be typed as text
    UniChar c;
    if (!down)
      return;
    if (keysym >= 0x20 && keysym <= 0xff) {
      c = keysym;
    } else if (keysym >= 0x01000100 && keysym <= 0x0100ffff) {
      c = keysym & 0xffff;
    } else {
      vlog.debug("No key for symbol 0x%x", keysym);
      return;
    }
    for (bool d : { true, false }) {
      event = CGEventCreateKeyboardEvent(source, 0, d);
      if (event) {
        CGEventKeyboardSetUnicodeString(event, 1, &c);
        CGEventPost(kCGHIDEventTap, event);
        CFRelease(event);
      }
    }
    return;
  }

  flag = flagFor(code);
  if (down)
    flags |= flag;
  else
    flags &= ~flag;
  // The other key of a pair might still be down
  for (const auto& p : pressed) {
    if (p.second && p.first != code)
      flags |= flagFor(p.first);
  }

  event = CGEventCreateKeyboardEvent(source, code, down);
  if (event && pressed[code] && down)
    CGEventSetIntegerValueField(event, kCGKeyboardEventAutorepeat, 1);
  pressed[code] = down;
  post(event);
}

void MacInput::releaseKeys()
{
  std::map<CGKeyCode, bool> keys = pressed;

  for (const auto& p : keys) {
    if (p.second) {
      flags &= ~flagFor(p.first);
      post(CGEventCreateKeyboardEvent(source, p.first, false));
    }
  }
  pressed.clear();
  flags = 0;
  if (lastButtons)
    pointer(position.x, position.y, 0);
}
