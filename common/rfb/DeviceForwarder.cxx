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

#include <chrono>

#include <core/LogWriter.h>

#include <rfb/UsbWire.h>

using namespace rfb;

static core::LogWriter vlog("DeviceForwarder");

static const uint8_t protocolVersion = 1;
// Set in the sessions that the server has chosen
static const uint32_t serverBit = 0x80000000;

DeviceForwarder::DeviceForwarder(bool server_,
                                 std::unique_ptr<DeviceChannel> channel_)
  : server(server_), channel(std::move(channel_)), stopping(false),
    isConnected(true), heard(false), nextSession(1)
{
  for (Side& side : sides)
    side.sends = side.receives = false;
}

DeviceForwarder::~DeviceForwarder()
{
  channel->join();
  {
    std::lock_guard<std::mutex> lock(mutex);
    stopping = true;
    wake.notify_all();
  }
  if (housekeeper.joinable())
    housekeeper.join();
  tasks.clear();
  givers.clear();
  takers.clear();
}

void DeviceForwarder::run()
{
  housekeeper = std::thread([this]() { housekeeping(); });
  channel->start([this](const uint8_t* data, size_t length) {
                   message(data, length);
                 },
                 [this]() { closed(); });
}

bool DeviceForwarder::connected()
{
  std::lock_guard<std::mutex> lock(mutex);
  return isConnected;
}

bool DeviceForwarder::ready()
{
  std::lock_guard<std::mutex> lock(mutex);
  return isConnected && heard;
}

DeviceForwarder::Side DeviceForwarder::side(bool remote)
{
  std::lock_guard<std::mutex> lock(mutex);
  return sides[remote ? 1 : 0];
}

void DeviceForwarder::tellChanged()
{
  if (changed)
    changed();
}

void DeviceForwarder::later(std::function<void()> task)
{
  std::lock_guard<std::mutex> lock(mutex);
  tasks.push_back(task);
  wake.notify_all();
}

void DeviceForwarder::send(std::vector<uint8_t> message)
{
  channel->send(std::move(message));
}

void DeviceForwarder::setState(bool remote, const std::string& id,
                               Device::State state, const std::string& error)
{
  {
    std::lock_guard<std::mutex> lock(mutex);
    for (Device& d : sides[remote ? 1 : 0].devices) {
      if (d.info.id == id) {
        d.state = state;
        d.error = error;
      }
    }
  }
  tellChanged();
}

void DeviceForwarder::start(bool remote, const std::string& id)
{
  setState(remote, id, Device::Starting, "");
  if (remote) {
    {
      std::lock_guard<std::mutex> lock(mutex);
      wanted.insert(id);
    }
    WireWriter out(DeviceTake);
    out.string(id);
    send(std::move(out.out));
  } else {
    later([this, id]() { give(id); });
  }
}

void DeviceForwarder::stop(bool remote, const std::string& id)
{
  std::vector<uint32_t> found;

  {
    std::lock_guard<std::mutex> lock(mutex);
    if (remote)
      wanted.erase(id);
    for (const auto& s : sessionDevices) {
      if (s.second.first == remote && s.second.second == id)
        found.push_back(s.first);
    }
  }
  for (uint32_t session : found)
    end(session, "", true);
}

// All of the following until end() is done by the housekeeper

void DeviceForwarder::give(const std::string& id)
{
  std::unique_ptr<usb::Source> source;
  std::string error, name;
  uint32_t session;

  {
    std::lock_guard<std::mutex> lock(mutex);
    for (const auto& s : sessionDevices) {
      if (!s.second.first && s.second.second == id)
        return;
    }
    for (const Device& d : sides[0].devices) {
      if (d.info.id == id)
        name = d.info.name;
    }
  }

  try {
    source = usb::openEmulated(id);
    if (!source)
      source = usb::open(id);
  } catch (std::exception& e) {
    vlog.error("Can't forward %s: %s", name.c_str(), e.what());
    setState(false, id, Device::Idle, e.what());
    WireWriter out(DeviceRefused);
    out.string(id);
    out.string(e.what());
    send(std::move(out.out));
    return;
  }

  vlog.info("Forwarding %s", name.c_str());
  WireWriter out(DeviceOpen);
  {
    std::lock_guard<std::mutex> lock(mutex);
    session = nextSession++ | (server ? serverBit : 0);
    sessionDevices[session] = std::make_pair(false, id);
  }
  out.u32(session);
  out.string(id);
  out.string(name);
  out.u8(source->speed);
  out.bytes(source->deviceDescriptor);
  out.u8(source->configurations.size());
  for (const std::vector<uint8_t>& c : source->configurations)
    out.bytes(c);

  std::shared_ptr<UsbGiver> giver(new UsbGiver(this, session,
                                               std::move(source)));
  {
    std::lock_guard<std::mutex> lock(mutex);
    givers[session] = giver;
  }
  send(std::move(out.out));
}

void DeviceForwarder::take(uint32_t session, const std::string& id,
                           const std::string& name, uint8_t speed,
                           const std::vector<uint8_t>& deviceDescriptor,
                           const std::vector<std::vector<uint8_t>>&
                             configurations)
{
  std::string error;

  try {
    int fd = usb::plug(speed, deviceDescriptor, configurations, name);
    std::shared_ptr<UsbTaker> taker(new UsbTaker(this, session, fd, speed,
                                                 deviceDescriptor,
                                                 configurations));
    std::lock_guard<std::mutex> lock(mutex);
    takers[session] = taker;
    sessionDevices[session] = std::make_pair(true, id);
  } catch (std::exception& e) {
    vlog.error("Can't plug in %s: %s", name.c_str(), e.what());
    WireWriter out(DeviceClose);
    out.u32(session);
    out.string(e.what());
    send(std::move(out.out));
    setState(true, id, Device::Idle, e.what());
    return;
  }

  vlog.info("Using %s from the other computer", name.c_str());
  WireWriter out(DeviceOpened);
  out.u32(session);
  send(std::move(out.out));
  setState(true, id, Device::Active, "");
}

void DeviceForwarder::end(uint32_t session, const std::string& error,
                          bool tell)
{
  later([this, session, error, tell]() {
    std::shared_ptr<UsbGiver> giver;
    std::shared_ptr<UsbTaker> taker;
    std::pair<bool, std::string> device;

    {
      std::lock_guard<std::mutex> lock(mutex);
      if (!sessionDevices.count(session))
        return;
      device = sessionDevices[session];
      sessionDevices.erase(session);
      if (givers.count(session))
        giver = givers[session];
      if (takers.count(session))
        taker = takers[session];
      givers.erase(session);
      takers.erase(session);
    }
    giver.reset();
    taker.reset();
    if (tell) {
      WireWriter out(DeviceClose);
      out.u32(session);
      out.string(error);
      send(std::move(out.out));
    }
    vlog.info("Stopped forwarding%s%s", error.empty() ? "" : ": ",
              error.c_str());
    setState(device.first, device.second, Device::Idle, error);
  });
}

// sideChanged() looks at what is plugged in here

bool DeviceForwarder::sideChanged()
{
  std::vector<usb::Info> infos, emulated = usb::emulated();
  std::vector<Device> devices;
  Side now;
  bool different;

  now.sends = usb::canSend(&now.sendProblem);
  now.receives = usb::canReceive(&now.receiveProblem);
  if (now.sends)
    infos = usb::list();
  if (!emulated.empty()) {
    infos.insert(infos.end(), emulated.begin(), emulated.end());
    now.sends = true;
  }

  std::lock_guard<std::mutex> lock(mutex);
  Side& side = sides[0];
  different = now.sends != side.sends || now.receives != side.receives ||
              infos.size() != side.devices.size();
  for (size_t i = 0; i < infos.size(); i++) {
    Device device;
    device.info = infos[i];
    device.state = Device::Idle;
    for (const Device& old : side.devices) {
      if (old.info.id == infos[i].id) {
        device.state = old.state;
        device.error = old.error;
      }
    }
    // What is in use here looks as if something else had it
    if (device.state != Device::Idle)
      device.info.problem = "";
    if (!different)
      different = side.devices[i].info.id != device.info.id ||
                  side.devices[i].info.name != device.info.name ||
                  side.devices[i].info.problem != device.info.problem;
    now.devices.push_back(device);
  }
  side = now;
  return different;
}

void DeviceForwarder::sendSide()
{
  WireWriter out(DeviceSide);
  Side side = this->side(false);

  out.u8((side.sends ? 1 : 0) | (side.receives ? 2 : 0));
  out.string(side.sendProblem);
  out.string(side.receiveProblem);
  out.u16(side.devices.size());
  for (const Device& d : side.devices) {
    out.string(d.info.id);
    out.string(d.info.name);
    out.u16(d.info.vendor);
    out.u16(d.info.product);
    out.u8(d.info.deviceClass);
    out.u8(d.info.speed);
    out.string(d.info.problem);
  }
  send(std::move(out.out));
}

void DeviceForwarder::housekeeping()
{
  bool sent = false;

  // The client only speaks when it has heard the server, so that nothing
  // gets lost while the server hands over the socket
  if (server) {
    WireWriter out(DeviceHello);
    out.u8(protocolVersion);
    send(std::move(out.out));
  }

  while (true) {
    std::function<void()> task;

    {
      std::unique_lock<std::mutex> lock(mutex);
      wake.wait_for(lock, std::chrono::seconds(1), [this, sent]() {
        return stopping || !tasks.empty() || (heard && !sent);
      });
      if (stopping)
        return;
      if (!tasks.empty()) {
        task = tasks.front();
        tasks.pop_front();
      }
      if (!task && (!isConnected || (!server && !heard)))
        continue;
    }

    if (task) {
      task();
      continue;
    }

    if (!sent && !server) {
      WireWriter out(DeviceHello);
      out.u8(protocolVersion);
      send(std::move(out.out));
    }
    if (sideChanged() || !sent) {
      sent = true;
      sendSide();
      tellChanged();
    }
  }
}

void DeviceForwarder::closed()
{
  std::vector<uint32_t> sessions;

  {
    std::lock_guard<std::mutex> lock(mutex);
    isConnected = false;
    for (const auto& s : sessionDevices)
      sessions.push_back(s.first);
  }
  for (uint32_t session : sessions)
    end(session, "", false);
  tellChanged();
}

void DeviceForwarder::message(const uint8_t* data, size_t length)
{
  WireReader in(data, length);
  uint8_t type = in.u8();

  if (type >= UsbSubmit) {
    uint32_t session = in.u32();
    std::shared_ptr<UsbGiver> giver;
    std::shared_ptr<UsbTaker> taker;

    {
      std::lock_guard<std::mutex> lock(mutex);
      if (givers.count(session))
        giver = givers[session];
      else if (takers.count(session))
        taker = takers[session];
    }
    if (giver)
      giver->message(type, &in);
    else if (taker)
      taker->message(type, &in);
    // It can have ended in the meantime
    return;
  }

  switch (type) {
  case DeviceHello:
    {
      std::lock_guard<std::mutex> lock(mutex);
      heard = true;
      wake.notify_all();
    }
    break;

  case DeviceSide:
    {
      Side side;
      uint8_t flags = in.u8();
      side.sends = flags & 1;
      side.receives = flags & 2;
      side.sendProblem = in.string();
      side.receiveProblem = in.string();
      size_t count = in.u16();

      std::unique_lock<std::mutex> lock(mutex);
      while (count--) {
        Device device;
        device.info.id = in.string();
        device.info.name = in.string();
        device.info.vendor = in.u16();
        device.info.product = in.u16();
        device.info.deviceClass = in.u8();
        device.info.speed = in.u8();
        device.info.problem = in.string();
        device.state = Device::Idle;
        for (const Device& old : sides[1].devices) {
          if (old.info.id == device.info.id) {
            device.state = old.state;
            device.error = old.error;
          }
        }
        side.devices.push_back(device);
      }
      sides[1] = side;
      lock.unlock();
      tellChanged();
    }
    break;

  case DeviceTake:
    {
      std::string id = in.string();
      if (!server) {
        vlog.error("The server tried to take a device");
        break;
      }
      later([this, id]() { give(id); });
    }
    break;

  case DeviceRefused:
    {
      std::string id = in.string(), error = in.string();
      setState(true, id, Device::Idle, error);
    }
    break;

  case DeviceOpen:
    {
      uint32_t session = in.u32();
      std::string id = in.string(), name = in.string();
      uint8_t speed = in.u8();
      std::vector<uint8_t> descriptor = in.bytes();
      std::vector<std::vector<uint8_t>> configurations;
      size_t count = in.u8();
      bool allowed = true;

      while (count--)
        configurations.push_back(in.bytes());
      if (descriptor.size() != 18 || configurations.empty() ||
          ((session & serverBit) != 0) == server)
        throw std::runtime_error("Bad USB device");
      {
        std::lock_guard<std::mutex> lock(mutex);
        if (!server)
          allowed = wanted.erase(id) > 0;
        // At most what the controller has room for anyway
        if (takers.size() >= 16)
          allowed = false;
      }
      if (!allowed) {
        vlog.error("The other side tried to plug in a device");
        WireWriter out(DeviceClose);
        out.u32(session);
        out.string("Not allowed");
        send(std::move(out.out));
        break;
      }
      later([=]() {
        take(session, id, name, speed, descriptor, configurations);
      });
    }
    break;

  case DeviceOpened:
    {
      uint32_t session = in.u32();
      std::string id;
      {
        std::lock_guard<std::mutex> lock(mutex);
        if (givers.count(session))
          id = sessionDevices[session].second;
      }
      if (!id.empty())
        setState(false, id, Device::Active, "");
    }
    break;

  case DeviceClose:
    {
      uint32_t session = in.u32();
      end(session, in.string(), false);
    }
    break;
  }
}
