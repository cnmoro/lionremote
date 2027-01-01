/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// USB devices, as far as forwarding needs them. See DeviceForwarder.h.

#ifndef __RFB_USB_H__
#define __RFB_USB_H__

#include <stddef.h>
#include <stdint.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace rfb {

  namespace usb {

    // The values of bmAttributes
    enum Type { Control = 0, Isochronous = 1, Bulk = 2, Interrupt = 3 };

    // The values of USB/IP, which are those of Linux
    enum Speed { SpeedUnknown = 0, SpeedLow = 1, SpeedFull = 2, SpeedHigh = 3,
                 SpeedSuper = 5, SpeedSuperPlus = 6 };

    // Errors are those of Linux on every system, as in USB/IP
    enum Outcome { StatusOk = 0, StatusNoDevice = -19, StatusStall = -32,
                  StatusCrossed = -18, StatusProtocol = -71,
                  StatusOverflow = -75, StatusCancelled = -104,
                  StatusShutdown = -108, StatusTimeout = -110,
                  StatusShort = -121 };

    enum Flags { ShortNotOk = 1, ZeroPacket = 2 };

    struct Info {
      // Identifies the device on its computer for as long as it is plugged in
      std::string id;
      std::string name;
      uint16_t vendor, product;
      // The class of the device, or of its most telling interface
      uint8_t deviceClass;
      uint8_t speed;
      // Why it can't be forwarded, if it can't
      std::string problem;
    };

    struct Packet {
      uint32_t length, actual;
      int32_t status;
    };

    struct Transfer {
      uint32_t id;
      uint8_t endpoint;             // 0x80 is set when the device sends
      uint8_t type;
      uint8_t flags;
      uint8_t setup[8];
      uint32_t length;
      int32_t status;
      uint32_t actual;
      // Isochronous. In data that was received there is nothing between the
      // packets, even if they weren't full.
      std::vector<Packet> packets;
      std::vector<uint8_t> data;

      Transfer() : id(0), endpoint(0), type(Control), flags(0), setup(),
                   length(0), status(0), actual(0) {}
      bool in() const { return endpoint & 0x80; }
    };

    struct Endpoint {
      uint8_t address, type, interval;
      uint8_t configuration, number, alternate;
      uint16_t maxPacket;           // as in the descriptor
      uint8_t interfaceClass, interfaceSubClass, interfaceProtocol;
    };

    // All endpoints in a configuration descriptor. It can come from a
    // device that lies.
    std::vector<Endpoint> parseConfiguration(const std::vector<uint8_t>& data);

    // An opened device on this computer

    class Source {
    public:
      virtual ~Source() {}

      uint8_t speed;
      std::vector<uint8_t> deviceDescriptor;
      std::vector<std::vector<uint8_t>> configurations;

      // Transfers of one endpoint are done in order. completed() is called
      // from another thread, once for each, also after cancel().
      virtual void submit(std::shared_ptr<Transfer> transfer) = 0;
      virtual void cancel(const std::shared_ptr<Transfer>& transfer) = 0;
      std::function<void(const std::shared_ptr<Transfer>&)> completed;

      // These wait for the device. The transfers of the endpoints that are
      // concerned have been cancelled.
      virtual int setConfiguration(int value) = 0;
      virtual int setInterface(int number, int alternate) = 0;
      virtual int clearHalt(uint8_t endpoint) = 0;
    };

    // Whether this computer can send devices. The reason is for the user.
    bool canSend(std::string* reason);
    std::vector<Info> list();
    // Throws if it doesn't work
    std::unique_ptr<Source> open(const std::string& id);

    // A device that only exists in this program. It is listed with the others.
    struct Emulation {
      Info info;
      std::function<std::unique_ptr<Source>()> open;
    };
    void setEmulations(const std::vector<Emulation>& emulations);
    std::vector<Info> emulated();
    // Returns nothing if there isn't one with this id
    std::unique_ptr<Source> openEmulated(const std::string& id);

    // A virtual device on this computer. What the system wants from it can be
    // read from the socket, as URBs of USB/IP.

    bool canReceive(std::string* reason);
    // Throws if it doesn't work
    int plug(uint8_t speed, const std::vector<uint8_t>& deviceDescriptor,
             const std::vector<std::vector<uint8_t>>& configurations,
             const std::string& name);
    // Has to be called before the socket is closed
    void unplug(int fd);

#ifdef __ANDROID__
    // Android only gives out devices that the user has allowed
    void setDevices(const std::vector<Info>& devices,
                    std::function<int(const std::string& id)> open);
#endif

  }

}

#endif
