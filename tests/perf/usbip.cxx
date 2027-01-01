/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Replaces the USB functions of the devices tool with those that go through
// USB/IP, so that what Windows uses can be tested on Linux. Needs root, and
//
//   modprobe -a usbip-host vhci-hcd; usbipd -D; usbip bind -b <bus id>
//
// with the bus id and the vendor:product in USBIP_DEVICE=<bus id>,<vvvv:pppp>.

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <stdexcept>

#include <core/string.h>

#include <rfb/UsbIp.h>

using namespace rfb;

static bool device(char* busId, unsigned* vendor, unsigned* product)
{
  const char* text = getenv("USBIP_DEVICE");
  return text && sscanf(text, "%31[^,],%x:%x", busId, vendor, product) == 3;
}

bool usb::canSend(std::string*) { return true; }
bool usb::canReceive(std::string*) { return true; }

std::vector<usb::Info> usb::list()
{
  std::vector<Info> infos;
  char busId[32];
  unsigned vendor, product;

  signal(SIGPIPE, SIG_IGN);
  if (device(busId, &vendor, &product)) {
    Info info = Info();
    info.id = busId;
    info.name = busId;
    info.vendor = vendor;
    info.product = product;
    infos.push_back(info);
  }
  return infos;
}

std::unique_ptr<usb::Source> usb::open(const std::string& id)
{
  return usbIpOpen(3240, id, []() { fprintf(stderr, "given back\n"); });
}

int usb::plug(uint8_t speed, const std::vector<uint8_t>& deviceDescriptor,
              const std::vector<std::vector<uint8_t>>& configurations,
              const std::string&)
{
  return usbIpOffer(speed, deviceDescriptor, configurations,
    [](int port, const std::string& busId) {
      std::string command = core::format(
        "usbip --tcp-port %d attach -r 127.0.0.1 -b %s &", port,
        busId.c_str());
      if (system(command.c_str()) != 0)
        throw std::runtime_error("usbip");
    },
    []() { return std::string(); });
}

void usb::unplug(int) {}
