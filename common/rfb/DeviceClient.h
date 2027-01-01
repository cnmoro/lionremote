/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// The client's end of the connection for devices. It is only made when the
// user wants to see the devices, as the other side gets to know which ones
// there are here.

#ifndef __RFB_DEVICECLIENT_H__
#define __RFB_DEVICECLIENT_H__

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include <rfb/DeviceChannel.h>
#include <rfb/DeviceForwarder.h>

namespace rfb {

  class DeviceClient {
  public:
    enum State { Unavailable, Idle, Connecting, Connected, Failed };

    DeviceClient();
    ~DeviceClient();

    // What the server gave for the next connection
    void setOffer(const DeviceOffer& offer);

    // Connects to where the socket is connected to, unless that is already
    // done or going on. Doesn't wait.
    void connect(int sessionSocket);

    // The reason is only for Failed
    State state(std::string* reason);

    // Is there once the state was Connected
    std::shared_ptr<DeviceForwarder> forwarder();

    // Called from other threads when something is different. Set it before
    // connect().
    std::function<void()> changed;

  private:
    void run();
    bool wait(int fd, bool write, double deadline);
    void open();

    std::mutex mutex;
    std::thread thread;
    std::atomic<bool> stopping;
    bool busy;
    bool offered, used;             // used: for a connection that worked
    DeviceOffer offer, tried;
    std::string error;
    std::vector<uint8_t> address;
    std::shared_ptr<DeviceForwarder> current;
  };

}

#endif
