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
#else
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <string.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

#include <nettle/gcm.h>
#include <nettle/version.h>

#include <core/LogWriter.h>

#include <rfb/DeviceChannel.h>

using namespace rfb;

static core::LogWriter vlog("DeviceChannel");

static const size_t tagSize = 16;

namespace {
  struct Cipher {
    gcm_aes128_ctx ctx;
    uint64_t sequence;

    void start(const uint8_t* key) {
      gcm_aes128_set_key(&ctx, key);
      sequence = 0;
    }
    // The length is in the clear, and has to be what the other side sent
    void next(const uint8_t* length) {
      uint8_t iv[GCM_IV_SIZE] = { 'L', 'D', 'e', 'v' };
      for (int i = 0; i < 8; i++)
        iv[4 + i] = sequence >> (56 - i * 8);
      sequence++;
      gcm_aes128_set_iv(&ctx, sizeof(iv), iv);
      gcm_aes128_update(&ctx, 4, length);
    }
    void digest(uint8_t* tag) {
#if NETTLE_VERSION_MAJOR >= 4
      gcm_aes128_digest(&ctx, tag);
#else
      gcm_aes128_digest(&ctx, tagSize, tag);
#endif
    }
  };
}

struct DeviceChannel::State {
  int fd;
  Cipher sealer, opener;
  Receive receive;
  std::function<void()> closed;
  std::thread reader, writer;

  std::mutex mutex;
  std::condition_variable wake;
  std::deque<std::vector<uint8_t>> queue;
  std::atomic<size_t> queued;
  bool stop;

  void read();
  void write();
  bool readAll(uint8_t* data, size_t length);
  void shutdown();
};

DeviceChannel::DeviceChannel(int fd, const uint8_t* sendKey,
                             const uint8_t* receiveKey)
  : state(new State())
{
  int one = 1;

  state->fd = fd;
  state->queued = 0;
  state->stop = false;
  state->sealer.start(sendKey);
  state->opener.start(receiveKey);

#ifdef WIN32
  u_long zero = 0;
  WSAEventSelect(fd, nullptr, 0);
  ioctlsocket(fd, FIONBIO, &zero);
#else
  fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
#endif
  // Fails for a UNIX socket, which doesn't need it
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
  setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, (const char*)&one, sizeof(one));
#ifdef TCP_KEEPIDLE
  int idle = 10, interval = 5, count = 3;
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, (const char*)&idle, sizeof(idle));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, (const char*)&interval,
             sizeof(interval));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, (const char*)&count, sizeof(count));
#endif
#ifdef SO_NOSIGPIPE
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
#if defined(TCP_NOTSENT_LOWAT) && !defined(WIN32)
  // What waits should wait in the queue, where it is known
  int low = 64 * 1024;
  setsockopt(fd, IPPROTO_TCP, TCP_NOTSENT_LOWAT, &low, sizeof(low));
#endif
}

DeviceChannel::~DeviceChannel()
{
  join();
  closeSocket(state->fd);
}

void DeviceChannel::closeSocket(int fd)
{
#ifdef WIN32
  closesocket(fd);
#else
  ::close(fd);
#endif
}

void DeviceChannel::start(Receive receive, std::function<void()> closed)
{
  state->receive = receive;
  state->closed = closed;
  state->reader = std::thread([this]() { state->read(); });
  state->writer = std::thread([this]() { state->write(); });
}

void DeviceChannel::send(std::vector<uint8_t> message)
{
  std::lock_guard<std::mutex> lock(state->mutex);

  if (state->stop)
    return;
  state->queued += message.size();
  state->queue.push_back(std::move(message));
  state->wake.notify_one();
}

size_t DeviceChannel::queued() const
{
  return state->queued;
}

void DeviceChannel::close()
{
  state->shutdown();
}

void DeviceChannel::join()
{
  close();
  if (state->reader.joinable())
    state->reader.join();
  if (state->writer.joinable())
    state->writer.join();
}

void DeviceChannel::State::shutdown()
{
  std::lock_guard<std::mutex> lock(mutex);

  if (stop)
    return;
  stop = true;
#ifdef WIN32
  ::shutdown(fd, SD_BOTH);
#else
  ::shutdown(fd, SHUT_RDWR);
#endif
  wake.notify_all();
}

bool DeviceChannel::State::readAll(uint8_t* data, size_t length)
{
  while (length > 0) {
    int n = recv(fd, (char*)data, length, 0);
#ifndef WIN32
    if (n < 0 && errno == EINTR)
      continue;
#endif
    if (n <= 0)
      return false;
    data += n;
    length -= n;
  }
  return true;
}

void DeviceChannel::State::read()
{
  std::vector<uint8_t> sealed, plain;
  uint8_t header[4], tag[tagSize];

  while (readAll(header, 4)) {
    uint8_t diff = 0;
    size_t length = (uint32_t)header[0] << 24 | header[1] << 16 |
                    header[2] << 8 | header[3];

    if (length <= tagSize || length > maxMessage + tagSize) {
      vlog.error("Bad length");
      break;
    }
    sealed.resize(length);
    if (!readAll(sealed.data(), length))
      break;
    length -= tagSize;
    plain.resize(length);
    opener.next(header);
    gcm_aes128_decrypt(&opener.ctx, length, plain.data(), sealed.data());
    opener.digest(tag);
    for (size_t i = 0; i < tagSize; i++)
      diff |= tag[i] ^ sealed[length + i];
    if (diff != 0) {
      vlog.error("A message was not made with our key");
      break;
    }

    try {
      receive(plain.data(), length);
    } catch (std::exception& e) {
      vlog.error("%s", e.what());
      break;
    }
  }

  shutdown();
  if (closed)
    closed();
}

void DeviceChannel::State::write()
{
  std::deque<std::vector<uint8_t>> batch;
  std::vector<uint8_t> out;

  while (true) {
    size_t sent = 0;

    {
      std::unique_lock<std::mutex> lock(mutex);
      while (queue.empty() && !stop)
        wake.wait(lock);
      if (stop)
        return;
      // Not too much at once, so that queued stays close to the truth
      size_t bytes = 0;
      while (!queue.empty() && bytes < 64 * 1024) {
        bytes += queue.front().size();
        batch.push_back(std::move(queue.front()));
        queue.pop_front();
      }
    }

    out.clear();
    size_t payload = 0;
    for (const std::vector<uint8_t>& message : batch) {
      size_t at = out.size();
      uint32_t length = message.size() + tagSize;
      out.resize(at + 4 + length);
      for (int i = 0; i < 4; i++)
        out[at + i] = length >> (24 - i * 8);
      sealer.next(&out[at]);
      gcm_aes128_encrypt(&sealer.ctx, message.size(), &out[at + 4],
                         message.data());
      sealer.digest(&out[at + 4 + message.size()]);
      payload += message.size();
    }
    batch.clear();

    while (sent < out.size()) {
#ifdef MSG_NOSIGNAL
      int n = ::send(fd, (const char*)&out[sent], out.size() - sent,
                     MSG_NOSIGNAL);
#else
      int n = ::send(fd, (const char*)&out[sent], out.size() - sent, 0);
#endif
#ifndef WIN32
      if (n < 0 && errno == EINTR)
        continue;
#endif
      if (n <= 0) {
        shutdown();
        return;
      }
      sent += n;
    }
    queued -= payload;
  }
}
