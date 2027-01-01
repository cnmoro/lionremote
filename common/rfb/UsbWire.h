/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// How things look on a DeviceChannel, and what the two ends of a USB device
// need from each other. Only for DeviceForwarder.

#ifndef __RFB_USBWIRE_H__
#define __RFB_USBWIRE_H__

#include <string.h>

#include <atomic>
#include <deque>
#include <stdexcept>

#include <rfb/DeviceForwarder.h>

namespace rfb {

  enum DeviceMessage {
    // u8 version, and the side as in DeviceSide
    DeviceHello = 1,
    // u8 1: sends, 2: receives, string and string why not, u16 count, and
    // for each: string id, string name, u16 vendor, u16 product, u8 class,
    // u8 speed, string problem
    DeviceSide = 2,
    // string id. Asks the owner to send the device.
    DeviceTake = 3,
    // string id, string error
    DeviceRefused = 4,
    // u32 session, string id, string name, u8 speed, bytes device descriptor,
    // u8 count, and for each: bytes configuration descriptor
    DeviceOpen = 5,
    // u32 session. The virtual device exists.
    DeviceOpened = 6,
    // u32 session, string error. From either side.
    DeviceClose = 7,

    // All of these begin with the u32 session.
    // A transfer
    UsbSubmit = 16,
    // A transfer
    UsbComplete = 17,
    // u32 id. The transfer isn't completed anymore.
    UsbCancel = 18,
    // A transfer that shows how to read from an interrupt or isochronous
    // endpoint. Its id comes back with everything that was read.
    UsbStart = 19,
    // u8 endpoint
    UsbStop = 20,
    // A transfer
    UsbRead = 21,
    // A transfer to an isochronous endpoint
    UsbPlay = 22,
    // u8 endpoint, u32 how many of them are done
    UsbPlayed = 23
  };

  static const size_t usbMaxLength = 2 * 1024 * 1024;
  static const size_t usbMaxPackets = 1024;

  struct WireWriter {
    std::vector<uint8_t> out;

    WireWriter(uint8_t type) { out.reserve(64); u8(type); }
    WireWriter(uint8_t type, uint32_t session) {
      out.reserve(64);
      u8(type);
      u32(session);
    }
    void u8(uint8_t v) { out.push_back(v); }
    void u16(uint16_t v) { u8(v >> 8); u8(v); }
    void u32(uint32_t v) { u16(v >> 16); u16(v); }
    void raw(const uint8_t* data, size_t n) {
      out.insert(out.end(), data, data + n);
    }
    void string(const std::string& s) {
      size_t n = s.size() < 1024 ? s.size() : 1024;
      u16(n);
      raw((const uint8_t*)s.data(), n);
    }
    void bytes(const std::vector<uint8_t>& b) {
      u32(b.size());
      raw(b.data(), b.size());
    }
    void transfer(const usb::Transfer& t) {
      u32(t.id);
      u8(t.endpoint);
      u8(t.type);
      u8(t.flags);
      if (t.type == usb::Control)
        raw(t.setup, 8);
      u32(t.length);
      u32(t.status);
      u32(t.actual);
      u16(t.packets.size());
      for (const usb::Packet& p : t.packets) {
        u16(p.length);
        u16(p.actual);
        u16(p.status);
      }
      raw(t.data.data(), t.data.size());
    }
  };

  // Throws when the other side sends nonsense
  struct WireReader {
    const uint8_t* data;
    size_t left;

    WireReader(const uint8_t* d, size_t n) : data(d), left(n) {}
    void need(size_t n) {
      if (left < n)
        throw std::runtime_error("Bad message about devices");
    }
    uint8_t u8() { need(1); left--; return *data++; }
    uint16_t u16() { uint16_t v = u8() << 8; return v | u8(); }
    uint32_t u32() { uint32_t v = (uint32_t)u16() << 16; return v | u16(); }
    std::string string() {
      size_t n = u16();
      need(n);
      std::string s((const char*)data, n);
      data += n;
      left -= n;
      return s;
    }
    std::vector<uint8_t> bytes() {
      size_t n = u32();
      need(n);
      std::vector<uint8_t> b(data, data + n);
      data += n;
      left -= n;
      return b;
    }
    // The rest is the data. In a transfer from here on, the lengths fit to
    // each other and to the data.
    std::shared_ptr<usb::Transfer> transfer() {
      std::shared_ptr<usb::Transfer> t(new usb::Transfer());
      size_t count, length = 0, actual = 0;

      t->id = u32();
      t->endpoint = u8();
      t->type = u8();
      t->flags = u8();
      if (t->type == usb::Control) {
        need(8);
        memcpy(t->setup, data, 8);
        data += 8;
        left -= 8;
      }
      t->length = u32();
      t->status = (int32_t)u32();
      t->actual = u32();
      count = u16();
      if (count > usbMaxPackets || t->length > usbMaxLength ||
          t->actual > t->length || t->type > usb::Interrupt ||
          (count > 0) != (t->type == usb::Isochronous))
        throw std::runtime_error("Bad USB transfer");
      t->packets.resize(count);
      for (usb::Packet& p : t->packets) {
        p.length = u16();
        p.actual = u16();
        p.status = (int16_t)u16();
        if (p.actual > p.length)
          throw std::runtime_error("Bad USB packet");
        length += p.length;
        actual += p.actual;
      }
      if (count > 0 && (length != t->length || actual != t->actual))
        throw std::runtime_error("Bad USB packets");
      t->data.assign(data, data + left);
      left = 0;
      return t;
    }
  };

  // The side that has the device

  class UsbGiver {
  public:
    UsbGiver(DeviceForwarder* forwarder, uint32_t session,
             std::unique_ptr<usb::Source> source);
    ~UsbGiver();

    void message(uint8_t type, WireReader* in);

  private:
    struct Stream {
      uint32_t id;
      bool running;
      unsigned inFlight, errors;
      std::vector<std::shared_ptr<usb::Transfer>> transfers;
    };
    struct Player {
      unsigned inFlight;            // without the silence
      double inFlightMs;
      uint32_t done;
    };

    void completed(const std::shared_ptr<usb::Transfer>& transfer);
    void control(const std::shared_ptr<usb::Transfer>& transfer);
    void startStream(const std::shared_ptr<usb::Transfer>& sample);
    void stopStream(uint8_t endpoint);
    void stopInterface(int interface);
    void play(const std::shared_ptr<usb::Transfer>& transfer);
    double duration(const usb::Transfer& transfer);

    DeviceForwarder* forwarder;
    uint32_t session;
    std::unique_ptr<usb::Source> source;
    std::vector<usb::Endpoint> endpoints;

    std::mutex mutex;
    std::condition_variable drained;
    bool gone;
    std::map<uint32_t, std::shared_ptr<usb::Transfer>> active;
    std::map<uint8_t, Stream> streams;
    std::map<uint8_t, Player> players;
  };

  // The side that uses it

  class UsbTaker {
  public:
    // Takes over the socket
    UsbTaker(DeviceForwarder* forwarder, uint32_t session, int fd,
             uint8_t speed, const std::vector<uint8_t>& deviceDescriptor,
             const std::vector<std::vector<uint8_t>>& configurations);
    ~UsbTaker();

    void message(uint8_t type, WireReader* in);

  private:
    typedef std::chrono::steady_clock Clock;
    typedef std::shared_ptr<usb::Transfer> TransferPtr;

    struct Stream {
      uint32_t id;                  // 0 when nothing is being read
      std::deque<TransferPtr> waiting, buffer;
      size_t packet, offset;        // in the front of the buffer
      size_t packets;               // in the buffer
      Clock::time_point used;
    };
    struct Player {
      std::deque<TransferPtr> waiting;
      Clock::time_point due;
      uint32_t sent, done;
      double target;                // how much is on the way, smoothed
    };

    void read();
    void tick();
    bool readAll(void* data, size_t length);
    void submit(const TransferPtr& transfer);
    void unlink(uint32_t sequence, uint32_t victim);
    void reply(const usb::Transfer& transfer);
    void write(const std::vector<uint8_t>& data);
    void feed(uint8_t endpoint, Stream* stream);
    void forget(int interface, int endpoint);
    bool describe(usb::Transfer* transfer);
    double packetMs(uint8_t endpoint);
    const usb::Endpoint* find(uint8_t endpoint);

    DeviceForwarder* forwarder;
    uint32_t session;
    int fd;
    uint8_t speed;
    std::vector<uint8_t> deviceDescriptor;
    std::vector<std::vector<uint8_t>> configurations;
    std::vector<usb::Endpoint> endpoints;

    std::thread reader, timer;
    std::mutex mutex;
    std::condition_variable wake;
    bool stopping;
    uint32_t nextStream, frame;
    std::map<uint32_t, TransferPtr> remote;
    std::map<uint8_t, Stream> streams;
    std::map<uint8_t, Player> players;
    std::map<int, int> alternates;
  };

}

#endif
