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

#import <AppKit/AppKit.h>
#import <IOKit/pwr_mgt/IOPMLib.h>

#include <signal.h>
#include <unistd.h>

#include <stdexcept>

#include <core/LogWriter.h>
#include <core/string.h>

#include <rfb/ServerCore.h>
#include <rfb/VNCServer.h>

#include "MacDesktop.h"

static core::LogWriter vlog("MacDesktop");

core::BoolParameter MacDesktop::retina
("Retina",
 "Send every pixel of a Retina display, instead of one for each point",
 false);
core::IntParameter MacDesktop::displayNumber
("DisplayNumber",
 "Which display to share, 0 is the main one",
 0, 0, 31);

MacDesktop::MacDesktop(int wakeFd_)
  : wakeFd(wakeFd_), server(nullptr), display(kCGNullDirectDisplay),
    bounds(CGRectZero), width(0), height(0), cursorTimer(this),
    slowTimer(this), clipboardCount(0),
    awake(kIOPMNullAssertionID)
{
}

MacDesktop::~MacDesktop()
{
}

void MacDesktop::init(rfb::VNCServer* vs)
{
  server = vs;
}

void MacDesktop::open()
{
  static const rfb::PixelFormat bgrx(32, 24, false, true,
                                     255, 255, 255, 16, 8, 0);
  CGDirectDisplayID displays[32];
  uint32_t count = 0;
  int fd = wakeFd;

  capture.reset();

  CGGetActiveDisplayList(32, displays, &count);
  if (count == 0)
    throw std::runtime_error("There is no active display");
  // The main display is always the first one
  display = displays[std::min((uint32_t)(int)displayNumber, count - 1)];
  bounds = CGDisplayBounds(display);

  width = bounds.size.width;
  height = bounds.size.height;
  if (retina) {
    CGDisplayModeRef mode = CGDisplayCopyDisplayMode(display);
    if (mode) {
      width = CGDisplayModeGetPixelWidth(mode);
      height = CGDisplayModeGetPixelHeight(mode);
      CGDisplayModeRelease(mode);
    }
  }

  capture.reset(new ScreenCapture(display, width, height,
                                  rfb::Server::frameRate, [fd]() {
    char c = 0;
    // A full pipe is fine, that wakes up the main loop as well
    (void)!write(fd, &c, 1);
  }, rfb::Server::audio ?
    ScreenCapture::Sound([this](const int16_t* samples, size_t frames) {
      sound.put(samples, frames);
    }) : ScreenCapture::Sound()));

  std::unique_ptr<rfb::ManagedPixelBuffer> old = std::move(pb);
  pb.reset(new rfb::ManagedPixelBuffer(bgrx, width, height));
  server->setPixelBuffer(pb.get());
  vlog.info("Sharing display %u, %dx%d", display, width, height);
}

void MacDesktop::start()
{
  IOPMAssertionID activity = kIOPMNullAssertionID;

  // There is only something to see while the screen is on
  IOPMAssertionDeclareUserActivity(CFSTR("LionRemote session"),
                                   kIOPMUserActiveRemote, &activity);
  if (awake == kIOPMNullAssertionID)
    IOPMAssertionCreateWithName(kIOPMAssertionTypePreventUserIdleDisplaySleep,
                                kIOPMAssertionLevelOn,
                                CFSTR("LionRemote session"), &awake);

  open();
  input.reset(new MacInput);
  cursorPixels.clear();
  @autoreleasepool {
    clipboardCount = NSPasteboard.generalPasteboard.changeCount;
  }
  cursorTimer.start(30);
  slowTimer.start(500);
}

void MacDesktop::stop()
{
  if (awake != kIOPMNullAssertionID)
    IOPMAssertionRelease(awake);
  awake = kIOPMNullAssertionID;

  cursorTimer.stop();
  slowTimer.stop();
  input.reset();
  capture.reset();
  server->setPixelBuffer(nullptr);
  pb.reset();
}

void MacDesktop::queryConnection(rfb::SConnection* conn)
{
  server->approveConnection(conn, true);
}

void MacDesktop::terminate()
{
  kill(getpid(), SIGTERM);
}

void MacDesktop::processEvents()
{
  core::Region changed;
  uint8_t* dst;
  int stride;

  if (!capture || !pb)
    return;

  if (capture->failed()) {
    try {
      open();
    } catch (std::exception& e) {
      vlog.error("%s", e.what());
      server->closeClients(e.what());
    }
    return;
  }

  dst = pb->getBufferRW(pb->getRect(), &stride);
  changed = capture->take(dst, (size_t)stride * 4);
  pb->commitBufferRW(pb->getRect());
  if (!changed.is_empty())
    server->add_changed(changed);
}

void MacDesktop::pointerEvent(const core::Point& pos, uint16_t buttonMask)
{
  if (input)
    input->pointer(bounds.origin.x + pos.x * bounds.size.width / width,
                   bounds.origin.y + pos.y * bounds.size.height / height,
                   buttonMask);
}

void MacDesktop::keyEvent(uint32_t keysym, uint32_t keycode, bool down)
{
  if (input)
    input->key(keysym, keycode, down);
}

void MacDesktop::updateCursor()
{
  @autoreleasepool {
    CGEventRef event = CGEventCreate(nullptr);
    CGPoint at = CGEventGetLocation(event);
    CFRelease(event);

    double sx = width / bounds.size.width, sy = height / bounds.size.height;
    if (CGRectContainsPoint(bounds, at))
      server->setCursorPos({(int)((at.x - bounds.origin.x) * sx),
                            (int)((at.y - bounds.origin.y) * sy)}, false);

    NSCursor* cursor = [NSCursor currentSystemCursor];
    if (cursor == nil)
      return;
    NSSize size = cursor.image.size;
    int w = (int)(size.width * sx), h = (int)(size.height * sy);
    if (w <= 0 || h <= 0 || w > 256 || h > 256)
      return;

    std::vector<uint8_t> rgba((size_t)w * h * 4);
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef context = CGBitmapContextCreate(
      rgba.data(), w, h, 8, w * 4, space,
      (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    CGColorSpaceRelease(space);
    if (!context)
      return;
    NSRect rect = NSMakeRect(0, 0, w, h);
    CGImageRef image = [cursor.image CGImageForProposedRect:&rect
                                                    context:nil
                                                      hints:nil];
    if (image)
      CGContextDrawImage(context, CGRectMake(0, 0, w, h), image);
    CGContextRelease(context);

    if (rgba == cursorPixels)
      return;
    cursorPixels = rgba;

    // RFB wants colours that aren't multiplied with alpha
    for (size_t i = 0; i < rgba.size(); i += 4) {
      int a = rgba[i + 3];
      if (a == 0 || a == 255)
        continue;
      for (int c = 0; c < 3; c++)
        rgba[i + c] = std::min(255, rgba[i + c] * 255 / a);
    }
    server->setCursor(w, h, {(int)(cursor.hotSpot.x * sx),
                             (int)(cursor.hotSpot.y * sy)}, rgba.data());
  }
}

void MacDesktop::handleTimeout(core::Timer* t)
{
  if (t == &cursorTimer) {
    updateCursor();
    cursorTimer.repeat();
  } else if (t == &slowTimer) {
    @autoreleasepool {
      long count = NSPasteboard.generalPasteboard.changeCount;
      if (count != clipboardCount) {
        NSString* text = [NSPasteboard.generalPasteboard
                           stringForType:NSPasteboardTypeString];
        clipboardCount = count;
        server->announceClipboard(text != nil);
      }
    }

    CGRect now = CGDisplayBounds(display);
    if (!CGRectEqualToRect(now, bounds)) {
      try {
        open();
      } catch (std::exception& e) {
        vlog.error("%s", e.what());
        server->closeClients(e.what());
        return;
      }
    }
    slowTimer.repeat();
  }
}

void MacDesktop::handleClipboardRequest()
{
  @autoreleasepool {
    NSString* text = [NSPasteboard.generalPasteboard
                       stringForType:NSPasteboardTypeString];
    if (text == nil)
      return;
    server->sendClipboardData(core::convertLF(text.UTF8String).c_str());
  }
}

void MacDesktop::handleClipboardAnnounce(bool available)
{
  if (available)
    server->requestClipboard();
}

void MacDesktop::handleClipboardData(const char* data)
{
  @autoreleasepool {
    NSPasteboard* board = NSPasteboard.generalPasteboard;
    [board clearContents];
    [board setString:[NSString stringWithUTF8String:data]
             forType:NSPasteboardTypeString];
    // That was us, no need to tell the clients about it
    clipboardCount = board.changeCount;
  }
}
