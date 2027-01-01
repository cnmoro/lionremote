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

#include <algorithm>
#include <chrono>

#include <core/LogWriter.h>

#include <rfb/UsbWire.h>

using namespace rfb;

static core::LogWriter vlog("UsbGiver");

// The ids of what this side does for itself. The other side chooses smaller
// ones.
static const uint32_t ownBit = 0x80000000;
static const uint32_t silenceId = ownBit | 1;

// How long reading goes on if this program doesn't get to run
static const double readAheadMs = 24;
// What is played is this much behind, so that the network may jitter
static const double playAheadMs = 8, playMostMs = 60;

UsbGiver::UsbGiver(DeviceForwarder* forwarder_, uint32_t session_,
                   std::unique_ptr<usb::Source> source_)
  : forwarder(forwarder_), session(session_), source(std::move(source_)),
    gone(false)
{
  for (const std::vector<uint8_t>& c : source->configurations) {
    std::vector<usb::Endpoint> more = usb::parseConfiguration(c);
    endpoints.insert(endpoints.end(), more.begin(), more.end());
  }
  source->completed = [this](const std::shared_ptr<usb::Transfer>& t) {
    completed(t);
  };
}

UsbGiver::~UsbGiver()
{
  {
    std::lock_guard<std::mutex> lock(mutex);
    gone = true;
  }
  // Waits for the last completed()
  source.reset();
}

void UsbGiver::message(uint8_t type, WireReader* in)
{
  if (type == UsbSubmit || type == UsbStart || type == UsbPlay) {
    std::shared_ptr<usb::Transfer> t = in->transfer();

    if (t->id & ownBit)
      throw std::runtime_error("Bad USB transfer");
    if (!t->in() && t->data.size() != t->length)
      throw std::runtime_error("Bad length of a USB transfer");
    // The first 8 bytes of a control transfer say how long the rest is
    if (t->type == usb::Control &&
        t->length != (size_t)(t->setup[6] | t->setup[7] << 8))
      throw std::runtime_error("Bad USB control transfer");

    if (type == UsbStart) {
      if (!t->in() || (t->type != usb::Interrupt &&
                       t->type != usb::Isochronous))
        throw std::runtime_error("Bad USB stream");
      startStream(t);
    } else if (type == UsbPlay) {
      if (t->in() || t->type != usb::Isochronous)
        throw std::runtime_error("Bad USB stream");
      play(t);
    } else if (t->type == usb::Control) {
      control(t);
    } else {
      std::lock_guard<std::mutex> lock(mutex);
      active[t->id] = t;
      source->submit(t);
    }
  } else if (type == UsbCancel) {
    uint32_t id = in->u32();
    std::lock_guard<std::mutex> lock(mutex);
    if (active.count(id))
      source->cancel(active[id]);
  } else if (type == UsbStop) {
    stopStream(in->u8());
  }
}

void UsbGiver::control(const std::shared_ptr<usb::Transfer>& t)
{
  const uint8_t* s = t->setup;
  int value = s[2] | s[3] << 8, index = s[4] | s[5] << 8;

  // The system wants to know about these
  if (s[0] == 0x00 && s[1] == 9) {
    stopInterface(-1);
    t->status = source->setConfiguration(value & 0xff);
  } else if (s[0] == 0x01 && s[1] == 11) {
    stopInterface(index & 0xff);
    t->status = source->setInterface(index & 0xff, value);
  } else if (s[0] == 0x02 && s[1] == 1 && value == 0) {
    stopStream(index & 0xff);
    t->status = source->clearHalt(index & 0xff);
  } else {
    std::lock_guard<std::mutex> lock(mutex);
    active[t->id] = t;
    source->submit(t);
    return;
  }

  t->data.clear();
  WireWriter out(UsbComplete, session);
  out.transfer(*t);
  forwarder->send(std::move(out.out));
}

double UsbGiver::duration(const usb::Transfer& t)
{
  double ms = source->speed >= usb::SpeedHigh ? 0.125 : 1;

  for (const usb::Endpoint& e : endpoints) {
    if (e.address == t.endpoint && e.type == usb::Isochronous) {
      if (e.interval >= 1 && e.interval <= 16)
        ms *= 1 << (e.interval - 1);
      break;
    }
  }
  return ms * t.packets.size();
}

void UsbGiver::startStream(const std::shared_ptr<usb::Transfer>& sample)
{
  size_t count = 4;

  stopStream(sample->endpoint);

  if (sample->type == usb::Isochronous) {
    double ms = duration(*sample);
    count = std::min(64.0, std::max(4.0, readAheadMs / ms));
  }

  std::lock_guard<std::mutex> lock(mutex);
  Stream& stream = streams[sample->endpoint];
  stream.id = sample->id;
  stream.running = true;
  stream.inFlight = count;
  stream.errors = 0;
  stream.transfers.clear();
  for (size_t i = 0; i < count; i++) {
    std::shared_ptr<usb::Transfer> t(new usb::Transfer(*sample));
    t->id |= ownBit;
    stream.transfers.push_back(t);
  }
  for (const std::shared_ptr<usb::Transfer>& t : stream.transfers)
    source->submit(t);
}

void UsbGiver::stopStream(uint8_t endpoint)
{
  std::unique_lock<std::mutex> lock(mutex);

  if (!streams.count(endpoint))
    return;
  Stream& stream = streams[endpoint];
  stream.running = false;
  for (const std::shared_ptr<usb::Transfer>& t : stream.transfers)
    source->cancel(t);
  if (!drained.wait_for(lock, std::chrono::seconds(1),
                        [&]() { return stream.inFlight == 0; }))
    vlog.error("Endpoint 0x%02x doesn't stop", endpoint);
  streams.erase(endpoint);
}

void UsbGiver::stopInterface(int interface)
{
  for (const usb::Endpoint& e : endpoints) {
    if (interface < 0 || e.interface == interface)
      stopStream(e.address);
  }
}

void UsbGiver::play(const std::shared_ptr<usb::Transfer>& t)
{
  double ms = duration(*t);
  std::lock_guard<std::mutex> lock(mutex);
  Player& player = players[t->endpoint];

  if (player.inFlightMs <= 0) {
    // Something to begin with, as the network isn't as even as the device
    for (double silence = 0; silence < playAheadMs; silence += ms) {
      std::shared_ptr<usb::Transfer> s(new usb::Transfer(*t));
      s->id = silenceId;
      std::fill(s->data.begin(), s->data.end(), 0);
      player.inFlightMs += ms;
      source->submit(s);
    }
  }

  if (player.inFlightMs > playMostMs) {
    player.done++;
    WireWriter out(UsbPlayed, session);
    out.u8(t->endpoint);
    out.u32(player.done);
    forwarder->send(std::move(out.out));
    return;
  }

  t->id = ownBit;
  player.inFlight++;
  player.inFlightMs += ms;
  source->submit(t);
}

void UsbGiver::completed(const std::shared_ptr<usb::Transfer>& t)
{
  std::lock_guard<std::mutex> lock(mutex);

  if (t->status == usb::StatusNoDevice || t->status == usb::StatusShutdown) {
    if (!gone)
      forwarder->end(session, "The device was unplugged", true);
    gone = true;
  }

  if (t->type == usb::Isochronous && !t->in()) {
    Player& player = players[t->endpoint];
    player.inFlightMs -= duration(*t);
    if (player.inFlightMs < 0.01)
      player.inFlightMs = 0;
    if (t->id == silenceId || gone)
      return;
    player.inFlight--;
    player.done++;
    WireWriter out(UsbPlayed, session);
    out.u8(t->endpoint);
    out.u32(player.done);
    forwarder->send(std::move(out.out));
    return;
  }

  if (t->id & ownBit) {
    std::map<uint8_t, Stream>::iterator it = streams.find(t->endpoint);
    bool again = true;

    if (it == streams.end() || it->second.id != (t->id & ~ownBit))
      return;
    Stream& stream = it->second;
    if (!stream.running || gone) {
      stream.inFlight--;
      drained.notify_all();
      return;
    }

    if (t->status != usb::StatusOk) {
      // A glitch on the cable is no reason to stop
      again = (t->status == usb::StatusProtocol ||
               t->status == usb::StatusOverflow) && ++stream.errors < 10;
    } else {
      stream.errors = 0;
    }

    if (t->status == usb::StatusOk || !again) {
      // A camera that is too much for the network has to lose something
      if (t->type == usb::Isochronous && forwarder->queued() > 512 * 1024) {
        for (usb::Packet& p : t->packets) {
          p.actual = 0;
          p.status = usb::StatusCrossed;
        }
        t->actual = 0;
        t->data.clear();
      }
      WireWriter out(UsbRead, session);
      t->id &= ~ownBit;
      out.transfer(*t);
      t->id |= ownBit;
      forwarder->send(std::move(out.out));
    }

    if (again) {
      t->status = 0;
      t->actual = 0;
      t->data.clear();
      for (usb::Packet& p : t->packets) {
        p.actual = 0;
        p.status = 0;
      }
      source->submit(t);
    } else {
      stream.running = false;
      stream.inFlight--;
      for (const std::shared_ptr<usb::Transfer>& other : stream.transfers)
        source->cancel(other);
      drained.notify_all();
    }
    return;
  }

  active.erase(t->id);
  if (gone)
    return;
  if (!t->in())
    t->data.clear();
  WireWriter out(UsbComplete, session);
  out.transfer(*t);
  forwarder->send(std::move(out.out));
}
