/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Devices of one computer, used on the other, over a DeviceChannel. Both ends
// are the same, except that only the user of the client decides what is
// forwarded: the server can't take a device from the client, or plug one in
// there, without having been asked to.
//
// USB devices are forwarded as they are. The computer with the virtual
// device has the driver, and the other one only passes on the transfers.
//
// USB/IP waits for the network each time that a driver wants to read, so a
// gamepad gives no more than one report per round trip. Here, the side with
// the device begins to read when the driver does, and then goes on for
// itself. What it gets is sent at once, and answers what the driver reads on
// the other side, which makes the delay that of one direction.

#ifndef __RFB_DEVICEFORWARDER_H__
#define __RFB_DEVICEFORWARDER_H__

#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <rfb/DeviceChannel.h>
#include <rfb/Usb.h>

namespace rfb {

  class UsbGiver;
  class UsbTaker;

  class DeviceForwarder {
  public:
    struct Device {
      enum State { Idle, Starting, Active };
      usb::Info info;
      State state;
      std::string error;            // why it stopped, or didn't start
    };
    struct Side {
      bool sends, receives;
      std::string sendProblem, receiveProblem;
      std::vector<Device> devices;
    };

    DeviceForwarder(bool server, std::unique_ptr<DeviceChannel> channel);
    ~DeviceForwarder();

    bool connected();
    // The other side has answered
    bool ready();
    // The devices of this computer, or of the other one
    Side side(bool remote);

    // Makes a device usable on the other computer than its own
    void start(bool remote, const std::string& id);
    void stop(bool remote, const std::string& id);

    // Called from another thread when something above is different. Set it
    // before run().
    std::function<void()> changed;
    void run();

  private:
    friend class UsbGiver;
    friend class UsbTaker;

    void message(const uint8_t* data, size_t length);
    void closed();
    void housekeeping();
    void send(std::vector<uint8_t> message);
    size_t queued() { return channel->queued(); }
    void sendSide();
    void give(const std::string& id);
    void take(uint32_t session, const std::string& id, const std::string& name,
              uint8_t speed, const std::vector<uint8_t>& deviceDescriptor,
              const std::vector<std::vector<uint8_t>>& configurations);
    // Ends a session, a bit later and from the thread of the housekeeper
    void end(uint32_t session, const std::string& error, bool tell);
    void later(std::function<void()> task);
    bool sideChanged();
    void setState(bool remote, const std::string& id, Device::State state,
                  const std::string& error);
    void tellChanged();

    bool server;
    std::unique_ptr<DeviceChannel> channel;
    std::thread housekeeper;

    std::mutex mutex;
    std::condition_variable wake;
    bool stopping, isConnected, heard;
    Side sides[2];                  // here, there
    uint32_t nextSession;
    std::deque<std::function<void()>> tasks;
    std::set<std::string> wanted;   // what the client has asked for
    std::map<uint32_t, std::shared_ptr<UsbGiver>> givers;
    std::map<uint32_t, std::shared_ptr<UsbTaker>> takers;
    // The bool is true for devices of the other side
    std::map<uint32_t, std::pair<bool, std::string>> sessionDevices;
  };

}

#endif
