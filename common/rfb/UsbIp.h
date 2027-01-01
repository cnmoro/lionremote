/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// USB/IP with other programs on this computer, for systems where those have
// the drivers. Nothing of this goes over the network: between the computers
// there is only the DeviceChannel.

#ifndef __RFB_USBIP_H__
#define __RFB_USBIP_H__

#include <functional>
#include <memory>
#include <string>

#include <rfb/Usb.h>

namespace rfb {

  // A device of a USB/IP server on this computer. Throws if it doesn't work.
  // closed() is called when the server has it back.
  std::unique_ptr<usb::Source> usbIpOpen(int port, const std::string& busId,
                                         std::function<void()> closed);

  // Offers a device to a USB/IP client on this computer, and waits until that
  // has taken it. attach() has to start the client, and is given what that
  // needs to know. failed() is asked now and then if there is a reason to stop
  // waiting. Returns the connection, where the URBs come from.
  int usbIpOffer(uint8_t speed, const std::vector<uint8_t>& deviceDescriptor,
                 const std::vector<std::vector<uint8_t>>& configurations,
                 std::function<void(int port, const std::string& busId)> attach,
                 std::function<std::string()> failed);

}

#endif
