/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <rfb/VideoUdp.h>

#ifdef HAVE_VIDEO_UDP

#ifdef WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mmsystem.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#endif

#include <math.h>
#include <string.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <thread>

#include <nettle/gcm.h>
#include <nettle/version.h>

#include <core/LogWriter.h>
#include <core/i18n.h>

#include <rdr/RandomStream.h>

#include <lioncore.h>

using namespace rfb;

static core::LogWriter vlog("VideoUdp");

enum { typeVideo = 1, typePong = 2, typeHello = 3, typeReport = 4,
       typePointer = 5, typeSound = 6 };

static const size_t shardSize = 1152;
static const size_t outerSize = 12, tagSize = 16;
// 6 ms, and always whole samples
static const size_t soundSize = 1152;
static const size_t videoHeader = 20;
// Fits the smallest MTU that IPv6 allows, with room for a VPN
static const size_t maxPacket = outerSize + videoHeader + shardSize + tagSize;
static const size_t maxBlock = 64;
static const unsigned wholeFrame = 0xffff;

// No frame is useful anymore after this time
static const double historyMs = 1500;

typedef std::chrono::steady_clock Clock;

static double nowMs()
{
  return std::chrono::duration<double, std::milli>(
    Clock::now().time_since_epoch()).count();
}

static uint32_t stamp(double ms)
{
  return (uint32_t)(uint64_t)(ms * 1000);
}

static void put(std::vector<uint8_t>* out, uint64_t value, int size)
{
  while (size--)
    out->push_back((uint8_t)(value >> (size * 8)));
}

namespace {
  struct Reader {
    const uint8_t* data;
    size_t left;
    bool bad;

    Reader(const uint8_t* d, size_t n) : data(d), left(n), bad(false) {}
    uint64_t get(size_t size) {
      uint64_t value = 0;
      if (left < size) {
        bad = true;
        left = 0;
        return 0;
      }
      left -= size;
      while (size--)
        value = value << 8 | *data++;
      return value;
    }
  };

  // One key for each direction, so the sequence number alone is a nonce
  struct Sealer {
    gcm_aes128_ctx ctx;

    void setKey(const uint8_t* key) { gcm_aes128_set_key(&ctx, key); }

    void start(const uint8_t* outer) {
      uint8_t iv[GCM_IV_SIZE] = { 'L', 'i', 'o', 'n' };
      memcpy(iv + 4, outer + 4, 8);
      gcm_aes128_set_iv(&ctx, sizeof(iv), iv);
      gcm_aes128_update(&ctx, outerSize, outer);
    }

    void digest(uint8_t* tag) {
#if NETTLE_VERSION_MAJOR >= 4
      gcm_aes128_digest(&ctx, tag);
#else
      gcm_aes128_digest(&ctx, tagSize, tag);
#endif
    }

    size_t seal(uint32_t id, uint64_t seq, const uint8_t* plain, size_t len,
                uint8_t* out) {
      for (int i = 0; i < 4; i++)
        out[i] = id >> (24 - i * 8);
      for (int i = 0; i < 8; i++)
        out[4 + i] = seq >> (56 - i * 8);
      start(out);
      gcm_aes128_encrypt(&ctx, len, out + outerSize, plain);
      digest(out + outerSize + len);
      return outerSize + len + tagSize;
    }

    // Returns false for anything that the other side didn't make
    bool open(const uint8_t* in, size_t len, uint64_t* seq,
              std::vector<uint8_t>* plain) {
      uint8_t tag[tagSize], diff = 0;
      if (len < outerSize + tagSize + 1)
        return false;
      len -= outerSize + tagSize;
      plain->resize(len);
      start(in);
      gcm_aes128_decrypt(&ctx, len, plain->data(), in + outerSize);
      digest(tag);
      for (size_t i = 0; i < tagSize; i++)
        diff |= tag[i] ^ in[outerSize + len + i];
      *seq = 0;
      for (int i = 0; i < 8; i++)
        *seq = *seq << 8 | in[4 + i];
      return diff == 0;
    }
  };
}

static void closeSocket(int fd)
{
#ifdef WIN32
  closesocket(fd);
#else
  close(fd);
#endif
}

static void setupSocket(int fd)
{
  int size = 4 * 1024 * 1024;
  setsockopt(fd, SOL_SOCKET, SO_RCVBUF, (const char*)&size, sizeof(size));
  size = 1024 * 1024;
  setsockopt(fd, SOL_SOCKET, SO_SNDBUF, (const char*)&size, sizeof(size));
#ifndef WIN32
  fcntl(fd, F_SETFD, FD_CLOEXEC);
#endif
}

static void setPort(sockaddr_storage* addr, uint16_t port)
{
  if (addr->ss_family == AF_INET)
    ((sockaddr_in*)addr)->sin_port = htons(port);
  else
    ((sockaddr_in6*)addr)->sin6_port = htons(port);
}

static uint16_t getPort(const sockaddr_storage& addr)
{
  return ntohs(addr.ss_family == AF_INET ?
               ((const sockaddr_in*)&addr)->sin_port :
               ((const sockaddr_in6*)&addr)->sin6_port);
}

static socklen_t addrSize(const sockaddr_storage& addr)
{
  return addr.ss_family == AF_INET ? sizeof(sockaddr_in)
                                   : sizeof(sockaddr_in6);
}

//
// Server
//

namespace {
  struct SentFrame {
    std::vector<uint8_t> shards;
    size_t k, rows, blocks, length;
    uint32_t key;                 // the last key frame
    double queuedAt, sentAt;
    int probes;
    size_t waiting;               // shards still in the queue

    size_t count() const { return k + rows * blocks; }
  };
  class Hub;
}

struct VideoUdpServer::Session {
  std::shared_ptr<Hub> hub;
  VideoUdpOffer offer;
  Sealer out, in;
  uint64_t sendSeq, seenSeq;

  sockaddr_storage peer;
  bool confirmed;
  double heardAt;

  std::map<uint32_t, SentFrame> frames;
  std::deque<std::pair<uint32_t, uint16_t>> queue;
  uint32_t newest, newestKey;
  uint32_t acked, epoch;
  bool lost;

  lioncore_Rate rate;
  lioncore_Pacer pacer;
  double sentBytes;
  bool reported;
  double reportAt, reportSent;
  uint32_t reportSeq, reportPackets, reportBytes;
  double overhead;                // parity for each byte of video

  VideoUdpPointer pointer;        // the newest one
  bool havePointer;

  uint32_t soundPosition;         // in the stream, in bytes
  std::deque<std::vector<uint8_t>> soundSent;

  unsigned total, resent, losses;

  double rtt() const { return reported ? rate.rtt_ms : 50; }
};

namespace {
  typedef VideoUdpServer::Session Session;

  // A UDP socket with its threads, shared by all connections that came in
  // through the same address
  class Hub {
  public:
    Hub(const sockaddr_storage& addr);
    ~Hub();

    static std::shared_ptr<Hub> get(int tcp);

    uint16_t port() const { return getPort(local); }
    void add(const std::shared_ptr<Session>& session);
    void remove(Session* session);
    // With the mutex locked
    void transmit(Session* s, const std::vector<uint8_t>& plain);

    std::mutex mutex;
    std::condition_variable wake;

  private:
    void receiver();
    void sender();
    void packet(const uint8_t* data, size_t len,
                const sockaddr_storage& from);
    void report(Session* s, Reader* r, double now);
    // Returns how many ms to wait before calling it again
    double pump(Session* s, double now);

    int fd;
    sockaddr_storage wanted, local;
    bool stop;
    std::map<uint32_t, std::shared_ptr<Session>> sessions;
    std::vector<uint8_t> plain, sealed;
    std::thread receiveThread, sendThread;
  };
}

static std::mutex hubsMutex;
static std::list<std::weak_ptr<Hub>> hubs;

Hub::Hub(const sockaddr_storage& addr)
  : wanted(addr), local(addr), stop(false)
{
  socklen_t len = sizeof(local);
#ifdef WIN32
  DWORD timeout = 100;
#else
  struct timeval timeout = { 0, 100000 };
#endif

  fd = socket(addr.ss_family, SOCK_DGRAM, 0);
  if (fd < 0)
    throw std::runtime_error(_("Unable to create a UDP socket"));
  setupSocket(fd);
  if (bind(fd, (const sockaddr*)&addr, addrSize(addr)) < 0) {
    // Somebody else has that port, but any other will do
    setPort(&local, 0);
    if (bind(fd, (const sockaddr*)&local, addrSize(local)) < 0) {
      closeSocket(fd);
      throw std::runtime_error(_("Unable to bind a UDP socket"));
    }
  }
  getsockname(fd, (sockaddr*)&local, &len);
  // So that the thread notices when it should stop
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout,
             sizeof(timeout));

  receiveThread = std::thread(&Hub::receiver, this);
  sendThread = std::thread(&Hub::sender, this);
}

Hub::~Hub()
{
  {
    std::lock_guard<std::mutex> lock(mutex);
    stop = true;
  }
  wake.notify_all();
  receiveThread.join();
  sendThread.join();
  closeSocket(fd);
}

std::shared_ptr<Hub> Hub::get(int tcp)
{
  std::lock_guard<std::mutex> lock(hubsMutex);
  std::shared_ptr<Hub> hub;
  sockaddr_storage addr;
  socklen_t len = sizeof(addr);

  memset(&addr, 0, sizeof(addr));
  if (getsockname(tcp, (sockaddr*)&addr, &len) < 0 ||
      (addr.ss_family != AF_INET && addr.ss_family != AF_INET6))
    throw std::runtime_error(_("Not a network connection"));

  for (std::list<std::weak_ptr<Hub>>::iterator i = hubs.begin();
       i != hubs.end();) {
    hub = i->lock();
    if (!hub) {
      i = hubs.erase(i);
      continue;
    }
    if (memcmp(&hub->wanted, &addr, sizeof(addr)) == 0)
      return hub;
    i++;
  }

  hub = std::make_shared<Hub>(addr);
  hubs.push_back(hub);
  return hub;
}

void Hub::add(const std::shared_ptr<Session>& session)
{
  std::lock_guard<std::mutex> lock(mutex);
  while (session->offer.id == 0 || sessions.count(session->offer.id))
    session->offer.id++;
  sessions[session->offer.id] = session;
}

void Hub::remove(Session* session)
{
  std::lock_guard<std::mutex> lock(mutex);
  sessions.erase(session->offer.id);
}

void Hub::receiver()
{
  std::vector<uint8_t> buffer(2048);

  while (true) {
    sockaddr_storage from;
    socklen_t len = sizeof(from);
    int n;

    memset(&from, 0, sizeof(from));
    n = recvfrom(fd, (char*)buffer.data(), buffer.size(), 0,
                 (sockaddr*)&from, &len);

    std::unique_lock<std::mutex> lock(mutex);
    if (stop)
      break;
    if (n > 0) {
      packet(buffer.data(), n, from);
#ifndef WIN32
    } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
      lock.unlock();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
#endif
    }
  }
  blood_thread_leave();
}

void Hub::packet(const uint8_t* data, size_t len,
                 const sockaddr_storage& from)
{
  std::map<uint32_t, std::shared_ptr<Session>>::iterator found;
  std::vector<uint8_t> opened;
  Session* s;
  uint64_t seq;
  double now = nowMs();

  if (len < outerSize)
    return;
  found = sessions.find((uint32_t)data[0] << 24 | data[1] << 16 |
                        data[2] << 8 | data[3]);
  if (found == sessions.end())
    return;
  s = found->second.get();
  // Old packets have nothing to tell us, and might be a replay
  if (!s->in.open(data, len, &seq, &opened) || seq <= s->seenSeq)
    return;
  s->seenSeq = seq;

  // The client may move to another network
  s->peer = from;
  s->heardAt = now;

  Reader r(opened.data(), opened.size());
  switch (r.get(1)) {
  case typeHello:
    {
      std::vector<uint8_t> answer;
      put(&answer, typePong, 1);
      put(&answer, r.get(4), 4);
      if (r.get(1) != 0 && !r.bad)
        s->confirmed = true;
      transmit(s, answer);
    }
    break;
  case typeReport:
    s->confirmed = true;
    report(s, &r, now);
    wake.notify_all();
    break;
  case typePointer:
    {
      VideoUdpPointer p;
      p.count = r.get(4);
      p.buttonsAt = r.get(4);
      p.x = r.get(2);
      p.y = r.get(2);
      p.mask = r.get(2);
      if (!r.bad && p.count > s->pointer.count) {
        s->pointer = p;
        s->havePointer = true;
      }
    }
    break;
  }
}

void Hub::report(Session* s, Reader* r, double now)
{
  uint32_t ack, epoch, lost, echo, hold, highest, packets, bytes, queue;
  unsigned flags, count;

  ack = r->get(4);
  epoch = r->get(4);
  flags = r->get(1);
  lost = r->get(4);
  echo = r->get(4);
  hold = r->get(4);
  highest = r->get(4);
  packets = r->get(4);
  bytes = r->get(4);
  queue = r->get(4);
  count = r->get(1);
  if (r->bad)
    return;

  s->epoch = epoch;
  if (ack > s->acked && ack <= s->newest) {
    s->acked = ack;
    s->frames.erase(s->frames.begin(), s->frames.upper_bound(ack));
  }
  // Ignore it if a key frame is already on its way
  if ((flags & 1) && s->newestKey <= lost && lost <= s->newest &&
      !s->lost) {
    s->lost = true;
    s->losses++;
    s->queue.clear();
    s->frames.clear();
  }

  if (!s->reported) {
    if (packets > 0) {
      s->reported = true;
      s->reportAt = now;
      s->reportSent = s->sentBytes;
      s->reportSeq = highest;
      s->reportPackets = packets;
      s->reportBytes = bytes;
    }
  } else if (now - s->reportAt >= 25) {
    lioncore_Report p;
    double elapsed = now - s->reportAt;
    double expected = (int32_t)(highest - s->reportSeq);
    double received = (int32_t)(packets - s->reportPackets);

    memset(&p, 0, sizeof(p));
    p.now_ms = now;
    p.rtt_ms = (int32_t)(stamp(now) - echo - hold) / 1000.0;
    if (p.rtt_ms < 0 || p.rtt_ms > 10000)
      p.rtt_ms = s->rate.rtt_ms;
    p.queue_ms = queue / 1000.0;
    p.delivered = (uint32_t)(bytes - s->reportBytes) * 8000.0 / elapsed;
    p.offered = (s->sentBytes - s->reportSent) * 8000.0 / elapsed;
    p.expected = std::max(expected, 0.0);
    p.lost = std::max(expected - received, 0.0);
    lc_rate_report(&s->rate, &p);

    s->reportAt = now;
    s->reportSent = s->sentBytes;
    s->reportSeq = highest;
    s->reportPackets = packets;
    s->reportBytes = bytes;
  }

  // What the client wants again goes first, as everything after it waits
  std::vector<std::pair<uint32_t, uint16_t>> again;
  while (count--) {
    uint32_t number = r->get(4);
    unsigned missing = r->get(1);
    std::map<uint32_t, SentFrame>::iterator f = s->frames.find(number);
    while (missing--) {
      unsigned index = r->get(2);
      if (r->bad)
        return;
      // Still in the queue, so it can't be lost
      if (f == s->frames.end() || f->second.waiting > 0)
        continue;
      if (index == wholeFrame) {
        for (size_t i = 0; i < f->second.k; i++)
          again.push_back(std::make_pair(number, (uint16_t)i));
      } else if (index < f->second.count()) {
        again.push_back(std::make_pair(number, (uint16_t)index));
      }
    }
    if (f != s->frames.end())
      f->second.probes = 0;
  }
  for (const std::pair<uint32_t, uint16_t>& entry : again)
    s->frames[entry.first].waiting++;
  s->resent += again.size();
  s->queue.insert(s->queue.begin(), again.begin(), again.end());
}

void Hub::transmit(Session* s, const std::vector<uint8_t>& packet)
{
  size_t len;

  sealed.resize(outerSize + packet.size() + tagSize);
  len = s->out.seal(s->offer.id, ++s->sendSeq, packet.data(), packet.size(),
                    sealed.data());
  // If this fails then the packet is as good as lost, which is fine
  sendto(fd, (const char*)sealed.data(), len, 0,
         (const sockaddr*)&s->peer, addrSize(s->peer));
  s->sentBytes += len;
}

double Hub::pump(Session* s, double now)
{
  SentFrame* last;

  // Forget what is too old to matter
  while (!s->frames.empty() &&
         s->frames.begin()->second.queuedAt < now - historyMs)
    s->frames.erase(s->frames.begin());

  while (!s->queue.empty()) {
    std::pair<uint32_t, uint16_t> next = s->queue.front();
    std::map<uint32_t, SentFrame>::iterator f = s->frames.find(next.first);
    uint64_t wait;

    if (f == s->frames.end()) {
      s->queue.pop_front();
      continue;
    }

    now = nowMs();
    wait = lc_pace(&s->pacer, (uint64_t)(now * 1000), maxPacket,
                   s->rate.target,
                   lc_pace_gain(s->queue.size() * maxPacket,
                                s->rate.target));
    if (wait > 0)
      return wait / 1000.0;

    SentFrame& frame = f->second;
    plain.clear();
    put(&plain, typeVideo, 1);
    put(&plain, frame.rows, 1);
    put(&plain, frame.blocks, 1);
    put(&plain, (uint64_t)std::min(255.0, ceil(s->rtt())), 1);
    put(&plain, next.first, 4);
    put(&plain, next.second, 2);
    put(&plain, frame.k, 2);
    put(&plain, frame.length, 3);
    put(&plain, std::min(next.first - frame.key, (uint32_t)255), 1);
    put(&plain, stamp(now), 4);
    plain.insert(plain.end(), &frame.shards[next.second * shardSize],
                 &frame.shards[next.second * shardSize] + shardSize);
    transmit(s, plain);

    frame.sentAt = now;
    frame.waiting--;
    s->queue.pop_front();
  }

  // The end of a frame might have been lost, with nothing after it to show
  // that to the client
  if (s->frames.empty())
    return 1000;
  last = &s->frames.rbegin()->second;
  if (last->waiting > 0 || last->probes >= 6)
    return 1000;
  double due = last->sentAt + (s->rtt() * 1.5 + 25) * (1 + last->probes);
  if (due > now)
    return due - now;
  last->probes++;
  last->waiting++;
  s->queue.push_back(std::make_pair(s->frames.rbegin()->first, (uint16_t)0));
  return 0;
}

void Hub::sender()
{
  std::unique_lock<std::mutex> lock(mutex);

#ifdef WIN32
  timeBeginPeriod(1);
#endif
  while (!stop) {
    double wait = 1000;
    for (const std::pair<const uint32_t, std::shared_ptr<Session>>& s :
         sessions)
      wait = std::min(wait, pump(s.second.get(), nowMs()));
    if (wait > 0)
      wake.wait_for(lock, std::chrono::microseconds(
                            (int64_t)(std::max(wait, 0.05) * 1000)));
  }
#ifdef WIN32
  timeEndPeriod(1);
#endif
  lock.unlock();
  blood_thread_leave();
}

VideoUdpServer::VideoUdpServer(int fd, double maxBitrate)
  : session(std::make_shared<Session>())
{
  Session* s = session.get();
  rdr::RandomStream random;

  s->hub = Hub::get(fd);

  s->offer.port = s->hub->port();
  if (!random.hasData(4 + 2 * videoUdpKeySize))
    throw std::runtime_error(_("Not enough random data"));
  s->offer.id = random.readU32();
  random.readBytes(s->offer.serverKey, videoUdpKeySize);
  random.readBytes(s->offer.clientKey, videoUdpKeySize);
  s->out.setKey(s->offer.serverKey);
  s->in.setKey(s->offer.clientKey);

  s->sendSeq = s->seenSeq = 0;
  memset(&s->peer, 0, sizeof(s->peer));
  s->confirmed = false;
  s->heardAt = 0;
  s->newest = s->newestKey = s->acked = s->epoch = 0;
  s->lost = false;
  s->havePointer = false;
  s->soundPosition = 0;
  memset(&s->pointer, 0, sizeof(s->pointer));
  lc_rate_init(&s->rate, 15e6, 5e5, maxBitrate);
  memset(&s->pacer, 0, sizeof(s->pacer));
  s->sentBytes = 0;
  s->reported = false;
  s->overhead = 0;
  s->total = s->resent = s->losses = 0;

  s->hub->add(session);
}

VideoUdpServer::~VideoUdpServer()
{
  Session* s = session.get();
  s->hub->remove(s);
  if (s->total > 0)
    vlog.info(_("%u frames sent over UDP, %u packets sent again, %u times "
                "lost for good, %.1f ms round trip, %.1f Mbit/s possible"),
              s->total, s->resent, s->losses, s->rtt(),
              s->rate.target / 1e6);
}

const VideoUdpOffer& VideoUdpServer::offer() const
{
  return session->offer;
}

bool VideoUdpServer::ready()
{
  std::lock_guard<std::mutex> lock(session->hub->mutex);
  return session->confirmed && nowMs() - session->heardAt < 1500;
}

void VideoUdpServer::send(uint32_t number, bool key,
                          const std::vector<uint8_t>& data)
{
  Session* s = session.get();
  std::lock_guard<std::mutex> lock(s->hub->mutex);
  SentFrame& frame = s->frames[number];

  frame.length = data.size();
  frame.k = (data.size() + shardSize - 1) / shardSize;
  frame.blocks = (frame.k + maxBlock - 1) / maxBlock;
  if (frame.k == 0 || data.size() > 0xffffff) {
    // Nobody makes frames like that, but don't send nonsense
    s->frames.erase(number);
    s->lost = true;
    return;
  }
  frame.rows = lc_fec_rows((frame.k + frame.blocks - 1) / frame.blocks,
                           s->rate.loss, s->rtt());
  frame.shards.assign(frame.count() * shardSize, 0);
  memcpy(frame.shards.data(), data.data(), data.size());
  if (frame.rows > 0 &&
      lc_fec_encode(frame.shards.data(), frame.shards.size(), frame.k,
                    frame.blocks, frame.rows, shardSize) != 0)
    frame.rows = 0;

  frame.queuedAt = frame.sentAt = nowMs();
  frame.probes = 0;
  frame.waiting = frame.count();
  for (size_t i = 0; i < frame.count(); i++)
    s->queue.push_back(std::make_pair(number, (uint16_t)i));

  s->overhead += ((double)(frame.count() * maxPacket) / data.size() - 1 -
                  s->overhead) * 0.1;
  s->newest = number;
  if (key)
    s->newestKey = number;
  frame.key = s->newestKey;
  s->total++;
  s->hub->wake.notify_all();
}

bool VideoUdpServer::full()
{
  Session* s = session.get();
  std::lock_guard<std::mutex> lock(s->hub->mutex);
  double now = nowMs();

  // More than a few ms of packets that haven't left yet
  if (s->queue.size() * maxPacket * 8 > s->rate.target * 0.006)
    return true;
  // Or a frame that should have been there by now
  return !s->frames.empty() &&
         s->frames.begin()->second.queuedAt < now - s->rtt() * 2 - 100;
}

bool VideoUdpServer::congested()
{
  std::lock_guard<std::mutex> lock(session->hub->mutex);
  return session->rate.congested != 0;
}

double VideoUdpServer::bitrate()
{
  std::lock_guard<std::mutex> lock(session->hub->mutex);
  return session->rate.target / (1 + std::min(session->overhead, 1.0));
}

void VideoUdpServer::sendSound(const uint8_t* data, size_t length)
{
  Session* s = session.get();
  std::lock_guard<std::mutex> lock(s->hub->mutex);

  // It doesn't wait for video, and is small enough not to get in its way
  while (length > 0) {
    size_t n = std::min(length, soundSize);
    std::vector<uint8_t> out;

    put(&out, typeSound, 1);
    put(&out, s->soundPosition, 4);
    out.insert(out.end(), data, data + n);
    s->hub->transmit(s, out);

    // There is no time to ask for it again, so send everything twice where
    // packets get lost. Not right away, as they get lost in groups.
    s->soundSent.push_back(std::move(out));
    if (s->soundSent.size() > 2) {
      if (s->rate.loss > 0.002)
        s->hub->transmit(s, s->soundSent.front());
      s->soundSent.pop_front();
    }

    s->soundPosition += n;
    data += n;
    length -= n;
  }
}

bool VideoUdpServer::takePointer(VideoUdpPointer* pointer)
{
  std::lock_guard<std::mutex> lock(session->hub->mutex);
  if (!session->havePointer)
    return false;
  *pointer = session->pointer;
  session->havePointer = false;
  return true;
}

uint32_t VideoUdpServer::acked()
{
  std::lock_guard<std::mutex> lock(session->hub->mutex);
  return session->acked;
}

uint32_t VideoUdpServer::epoch()
{
  std::lock_guard<std::mutex> lock(session->hub->mutex);
  return session->epoch;
}

bool VideoUdpServer::takeLost()
{
  std::lock_guard<std::mutex> lock(session->hub->mutex);
  bool result = session->lost;
  session->lost = false;
  return result;
}

//
// Client
//

struct VideoUdpClient::Crypto {
  Sealer out, in;
};

struct VideoUdpClient::Frame {
  std::vector<uint8_t> shards, present;
  size_t k, rows, blocks, length;
  size_t count;                   // shards that arrived
  bool complete;
  double firstAt, lastAt, askedAt, made;
};

VideoUdpClient::VideoUdpClient(int tcp, const VideoUdpOffer& offer)
  : fd(-1), id(offer.id), crypto(new Crypto), sendSeq(0), delivered(0),
    needKey(true), lost(0), keyNumber(0), waitingSince(0), epoch(0), heard(false),
    started(nowMs()), lastHello(0), lastReport(0), lastHeard(0), rtt(50),
    reportNow(false), highestSeq(0), packets(0), bytes(0), lastStamp(0),
    lastStampAt(0), wideStamp(-1), haveDelay(false), delayOrigin(0), delayMin(0),
    delayBaseAt(0), haveSound(false), soundPosition(0), soundGapAt(0), total(0), repaired(0), asked(0), dropped(0)
{
  sockaddr_storage addr;
  socklen_t len = sizeof(addr);

  delayBase[0] = delayBase[1] = 0;
  crypto->in.setKey(offer.serverKey);
  crypto->out.setKey(offer.clientKey);

  memset(&addr, 0, sizeof(addr));
  if (getpeername(tcp, (sockaddr*)&addr, &len) < 0 ||
      (addr.ss_family != AF_INET && addr.ss_family != AF_INET6))
    throw std::runtime_error(_("Not a network connection"));
  setPort(&addr, offer.port);

  fd = socket(addr.ss_family, SOCK_DGRAM, 0);
  if (fd < 0)
    throw std::runtime_error(_("Unable to create a UDP socket"));
  setupSocket(fd);
#ifdef __linux__
  int stamps = 1;
  setsockopt(fd, SOL_SOCKET, SO_TIMESTAMPNS, &stamps, sizeof(stamps));
#endif
#ifdef WIN32
  u_long on = 1;
  ioctlsocket(fd, FIONBIO, &on);
#else
  fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
#endif
  if (connect(fd, (const sockaddr*)&addr, addrSize(addr)) < 0) {
    closeSocket(fd);
    throw std::runtime_error(_("Unable to connect a UDP socket"));
  }
}

VideoUdpClient::~VideoUdpClient()
{
  closeSocket(fd);
  if (total > 0)
    vlog.info(_("%u frames received over UDP, %u repaired with parity, %u "
                "packets asked for again, %u times lost for good"),
              total, repaired, asked, dropped);
}

void VideoUdpClient::send(const uint8_t* data, size_t len)
{
  std::vector<uint8_t> sealed(outerSize + len + tagSize);
  len = crypto->out.seal(id, ++sendSeq, data, len, sealed.data());
  // Nothing useful to do about errors, such as a port that isn't open
  ::send(fd, (const char*)sealed.data(), len, 0);
}

#ifdef __linux__
// We are busy decoding when some packets arrive. That wait isn't a queue in
// the network, which the server would answer with a worse picture.
static int receiveStamped(int fd, uint8_t* buffer, size_t size, double* when)
{
  union {
    cmsghdr align;
    char space[CMSG_SPACE(sizeof(timespec))];
  } control;
  iovec part = { buffer, size };
  msghdr msg;
  int n;

  memset(&msg, 0, sizeof(msg));
  msg.msg_iov = &part;
  msg.msg_iovlen = 1;
  msg.msg_control = &control;
  msg.msg_controllen = sizeof(control);
  n = recvmsg(fd, &msg, 0);
  if (n < 0)
    return n;
  for (cmsghdr* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
    timespec stamp, now;
    double waited;
    if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_TIMESTAMPNS)
      continue;
    memcpy(&stamp, CMSG_DATA(c), sizeof(stamp));
    clock_gettime(CLOCK_REALTIME, &now);
    waited = (now.tv_sec - stamp.tv_sec) * 1e3 +
             (now.tv_nsec - stamp.tv_nsec) / 1e6;
    // The clock can have been set meanwhile
    if (waited > 0 && waited < 1000)
      *when = nowMs() - waited;
  }
  return n;
}
#endif

void VideoUdpClient::receive()
{
  uint8_t buffer[2048];

  while (true) {
    double arrived = nowMs();
#ifdef __linux__
    int n = receiveStamped(fd, buffer, sizeof(buffer), &arrived);
#else
    int n = recv(fd, (char*)buffer, sizeof(buffer), 0);
#endif
    if (n < 0) {
      // ICMP errors end up here as well, and they are no reason to stop
#ifdef WIN32
      if (WSAGetLastError() == WSAECONNRESET)
        continue;
#else
      if (errno == ECONNREFUSED || errno == EINTR)
        continue;
#endif
      break;
    }
    packet(buffer, n, arrived);
  }

  advance();
  if (reportNow)
    report();
}

void VideoUdpClient::packet(const uint8_t* data, size_t len, double now)
{
  std::vector<uint8_t> plain;
  uint64_t seq;

  if (len < outerSize || !crypto->in.open(data, len, &seq, &plain))
    return;
  lastHeard = now;
  if (!heard) {
    heard = true;
    lastHello = 0;
    vlog.info(_("Receiving video over UDP"));
  }

  highestSeq = std::max(highestSeq, seq);
  packets++;
  bytes += len;

  Reader r(plain.data(), plain.size());
  switch (r.get(1)) {
  case typePong:
    {
      double sample = (int32_t)(stamp(now) - (uint32_t)r.get(4)) / 1000.0;
      if (!r.bad && sample >= 0)
        rtt = sample;
    }
    break;
  case typeSound:
    {
      uint32_t position = r.get(4);
      if (!r.bad && plain.size() > 5)
        addSound(position, &plain[5], plain.size() - 5);
    }
    return;
  case typeVideo:
    break;
  default:
    return;
  }

  size_t rows = r.get(1), blocks = r.get(1);
  unsigned serverRtt = r.get(1);
  uint32_t number = r.get(4);
  size_t index = r.get(2), k = r.get(2), length = r.get(3);
  uint32_t age = r.get(1);
  uint32_t sent = r.get(4);
  if (r.bad || r.left != shardSize || k == 0 || blocks == 0 ||
      blocks > k || (k + blocks - 1) / blocks > maxBlock || rows > 16 ||
      index >= k + rows * blocks || length > k * shardSize ||
      length <= (k - 1) * shardSize)
    return;
  rtt = serverRtt;

  // Time on the way, compared with the fastest packet of late
  if (!haveDelay)
    delayOrigin = stamp(now) - sent;
  double delay = (int32_t)(stamp(now) - sent - delayOrigin) / 1000.0;
  if (!haveDelay) {
    haveDelay = true;
    delayBase[0] = delayBase[1] = delayMin = delay;
    delayBaseAt = now;
  }
  if (now - delayBaseAt > 5000) {
    delayBase[1] = delayBase[0];
    delayBase[0] = delay;
    delayBaseAt = now;
  }
  delayBase[0] = std::min(delayBase[0], delay);
  delayMin = std::min(delayMin, delay);
  lastStamp = sent;
  lastStampAt = now;
  if (wideStamp < 0)
    wideStamp = ((int64_t)1 << 32) + sent;
  wideStamp += (int32_t)(sent - (uint32_t)wideStamp);

  if (number <= delivered)
    return;
  if (age < 255)
    keyNumber = std::max(keyNumber, number - age);

  std::unique_ptr<Frame>& slot = frames[number];
  if (!slot) {
    slot.reset(new Frame);
    slot->k = k;
    slot->rows = rows;
    slot->blocks = blocks;
    slot->length = length;
    slot->shards.resize((k + rows * blocks) * shardSize);
    slot->present.assign(k + rows * blocks, 0);
    slot->count = 0;
    slot->complete = false;
    slot->firstAt = now;
    slot->askedAt = 0;
    slot->made = wideStamp / 1000.0;
  }
  Frame* frame = slot.get();
  frame->made = std::min(frame->made, wideStamp / 1000.0);
  if (frame->complete || index >= frame->present.size() ||
      frame->k != k || frame->present[index])
    return;
  memcpy(&frame->shards[index * shardSize], r.data, shardSize);
  frame->present[index] = 1;
  frame->count++;
  frame->lastAt = now;
  if (frame->count >= frame->k)
    finish(frame);
}

// Completes a frame, if there is enough of it
void VideoUdpClient::finish(Frame* frame)
{
  bool missing = false;

  for (size_t i = 0; i < frame->k && !missing; i++)
    missing = !frame->present[i];
  if (missing) {
    if (frame->rows == 0 ||
        lc_fec_recover(frame->shards.data(), frame->shards.size(),
                       frame->present.data(), frame->present.size(),
                       frame->k, frame->blocks, frame->rows,
                       shardSize) != 0)
      return;
    repaired++;
  }
  frame->complete = true;
  frame->shards.resize(frame->length);
}

// Moves complete frames to the ready queue
void VideoUdpClient::advance()
{
  // The server starts to use UDP with a key frame, and repairs with one
  if (needKey) {
    for (std::map<uint32_t, std::unique_ptr<Frame>>::iterator i =
           frames.begin(); i != frames.end(); i++) {
      // The flags are in the payload, see VNCSConnectionST
      if (i->second->complete && i->second->shards.size() > 9 &&
          (i->second->shards[9] & 1)) {
        delivered = i->first - 1;
        needKey = false;
        frames.erase(frames.begin(), i);
        break;
      }
    }
    // Anything before the next key frame is of no use
    while (needKey && !frames.empty() &&
           (keyNumber <= delivered || frames.begin()->first < keyNumber) &&
           frames.begin()->second->complete)
      frames.erase(frames.begin());
    if (needKey)
      return;
  }

  while (!frames.empty() && frames.begin()->first == delivered + 1 &&
         frames.begin()->second->complete) {
    delivered++;
    ready.push_back({ delivered, frames.begin()->second->made,
                      std::move(frames.begin()->second->shards) });
    frames.erase(frames.begin());
    waitingSince = 0;
    total++;
    reportNow = true;
  }
}

bool VideoUdpClient::next(std::vector<uint8_t>* data, uint32_t* number,
                          double* made)
{
  if (ready.empty())
    return false;
  *number = ready.front().number;
  *made = ready.front().made;
  *data = std::move(ready.front().data);
  ready.pop_front();
  return true;
}

void VideoUdpClient::restart(uint32_t number)
{
  if (number <= delivered)
    return;
  ready.clear();
  frames.erase(frames.begin(), frames.upper_bound(number));
  delivered = number;
  needKey = true;
  lost = 0;
  waitingSince = 0;
}

void VideoUdpClient::needKeyFrame()
{
  ready.clear();
  frames.clear();
  lost = delivered;
  needKey = true;
  waitingSince = 0;
  reportNow = true;
}

void VideoUdpClient::addSound(uint32_t position, const uint8_t* data,
                              size_t length)
{
  int32_t ahead;

  if (!haveSound)
    soundPosition = position;
  haveSound = true;

  ahead = (int32_t)(position - soundPosition);
  if (ahead > 0) {
    if (soundAhead.empty())
      soundGapAt = nowMs();
    if (soundAhead.size() < 64)
      soundAhead[position].assign(data, data + length);
    return;
  }
  if (ahead + (int64_t)length <= 0)
    return;
  // Nobody wants it
  if (sound.size() > 200000)
    sound.clear();
  sound.insert(sound.end(), data - ahead, data + length);
  soundPosition = position + length;

  while (!soundAhead.empty() &&
         (int32_t)(soundAhead.begin()->first - soundPosition) <= 0) {
    std::vector<uint8_t> next(std::move(soundAhead.begin()->second));
    int32_t behind = (int32_t)(soundPosition - soundAhead.begin()->first);

    soundAhead.erase(soundAhead.begin());
    if (behind < (int32_t)next.size()) {
      sound.insert(sound.end(), next.begin() + behind, next.end());
      soundPosition += next.size() - behind;
    }
  }
}

bool VideoUdpClient::takeSound(std::vector<uint8_t>* data)
{
  // What is still missing by now would come too late. The player fades around
  // the hole, which is only as long as what was lost.
  if (!soundAhead.empty() && nowMs() - soundGapAt > 15) {
    uint32_t first = soundAhead.begin()->first;
    uint32_t missing = first - soundPosition;

    if (missing < 20000)
      sound.insert(sound.end(), missing, 0);
    soundPosition = first;
    std::vector<uint8_t> next(std::move(soundAhead.begin()->second));
    soundAhead.erase(soundAhead.begin());
    addSound(first, next.data(), next.size());
    soundGapAt = nowMs();
  }

  data->clear();
  data->swap(sound);
  return !data->empty();
}

void VideoUdpClient::sendPointer(const VideoUdpPointer& p)
{
  std::vector<uint8_t> out;

  if (!heard)
    return;
  put(&out, typePointer, 1);
  put(&out, p.count, 4);
  put(&out, p.buttonsAt, 4);
  put(&out, p.x, 2);
  put(&out, p.y, 2);
  put(&out, p.mask, 2);
  send(out.data(), out.size());
}

void VideoUdpClient::tick()
{
  double now = nowMs();

  // Say hello until there is an answer, but not forever
  if (!heard || lastReport == 0) {
    double interval = now - started < 3000 ? 50 : 5000;
    if (now - lastHello >= interval) {
      std::vector<uint8_t> hello;
      put(&hello, typeHello, 1);
      put(&hello, stamp(now), 4);
      put(&hello, heard ? 1 : 0, 1);
      send(hello.data(), hello.size());
      lastHello = now;
    }
    if (!heard)
      return;
  }

  // Give up on a frame that doesn't come, and ask for a key frame
  if (!frames.empty()) {
    if (waitingSince == 0)
      waitingSince = now;
    if (now - waitingSince > std::min(std::max(rtt * 3 + 80, 150.0), 600.0)) {
      lost = frames.rbegin()->first;
      needKey = true;
      frames.clear();
      // Whatever still arrives of those is useless
      delivered = lost;
      waitingSince = 0;
      dropped++;
      reportNow = true;
    }
  }

  // See if anything has to be sent again
  bool ask = false;
  for (const std::pair<const uint32_t, std::unique_ptr<Frame>>& f : frames) {
    if (!f.second->complete && now - f.second->lastAt > 5 &&
        now - f.second->askedAt > std::max(rtt * 1.3 + 5, 15.0))
      ask = true;
  }

  if (ask || reportNow || now - lastReport > (now - lastStampAt < 1000 ? 100 : 250))
    report();
}

// Tells the server how it is going. All numbers are totals, so losing a
// report does no harm.
void VideoUdpClient::report()
{
  std::vector<uint8_t> out, list;
  double now = nowMs();
  unsigned count = 0, indices = 0;
  uint32_t expected;

  if (!needKey)
    expected = delivered + 1;
  else
    expected = keyNumber > delivered ? keyNumber : 0;
  for (const std::pair<const uint32_t, std::unique_ptr<Frame>>& f : frames) {
    Frame* frame = f.second.get();

    // Frames without a single packet
    while (expected != 0 && expected < f.first && count < 8) {
      if (now - frame->firstAt < 5 ||
          (waitingSince != 0 && now - lastReport < 5))
        break;
      put(&list, expected, 4);
      put(&list, 1, 1);
      put(&list, wholeFrame, 2);
      count++;
      asked++;
      expected++;
    }
    if (expected != 0)
      expected = f.first + 1;

    if (frame->complete || now - frame->lastAt <= 5 ||
        now - frame->askedAt <= std::max(rtt * 1.3 + 5, 15.0) ||
        count >= 16 || indices >= 300)
      continue;

    std::vector<uint16_t> missing;
    for (size_t block = 0; block < frame->blocks; block++) {
      size_t parity = 0, start = missing.size();
      for (size_t row = 0; row < frame->rows; row++)
        parity += frame->present[frame->k + row * frame->blocks + block];
      for (size_t i = block; i < frame->k; i += frame->blocks) {
        if (!frame->present[i])
          missing.push_back(i);
      }
      // Parity will take care of some of them
      if (missing.size() - start <= parity)
        missing.resize(start);
      else
        missing.resize(missing.size() - parity);
    }
    if (missing.empty())
      continue;
    missing.resize(std::min(missing.size(), (size_t)200));
    put(&list, f.first, 4);
    put(&list, missing.size(), 1);
    for (uint16_t i : missing)
      put(&list, i, 2);
    frame->askedAt = now;
    count++;
    indices += missing.size();
    asked += missing.size();
  }

  put(&out, typeReport, 1);
  put(&out, needKey ? 0 : delivered, 4);
  put(&out, epoch, 4);
  put(&out, needKey && lost != 0 ? 1 : 0, 1);
  put(&out, lost, 4);
  put(&out, lastStamp, 4);
  put(&out, (uint64_t)((now - lastStampAt) * 1000), 4);
  put(&out, highestSeq, 4);
  put(&out, packets, 4);
  put(&out, bytes, 4);
  if (delayMin > 1e8)
    put(&out, 0, 4);
  else
    put(&out, (uint64_t)(std::max(0.0, delayMin - std::min(delayBase[0],
                                                          delayBase[1])) *
                         1000), 4);
  put(&out, count, 1);
  out.insert(out.end(), list.begin(), list.end());
  send(out.data(), out.size());

  lastReport = now;
  reportNow = false;
  delayMin = 1e9;
}

#endif
