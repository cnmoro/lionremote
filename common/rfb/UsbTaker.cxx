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

#ifdef WIN32
#include <winsock2.h>
#else
#include <errno.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <math.h>

#include <algorithm>
#include <chrono>

#include <core/LogWriter.h>

#include <rfb/UsbWire.h>

using namespace rfb;

static core::LogWriter vlog("UsbTaker");

// What USB/IP has in its headers
enum { cmdSubmit = 1, cmdUnlink = 2, retSubmit = 3, retUnlink = 4 };
enum { urbShortNotOk = 0x01, urbZeroPacket = 0x40 };
static const size_t headerSize = 48, packetSize = 16;

// More than this is late, and not worth having
static const double bufferMs = 40;
static const size_t bufferReports = 64;
// Drivers stop reading without saying so
static const int idleMs = 500;

static uint32_t get32(const uint8_t* p)
{
  return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

static void put32(std::vector<uint8_t>* out, uint32_t v)
{
  for (int i = 24; i >= 0; i -= 8)
    out->push_back(v >> i);
}

UsbTaker::UsbTaker(DeviceForwarder* forwarder_, uint32_t session_, int fd_,
                   uint8_t speed_,
                   const std::vector<uint8_t>& deviceDescriptor_,
                   const std::vector<std::vector<uint8_t>>& configurations_)
  : forwarder(forwarder_), session(session_), fd(fd_), speed(speed_),
    deviceDescriptor(deviceDescriptor_), configurations(configurations_),
    stopping(false), nextStream(0), frame(0)
{
  for (const std::vector<uint8_t>& c : configurations) {
    std::vector<usb::Endpoint> more = usb::parseConfiguration(c);
    endpoints.insert(endpoints.end(), more.begin(), more.end());
  }
  reader = std::thread([this]() { read(); });
  timer = std::thread([this]() { tick(); });
}

UsbTaker::~UsbTaker()
{
  usb::unplug(fd);
  {
    std::lock_guard<std::mutex> lock(mutex);
    stopping = true;
    wake.notify_all();
  }
#ifdef WIN32
  shutdown(fd, SD_BOTH);
#else
  shutdown(fd, SHUT_RDWR);
#endif
  reader.join();
  timer.join();
#ifdef WIN32
  closesocket(fd);
#else
  close(fd);
#endif
}

const usb::Endpoint* UsbTaker::find(uint8_t address)
{
  const usb::Endpoint* found = nullptr;

  for (const usb::Endpoint& e : endpoints) {
    if (e.address != address)
      continue;
    if (found == nullptr)
      found = &e;
    std::map<int, int>::iterator alternate = alternates.find(e.number);
    if (alternate != alternates.end() && alternate->second == e.alternate)
      return &e;
  }
  return found;
}

double UsbTaker::packetMs(uint8_t address)
{
  const usb::Endpoint* e = find(address);
  double ms = speed >= usb::SpeedHigh ? 0.125 : 1;

  if (e != nullptr && e->interval >= 1 && e->interval <= 16)
    ms *= 1 << (e->interval - 1);
  return ms;
}

bool UsbTaker::readAll(void* data, size_t length)
{
  char* at = (char*)data;

  while (length > 0) {
    int n = recv(fd, at, length, 0);
#ifndef WIN32
    if (n < 0 && errno == EINTR)
      continue;
#endif
    if (n <= 0)
      return false;
    at += n;
    length -= n;
  }
  return true;
}

void UsbTaker::write(const std::vector<uint8_t>& data)
{
  size_t sent = 0;

  while (sent < data.size()) {
#ifdef MSG_NOSIGNAL
    int n = ::send(fd, (const char*)&data[sent], data.size() - sent,
                   MSG_NOSIGNAL);
#else
    int n = ::send(fd, (const char*)&data[sent], data.size() - sent, 0);
#endif
#ifndef WIN32
    if (n < 0 && errno == EINTR)
      continue;
#endif
    // read() sees it too, and ends this
    if (n <= 0)
      return;
    sent += n;
  }
}

void UsbTaker::read()
{
  uint8_t header[headerSize];

  while (readAll(header, headerSize)) {
    uint32_t command = get32(header), sequence = get32(header + 4);
    uint32_t in = get32(header + 12), endpoint = get32(header + 16);

    if (command == cmdUnlink) {
      unlink(sequence, get32(header + 20));
      continue;
    }

    uint32_t flags = get32(header + 20), length = get32(header + 24);
    uint32_t count = get32(header + 32);
    TransferPtr t(new usb::Transfer());
    const usb::Endpoint* e;

    t->id = sequence;
    t->endpoint = (endpoint & 0x0f) | (in ? 0x80 : 0);
    t->flags = ((flags & urbShortNotOk) ? usb::ShortNotOk : 0) |
               ((flags & urbZeroPacket) ? usb::ZeroPacket : 0);
    memcpy(t->setup, header + 40, 8);
    t->length = length;
    // Windows has more than one value for none
    if (count == 0xffffffff)
      count = 0;
    if (command != cmdSubmit || length > usbMaxLength ||
        count > usbMaxPackets) {
      vlog.error("Unexpected request %u of %u bytes", command, length);
      break;
    }

    if (!in) {
      t->data.resize(length);
      if (length > 0 && !readAll(t->data.data(), length))
        break;
    }
    if (count > 0) {
      std::vector<uint8_t> raw(count * packetSize);
      size_t offset = 0;
      bool bad = false;

      if (!readAll(raw.data(), raw.size()))
        break;
      for (size_t i = 0; i < count; i++) {
        usb::Packet p = usb::Packet();
        p.length = get32(&raw[i * packetSize + 4]);
        bad |= get32(&raw[i * packetSize]) != offset || p.length > 0xffff;
        offset += p.length;
        t->packets.push_back(p);
      }
      if (bad || offset != length) {
        vlog.error("Unexpected packets");
        break;
      }
    }

    std::lock_guard<std::mutex> lock(mutex);
    e = find(t->endpoint);
    if ((endpoint & 0x0f) == 0)
      t->type = usb::Control;
    else if (count > 0)
      t->type = usb::Isochronous;
    else
      t->type = e != nullptr ? e->type : (uint8_t)usb::Bulk;
    submit(t);
  }

  std::lock_guard<std::mutex> lock(mutex);
  if (!stopping)
    forwarder->end(session, "", true);
}

// Everything below is called with the mutex

void UsbTaker::reply(const usb::Transfer& t)
{
  std::vector<uint8_t> out;
  int32_t status = t.status;

  if (status == 0 && (t.flags & usb::ShortNotOk) && t.in() &&
      t.actual < t.length)
    status = usb::StatusShort;

  out.reserve(headerSize + t.data.size() + t.packets.size() * packetSize);
  put32(&out, retSubmit);
  put32(&out, t.id);
  put32(&out, 0);
  put32(&out, 0);
  put32(&out, 0);
  put32(&out, status);
  put32(&out, t.actual);
  put32(&out, t.packets.empty() ? 0 : frame);
  put32(&out, t.packets.empty() ? 0xffffffff : t.packets.size());
  size_t errors = out.size();
  put32(&out, 0);
  put32(&out, 0);
  put32(&out, 0);
  if (t.in())
    out.insert(out.end(), t.data.begin(), t.data.end());

  uint32_t offset = 0, bad = 0;
  for (const usb::Packet& p : t.packets) {
    put32(&out, offset);
    put32(&out, p.length);
    put32(&out, p.actual);
    put32(&out, p.status);
    offset += p.length;
    bad += p.status != 0;
  }
  for (int i = 0; i < 4; i++)
    out[errors + i] = bad >> (24 - i * 8);
  if (!t.packets.empty())
    frame += std::max(1.0, t.packets.size() * packetMs(t.endpoint));

  write(out);
}

// What is known already doesn't have to cross the network

bool UsbTaker::describe(usb::Transfer* t)
{
  const std::vector<uint8_t>* data = nullptr;

  if (t->setup[0] != 0x80 || t->setup[1] != 6)
    return false;
  if (t->setup[3] == 1)
    data = &deviceDescriptor;
  else if (t->setup[3] == 2 && t->setup[2] < configurations.size())
    data = &configurations[t->setup[2]];
  if (data == nullptr)
    return false;
  t->actual = std::min((size_t)t->length, data->size());
  t->data.assign(data->begin(), data->begin() + t->actual);
  return true;
}

void UsbTaker::submit(const TransferPtr& t)
{
  Clock::time_point now = Clock::now();

  if (t->type == usb::Control) {
    const uint8_t* s = t->setup;

    if (describe(t.get())) {
      reply(*t);
      return;
    }
    if (s[0] == 0x00 && s[1] == 9) {
      forget(-1, -1);
      alternates.clear();
    } else if (s[0] == 0x01 && s[1] == 11) {
      forget(s[4], -1);
      alternates[s[4]] = s[2];
    } else if (s[0] == 0x02 && s[1] == 1) {
      forget(-1, s[4]);
    }
  } else if (t->in() && (t->type == usb::Interrupt ||
                         t->type == usb::Isochronous)) {
    Stream& stream = streams[t->endpoint];
    stream.waiting.push_back(t);
    stream.used = now;
    if (stream.id == 0) {
      usb::Transfer sample(*t);

      if (++nextStream >= 0x80000000)
        nextStream = 1;
      stream.id = nextStream;
      sample.id = stream.id;
      sample.flags = 0;
      if (t->type == usb::Isochronous) {
        // No more than what comes in a millisecond has to wait for the rest
        size_t n = std::max(1.0, 1 / packetMs(t->endpoint));
        sample.packets.assign(n, t->packets[0]);
        sample.length = n * t->packets[0].length;
      }
      WireWriter out(UsbStart, session);
      out.transfer(sample);
      forwarder->send(std::move(out.out));
    }
    feed(t->endpoint, &stream);
    return;
  } else if (t->type == usb::Isochronous) {
    double ms = packetMs(t->endpoint) * t->packets.size();
    Player& player = players[t->endpoint];

    // The driver goes by when it is told that this was played, so that has
    // to be as even as with a real device
    if (player.waiting.empty() &&
        now - player.due > std::chrono::milliseconds(idleMs)) {
      player.sent = player.done = 0;
      player.target = -1;
    }
    WireWriter out(UsbPlay, session);
    usb::Transfer sent(*t);
    sent.id = 0;
    sent.flags = 0;
    out.transfer(sent);
    forwarder->send(std::move(out.out));
    t->data.clear();
    t->actual = t->length;
    for (usb::Packet& p : t->packets)
      p.actual = p.length;
    if (player.waiting.empty() && player.due < now)
      player.due = now + std::chrono::microseconds((int64_t)(ms * 1000));
    player.waiting.push_back(t);
    player.sent++;
    wake.notify_all();
    return;
  }

  remote[t->id] = t;
  WireWriter out(UsbSubmit, session);
  out.transfer(*t);
  // It isn't needed here anymore
  std::vector<uint8_t>().swap(t->data);
  forwarder->send(std::move(out.out));
}

void UsbTaker::unlink(uint32_t sequence, uint32_t victim)
{
  std::lock_guard<std::mutex> lock(mutex);
  std::vector<uint8_t> out;
  bool found = false;

  std::function<void(std::deque<TransferPtr>*)> remove =
    [&](std::deque<TransferPtr>* queue) {
      for (size_t i = 0; i < queue->size(); i++) {
        if ((*queue)[i]->id == victim) {
          queue->erase(queue->begin() + i);
          found = true;
          return;
        }
      }
    };
  for (std::pair<const uint8_t, Stream>& s : streams)
    remove(&s.second.waiting);
  for (std::pair<const uint8_t, Player>& p : players)
    remove(&p.second.waiting);
  if (remote.erase(victim)) {
    WireWriter cancel(UsbCancel, session);
    cancel.u32(victim);
    forwarder->send(std::move(cancel.out));
    found = true;
  }

  put32(&out, retUnlink);
  put32(&out, sequence);
  for (int i = 0; i < 3; i++)
    put32(&out, 0);
  put32(&out, found ? usb::StatusCancelled : 0);
  out.resize(headerSize);
  write(out);
}

// forget() is for when the device begins anew with an endpoint. The other
// side stops reading for itself then. -1 stands for all.

void UsbTaker::forget(int number, int endpoint)
{
  for (const usb::Endpoint& e : endpoints) {
    std::map<uint8_t, Stream>::iterator it = streams.find(e.address);
    if (it == streams.end() ||
        (number >= 0 && e.number != number) ||
        (endpoint >= 0 && e.address != endpoint))
      continue;
    Stream& stream = it->second;
    if (stream.id != 0) {
      WireWriter out(UsbStop, session);
      out.u8(e.address);
      forwarder->send(std::move(out.out));
    }
    stream.id = 0;
    stream.buffer.clear();
    stream.packet = stream.offset = stream.packets = 0;
  }
}

// feed() gives what there is to those who wait for it

void UsbTaker::feed(uint8_t endpoint, Stream* s)
{
  while (!s->waiting.empty() && !s->buffer.empty()) {
    TransferPtr t = s->waiting.front();

    if (t->type == usb::Interrupt) {
      TransferPtr got = s->buffer.front();
      s->buffer.pop_front();
      t->actual = std::min(t->length, got->actual);
      t->data.assign(got->data.begin(), got->data.begin() + t->actual);
    } else {
      if (s->packets < t->packets.size())
        break;
      t->data.reserve(t->length);
      for (usb::Packet& p : t->packets) {
        const usb::Transfer& got = *s->buffer.front();
        const usb::Packet& from = got.packets[s->packet];

        p.actual = std::min(p.length, from.actual);
        p.status = from.status;
        t->data.insert(t->data.end(), got.data.begin() + s->offset,
                       got.data.begin() + s->offset + p.actual);
        t->actual += p.actual;
        s->offset += from.actual;
        s->packets--;
        if (++s->packet == got.packets.size()) {
          s->buffer.pop_front();
          s->packet = s->offset = 0;
        }
      }
    }
    s->waiting.pop_front();
    s->used = Clock::now();
    reply(*t);
  }

  if (s->buffer.empty())
    return;
  if (s->buffer.front()->type == usb::Interrupt) {
    while (s->buffer.size() > bufferReports)
      s->buffer.pop_front();
  } else {
    size_t most = bufferMs / packetMs(endpoint);
    if (!s->waiting.empty())
      most = std::max(most, s->waiting.front()->packets.size() * 2);
    while (s->packets > most && s->buffer.size() > 1) {
      s->packets -= s->buffer.front()->packets.size() - s->packet;
      s->buffer.pop_front();
      s->packet = s->offset = 0;
    }
  }
}

void UsbTaker::message(uint8_t type, WireReader* in)
{
  std::lock_guard<std::mutex> lock(mutex);

  if (type == UsbComplete) {
    TransferPtr got = in->transfer();
    std::map<uint32_t, TransferPtr>::iterator it = remote.find(got->id);

    // It was cancelled, if it isn't there
    if (it == remote.end())
      return;
    TransferPtr t = it->second;
    remote.erase(it);
    if (got->actual > t->length || (t->in() && got->data.size() != got->actual))
      throw std::runtime_error("Bad answer to a USB transfer");
    t->status = got->status;
    t->actual = got->actual;
    if (t->in())
      t->data.swap(got->data);
    reply(*t);
  } else if (type == UsbRead) {
    TransferPtr got = in->transfer();
    std::map<uint8_t, Stream>::iterator it = streams.find(got->endpoint);

    // Or it is from before the last time it was started
    if (it == streams.end() || it->second.id != got->id)
      return;
    if (got->data.size() != got->actual ||
        (got->type != usb::Interrupt && got->type != usb::Isochronous))
      throw std::runtime_error("Bad data from a USB device");
    Stream& stream = it->second;
    if (got->status != 0) {
      // That was the last of it
      std::deque<TransferPtr> waiting;
      waiting.swap(stream.waiting);
      stream.id = 0;
      stream.buffer.clear();
      stream.packet = stream.offset = stream.packets = 0;
      for (const TransferPtr& t : waiting) {
        t->status = got->status;
        reply(*t);
      }
      return;
    }
    // Both kinds are never in one queue
    if (!stream.buffer.empty() && stream.buffer.front()->type != got->type)
      throw std::runtime_error("Bad data from a USB device");
    if (!stream.waiting.empty() && stream.waiting.front()->type != got->type)
      throw std::runtime_error("Bad data from a USB device");
    stream.packets += got->packets.size();
    stream.buffer.push_back(got);
    feed(got->endpoint, &stream);
  } else if (type == UsbPlayed) {
    uint8_t endpoint = in->u8();
    uint32_t done = in->u32();
    std::map<uint8_t, Player>::iterator it = players.find(endpoint);

    (void)done;
    if (it != players.end() && it->second.done < it->second.sent)
      it->second.done++;
  }
}

// tick() runs in a thread, tells the driver when something was played, and
// notices when nobody reads anymore

void UsbTaker::tick()
{
  std::unique_lock<std::mutex> lock(mutex);

  while (!stopping) {
    Clock::time_point now = Clock::now();
    Clock::time_point next = now + std::chrono::milliseconds(100);

    for (std::pair<const uint8_t, Player>& entry : players) {
      Player& player = entry.second;

      while (!player.waiting.empty() && player.due <= now) {
        TransferPtr t = player.waiting.front();
        double ms = packetMs(t->endpoint) * t->packets.size();
        double behind = (player.sent - player.done) * ms, factor = 1;

        player.waiting.pop_front();
        reply(*t);

        // The clocks of both computers and of the device are never the same.
        // If more and more is on the way, this one is too fast.
        if (player.done > 0) {
          if (player.target < 0)
            player.target = behind;
          factor += std::max(-0.02, std::min(0.02, (behind - player.target) *
                                                   0.002));
          player.target += (behind - player.target) *
                           (player.sent < 300 ? 0.05 : 0.0005);
        }
        player.due += std::chrono::microseconds((int64_t)(ms * 1000 * factor));
        // After a pause there is nothing to catch up with
        if (now - player.due > std::chrono::milliseconds(100))
          player.due = now;
      }
      if (!player.waiting.empty())
        next = std::min(next, player.due);
    }

    for (std::pair<const uint8_t, Stream>& entry : streams) {
      Stream& stream = entry.second;
      if (stream.id == 0 || !stream.waiting.empty() ||
          now - stream.used < std::chrono::milliseconds(idleMs))
        continue;
      forget(-1, entry.first);
    }

    wake.wait_until(lock, next);
  }
}
