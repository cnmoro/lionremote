/* Copyright (C) 2002-2005 RealVNC Ltd.  All Rights Reserved.
 * Copyright 2009-2019 Pierre Ossman for Cendio AB
 * Copyright 2018 Peter Astrand for Cendio AB
 * 
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * 
 * This software is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * 
 * You should have received a copy of the GNU General Public License
 * along with this software; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307,
 * USA.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <assert.h>

#include <core/LogWriter.h>
#include <core/i18n.h>
#include <core/string.h>
#include <core/time.h>

#include <algorithm>
#include <vector>

#include <rdr/FdInStream.h>
#include <rdr/FdOutStream.h>
#include <rdr/RandomStream.h>

#include <network/TcpSocket.h>

#include <rfb/ComparingUpdateTracker.h>
#include <rfb/DeviceForwarder.h>
#include <rfb/Encoder.h>
#include <rfb/Exception.h>
#include <rfb/FileTransfer.h>
#include <rfb/KeyRemapper.h>
#include <rfb/KeysymStr.h>
#include <rfb/Security.h>
#include <rfb/ServerCore.h>
#include <rfb/SMsgWriter.h>
#include <rfb/VNCServerST.h>
#include <rfb/VNCSConnectionST.h>
#include <rfb/encodings.h>
#ifdef HAVE_VIDEO
#include <rfb/AudioSource.h>
#include <rfb/VideoStream.h>
#include <rdr/MemOutStream.h>
#endif
#include <rfb/screenTypes.h>
#include <rfb/fenceTypes.h>
#include <rfb/ledStates.h>
#define XK_LATIN1
#define XK_MISCELLANY
#define XK_XKB_KEYS
#include <rfb/keysymdef.h>

using namespace rfb;

static core::LogWriter vlog("VNCSConnST");

static Cursor emptyCursor(0, 0, {0, 0}, nullptr);

VNCSConnectionST::VNCSConnectionST(VNCServerST* server_, network::Socket *s,
                                   bool reverse, AccessRights ar)
  : SConnection(s, ar),
    reverseConnection(reverse),
    inProcessMessages(false),
    pendingSyncFence(false), syncFence(false), fenceFlags(0),
    fenceDataLen(0), fenceData(nullptr), congestionTimer(this),
    losslessTimer(this), server(server_),
    updateRenderedCursor(false), removeRenderedCursor(false),
    continuousUpdates(false), encodeManager(this),
#ifdef HAVE_VIDEO
    videoTimer(this),
#endif
#ifdef HAVE_VIDEO_UDP
    videoUdpTimer(this), videoOnUdp(false), videoUdpNeedsKey(false),
    videoEpoch(0), videoMinEpoch(0), videoLast(0),
#endif
    idleTimer(this),
#ifdef HAVE_DEVICES
    deviceSocket(-1), deviceToken(), deviceOffer(), devicesOffered(false),
#endif
    fileTimer(this), fileBytes(0),
    audioOffered(false), audioStarted(false), audioSource(nullptr),
    audioTimer(this),
    pointerEventTime(0), pointerMask(0), pointerCount(0),
    pointerNewest(0), pointerBusy(false), pointerAt(),
    clientHasCursor(false)
{
}


VNCSConnectionST::~VNCSConnectionST()
{
#ifdef HAVE_DEVICES
  // A claim that nobody has picked up
  if (deviceSocket >= 0)
    DeviceChannel::closeSocket(deviceSocket);
#endif

  // If we reach here then VNCServerST is deleting us!
  if (!closeReason.empty())
    vlog.info(_("Closing %s: %s"), getPeerEndpoint(),
              closeReason.c_str());

  enableAudio(false);

  // Release any keys the client still had pressed
  while (!pressedKeys.empty()) {
    uint32_t keysym, keycode;

    keysym = pressedKeys.begin()->second;
    keycode = pressedKeys.begin()->first;
    pressedKeys.erase(pressedKeys.begin());

    vlog.debug("Releasing key 0x%04x / XK_%s (0x%04x) on client disconnect",
               keycode, KeySymName(keysym), keysym);
    server->keyEvent(keysym, keycode, false);
  }

  delete [] fenceData;
}


// SConnection methods

bool VNCSConnectionST::accessCheck(AccessRights ar) const
{
  // Reverse connections are user initiated, so they are implicitly
  // allowed to bypass the query
  if (reverseConnection)
    ar &= ~AccessNoQuery;

  return SConnection::accessCheck(ar);
}

void VNCSConnectionST::close(const char* reason)
{
  // There is no one to write to after this
  enableAudio(false);
  audioOffered = false;

  // Just shutdown the socket and mark our state as closing.  Eventually the
  // calling code will call VNCServerST's removeSocket() method causing us to
  // be deleted.
  SConnection::close(reason);

  // Log the reason for the close
  if (closeReason.empty())
    closeReason = reason;
  else
    vlog.debug("Second close: %s (%s)", getPeerEndpoint(), reason);
}


#ifdef HAVE_DEVICES
// This connection is only an addition to another one. The server looks for
// that when this object is removed, as nobody watches the socket then.
void VNCSConnectionST::deviceConnection(const uint8_t* token)
{
  memcpy(deviceToken, token, sizeof(deviceToken));
  deviceSocket = getSock()->detach();
  close("Connection for devices");
}

int VNCSConnectionST::takeDeviceSocket(uint8_t* token)
{
  int fd = deviceSocket;
  memcpy(token, deviceToken, sizeof(deviceToken));
  deviceSocket = -1;
  return fd;
}

bool VNCSConnectionST::connectDevices(const uint8_t* token, int fd)
{
  uint8_t different = 0;

  if (!devicesOffered || state() != RFBSTATE_NORMAL)
    return false;
  for (size_t i = 0; i < sizeof(deviceOffer.token); i++)
    different |= token[i] ^ deviceOffer.token[i];
  // The settings can change during a session
  if (different || !rfb::Server::devices || !hasEverything())
    return false;

  // Each key may be used for one connection only, or the same numbers would
  // encrypt different things
  devicesOffered = false;
  vlog.info(_("%s forwards devices"), getPeerEndpoint());
  devices.reset();
  devices.reset(new DeviceForwarder(true, std::unique_ptr<DeviceChannel>(
    new DeviceChannel(fd, deviceOffer.serverKey, deviceOffer.clientKey))));
  devices->run();

  // For the next time
  rdr::RandomStream random;
  if (random.hasData(sizeof(deviceOffer))) {
    random.readBytes((uint8_t*)&deviceOffer, sizeof(deviceOffer));
    devicesOffered = true;
    writer()->writeLionDevices(deviceOffer);
  }
  return true;
}
#endif

// Methods called from VNCServerST

bool VNCSConnectionST::init()
{
  try {
    initialiseProtocol();
  } catch (std::exception& e) {
    close(e.what());
    return false;
  }
  return true;
}


void VNCSConnectionST::processSocketReadEvent()
{
  // Are we flushing remaining incoming data?
  if (state() == RFBSTATE_CLOSING) {
    assert(getSock()->isShutdownWrite());

    // Shouldn't really get called if we've already finished reading,
    // but let's be lenient
    if (getSock()->isShutdownRead())
      return;

    // Do a graceful close by waiting for the peer to close their end
    while (true) {
      try {
        getInStream()->skip(getInStream()->avail());
        if (!getInStream()->hasData(1))
          break;
      } catch (std::exception&) {
        // Handle both graceful close and resets
        getSock()->shutdownRead();
        break;
      }
    }

    return;
  }

  try {
    inProcessMessages = true;

    // Get the underlying transport to build large packets if we send
    // multiple small responses.
    getOutStream()->cork(true);

    while (true) {
      if (pendingSyncFence)
        syncFence = true;

      if (!processMsg())
        break;

      if (syncFence) {
        writer()->writeFence(fenceFlags, fenceDataLen, fenceData);
        syncFence = false;
        pendingSyncFence = false;
      }
    }

    // Flush out everything in case we go idle after this.
    getOutStream()->cork(false);

    inProcessMessages = false;

    // If there were anything requiring an update, try to send it here.
    // We wait until now with this to aggregate responses and to give 
    // higher priority to user actions such as keyboard and pointer events.
    writeFramebufferUpdate();
  } catch (rdr::end_of_stream&) {
    close(_("Clean disconnection"));
  } catch (std::exception& e) {
    close(e.what());
  }
}

void VNCSConnectionST::processSocketWriteEvent()
{
  if (state() == RFBSTATE_CLOSING) return;
  try {
    getSock()->outStream().flush();
    // Flushing the socket might release an update that was previously
    // delayed because of congestion.
    if (!getSock()->outStream().hasBufferedData())
      writeFramebufferUpdate();
  } catch (std::exception& e) {
    close(e.what());
  }
}

void VNCSConnectionST::pixelBufferChange()
{
  try {
    if (state() != RFBSTATE_NORMAL)
      return;
    if (client.width() && client.height() &&
        (server->getPixelBuffer()->width() != client.width() ||
         server->getPixelBuffer()->height() != client.height()))
    {
      // We need to clip the next update to the new size, but also add any
      // extra bits if it's bigger.  If we wanted to do this exactly, something
      // like the code below would do it, but at the moment we just update the
      // entire new size.  However, we do need to clip the damagedCursorRegion
      // because that might be added to updates in writeFramebufferUpdate().

      //updates.intersect(server->pb->getRect());
      //
      //if (server->pb->width() > client.width())
      //  updates.add_changed({client.width(), 0, server->pb->width(),
      //                       server->pb->height()});
      //if (server->pb->height() > client.height())
      //  updates.add_changed({0, client.height(), client.width(),
      //                       server->pb->height()});

      damagedCursorRegion.assign_intersect(server->getPixelBuffer()->getRect());

      client.setDimensions(server->getPixelBuffer()->width(),
                           server->getPixelBuffer()->height(),
                           server->getScreenLayout());
      if (state() == RFBSTATE_NORMAL) {
        if (!client.supportsDesktopSize()) {
          close(_("Client does not support resizing the desktop"));
          return;
        }
        writer()->writeDesktopSize(reasonServer);
      }

      // Drop any lossy tracking that is now outside the framebuffer
      encodeManager.pruneLosslessRefresh(server->getPixelBuffer()->getRect());
    }
    // Just update the whole screen at the moment because we're too lazy to
    // work out what's actually changed.
    updates.clear();
    updates.add_changed(server->getPixelBuffer()->getRect());
    writeFramebufferUpdate();
  } catch(std::exception& e) {
    close(e.what());
  }
}

void VNCSConnectionST::writeFramebufferUpdateOrClose()
{
  try {
    writeFramebufferUpdate();
  } catch(std::exception& e) {
    close(e.what());
  }
}

void VNCSConnectionST::screenLayoutChangeOrClose(uint16_t reason)
{
  try {
    screenLayoutChange(reason);
    writeFramebufferUpdate();
  } catch(std::exception& e) {
    close(e.what());
  }
}

void VNCSConnectionST::bellOrClose()
{
  try {
    if (state() == RFBSTATE_NORMAL) writer()->writeBell();
  } catch(std::exception& e) {
    close(e.what());
  }
}

void VNCSConnectionST::setDesktopNameOrClose(const char *name)
{
  try {
    setDesktopName(name);
    writeFramebufferUpdate();
  } catch(std::exception& e) {
    close(e.what());
  }
}

void VNCSConnectionST::setCursorOrClose()
{
  try {
    setCursor();
    writeFramebufferUpdate();
  } catch(std::exception& e) {
    close(e.what());
  }
}

void VNCSConnectionST::setLEDStateOrClose(unsigned int state)
{
  try {
    setLEDState(state);
    writeFramebufferUpdate();
  } catch(std::exception& e) {
    close(e.what());
  }
}

void VNCSConnectionST::requestClipboardOrClose()
{
  try {
    if (state() != RFBSTATE_NORMAL) return;
    requestClipboard();
  } catch(std::exception& e) {
    close(e.what());
  }
}

void VNCSConnectionST::announceClipboardOrClose(bool available)
{
  try {
    if (state() != RFBSTATE_NORMAL) return;
    announceClipboard(available);
  } catch(std::exception& e) {
    close(e.what());
  }
}

void VNCSConnectionST::sendClipboardDataOrClose(const char* data)
{
  try {
    if (state() != RFBSTATE_NORMAL) return;
    sendClipboardData(data);
  } catch(std::exception& e) {
    close(e.what());
  }
}

void VNCSConnectionST::desktopReadyOrClose()
{
  try {
    if (state() != RFBSTATE_CLIENT_READY) return;
    desktopReady();
  } catch(std::exception& e) {
    close(e.what());
  }
}

bool VNCSConnectionST::getComparerState()
{
  // We interpret a low compression level as an indication that the client
  // wants to prioritise CPU usage over bandwidth, and hence disable the
  // comparing update tracker.
  return (client.compressLevel == -1) || (client.compressLevel > 1);
}


// renderedCursorChange() is called whenever the server-side rendered cursor
// changes shape or position.  It ensures that the next update will clean up
// the old rendered cursor and if necessary draw the new rendered cursor.

void VNCSConnectionST::renderedCursorChange()
{
  if (state() != RFBSTATE_NORMAL) return;
  // Are we switching between client-side and server-side cursor?
  if (clientHasCursor == needRenderedCursor())
    setCursorOrClose();
  bool hasRenderedCursor = !damagedCursorRegion.is_empty();
  if (hasRenderedCursor)
    removeRenderedCursor = true;
  if (needRenderedCursor()) {
    updateRenderedCursor = true;
    writeFramebufferUpdateOrClose();
  }
}

// cursorPositionChange() is called whenever the cursor has changed position by
// the server.  If the client supports being informed about these changes then
// it will arrange for the new cursor position to be sent to the client.

void VNCSConnectionST::cursorPositionChange()
{
  setCursorPos();
}

// needRenderedCursor() returns true if this client needs the server-side
// rendered cursor.  This may be because it does not support local cursor or
// because the current cursor position has not been set by this client.
// Unfortunately we can't know for sure when the current cursor position has
// been set by this client.  We guess that this is the case when the current
// cursor position is the same as the last pointer event from this client, or
// if it is a very short time since this client's last pointer event (up to a
// second).  [ Ideally we should do finer-grained timing here and make the time
// configurable, but I don't think it's that important. ]

bool VNCSConnectionST::needRenderedCursor()
{
  if (state() != RFBSTATE_NORMAL)
    return false;

  if (!client.supportsLocalCursor())
    return true;
  if ((server->getCursorPos() != pointerEventPos) &&
      (time(nullptr) - pointerEventTime) > 0)
    return true;

  return false;
}

void VNCSConnectionST::desktopReady()
{
  if (state() != RFBSTATE_CLIENT_READY)
    return;

  // - Set the connection parameters appropriately
  client.setDimensions(server->getPixelBuffer()->width(),
                       server->getPixelBuffer()->height(),
                       server->getScreenLayout());
  client.setName(server->getName());
  client.setLEDState(server->getLEDState());
  
  // - Set the default pixel format
  client.setPF(server->getPixelBuffer()->getPF());
  char buffer[256];
  client.pf().print(buffer, 256);
  vlog.info(_("Server default pixel format: %s"), buffer);

  // - Mark the entire display as "dirty"
  updates.add_changed(server->getPixelBuffer()->getRect());

  SConnection::desktopReady();
}


void VNCSConnectionST::approveConnectionOrClose(bool accept,
                                                const char* reason)
{
  try {
    approveConnection(accept, reason);
  } catch (std::exception& e) {
    close(e.what());
  }
}



// -=- Callbacks from SConnection

void VNCSConnectionST::authSuccess()
{
  if (rfb::Server::idleTimeout)
    idleTimer.start(core::secsToMillis(rfb::Server::idleTimeout));
}

void VNCSConnectionST::queryConnection()
{
  server->queryConnection(this);
}

void VNCSConnectionST::clientReady(bool shared)
{
  if (rfb::Server::idleTimeout)
    idleTimer.start(core::secsToMillis(rfb::Server::idleTimeout));

  if (rfb::Server::alwaysShared || reverseConnection) shared = true;
  if (!accessCheck(AccessNonShared)) shared = true;
  if (rfb::Server::neverShared) shared = false;
  server->clientReady(this, shared);

  if (server->isDesktopReady())
    desktopReady();
}

void VNCSConnectionST::setPixelFormat(const PixelFormat& pf)
{
  SConnection::setPixelFormat(pf);
  char buffer[256];
  pf.print(buffer, 256);
  vlog.info(_("Client pixel format: %s"), buffer);
  setCursor();
  encodeManager.forceRefresh(server->getPixelBuffer()->getRect());
}

void VNCSConnectionST::pointerEvent(const core::Point& pos,
                                    uint16_t buttonMask)
{
  if (rfb::Server::idleTimeout)
    idleTimer.start(core::secsToMillis(rfb::Server::idleTimeout));
  pointerEventTime = time(nullptr);
  pointerCount++;
#ifdef HAVE_VIDEO_UDP
  if (videoUdp) {
    gettimeofday(&pointerAt, nullptr);
    pointerBusy = true;
    if (!videoUdpTimer.isStarted())
      videoUdpTimer.start(5);
  }
#endif
  // Something newer was quicker over UDP
  if (buttonMask == pointerMask && pointerCount < pointerNewest)
    return;
  pointerMask = buttonMask;
  pointerNewest = std::max(pointerNewest, pointerCount);
  if (!accessCheck(AccessPtrEvents)) return;
  pointerEventPos = pos;
  server->pointerEvent(this, pointerEventPos, buttonMask);
}


class VNCSConnectionSTShiftPresser {
public:
  VNCSConnectionSTShiftPresser(VNCServerST* server_)
    : server(server_), pressed(false) {}
  ~VNCSConnectionSTShiftPresser() {
    if (pressed) {
      vlog.debug("Releasing fake Shift_L");
      server->keyEvent(XK_Shift_L, 0x2a, false);
    }
  }
  void press() {
    vlog.debug("Pressing fake Shift_L");
    server->keyEvent(XK_Shift_L, 0x2a, true);
    pressed = true;
  }
  VNCServerST* server;
  bool pressed;
};

// keyEvent() - record in the pressedKeys which keys were pressed.  Allow
// multiple down events (for autorepeat), but only allow a single up event.
void VNCSConnectionST::keyEvent(uint32_t keysym, uint32_t keycode, bool down) {
  uint32_t lookup;

  if (rfb::Server::idleTimeout)
    idleTimer.start(core::secsToMillis(rfb::Server::idleTimeout));
  if (!accessCheck(AccessKeyEvents)) return;
  // FIXME: This check isn't strictly needed, but we get a lot of
  //        confusing debug logging without it
  if (!rfb::Server::acceptKeyEvents) return;

  if (down)
    vlog.debug("Key pressed: 0x%04x / XK_%s (0x%04x)",
               keycode, KeySymName(keysym), keysym);
  else
    vlog.debug("Key released: 0x%04x / XK_%s (0x%04x)",
               keycode, KeySymName(keysym), keysym);

  // Avoid lock keys if we don't know the server state
  if ((server->getLEDState() == ledUnknown) &&
      ((keysym == XK_Caps_Lock) ||
       (keysym == XK_Num_Lock))) {
    vlog.debug("Ignoring lock key (e.g. caps lock)");
    return;
  }

  // Lock key heuristics
  // (only for clients that do not support the LED state extension)
  if (!client.supportsLEDState()) {
    if (down && (server->getLEDState() != ledUnknown)) {
      // CapsLock synchronisation heuristic
      // (this assumes standard interaction between CapsLock the Shift
      // keys and normal characters)
      if (((keysym >= XK_A) && (keysym <= XK_Z)) ||
          ((keysym >= XK_a) && (keysym <= XK_z))) {
        bool uppercase, shift, lock;

        uppercase = (keysym >= XK_A) && (keysym <= XK_Z);
        shift = isShiftPressed();
        lock = server->getLEDState() & ledCapsLock;

        if (lock == (uppercase == shift)) {
          vlog.debug("Inserting fake CapsLock to get in sync with client");
          server->keyEvent(XK_Caps_Lock, 0x3a, true);
          server->keyEvent(XK_Caps_Lock, 0x3a, false);
        }
      }

      // NumLock synchronisation heuristic
      // (this is more cautious because of the differences between Unix,
      // Windows and macOS)
      if (((keysym >= XK_KP_Home) && (keysym <= XK_KP_Delete)) ||
          ((keysym >= XK_KP_0) && (keysym <= XK_KP_9)) ||
          (keysym == XK_KP_Separator) || (keysym == XK_KP_Decimal)) {
        bool number, shift, lock;

        number = ((keysym >= XK_KP_0) && (keysym <= XK_KP_9)) ||
                  (keysym == XK_KP_Separator) || (keysym == XK_KP_Decimal);
        shift = isShiftPressed();
        lock = server->getLEDState() & ledNumLock;

        if (shift) {
          // We don't know the appropriate NumLock state for when Shift
          // is pressed as it could be one of:
          //
          // a) A Unix client where Shift negates NumLock
          //
          // b) A Windows client where Shift only cancels NumLock
          //
          // c) A macOS client where Shift doesn't have any effect
          //
        } else if (lock == (number == shift)) {
          vlog.debug("Inserting fake NumLock to get in sync with client");
          server->keyEvent(XK_Num_Lock, 0x45, true);
          server->keyEvent(XK_Num_Lock, 0x45, false);
        }
      }
    }
  }

  // Turn ISO_Left_Tab into shifted Tab.
  VNCSConnectionSTShiftPresser shiftPresser(server);
  if (keysym == XK_ISO_Left_Tab) {
    if (!isShiftPressed())
      shiftPresser.press();
    keysym = XK_Tab;
  }

  // We need to be able to track keys, so generate a fake index when we
  // aren't given a keycode
  if (keycode == 0)
    lookup = 0x80000000 | keysym;
  else
    lookup = keycode;

  // We force the same keysym for an already down key for the
  // sake of sanity
  if (pressedKeys.find(lookup) != pressedKeys.end())
    keysym = pressedKeys[lookup];

  if (down) {
    pressedKeys[lookup] = keysym;
  } else {
    if (!pressedKeys.erase(lookup))
      return;
  }

  server->keyEvent(keysym, keycode, down);
}

void VNCSConnectionST::framebufferUpdateRequest(const core::Rect& r,
                                                bool incremental)
{
  core::Rect safeRect;

  if (!accessCheck(AccessView)) return;

  SConnection::framebufferUpdateRequest(r, incremental);

  // Check that the client isn't sending crappy requests
  if (!r.enclosed_by({0, 0, client.width(), client.height()})) {
    vlog.error(_("Update request %dx%d at %d,%d exceeds "
                 "framebuffer %dx%d"),
               r.width(), r.height(), r.tl.x, r.tl.y,
               client.width(), client.height());
    safeRect = r.intersect({0, 0, client.width(), client.height()});
  } else {
    safeRect = r;
  }

  // Just update the requested region.
  // Framebuffer update will be sent a bit later, see processMessages().
  core::Region reqRgn(safeRect);
  if (!incremental || !continuousUpdates)
    requested.assign_union(reqRgn);

  if (!incremental) {
    // Non-incremental update - treat as if area requested has changed
    updates.add_changed(reqRgn);

    // And send the screen layout to the client (which, unlike the
    // framebuffer dimensions, the client doesn't get during init)
    if (client.supportsEncoding(pseudoEncodingExtendedDesktopSize))
      writer()->writeDesktopSize(reasonServer);

    // We do not send a DesktopSize since it only contains the
    // framebuffer size (which the client already should know) and
    // because some clients don't handle extra DesktopSize events
    // very well.
  }
}

void VNCSConnectionST::setDesktopSize(int fb_width, int fb_height,
                                      const ScreenSet& layout)
{
  unsigned int result;

  vlog.debug("Got request for framebuffer resize to %dx%d",
             fb_width, fb_height);
  vlog.debug("%s", layout.print().c_str());

  if (!accessCheck(AccessSetDesktopSize)) {
    vlog.debug("Rejecting unauthorized framebuffer resize request");
    result = resultProhibited;
  } else {
    result = server->setDesktopSize(this, fb_width, fb_height, layout);
  }

  writer()->writeDesktopSize(reasonClient, result);
}

void VNCSConnectionST::fence(uint32_t flags, unsigned len, const uint8_t data[])
{
  uint8_t type;

  if (flags & fenceFlagRequest) {
    if (flags & fenceFlagSyncNext) {
      pendingSyncFence = true;

      fenceFlags = flags & (fenceFlagBlockBefore | fenceFlagBlockAfter | fenceFlagSyncNext);
      fenceDataLen = len;
      delete [] fenceData;
      fenceData = nullptr;
      if (len > 0) {
        fenceData = new uint8_t[len];
        memcpy(fenceData, data, len);
      }

      return;
    }

    // We handle everything synchronously so we trivially honor these modes
    flags = flags & (fenceFlagBlockBefore | fenceFlagBlockAfter);

    writer()->writeFence(flags, len, data);
    return;
  }

  if (len < 1) {
    vlog.error(_("Fence response of unexpected size received"));
    return;
  }

  type = data[0];

  switch (type) {
  case 0:
    // Initial dummy fence;
    break;
  case 1:
    // File transfers keep a queue in the network
    congestion.gotPong(fileBytes == 0 || core::msSince(&lastFileData) > 1000);
    break;
  default:
    vlog.error(_("Fence response of unexpected type received"));
  }
}

void VNCSConnectionST::enableContinuousUpdates(bool enable,
                                               int x, int y, int w, int h)
{
  core::Rect rect;

  if (!accessCheck(AccessView))
    return;

  if (!client.supportsFence() || !client.supportsContinuousUpdates())
    throw protocol_error(
      _("Client tried to enable continuous updates when not allowed"));

  continuousUpdates = enable;

  rect.setXYWH(x, y, w, h);
  cuRegion.reset(rect);

  if (enable) {
    requested.clear();
  } else {
    writer()->writeEndOfContinuousUpdates();
  }
}

void VNCSConnectionST::handleClipboardRequest()
{
  server->handleClipboardRequest(this);
}

void VNCSConnectionST::handleClipboardAnnounce(bool available)
{
  server->handleClipboardAnnounce(this, available);
}

void VNCSConnectionST::handleClipboardData(const char* data)
{
  server->handleClipboardData(this, data);
}

// supportsLocalCursor() is called whenever the status of
// client.supportsLocalCursor() has changed.  If the client does now support local
// cursor, we make sure that the old server-side rendered cursor is cleaned up
// and the cursor is sent to the client.

void VNCSConnectionST::supportsLocalCursor()
{
  bool hasRenderedCursor = !damagedCursorRegion.is_empty();
  if (hasRenderedCursor && !needRenderedCursor())
    removeRenderedCursor = true;
  setCursor();
}

void VNCSConnectionST::supportsFence()
{
  uint8_t type = 0;
  writer()->writeFence(fenceFlagRequest, sizeof(type), &type);
}

void VNCSConnectionST::supportsContinuousUpdates()
{
  // We refuse to use continuous updates if we cannot monitor the buffer
  // usage using fences.
  if (!client.supportsFence())
    return;

  writer()->writeEndOfContinuousUpdates();
}

void VNCSConnectionST::supportsLEDState()
{
  if (client.ledState() == ledUnknown)
    return;

  writer()->writeLEDState();
}

// File transfers. Those who may use the desktop could get at the files in
// other ways too, and the others shouldn't.

bool VNCSConnectionST::filesAllowed()
{
  return rfb::Server::fileTransfer && hasEverything();
}

bool VNCSConnectionST::hasEverything()
{
  return rfb::Server::acceptKeyEvents && rfb::Server::acceptPointerEvents &&
         rfb::Server::acceptCutText && rfb::Server::sendCutText &&
         accessCheck(AccessView) && accessCheck(AccessKeyEvents) &&
         accessCheck(AccessPtrEvents) && accessCheck(AccessCutText);
}

void VNCSConnectionST::setEncodings(int nEncodings, const int32_t* encodings)
{
  SConnection::setEncodings(nEncodings, encodings);

  if (!fileServer && client.supportsEncoding(pseudoEncodingLionFiles) &&
      filesAllowed()) {
    fileServer.reset(new FileServer([this](const uint8_t* data,
                                           size_t length) {
      writer()->writeFileMessage(data, length);
      fileBytes += length + 5;
      gettimeofday(&lastFileData, nullptr);
    }));
#ifdef HAVE_VIDEO_UDP
    // A file can take longer, the picture can't
    fileServer->crowded = [this] {
      return videoOnUdp && videoUdp->congested();
    };
#endif
    fileServer->hello();
  }

#ifdef HAVE_DEVICES
  if (!devicesOffered && rfb::Server::devices && hasEverything() &&
      client.supportsEncoding(pseudoEncodingLionDevices)) {
    rdr::RandomStream random;
    if (random.hasData(sizeof(deviceOffer))) {
      random.readBytes((uint8_t*)&deviceOffer, sizeof(deviceOffer));
      devicesOffered = true;
      writer()->writeLionDevices(deviceOffer);
    }
  }
#endif

#ifdef HAVE_VIDEO
  if (!audioOffered && client.supportsEncoding(pseudoEncodingQEMUAudio) &&
      rfb::Server::audio && server->getAudioSource() != nullptr) {
    audioOffered = true;
    writer()->writeQEMUAudio();
  }
#endif
}

void VNCSConnectionST::enableAudio(bool enable)
{
#ifdef HAVE_VIDEO
  if (enable == (audioSource != nullptr))
    return;

  if (!enable) {
    audioTimer.stop();
    audioSource->remove(audioFeed.get());
    audioSource = nullptr;
    return;
  }

  if (!audioOffered || !rfb::Server::audio)
    return;
  if (!audioFeed)
    audioFeed.reset(new AudioFeed);
  audioSource = server->getAudioSource();
  audioSource->add(audioFeed.get());
  audioTimer.start(5);
  vlog.info("Sending the sound of the desktop to %s", getPeerEndpoint());
#else
  (void)enable;
#endif
}

void VNCSConnectionST::setAudioFormat(uint8_t format, uint8_t channels,
                                      uint32_t rate)
{
#ifdef HAVE_VIDEO
  if (!audioFeed)
    audioFeed.reset(new AudioFeed);
  if (!audioFeed->setFormat(format, channels, rate))
    throw protocol_error(_("Unknown audio format"));
#else
  (void)format;
  (void)channels;
  (void)rate;
#endif
}

void VNCSConnectionST::sendAudio()
{
#ifdef HAVE_VIDEO
  std::vector<uint8_t> data;
  bool active;

  bool udp = false;
#ifdef HAVE_VIDEO_UDP
  udp = videoUdp && client.supportsEncoding(pseudoEncodingLionSound) &&
        videoUdp->ready();
#endif

  // It can wait where it is, and will be dropped there if that takes long
  if (!udp && getSock()->outStream().hasBufferedData())
    return;

  active = audioFeed->take(&data);
  if (!data.empty()) {
    if (!audioStarted)
      writer()->writeAudioBegin();
    audioStarted = true;
#ifdef HAVE_VIDEO_UDP
    if (udp)
      videoUdp->sendSound(data.data(), data.size());
    else
#endif
      writer()->writeAudioData(data.data(), data.size());
  }
  if (!active && audioStarted) {
    writer()->writeAudioEnd();
    audioStarted = false;
  }
#endif
}

void VNCSConnectionST::fileMessage(const uint8_t* data, size_t length)
{
  if (!fileServer)
    throw protocol_error(_("File transfers are not allowed"));
  // The settings can change during a session
  if (!filesAllowed())
    return;

  if (rfb::Server::idleTimeout)
    idleTimer.start(core::secsToMillis(rfb::Server::idleTimeout));

  fileServer->message(data, length);
  if (fileServer->busy() && !fileTimer.isStarted())
    fileTimer.start(2);
}

void VNCSConnectionST::handleTimeout(core::Timer* t)
{
  // Nobody is left to write to. This is deleted soon.
  if (state() == RFBSTATE_CLOSING)
    return;

  try {
    if (t == &audioTimer) {
      sendAudio();
      audioTimer.repeat();
    }
    if (t == &fileTimer) {
      fileServer->poll();
      if (fileServer->busy())
        fileTimer.repeat();
    }
    if ((t == &congestionTimer) ||
        (t == &losslessTimer))
      writeFramebufferUpdate();
#ifdef HAVE_VIDEO
    if (t == &videoTimer)
      sendVideoFrame();
#endif
#ifdef HAVE_VIDEO_UDP
    if (t == &videoUdpTimer) {
      checkPointerUdp();
      checkVideoUdp();
      writeFramebufferUpdate();
    }
#endif
  } catch (std::exception& e) {
    close(e.what());
  }

  if (t == &idleTimer)
    close(_("Idle for too long"));
}

bool VNCSConnectionST::isShiftPressed()
{
    std::map<uint32_t, uint32_t>::const_iterator iter;

    for (iter = pressedKeys.begin(); iter != pressedKeys.end(); ++iter) {
      if (iter->second == XK_Shift_L)
        return true;
      if (iter->second == XK_Shift_R)
        return true;
    }

  return false;
}

void VNCSConnectionST::writeRTTPing()
{
  uint8_t type;

  if (!client.supportsFence())
    return;

  congestion.updatePosition(streamPosition());

  // We need to make sure any old update are already processed by the
  // time we get the response back. This allows us to reliably throttle
  // back on client overload, as well as network overload.
  type = 1;
  writer()->writeFence(fenceFlagRequest | fenceFlagBlockBefore,
                       sizeof(type), &type);

  congestion.sentPing();
}

// Files have their own control, and must not keep the screen waiting

unsigned VNCSConnectionST::streamPosition()
{
  return getSock()->outStream().length() - fileBytes;
}

bool VNCSConnectionST::isCongested()
{
  int eta;

  congestionTimer.stop();

  // Stuff still waiting in the send buffer?
  getSock()->outStream().flush();
  congestion.debugTrace("congestion-trace.csv", getSock()->getFd());
  if (getSock()->outStream().hasBufferedData())
    return true;

  if (!client.supportsFence())
    return false;

  congestion.updatePosition(streamPosition());
  if (!congestion.isCongested())
    return false;

  eta = congestion.getUncongestedETA();
  if (eta >= 0)
    congestionTimer.start(eta);

  return true;
}


void VNCSConnectionST::writeFramebufferUpdate()
{
  congestion.updatePosition(streamPosition());

  // We're in the middle of processing a command that's supposed to be
  // synchronised. Allowing an update to slip out right now might violate
  // that synchronisation.
  if (syncFence)
    return;

  // We try to aggregate responses, so don't send out anything whilst we
  // still have incoming messages. processMessages() will give us another
  // chance to run once things are idle.
  if (inProcessMessages)
    return;

  if (state() != RFBSTATE_NORMAL)
    return;
  if (requested.is_empty() && !continuousUpdates)
    return;

  // Check that we actually have some space on the link and retry in a
  // bit if things are congested.
  if (isCongested())
    return;

  // Updates often consists of many small writes, and in continuous
  // mode, we will also have small fence messages around the update. We
  // need to aggregate these in order to not clog up TCP's congestion
  // window.
  getOutStream()->cork(true);

  // First take care of any updates that cannot contain framebuffer data
  // changes.
  writeNoDataUpdate();

  // Then real data (if possible)
  writeDataUpdate();

  getOutStream()->cork(false);

  congestion.updatePosition(streamPosition());
}

void VNCSConnectionST::writeNoDataUpdate()
{
  if (!writer()->needNoDataUpdate())
    return;

  writer()->writeNoDataUpdate();

  // Make sure no data update is sent until next request
  requested.clear();
}

void VNCSConnectionST::writeDataUpdate()
{
  core::Region req;
  UpdateInfo ui;
  bool needNewUpdateInfo;
  const RenderedCursor *cursor;

  // See what the client has requested (if anything)
  if (continuousUpdates)
    req = cuRegion.union_(requested);
  else
    req = requested;

  if (req.is_empty())
    return;

  // Get the lists of updates. Prior to exporting the data to the `ui' object,
  // getUpdateInfo() will normalize the `updates' object such way that its
  // `changed' and `copied' regions would not intersect.
  updates.getUpdateInfo(&ui, req);
  needNewUpdateInfo = false;

  // If the previous position of the rendered cursor overlaps the source of the
  // copy, then when the copy happens the corresponding rectangle in the
  // destination will be wrong, so add it to the changed region.

  if (!ui.copied.is_empty() && !damagedCursorRegion.is_empty()) {
    core::Region bogusCopiedCursor;

    bogusCopiedCursor = damagedCursorRegion;
    bogusCopiedCursor.translate(ui.copy_delta);
    bogusCopiedCursor.assign_intersect(server->getPixelBuffer()->getRect());
    if (!ui.copied.intersect(bogusCopiedCursor).is_empty()) {
      updates.add_changed(bogusCopiedCursor);
      needNewUpdateInfo = true;
    }
  }

  // If we need to remove the old rendered cursor, just add the region to
  // the changed region.

  if (removeRenderedCursor) {
    updates.add_changed(damagedCursorRegion);
    needNewUpdateInfo = true;
    damagedCursorRegion.clear();
    removeRenderedCursor = false;
  }

  // If we need a full cursor update then make sure its entire region
  // is marked as changed.

  if (updateRenderedCursor) {
    updates.add_changed(server->getRenderedCursor()->getEffectiveRect());
    needNewUpdateInfo = true;
    updateRenderedCursor = false;
  }

  // The `updates' object could change, make sure we have valid update info.

  if (needNewUpdateInfo)
    updates.getUpdateInfo(&ui, req);

  // If there are queued updates then we cannot safely send an update
  // without risking a partially updated screen
  if (!server->getPendingRegion().is_empty()) {
    req.clear();
    ui.changed.clear();
    ui.copied.clear();
  }

  // Does the client need a server-side rendered cursor?

  cursor = nullptr;
  if (needRenderedCursor()) {
    core::Rect renderedCursorRect;

    cursor = server->getRenderedCursor();
    renderedCursorRect = cursor->getEffectiveRect();

    // Check that we don't try to copy over the cursor area, and
    // if that happens we need to treat it as changed so that we can
    // re-render it
    if (!ui.copied.intersect(renderedCursorRect).is_empty()) {
      ui.changed.assign_union(ui.copied.intersect(renderedCursorRect));
      ui.copied.assign_subtract(renderedCursorRect);
    }

    // Track where we've rendered the cursor
    damagedCursorRegion.assign_union(ui.changed.intersect(renderedCursorRect));
  }

#ifdef HAVE_VIDEO
  // Only one frame at a time. Everything that changes until it is done
  // goes in the next one, which is what keeps us from building a queue.
  if (videoStream && videoStream->busy())
    return;
#endif
#ifdef HAVE_VIDEO_UDP
  // The same goes for the packets of the last frame
  if (videoOnUdp && videoUdp->full()) {
    videoUdpTimer.start(2);
    return;
  }
#endif

#ifdef HAVE_VIDEO
  // Nothing but another frame may overtake one that is being encoded
  if (videoStream && videoStream->active() && ui.is_empty())
    return;
#endif

  // If we don't have a normal update, then try a lossless refresh
  if (ui.is_empty() && !writer()->needFakeUpdate()) {
    writeLosslessRefresh();
    return;
  }

#ifdef HAVE_VIDEO
  if (!ui.is_empty() && usesVideo() && writeVideoUpdate(ui, cursor)) {
    updates.subtract(req);
    requested.clear();
    return;
  }
#endif

  // We have something to send, so let's get to it

  writeRTTPing();

#ifdef HAVE_VIDEO_UDP
  if (videoUdp) {
    // The source of a copy might be in a frame that is still on its way
    ui.changed.assign_union(ui.copied);
    ui.copied.clear();
    orderBefore(videoLast);
  }
#endif

  encodeManager.writeUpdate(ui, server->getPixelBuffer(), cursor);

#ifdef HAVE_VIDEO
  orderAfter(ui.changed);
#endif

  writeRTTPing();

  // The request might be for just part of the screen, so we cannot
  // just clear the entire update tracker.
  updates.subtract(req);

  requested.clear();
}

int VNCSConnectionST::frameRate()
{
#ifdef HAVE_VIDEO
  // The processor has better things to do than twice as many pictures
  if (videoStream && videoStream->hardware())
    return client.frameRate;
#endif
  return 0;
}

#ifdef HAVE_VIDEO
bool VNCSConnectionST::usesVideo()
{
  unsigned codecs;

  if (!rfb::Server::video)
    return false;

  codecs = 0;
  if (client.supportsEncoding(encodingLionVideo)) {
    for (int i = 0; i < videoCodecMax; i++) {
      if (client.supportsEncoding(pseudoEncodingLionCodec0 + i))
        codecs |= 1u << i;
    }
  } else if (prefersH264()) {
    codecs = 1u << videoCodecH264;
  }
  if (codecs == 0) {
    // The client might have changed its mind
    videoStream.reset();
    return false;
  }
  if (videoStream)
    return !videoStream->failed();

#ifdef HAVE_VIDEO_UDP
  startVideoUdp();
#endif

  videoStream.reset(new VideoStream(codecs,
                                    rfb::Server::videoEncoder.getValueStr(),
                                    std::min(std::max(client.frameRate, 60),
                                             (int)rfb::Server::frameRate)));
  return true;
}

// writeVideoUpdate() starts to encode an update as video. Returns false if
// it is better sent in the classic way.

bool VNCSConnectionST::writeVideoUpdate(const UpdateInfo& ui,
                                        const RenderedCursor* cursor)
{
  const PixelBuffer* pb;
  core::Region changed;
  core::Rect cursorRect;

  pb = server->getPixelBuffer();
  changed = ui.changed.union_(ui.copied);

#ifdef HAVE_VIDEO_UDP
  switchToUdp();
#endif

  // Typing or a blinking caret is a few hundred bytes without any loss,
  // and quicker than a video frame
  if (rfb::Server::videoSmallUpdates && !videoStream->active() &&
      client.supportsEncoding(encodingLionVideo)) {
    int area = 0;
    std::vector<core::Rect> rects;
    changed.get_rects(&rects);
    for (const core::Rect& r : rects)
      area += r.area();
    if (area <= pb->getRect().area() / 50) {
      if (cursor != nullptr)
        changed.assign_union(cursor->getEffectiveRect());
      videoStream->damage(changed);
      return false;
    }
  }

  if (cursor != nullptr)
    cursorRect = cursor->getEffectiveRect();

#ifdef HAVE_VIDEO_UDP
  if (videoOnUdp)
    videoStream->setCongested(videoUdp->congested());
#endif

  videoStream->submit(pb, changed, cursor, cursorRect, videoBandwidth());
  if (videoStream->failed())
    return false;

  videoTimer.start(1);
  return true;
}

bool VNCSConnectionST::switchToUdp()
{
#ifdef HAVE_VIDEO_UDP
  checkVideoUdp();
  if (!videoOnUdp && videoUdp && continuousUpdates && videoUdp->ready()) {
    vlog.info(_("Sending video to %s over UDP"), getPeerEndpoint());
    videoOnUdp = true;
    videoUdpNeedsKey = true;
    videoMinEpoch = videoEpoch;
    videoStream->requestKey();
    return true;
  }
#endif
  return false;
}

double VNCSConnectionST::videoBandwidth()
{
  double bitrate = congestion.getBandwidth() * 8.0 * 0.85;
#ifdef HAVE_VIDEO_UDP
  if (videoOnUdp)
    bitrate = videoUdp->bitrate() * 0.9;
#endif
  return std::min(bitrate, rfb::Server::videoBitrate * 1e6);
}

bool VNCSConnectionST::refineVideo()
{
  const RenderedCursor* cursor = nullptr;
  core::Rect cursorRect;
  double wait;

  // That needs a key frame, which is best sent while nothing moves
  if (!videoStream->active() && switchToUdp())
    videoStream->refineAll();

  if (videoStream->unrefined()) {
    // sendVideoFrame() gets us back here
    if (videoStream->active())
      return false;
    // More changes are about to come, and they are more important
    if (!server->getPendingRegion().is_empty()) {
      losslessTimer.start(5);
      return false;
    }
    wait = videoStream->frameMs() * 1.5 - videoStream->stillMs();
    if (wait >= 1) {
      losslessTimer.start((int)wait);
      return false;
    }
#ifdef HAVE_VIDEO_UDP
    if (videoOnUdp && videoUdp->full()) {
      videoUdpTimer.start(2);
      return false;
    }
#endif
    if (needRenderedCursor()) {
      cursor = server->getRenderedCursor();
      cursorRect = cursor->getEffectiveRect();
    }
    videoStream->refine(server->getPixelBuffer(), cursor, cursorRect,
                        videoBandwidth());
    if (videoStream->failed())
      return true;
    videoTimer.start(1);
    requested.clear();
    return false;
  }

  wait = 1000 - videoStream->stillMs();
  if (wait >= 1) {
    losslessTimer.start((int)wait);
    return false;
  }
  return true;
}

// sendVideoFrame() is called regularly while a frame is being encoded

void VNCSConnectionST::sendVideoFrame()
{
  std::unique_ptr<VideoFrame> frame;
  core::Region region;

  if (state() != RFBSTATE_NORMAL)
    return;

  frame = videoStream->take();
  if (!frame) {
    if (videoStream->active()) {
      videoTimer.repeat(1);
    } else {
      // The encoder broke, so send everything again without it
      updates.add_changed(server->getPixelBuffer()->getRect());
      writeFramebufferUpdate();
    }
    return;
  }

  if (videoStream->active())
    videoTimer.start(1);

  if (frame->width != client.width() || frame->height != client.height()) {
    // Resized in the meantime, and that refreshes everything anyway
    videoStream->requestKey();
    writeFramebufferUpdate();
    return;
  }

  if (client.supportsEncoding(encodingLionVideo)) {
    for (const core::Rect& r : frame->rects)
      region.assign_union(r);
  } else {
    region = server->getPixelBuffer()->getRect();
  }

#ifdef HAVE_VIDEO_UDP
  if (videoOnUdp) {
    sendVideoUdp(*frame, region);
    writeFramebufferUpdate();
    return;
  }
#endif

  getOutStream()->cork(true);
  writeRTTPing();
  orderBefore(frame->number);
  writeVideoRect(*frame);
  orderAfter(region);
  writeRTTPing();
  getOutStream()->cork(false);
  congestion.updatePosition(streamPosition());

  encodeManager.markLossy(region);

  writeFramebufferUpdate();
}

void VNCSConnectionST::orderBefore(uint32_t frame)
{
#ifdef HAVE_VIDEO_UDP
  if (!videoUdp)
    return;
  videoLast = frame;
  writer()->writeLionOrder(videoEpoch, videoLast);
#else
  (void)frame;
#endif
}

void VNCSConnectionST::orderAfter(const core::Region& region)
{
#ifdef HAVE_VIDEO_UDP
  if (!videoUdp)
    return;
  writer()->writeLionOrder(++videoEpoch, videoLast);
  videoClassic.push_back(std::make_pair(videoEpoch, region));
  while (!videoClassic.empty() &&
         videoClassic.front().first <= videoUdp->epoch())
    videoClassic.pop_front();
#else
  (void)region;
#endif
}

#ifdef HAVE_VIDEO_UDP
void VNCSConnectionST::startVideoUdp()
{
  if (videoUdp || !rfb::Server::videoUdp ||
      !client.supportsEncoding(pseudoEncodingLionUdp))
    return;
  try {
    videoUdp.reset(new VideoUdpServer(getSock()->getFd(),
                                      rfb::Server::videoBitrate * 1e6));
  } catch (std::exception& e) {
    vlog.info(_("Video stays on the RFB connection: %s"), e.what());
    return;
  }
  writer()->writeLionUdp(videoUdp->offer());
}

// checkPointerUdp() looks for a position that TCP still holds back

void VNCSConnectionST::checkPointerUdp()
{
  VideoUdpPointer p;

  if (!videoUdp || !pointerBusy)
    return;
  if (core::msSince(&pointerAt) > 1000)
    pointerBusy = false;
  else
    videoUdpTimer.start(5);

  // Not before all buttons are as they were on the client
  if (!videoUdp->takePointer(&p) || p.count <= pointerNewest ||
      p.buttonsAt > pointerCount || p.mask != pointerMask)
    return;
  pointerNewest = p.count;
  gettimeofday(&pointerAt, nullptr);
  pointerBusy = true;
  if (!accessCheck(AccessPtrEvents))
    return;
  pointerEventPos = {p.x, p.y};
  server->pointerEvent(this, pointerEventPos, pointerMask);
}

// checkVideoUdp() looks at what the client has told us

void VNCSConnectionST::checkVideoUdp()
{
  if (!videoOnUdp)
    return;

  videoUnacked.erase(videoUnacked.begin(),
                     videoUnacked.upper_bound(videoUdp->acked()));

  if (!videoUdp->ready()) {
    vlog.info(_("UDP to %s stopped working, going back to TCP"),
              getPeerEndpoint());
    videoOnUdp = false;
    resendVideoUdp();
  } else if (videoUdp->takeLost()) {
    resendVideoUdp();
    videoUdpNeedsKey = true;
  }

  // Keep looking while there is something to wait for
  if (!videoUnacked.empty())
    videoUdpTimer.start(5);
}

void VNCSConnectionST::resendVideoUdp()
{
  for (const std::pair<const uint32_t, core::Region>& f : videoUnacked)
    updates.add_changed(f.second.intersect(
                          server->getPixelBuffer()->getRect()));
  videoUnacked.clear();
  if (videoStream)
    videoStream->requestKey();
}

void VNCSConnectionST::sendVideoUdp(const VideoFrame& frame,
                                    const core::Region& region)
{
  rdr::MemOutStream out;
  uint32_t epoch = videoMinEpoch;

  checkVideoUdp();
  if (!videoOnUdp || (videoUdpNeedsKey && !frame.key)) {
    // It wouldn't be of any use to the client
    updates.add_changed(region);
    videoStream->requestKey();
    return;
  }
  videoUdpNeedsKey = false;

  // A new size went over the other connection
  if (videoLastSize != core::Point(frame.width, frame.height)) {
    videoLastSize = {frame.width, frame.height};
    writer()->writeLionOrder(++videoEpoch, videoLast);
    videoMinEpoch = epoch = videoEpoch;
  }
  for (const std::pair<uint32_t, core::Region>& c : videoClassic) {
    if (!c.second.intersect(region).is_empty())
      epoch = std::max(epoch, c.first);
  }

  out.writeU32(epoch);
  out.writeU16(frame.width);
  out.writeU16(frame.height);
  out.writeU8(frame.codec);
  out.writeU8(frame.key ? videoFlagKey : 0);
  out.writeU16(frame.rects.size());
  out.writeU32(frame.number);
  out.writeU32(frame.data.size());
  for (const core::Rect& r : frame.rects) {
    out.writeU16(r.tl.x);
    out.writeU16(r.tl.y);
    out.writeU16(r.width());
    out.writeU16(r.height());
  }
  out.writeBytes(frame.data.data(), frame.data.size());

  videoUdp->send(frame.number, frame.key,
                 std::vector<uint8_t>((const uint8_t*)out.data(),
                                      (const uint8_t*)out.data() +
                                      out.length()));
  videoLast = frame.number;
  videoUnacked[frame.number] = region;
  encodeManager.markLossy(region);
  videoUdpTimer.start(5);
}
#endif

void VNCSConnectionST::writeVideoRect(const VideoFrame& frame)
{
  core::Rect rect(0, 0, frame.width, frame.height);
  rdr::OutStream* out = getOutStream();

  writer()->writeFramebufferUpdateStart(1);
  if (client.supportsEncoding(encodingLionVideo)) {
    writer()->startRect(rect, encodingLionVideo);
    out->writeU8(frame.codec);
    out->writeU8(frame.key ? videoFlagKey : 0);
    out->writeU16(frame.rects.size());
    out->writeU32(frame.number);
    out->writeU32(frame.data.size());
    for (const core::Rect& r : frame.rects) {
      out->writeU16(r.tl.x);
      out->writeU16(r.tl.y);
      out->writeU16(r.width());
      out->writeU16(r.height());
    }
  } else {
    writer()->startRect(rect, encodingH264);
    out->writeU32(frame.data.size());
    // A key frame comes with a new decoder context
    out->writeU32(frame.key ? 1 : 0);
  }
  out->writeBytes(frame.data.data(), frame.data.size());
  writer()->endRect();
  writer()->writeFramebufferUpdateEnd();
}
#endif

void VNCSConnectionST::writeLosslessRefresh()
{
  core::Region req, pending;
  const RenderedCursor *cursor;

  int nextRefresh, nextUpdate;
  size_t bandwidth, maxUpdateSize;

  if (continuousUpdates)
    req = cuRegion.union_(requested);
  else
    req = requested;

  // If there are queued updates then we could not safely send an
  // update without risking a partially updated screen, however we
  // might still be able to send a lossless refresh
  pending = server->getPendingRegion();
  if (!pending.is_empty()) {
    UpdateInfo ui;

    // Don't touch the updates pending in the server core
    req.assign_subtract(pending);

    // Or any updates pending just for this connection
    updates.getUpdateInfo(&ui, req);
    req.assign_subtract(ui.changed);
    req.assign_subtract(ui.copied);
  }

  // Any lossy area we can refresh?
  if (!encodeManager.needsLosslessRefresh(req))
    return;

#ifdef HAVE_VIDEO
  // A screen that gets sharp piece by piece catches the eye more than one
  // that isn't perfect, so video gets sharper as a whole
  bool video = videoStream && client.supportsEncoding(encodingLionVideo) &&
               usesVideo();
  if (video && !refineVideo())
    return;
#endif

  // Right away? Or later?
  nextRefresh = encodeManager.getNextLosslessRefresh(req);
  if (nextRefresh > 0) {
    losslessTimer.start(nextRefresh);
    return;
  }

  // Prepare the cursor in case it overlaps with a region getting
  // refreshed
  cursor = nullptr;
  if (needRenderedCursor())
    cursor = server->getRenderedCursor();

  // FIXME: If continuous updates aren't used then the client might
  //        be slower than frameRate in its requests and we could
  //        afford a larger update size
  nextUpdate = server->msToNextUpdate();

  // Don't bother if we're about to send a real update, but come back in
  // case that one turns out to be empty
  if (nextUpdate == 0) {
    losslessTimer.start(2);
    return;
  }

  // FIXME: Bandwidth estimation without congestion control
  bandwidth = congestion.getBandwidth();

  // FIXME: Hard coded value for maximum CPU throughput
  if (bandwidth > 5000000)
    bandwidth = 5000000;

  maxUpdateSize = bandwidth * nextUpdate / 1000;

#ifdef HAVE_VIDEO
  // What is left after that is how video stores colours. It is replaced in
  // one go, or not at all where that would take long.
  if (video) {
    size_t area = 0;
    std::vector<core::Rect> rects;
    req.get_rects(&rects);
    for (const core::Rect& r : rects)
      area += r.area();
    if (area * 0.6 > videoBandwidth() / 8 * 0.25)
      return;
    maxUpdateSize = area * 4;
  }
#endif

  writeRTTPing();

#ifdef HAVE_VIDEO_UDP
  if (videoUdp)
    orderBefore(videoLast);
#endif

  encodeManager.writeLosslessRefresh(req, server->getPixelBuffer(),
                                     cursor, maxUpdateSize);

#ifdef HAVE_VIDEO
  orderAfter(encodeManager.getLastRefresh());
#endif

  // Nothing else might happen that gets us to send the rest
  if (encodeManager.needsLosslessRefresh(req))
    losslessTimer.start(nextUpdate);

  writeRTTPing();

  requested.clear();
}


void VNCSConnectionST::screenLayoutChange(uint16_t reason)
{
  if (state() != RFBSTATE_NORMAL)
    return;

  client.setDimensions(client.width(), client.height(),
                       server->getScreenLayout());

  writer()->writeDesktopSize(reason);
}


// setCursor() is called whenever the cursor has changed shape or pixel format.
// If the client supports local cursor then it will arrange for the cursor to
// be sent to the client.

void VNCSConnectionST::setCursor()
{
  if (state() != RFBSTATE_NORMAL)
    return;

  // We need to blank out the client's cursor or there will be two
  if (needRenderedCursor()) {
    client.setCursor(emptyCursor);
    clientHasCursor = false;
  } else {
    client.setCursor(*server->getCursor());
    clientHasCursor = true;
  }

  if (client.supportsLocalCursor())
    writer()->writeCursor();
}

// setCursorPos() is called whenever the cursor has changed position by the
// server.  If the client supports being informed about these changes then it
// will arrange for the new cursor position to be sent to the client.

void VNCSConnectionST::setCursorPos()
{
  if (state() != RFBSTATE_NORMAL)
    return;

  if (client.supportsCursorPosition()) {
    client.setCursorPos(server->getCursorPos());
    writer()->writeCursorPos();
  }
}

void VNCSConnectionST::setDesktopName(const char *name)
{
  client.setName(name);

  if (state() != RFBSTATE_NORMAL)
    return;

  if (client.supportsEncoding(pseudoEncodingDesktopName))
    writer()->writeSetDesktopName();
}

void VNCSConnectionST::setLEDState(unsigned int ledstate)
{
  if (state() != RFBSTATE_NORMAL)
    return;

  client.setLEDState(ledstate);

  if (client.supportsLEDState())
    writer()->writeLEDState();
}
