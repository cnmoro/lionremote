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
#include <ws2tcpip.h>
#define errorNumber WSAGetLastError()
#define poll WSAPoll
#define SHUT_RDWR SD_BOTH
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#define errorNumber errno
#define closesocket close
#endif

#include <string.h>

#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>

#include <core/Exception.h>
#include <core/LogWriter.h>
#include <core/i18n.h>
#include <core/string.h>

#include <rdr/RandomStream.h>

#include <rfb/UsbIp.h>

using namespace rfb;

static core::LogWriter vlog("UsbIp");

enum { cmdSubmit = 1, cmdUnlink = 2, retSubmit = 3, retUnlink = 4 };
enum { opImport = 0x03, opList = 0x05, opRequest = 0x8000 };
// Of Linux
enum { urbShortNotOk = 0x01, urbIsoAsap = 0x02, urbZeroPacket = 0x40,
       urbDirIn = 0x200 };
static const int version = 0x0111;
static const size_t headerSize = 48, packetSize = 16, deviceSize = 312;
static const size_t maxTransfer = 64 * 1024 * 1024;

static uint32_t get32(const uint8_t* p)
{
  return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

static uint16_t get16(const uint8_t* p)
{
  return p[0] << 8 | p[1];
}

static void put32(std::vector<uint8_t>* out, uint32_t v)
{
  for (int i = 24; i >= 0; i -= 8)
    out->push_back(v >> i);
}

static void put16(std::vector<uint8_t>* out, uint16_t v)
{
  out->push_back(v >> 8);
  out->push_back(v);
}

static void putText(std::vector<uint8_t>* out, const std::string& text,
                    size_t size)
{
  size_t start = out->size();
  out->insert(out->end(), text.begin(), text.end());
  out->resize(start + size);
}

static bool readAll(int fd, void* data, size_t length)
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

static bool writeAll(int fd, const std::vector<uint8_t>& data)
{
  size_t sent = 0;

  while (sent < data.size()) {
#ifdef MSG_NOSIGNAL
    int flags = MSG_NOSIGNAL;
#else
    int flags = 0;
#endif
    int n = send(fd, (const char*)data.data() + sent, data.size() - sent,
                 flags);
#ifndef WIN32
    if (n < 0 && errno == EINTR)
      continue;
#endif
    if (n <= 0)
      return false;
    sent += n;
  }
  return true;
}

static void setTimeout(int fd, int seconds)
{
#ifdef WIN32
  DWORD value = seconds * 1000;
#else
  struct timeval value = { seconds, 0 };
#endif
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char*)&value, sizeof(value));
}

static void setOptions(int fd)
{
  int one = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
#ifdef SO_NOSIGPIPE
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
}

static struct sockaddr_in loopback(int port)
{
  struct sockaddr_in address;

  memset(&address, 0, sizeof(address));
  address.sin_family = AF_INET;
  address.sin_port = htons(port);
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  return address;
}

// A device of a server

namespace {

  class UsbIpSource : public usb::Source {
  public:
    UsbIpSource(int fd, const uint8_t* device);
    std::function<void()> closed;
    ~UsbIpSource();

    void submit(std::shared_ptr<usb::Transfer> transfer) override;
    void cancel(const std::shared_ptr<usb::Transfer>& transfer) override;
    int setConfiguration(int value) override;
    int setInterface(int number, int alternate) override;
    int clearHalt(uint8_t endpoint) override;

  private:
    typedef std::shared_ptr<usb::Transfer> TransferPtr;

    void read();
    bool readAnswer();
    void finish(uint32_t sequence, int32_t status);
    int interval(const usb::Transfer& transfer);
    int control(uint8_t type, uint8_t request, uint16_t value, uint16_t index,
                uint16_t length, std::vector<uint8_t>* data);
    std::vector<uint8_t> descriptor(uint8_t type, uint8_t index,
                                    uint16_t length);

    int fd;
    uint32_t id;
    std::vector<usb::Endpoint> endpoints;
    std::thread thread;

    std::mutex writing;
    std::mutex mutex;
    std::condition_variable wake;
    bool stop, lost;
    uint32_t nextSequence;
    std::map<uint32_t, TransferPtr> jobs;
    std::map<uint32_t, uint32_t> unlinks; // theirs and that of the transfer
    TransferPtr waiting;                  // for control()
    bool waitingDone;
  };

}

UsbIpSource::UsbIpSource(int fd_, const uint8_t* device)
  : fd(fd_), stop(false), lost(false), nextSequence(1), waitingDone(false)
{
  id = get32(device + 288) << 16 | get32(device + 292);
  speed = get32(device + 296);
  if (speed < usb::SpeedLow || speed > usb::SpeedSuperPlus)
    speed = usb::SpeedHigh;
  thread = std::thread([this]() { read(); });

  try {
    deviceDescriptor = descriptor(1, 0, 18);
    if (deviceDescriptor.size() != 18)
      throw std::runtime_error(_("The device doesn't answer"));
    for (int i = 0; i < deviceDescriptor[17]; i++) {
      std::vector<uint8_t> start = descriptor(2, i, 9), all;
      if (start.size() != 9)
        throw std::runtime_error(_("The device doesn't answer"));
      all = descriptor(2, i, start[2] | start[3] << 8);
      std::vector<usb::Endpoint> more = usb::parseConfiguration(all);
      endpoints.insert(endpoints.end(), more.begin(), more.end());
      configurations.push_back(all);
    }
  } catch (...) {
    {
      std::lock_guard<std::mutex> lock(mutex);
      stop = true;
      wake.notify_all();
    }
    shutdown(fd, SHUT_RDWR);
    thread.join();
    closesocket(fd);
    throw;
  }
}

UsbIpSource::~UsbIpSource()
{
  std::vector<TransferPtr> left;

  {
    std::lock_guard<std::mutex> lock(mutex);
    for (const auto& j : jobs)
      left.push_back(j.second);
  }
  for (const TransferPtr& t : left)
    cancel(t);
  {
    std::unique_lock<std::mutex> lock(mutex);
    // Those who wait for a transfer get it back from the thread
    wake.wait_for(lock, std::chrono::seconds(2),
                  [this]() { return jobs.empty(); });
    stop = true;
    wake.notify_all();
  }
  shutdown(fd, SHUT_RDWR);
  thread.join();
  closesocket(fd);
  if (closed)
    closed();
}

// What Linux has in an URB, which is not what is in the descriptor
int UsbIpSource::interval(const usb::Transfer& transfer)
{
  if (transfer.type != usb::Interrupt && transfer.type != usb::Isochronous)
    return 0;
  for (const usb::Endpoint& e : endpoints) {
    if (e.address != transfer.endpoint || e.interval < 1)
      continue;
    if (transfer.type == usb::Interrupt && speed < usb::SpeedHigh)
      return e.interval;
    return 1 << ((e.interval > 16 ? 16 : e.interval) - 1);
  }
  return 1;
}

void UsbIpSource::submit(TransferPtr t)
{
  std::vector<uint8_t> out;
  uint32_t sequence, flags = 0, offset = 0;

  {
    std::lock_guard<std::mutex> lock(mutex);
    sequence = nextSequence++;
    jobs[sequence] = t;
    // The thread finishes it
    wake.notify_all();
    if (lost)
      return;
  }

  if (t->in())
    flags |= urbDirIn;
  if (t->flags & usb::ShortNotOk)
    flags |= urbShortNotOk;
  if (t->flags & usb::ZeroPacket)
    flags |= urbZeroPacket;
  if (t->type == usb::Isochronous)
    flags |= urbIsoAsap;

  out.reserve(headerSize + t->data.size() + t->packets.size() * packetSize);
  put32(&out, cmdSubmit);
  put32(&out, sequence);
  put32(&out, id);
  put32(&out, t->in() ? 1 : 0);
  put32(&out, t->endpoint & 15);
  put32(&out, flags);
  put32(&out, t->length);
  put32(&out, 0);
  put32(&out, t->packets.size());
  put32(&out, interval(*t));
  out.insert(out.end(), t->setup, t->setup + 8);
  if (!t->in()) {
    out.insert(out.end(), t->data.begin(), t->data.end());
    out.resize(headerSize + t->length);
  }
  for (const usb::Packet& p : t->packets) {
    put32(&out, offset);
    put32(&out, p.length);
    put32(&out, 0);
    put32(&out, 0);
    offset += p.length;
  }

  // If this fails, the thread notices it as well
  std::lock_guard<std::mutex> lock(writing);
  writeAll(fd, out);
}

void UsbIpSource::cancel(const TransferPtr& transfer)
{
  std::vector<uint8_t> out;

  {
    std::lock_guard<std::mutex> lock(mutex);
    uint32_t target = 0, sequence;
    for (const auto& j : jobs) {
      if (j.second == transfer)
        target = j.first;
    }
    if (target == 0 || lost)
      return;
    sequence = nextSequence++;
    unlinks[sequence] = target;
    put32(&out, cmdUnlink);
    put32(&out, sequence);
    put32(&out, id);
    put32(&out, 0);
    put32(&out, 0);
    put32(&out, target);
    out.resize(headerSize);
  }

  std::lock_guard<std::mutex> lock(writing);
  writeAll(fd, out);
}

void UsbIpSource::finish(uint32_t sequence, int32_t status)
{
  TransferPtr t;

  {
    std::lock_guard<std::mutex> lock(mutex);
    std::map<uint32_t, TransferPtr>::iterator j = jobs.find(sequence);
    if (j == jobs.end())
      return;
    t = j->second;
    jobs.erase(j);
    t->status = status;
    wake.notify_all();
    if (t == waiting) {
      waitingDone = true;
      return;
    }
  }
  if (completed)
    completed(t);
}

bool UsbIpSource::readAnswer()
{
  uint8_t header[headerSize];
  uint32_t command, sequence;
  TransferPtr t;

  if (!readAll(fd, header, sizeof(header)))
    return false;
  command = get32(header);
  sequence = get32(header + 4);

  if (command == retUnlink) {
    uint32_t target = 0;
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (unlinks.count(sequence)) {
        target = unlinks[sequence];
        unlinks.erase(sequence);
      }
    }
    // It was done before that, if it isn't there anymore
    finish(target, usb::StatusCancelled);
    return true;
  }
  if (command != retSubmit) {
    vlog.error("Unknown answer %u", command);
    return false;
  }

  {
    std::lock_guard<std::mutex> lock(mutex);
    if (jobs.count(sequence))
      t = jobs[sequence];
  }
  if (!t) {
    vlog.error("Answer to something that wasn't asked");
    return false;
  }

  t->actual = get32(header + 24);
  if (t->actual > t->length || t->actual > maxTransfer)
    return false;
  if (t->in()) {
    t->data.resize(t->actual);
    if (t->actual > 0 && !readAll(fd, t->data.data(), t->actual))
      return false;
  }
  if (!t->packets.empty()) {
    std::vector<uint8_t> packets(t->packets.size() * packetSize);
    if (get32(header + 32) != t->packets.size() ||
        !readAll(fd, packets.data(), packets.size()))
      return false;
    for (size_t i = 0; i < t->packets.size(); i++) {
      uint32_t actual = get32(&packets[i * packetSize + 8]);
      if (actual > t->packets[i].length)
        return false;
      t->packets[i].actual = actual;
      t->packets[i].status = (int32_t)get32(&packets[i * packetSize + 12]);
    }
  }
  int32_t status = (int32_t)get32(header + 20);
  // ENOENT and ESHUTDOWN: what was under way when an interface was changed.
  // The device isn't gone because of that.
  if (status == -2 || status == usb::StatusShutdown)
    status = usb::StatusCancelled;
  finish(sequence, status);
  return true;
}

void UsbIpSource::read()
{
  while (readAnswer())
    ;

  // Whatever is asked for now, there is no device
  while (true) {
    uint32_t sequence;
    {
      std::unique_lock<std::mutex> lock(mutex);
      lost = true;
      wake.wait(lock, [this]() { return stop || !jobs.empty(); });
      if (jobs.empty())
        return;
      sequence = jobs.begin()->first;
    }
    finish(sequence, usb::StatusNoDevice);
  }
}

// Only one of these at a time
int UsbIpSource::control(uint8_t type, uint8_t request, uint16_t value,
                         uint16_t index, uint16_t length,
                         std::vector<uint8_t>* data)
{
  TransferPtr t(new usb::Transfer());

  t->endpoint = type & 0x80;
  t->length = length;
  t->setup[0] = type;
  t->setup[1] = request;
  t->setup[2] = value;
  t->setup[3] = value >> 8;
  t->setup[4] = index;
  t->setup[5] = index >> 8;
  t->setup[6] = length;
  t->setup[7] = length >> 8;
  {
    std::lock_guard<std::mutex> lock(mutex);
    waiting = t;
    waitingDone = false;
  }
  submit(t);

  std::unique_lock<std::mutex> lock(mutex);
  if (!wake.wait_for(lock, std::chrono::seconds(5),
                     [this]() { return waitingDone; })) {
    lock.unlock();
    cancel(t);
    lock.lock();
    if (!wake.wait_for(lock, std::chrono::seconds(1),
                       [this]() { return waitingDone; }))
      return usb::StatusTimeout;
  }
  waiting.reset();
  if (t->status == 0 && data)
    *data = t->data;
  return t->status;
}

std::vector<uint8_t> UsbIpSource::descriptor(uint8_t type, uint8_t index,
                                             uint16_t length)
{
  std::vector<uint8_t> data;
  control(0x80, 6, type << 8 | index, 0, length, &data);
  return data;
}

int UsbIpSource::setConfiguration(int value)
{
  return control(0, 9, value, 0, 0, nullptr);
}

int UsbIpSource::setInterface(int number, int alternate)
{
  return control(1, 11, alternate, number, 0, nullptr);
}

int UsbIpSource::clearHalt(uint8_t endpoint)
{
  return control(2, 1, 0, endpoint, 0, nullptr);
}

std::unique_ptr<usb::Source> rfb::usbIpOpen(int port,
                                            const std::string& busId,
                                            std::function<void()> closed)
{
  struct sockaddr_in address = loopback(port);
  std::vector<uint8_t> out;
  uint8_t start[8], device[deviceSize];
  int fd = socket(AF_INET, SOCK_STREAM, 0);

  if (fd < 0)
    throw core::socket_error("socket", errorNumber);
#ifndef WIN32
  fcntl(fd, F_SETFD, FD_CLOEXEC);
#endif
  put16(&out, version);
  put16(&out, opRequest | opImport);
  put32(&out, 0);
  putText(&out, busId.substr(0, 31), 32);

  setOptions(fd);
  setTimeout(fd, 15);
  if (connect(fd, (struct sockaddr*)&address, sizeof(address)) != 0 ||
      !writeAll(fd, out) || !readAll(fd, start, sizeof(start)) ||
      get16(start + 2) != opImport) {
    closesocket(fd);
    throw std::runtime_error(_("The USB/IP service of this computer doesn't "
                               "answer"));
  }
  if (get32(start + 4) != 0 || !readAll(fd, device, sizeof(device))) {
    closesocket(fd);
    throw std::runtime_error(_("The USB/IP service of this computer doesn't "
                               "give out the device"));
  }
  setTimeout(fd, 0);
  std::unique_ptr<UsbIpSource> source(new UsbIpSource(fd, device));
  source->closed = closed;
  return std::unique_ptr<usb::Source>(source.release());
}

// A device for a client

static std::vector<uint8_t> describe(const std::string& busId, uint8_t speed,
                                     const std::vector<uint8_t>& d,
                                     const std::vector<std::vector<uint8_t>>&
                                       configurations)
{
  std::vector<uint8_t> out;

  putText(&out, "/lionremote/" + busId, 256);
  putText(&out, busId, 32);
  put32(&out, 1);
  put32(&out, 2);
  put32(&out, speed);
  // Little endian in the descriptor
  for (int at = 8; at < 14; at += 2)
    put16(&out, d[at] | d[at + 1] << 8);
  out.insert(out.end(), d.begin() + 4, d.begin() + 7);
  out.push_back(configurations[0][5]);
  out.push_back(d[17]);
  out.push_back(configurations[0][4]);
  return out;
}

int rfb::usbIpOffer(uint8_t speed, const std::vector<uint8_t>& deviceDescriptor,
                    const std::vector<std::vector<uint8_t>>& configurations,
                    std::function<void(int, const std::string&)> attach,
                    std::function<std::string()> failed)
{
  struct sockaddr_in address = loopback(0);
  socklen_t length = sizeof(address);
  std::string busId, problem;
  std::vector<uint8_t> device;
  rdr::RandomStream random;
  int server, fd = -1;

  if (deviceDescriptor.size() < 18 || configurations.empty() ||
      configurations[0].size() < 9)
    throw std::runtime_error(_("The device has no usable description"));

  // Others on this computer could be faster than the driver, but don't know
  // this number
  if (!random.hasData(4))
    throw std::runtime_error("No random numbers");
  busId = core::format("1-%u", random.readU32() >> 1);
  device = describe(busId, speed, deviceDescriptor, configurations);

  server = socket(AF_INET, SOCK_STREAM, 0);
  if (server < 0)
    throw core::socket_error("socket", errorNumber);
#ifndef WIN32
  fcntl(server, F_SETFD, FD_CLOEXEC);
#endif
  try {
    std::chrono::steady_clock::time_point end =
      std::chrono::steady_clock::now() + std::chrono::seconds(30);

    if (bind(server, (struct sockaddr*)&address, sizeof(address)) != 0 ||
        listen(server, 4) != 0 ||
        getsockname(server, (struct sockaddr*)&address, &length) != 0)
      throw core::socket_error("listen", errorNumber);
    attach(ntohs(address.sin_port), busId);

    while (fd < 0) {
      struct pollfd p;
      uint8_t request[8];
      char wanted[33] = "";
      std::vector<uint8_t> out;

      memset(&p, 0, sizeof(p));
      p.fd = server;
      p.events = POLLIN;
      if (poll(&p, 1, 100) <= 0) {
        problem = failed();
        if (problem.empty() && std::chrono::steady_clock::now() > end)
          problem = _("The driver for virtual USB devices doesn't answer");
        if (!problem.empty())
          throw std::runtime_error(problem);
        continue;
      }
      fd = accept(server, nullptr, nullptr);
      if (fd < 0)
        continue;
#ifndef WIN32
      fcntl(fd, F_SETFD, FD_CLOEXEC);
#endif
      setOptions(fd);
      setTimeout(fd, 5);

      // Some clients want to see a list before
      bool good = readAll(fd, request, sizeof(request));
      int code = good ? get16(request + 2) : 0;
      if (code == (opRequest | opList)) {
        put16(&out, version);
        put16(&out, opList);
        put32(&out, 0);
        put32(&out, 0);
        writeAll(fd, out);
        good = false;
      } else if (code == (opRequest | opImport)) {
        good = readAll(fd, wanted, 32) && busId == wanted;
        put16(&out, version);
        put16(&out, opImport);
        put32(&out, good ? 0 : 1);
        if (good)
          out.insert(out.end(), device.begin(), device.end());
        good = writeAll(fd, out) && good;
      } else {
        good = false;
      }
      if (!good) {
        closesocket(fd);
        fd = -1;
      }
    }
    setTimeout(fd, 0);
  } catch (...) {
    closesocket(server);
    throw;
  }
  closesocket(server);
  return fd;
}
