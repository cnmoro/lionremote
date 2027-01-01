/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// A USB device without hardware. What isn't USB here, such as a gamepad with
// Bluetooth or the microphone of a phone, can be forwarded like this to every
// computer that can use USB devices of others.

#ifndef __RFB_USBEMULATED_H__
#define __RFB_USBEMULATED_H__

#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

#include <rfb/Usb.h>

namespace rfb {

  class UsbEmulated : public usb::Source {
  public:
    ~UsbEmulated();

    void submit(std::shared_ptr<usb::Transfer> transfer) override;
    void cancel(const std::shared_ptr<usb::Transfer>& transfer) override;
    int setConfiguration(int value) override;
    int setInterface(int number, int alternate) override;
    int clearHalt(uint8_t endpoint) override;

  protected:
    // strings are for the numbers from 1 in the descriptors
    UsbEmulated(uint8_t speed, const std::vector<uint8_t>& deviceDescriptor,
                const std::vector<uint8_t>& configuration,
                const std::vector<std::string>& strings);

    // For everything that isn't about the descriptors. data is what came with
    // it, or takes the answer. Returns a usb::Outcome.
    virtual int request(const uint8_t* setup, std::vector<uint8_t>* data);
    virtual void interfaceChanged(int /*number*/, int /*alternate*/) {}
    virtual void received(uint8_t /*endpoint*/,
                          const std::vector<uint8_t>& /*data*/) {}

    // Something for an endpoint that isn't isochronous. When nobody reads, only
    // the newest few are kept.
    void give(uint8_t endpoint, const std::vector<uint8_t>& data);

  private:
    typedef std::shared_ptr<usb::Transfer> TransferPtr;

    void run();
    void answer(const TransferPtr& transfer);
    void match(uint8_t endpoint);
    void done(const TransferPtr& transfer);

    std::vector<std::string> strings;
    std::mutex mutex;
    std::condition_variable wake;
    std::thread thread;
    bool stop;
    uint8_t current;
    std::map<int, int> alternates;
    std::deque<TransferPtr> incoming, finished;
    std::map<uint8_t, std::deque<TransferPtr>> waiting;
    std::map<uint8_t, std::deque<std::vector<uint8_t>>> offered;
  };

  // A gamepad with two sticks, two triggers, a hat and 16 buttons
  class UsbGamepad : public UsbEmulated {
  public:
    struct State {
      int8_t x, y, rx, ry;
      uint8_t left, right;          // the triggers
      uint8_t hat;                  // 0 to 7 from the top, or 8
      uint16_t buttons;
    };

    UsbGamepad(const std::string& name);
    void set(const State& state);

  protected:
    int request(const uint8_t* setup, std::vector<uint8_t>* data) override;

  private:
    std::mutex stateMutex;
    std::vector<uint8_t> report;
  };

}

#endif
