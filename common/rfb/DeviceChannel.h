/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// The connection that forwarded devices have for themselves, so that the
// screen and the devices never wait for each other.
//
// The server gives a token and two keys to the client over the RFB
// connection. The client then connects to the same port again, and answers
// the version of the server with deviceChannelGreeting and the token instead
// of a version. From then on there are only messages, in both directions:
// u32 length, and that many bytes sealed with AES-128-GCM, tag included.

#ifndef __RFB_DEVICECHANNEL_H__
#define __RFB_DEVICECHANNEL_H__

#include <stddef.h>
#include <stdint.h>

#include <functional>
#include <memory>
#include <vector>

namespace rfb {

  // As long as the version of RFB
  static const char deviceChannelGreeting[] = "LIONDEV 001\n";
  static const size_t deviceTokenSize = 16;
  static const size_t deviceKeySize = 16;

  struct DeviceOffer {
    uint8_t token[deviceTokenSize];
    uint8_t serverKey[deviceKeySize];   // for what the server sends
    uint8_t clientKey[deviceKeySize];
  };

  class DeviceChannel {
  public:
    typedef std::function<void(const uint8_t* data, size_t length)> Receive;

    // Takes over the socket. The callbacks come from a thread of the channel,
    // which starts with start().
    DeviceChannel(int fd, const uint8_t* sendKey, const uint8_t* receiveKey);
    // Must not be called from a callback
    ~DeviceChannel();

    void start(Receive receive, std::function<void()> closed);

    // Can be called from every thread, and never waits
    void send(std::vector<uint8_t> message);
    // How many bytes are still waiting here
    size_t queued() const;
    void close();
    // Waits until there can't be another callback. Not from a callback.
    void join();

    // For a socket that never got a channel
    static void closeSocket(int fd);

    static const size_t maxMessage = 4 * 1024 * 1024;

  private:
    struct State;
    std::unique_ptr<State> state;
  };

}

#endif
