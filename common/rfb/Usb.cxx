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

#include <mutex>

#include <rfb/Usb.h>

using namespace rfb;

std::vector<usb::Endpoint> usb::parseConfiguration(
  const std::vector<uint8_t>& data)
{
  std::vector<Endpoint> endpoints;
  uint8_t configuration = data.size() > 5 ? data[5] : 0;
  Endpoint current = Endpoint();
  bool inInterface = false;

  for (size_t at = 0; at + 2 <= data.size(); ) {
    size_t length = data[at];
    if (length < 2 || at + length > data.size())
      break;
    if (data[at + 1] == 4 && length >= 9) {
      current.configuration = configuration;
      current.number = data[at + 2];
      current.alternate = data[at + 3];
      current.interfaceClass = data[at + 5];
      current.interfaceSubClass = data[at + 6];
      current.interfaceProtocol = data[at + 7];
      inInterface = true;
    } else if (data[at + 1] == 5 && length >= 7 && inInterface) {
      Endpoint endpoint = current;
      endpoint.address = data[at + 2];
      endpoint.type = data[at + 3] & 3;
      endpoint.maxPacket = data[at + 4] | data[at + 5] << 8;
      endpoint.interval = data[at + 6];
      endpoints.push_back(endpoint);
    }
    at += length;
  }

  return endpoints;
}

static std::mutex emulationMutex;
static std::vector<usb::Emulation> emulations;

void usb::setEmulations(const std::vector<Emulation>& emulations_)
{
  std::lock_guard<std::mutex> lock(emulationMutex);
  emulations = emulations_;
}

std::vector<usb::Info> usb::emulated()
{
  std::lock_guard<std::mutex> lock(emulationMutex);
  std::vector<Info> infos;
  for (const Emulation& e : emulations)
    infos.push_back(e.info);
  return infos;
}

std::unique_ptr<usb::Source> usb::openEmulated(const std::string& id)
{
  std::function<std::unique_ptr<Source>()> open;
  {
    std::lock_guard<std::mutex> lock(emulationMutex);
    for (const Emulation& e : emulations) {
      if (e.info.id == id)
        open = e.open;
    }
  }
  return open ? open() : nullptr;
}
