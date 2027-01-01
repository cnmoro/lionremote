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

#include <math.h>
#include <string.h>

#include <algorithm>

#if defined(WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include <ApplicationServices/ApplicationServices.h>
#else
#include <FL/x.H>
#ifdef HAVE_XRANDR
#include <X11/extensions/Xrandr.h>
#endif
#endif

#include "ScreenRate.h"

int screenRate()
{
  double rate = 0;

#if defined(WIN32)
  DISPLAY_DEVICEW device;

  device.cb = sizeof(device);
  for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &device, 0); i++) {
    DEVMODEW mode;
    memset(&mode, 0, sizeof(mode));
    mode.dmSize = sizeof(mode);
    // 0 and 1 stand for whatever is the default of the hardware
    if ((device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) &&
        EnumDisplaySettingsW(device.DeviceName, ENUM_CURRENT_SETTINGS, &mode) &&
        mode.dmDisplayFrequency > 1)
      rate = std::max(rate, (double)mode.dmDisplayFrequency);
  }
#elif defined(__APPLE__)
  CGDirectDisplayID displays[16];
  uint32_t count = 0;

  CGGetActiveDisplayList(16, displays, &count);
  for (uint32_t i = 0; i < count; i++) {
    CGDisplayModeRef mode = CGDisplayCopyDisplayMode(displays[i]);
    if (!mode)
      continue;
    // This is 0 for some built-in screens
    rate = std::max(rate, CGDisplayModeGetRefreshRate(mode));
    CGDisplayModeRelease(mode);
  }
#elif defined(HAVE_XRANDR)
  int event, error;
  XRRScreenResources* resources;

  if (!fl_display || !XRRQueryExtension(fl_display, &event, &error))
    return 0;
  resources = XRRGetScreenResourcesCurrent(fl_display,
                                           DefaultRootWindow(fl_display));
  if (!resources)
    return 0;
  for (int i = 0; i < resources->ncrtc; i++) {
    XRRCrtcInfo* crtc = XRRGetCrtcInfo(fl_display, resources,
                                       resources->crtcs[i]);
    if (!crtc)
      continue;
    for (int j = 0; j < resources->nmode; j++) {
      const XRRModeInfo& mode = resources->modes[j];
      if (mode.id == crtc->mode && mode.hTotal && mode.vTotal)
        rate = std::max(rate, (double)mode.dotClock /
                              ((double)mode.hTotal * mode.vTotal));
    }
    XRRFreeCrtcInfo(crtc);
  }
  XRRFreeScreenResources(resources);
#endif

  return rate < 1000 ? (int)lround(rate) : 0;
}
