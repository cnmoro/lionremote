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

#include <core/string.h>

#include <rfb/UsbEmulated.h>

using namespace rfb;

static const size_t maxOffered = 4;

UsbEmulated::UsbEmulated(uint8_t speed_,
                         const std::vector<uint8_t>& deviceDescriptor_,
                         const std::vector<uint8_t>& configuration,
                         const std::vector<std::string>& strings_)
  : strings(strings_), stop(false), current(0)
{
  speed = speed_;
  deviceDescriptor = deviceDescriptor_;
  configurations.push_back(configuration);
  thread = std::thread([this]() { run(); });
}

UsbEmulated::~UsbEmulated()
{
  {
    std::lock_guard<std::mutex> lock(mutex);
    stop = true;
    wake.notify_all();
  }
  thread.join();
}

void UsbEmulated::submit(TransferPtr transfer)
{
  std::lock_guard<std::mutex> lock(mutex);
  incoming.push_back(transfer);
  wake.notify_all();
}

void UsbEmulated::cancel(const TransferPtr& transfer)
{
  std::lock_guard<std::mutex> lock(mutex);

  std::deque<TransferPtr>* queues[2] = { &incoming,
                                         &waiting[transfer->endpoint] };
  for (std::deque<TransferPtr>* queue : queues) {
    std::deque<TransferPtr>::iterator at =
      std::find(queue->begin(), queue->end(), transfer);
    if (at == queue->end())
      continue;
    queue->erase(at);
    transfer->status = usb::StatusCancelled;
    done(transfer);
    return;
  }
}

int UsbEmulated::setConfiguration(int value)
{
  std::lock_guard<std::mutex> lock(mutex);
  current = value;
  alternates.clear();
  return usb::StatusOk;
}

int UsbEmulated::setInterface(int number, int alternate)
{
  {
    std::lock_guard<std::mutex> lock(mutex);
    alternates[number] = alternate;
  }
  interfaceChanged(number, alternate);
  return usb::StatusOk;
}

int UsbEmulated::clearHalt(uint8_t)
{
  return usb::StatusOk;
}

int UsbEmulated::request(const uint8_t*, std::vector<uint8_t>*)
{
  return usb::StatusStall;
}

void UsbEmulated::give(uint8_t endpoint, const std::vector<uint8_t>& data)
{
  std::lock_guard<std::mutex> lock(mutex);
  std::deque<std::vector<uint8_t>>& queue = offered[endpoint];

  queue.push_back(data);
  while (queue.size() > maxOffered)
    queue.pop_front();
  match(endpoint);
}

// The rest is with the lock

void UsbEmulated::done(const TransferPtr& transfer)
{
  finished.push_back(transfer);
  wake.notify_all();
}

void UsbEmulated::match(uint8_t endpoint)
{
  std::deque<std::vector<uint8_t>>& queue = offered[endpoint];
  std::deque<TransferPtr>& readers = waiting[endpoint];

  while (!queue.empty() && !readers.empty()) {
    TransferPtr t = readers.front();
    readers.pop_front();
    t->data = queue.front();
    queue.pop_front();
    if (t->data.size() > t->length)
      t->data.resize(t->length);
    t->actual = t->data.size();
    t->status = usb::StatusOk;
    done(t);
  }
}

void UsbEmulated::run()
{
  std::unique_lock<std::mutex> lock(mutex);

  while (true) {
    TransferPtr t;

    wake.wait(lock, [this]() {
      return stop || !incoming.empty() || !finished.empty();
    });
    if (!finished.empty()) {
      t = finished.front();
      finished.pop_front();
      lock.unlock();
      if (completed)
        completed(t);
      lock.lock();
      continue;
    }
    if (stop)
      return;

    t = incoming.front();
    incoming.pop_front();
    if (t->type == usb::Control) {
      lock.unlock();
      answer(t);
      lock.lock();
      done(t);
    } else if (t->in()) {
      waiting[t->endpoint].push_back(t);
      match(t->endpoint);
    } else {
      lock.unlock();
      received(t->endpoint, t->data);
      lock.lock();
      t->actual = t->length;
      t->status = usb::StatusOk;
      done(t);
    }
  }
}

static std::vector<uint8_t> stringDescriptor(const std::string& text)
{
  std::vector<uint8_t> out(2);
  size_t at = 0;

  while (at < text.size() && out.size() < 250) {
    unsigned ucs;
    size_t n = core::utf8ToUCS4(text.data() + at, text.size() - at, &ucs);
    if (n == 0)
      break;
    at += n;
    if (ucs > 0xffff)
      ucs = '?';
    out.push_back(ucs);
    out.push_back(ucs >> 8);
  }
  out[0] = out.size();
  out[1] = 3;
  return out;
}

void UsbEmulated::answer(const TransferPtr& t)
{
  const uint8_t* s = t->setup;
  std::vector<uint8_t> data;
  int status = usb::StatusOk;

  if (!t->in())
    data = t->data;

  if (s[0] == 0x80 && s[1] == 6 && s[3] == 1) {
    data = deviceDescriptor;
  } else if (s[0] == 0x80 && s[1] == 6 && s[3] == 2 && s[2] == 0) {
    data = configurations[0];
  } else if (s[0] == 0x80 && s[1] == 6 && s[3] == 3 && s[2] == 0) {
    data = { 4, 3, 0x09, 0x04 };
  } else if (s[0] == 0x80 && s[1] == 6 && s[3] == 3 &&
             s[2] <= strings.size()) {
    data = stringDescriptor(strings[s[2] - 1]);
  } else if ((s[0] & 0xe0) == 0x80 && s[1] == 0) {
    data = { 0, 0 };
  } else if (s[0] == 0x80 && s[1] == 8) {
    std::lock_guard<std::mutex> lock(mutex);
    data = { current };
  } else if (s[0] == 0x81 && s[1] == 10) {
    std::lock_guard<std::mutex> lock(mutex);
    data = { (uint8_t)alternates[s[4]] };
  } else if ((s[0] & 0xe0) == 0x00 && (s[1] == 1 || s[1] == 3)) {
    // Features, such as to wake up the computer
  } else {
    status = request(s, &data);
  }

  t->status = status;
  t->actual = 0;
  if (status != usb::StatusOk) {
    t->data.clear();
  } else if (t->in()) {
    if (data.size() > t->length)
      data.resize(t->length);
    t->data = data;
    t->actual = data.size();
  } else {
    t->actual = t->length;
  }
}

// The gamepad

static const uint8_t gamepadReport[] = {
  0x05, 0x01, 0x09, 0x05, 0xa1, 0x01,     // Gamepad
  0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x04,
  0x09, 0x30, 0x09, 0x31, 0x09, 0x33, 0x09, 0x34, 0x81, 0x02, // X Y Rx Ry
  0x15, 0x00, 0x26, 0xff, 0x00, 0x95, 0x02,
  0x09, 0x32, 0x09, 0x35, 0x81, 0x02,     // Z Rz
  0x25, 0x07, 0x35, 0x00, 0x46, 0x3b, 0x01, 0x65, 0x14,
  0x75, 0x04, 0x95, 0x01, 0x09, 0x39, 0x81, 0x42,
  0x65, 0x00, 0x75, 0x04, 0x95, 0x01, 0x81, 0x03,
  0x05, 0x09, 0x19, 0x01, 0x29, 0x10, 0x15, 0x00, 0x25, 0x01,
  0x75, 0x01, 0x95, 0x10, 0x81, 0x02,     // 16 buttons
  0xc0
};

static const uint8_t gamepadIn = 0x81;

static std::vector<uint8_t> gamepadDevice()
{
  // 1209:0001 is for tests, see pid.codes
  return { 18, 1, 0x00, 0x02, 0, 0, 0, 64, 0x09, 0x12, 0x01, 0x00,
           0x00, 0x01, 1, 2, 0, 1 };
}

static std::vector<uint8_t> gamepadConfiguration()
{
  return { 9, 2, 34, 0, 1, 1, 0, 0x80, 50,
           9, 4, 0, 0, 1, 3, 0, 0, 0,
           9, 0x21, 0x11, 0x01, 0, 1, 0x22, sizeof(gamepadReport), 0,
           7, 5, gamepadIn, 3, 16, 0, 1 };
}

UsbGamepad::UsbGamepad(const std::string& name)
  : UsbEmulated(usb::SpeedFull, gamepadDevice(), gamepadConfiguration(),
                { "LionRemote", name }),
    report({ 0, 0, 0, 0, 0, 0, 8, 0, 0 })
{
}

void UsbGamepad::set(const State& s)
{
  std::vector<uint8_t> now = { (uint8_t)s.x, (uint8_t)s.y, (uint8_t)s.rx,
                               (uint8_t)s.ry, s.left, s.right, s.hat,
                               (uint8_t)s.buttons,
                               (uint8_t)(s.buttons >> 8) };
  {
    std::lock_guard<std::mutex> lock(stateMutex);
    if (now == report)
      return;
    report = now;
  }
  give(gamepadIn, now);
}

int UsbGamepad::request(const uint8_t* s, std::vector<uint8_t>* data)
{
  if (s[0] == 0x81 && s[1] == 6 && s[3] == 0x22) {
    data->assign(gamepadReport, gamepadReport + sizeof(gamepadReport));
    return usb::StatusOk;
  }
  if (s[0] == 0x81 && s[1] == 6 && s[3] == 0x21) {
    data->assign(configurations[0].begin() + 18,
                 configurations[0].begin() + 27);
    return usb::StatusOk;
  }
  if (s[0] == 0xa1 && s[1] == 1) {
    std::lock_guard<std::mutex> lock(stateMutex);
    *data = report;
    return usb::StatusOk;
  }
  // How often to repeat
  if (s[0] == 0x21 && (s[1] == 10 || s[1] == 11))
    return usb::StatusOk;
  return usb::StatusStall;
}
