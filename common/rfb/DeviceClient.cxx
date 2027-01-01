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
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#define errorNumber errno
#endif

#include <string.h>

#include <chrono>
#include <stdexcept>

#include <core/Exception.h>
#include <core/LogWriter.h>
#include <core/i18n.h>

#include <rfb/DeviceClient.h>

using namespace rfb;

static core::LogWriter vlog("DeviceClient");

static const double timeout = 8;

static double seconds()
{
  return std::chrono::duration<double>(
    std::chrono::steady_clock::now().time_since_epoch()).count();
}

DeviceClient::DeviceClient()
  : stopping(false), busy(false), offered(false), used(false), offer(),
    tried()
{
}

DeviceClient::~DeviceClient()
{
  stopping = true;
  if (thread.joinable())
    thread.join();
  current.reset();
}

void DeviceClient::setOffer(const DeviceOffer& offer_)
{
  {
    std::lock_guard<std::mutex> lock(mutex);
    offer = offer_;
    offered = true;
    used = false;
  }
  if (changed)
    changed();
}

void DeviceClient::connect(int sessionSocket)
{
  struct sockaddr_storage peer;
  socklen_t length = sizeof(peer);

  {
    std::lock_guard<std::mutex> lock(mutex);
    if (busy || !offered || used || (current && current->connected()))
      return;
    if (getpeername(sessionSocket, (struct sockaddr*)&peer, &length) != 0) {
      error = core::socket_error("getpeername", errorNumber).what();
      return;
    }
    address.assign((uint8_t*)&peer, (uint8_t*)&peer + length);
    error.clear();
    tried = offer;
    busy = true;
  }
  if (thread.joinable())
    thread.join();
  thread = std::thread([this]() { run(); });
}

DeviceClient::State DeviceClient::state(std::string* reason)
{
  std::lock_guard<std::mutex> lock(mutex);

  if (busy)
    return Connecting;
  if (current && current->connected())
    return Connected;
  if (!error.empty() || current) {
    if (reason)
      *reason = !error.empty() ? error :
                _("The connection for devices was lost");
    return Failed;
  }
  return offered ? Idle : Unavailable;
}

std::shared_ptr<DeviceForwarder> DeviceClient::forwarder()
{
  std::lock_guard<std::mutex> lock(mutex);
  return current;
}

void DeviceClient::run()
{
  std::string problem;

  try {
    open();
  } catch (std::exception& e) {
    vlog.error("%s", e.what());
    problem = e.what();
  }
  {
    std::lock_guard<std::mutex> lock(mutex);
    error = problem;
    busy = false;
  }
  if (changed && !stopping)
    changed();
}

// In short steps, so that the end of the session doesn't have to wait
bool DeviceClient::wait(int fd, bool write, double deadline)
{
  while (!stopping && seconds() < deadline) {
    struct pollfd p;
    memset(&p, 0, sizeof(p));
    p.fd = fd;
    p.events = write ? POLLOUT : POLLIN;
    if (poll(&p, 1, 50) > 0)
      return true;
  }
  return false;
}

void DeviceClient::open()
{
  const struct sockaddr* peer = (const struct sockaddr*)address.data();
  double deadline = seconds() + timeout;
  std::shared_ptr<DeviceForwarder> forwarder, old;
  int fd, result = 0;
  socklen_t length = sizeof(result);

  {
    std::lock_guard<std::mutex> lock(mutex);
    old.swap(current);
  }
  old.reset();

  fd = socket(peer->sa_family, SOCK_STREAM, 0);
  if (fd < 0)
    throw core::socket_error("socket", errorNumber);

  try {
    char version[12];
    size_t have = 0;
    std::string hello(deviceChannelGreeting);

#ifdef WIN32
    u_long one = 1;
    ioctlsocket(fd, FIONBIO, &one);
#else
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
#endif

    if (::connect(fd, peer, address.size()) != 0) {
      int e = errorNumber;
#ifdef WIN32
      if (e != WSAEWOULDBLOCK)
#else
      if (e != EINPROGRESS)
#endif
        throw core::socket_error(_("Can't connect for devices"), e);
      if (!wait(fd, true, deadline))
        throw std::runtime_error(_("The server doesn't answer"));
      if (getsockopt(fd, SOL_SOCKET, SO_ERROR, (char*)&result, &length) != 0)
        result = errorNumber;
      if (result != 0)
        throw core::socket_error(_("Can't connect for devices"), result);
    }

    while (have < sizeof(version)) {
      if (!wait(fd, false, deadline))
        throw std::runtime_error(_("The server doesn't answer"));
      int n = recv(fd, version + have, sizeof(version) - have, 0);
      if (n <= 0)
        throw std::runtime_error(_("The server closed the connection for "
                                   "devices"));
      have += n;
    }
    if (memcmp(version, "RFB ", 4) != 0)
      throw std::runtime_error(_("The server doesn't answer"));

    // Never too much for a new socket
    hello.append((const char*)tried.token, sizeof(tried.token));
    if (send(fd, hello.data(), hello.size(), 0) != (int)hello.size())
      throw core::socket_error("send", errorNumber);
  } catch (...) {
    DeviceChannel::closeSocket(fd);
    throw;
  }

  forwarder.reset(new DeviceForwarder(false, std::unique_ptr<DeviceChannel>(
    new DeviceChannel(fd, tried.clientKey, tried.serverKey))));
  forwarder->changed = [this]() {
    if (changed && !stopping)
      changed();
  };
  forwarder->run();
  while (!forwarder->ready()) {
    if (stopping)
      return;
    if (!forwarder->connected())
      throw std::runtime_error(_("The server refused the connection for "
                                 "devices"));
    if (seconds() > deadline)
      throw std::runtime_error(_("The server doesn't answer"));
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  // The server has sent something with these keys
  std::lock_guard<std::mutex> lock(mutex);
  if (memcmp(tried.token, offer.token, sizeof(offer.token)) == 0)
    used = true;
  current = forwarder;
}
