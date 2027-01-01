/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Video frames over UDP, so that a lost packet costs the time to repair one
// frame instead of stalling everything behind it, as with TCP.
//
// The server offers this over the RFB connection, together with fresh keys.
// The client answers from a UDP socket of its own, and video moves over when
// packets were seen to arrive in both directions. If they stop, video goes
// back to the RFB connection.
//
// Every datagram is: u32 connection, u64 sequence number, and then sealed
// with AES-128-GCM: u8 type and the fields of that type.
//
//   video (server): u8 rows, u8 blocks, u8 rtt (ms), u32 frame, u16 index,
//                   u16 k, u24 length, u8 frames since the last key frame,
//                   u32 time (us), one shard
//   pong (server):  u32 time from the hello
//   hello (client): u32 time (us), u8 confirmed
//   report (client): see VideoUdpClient::report()
//
// A frame is cut into k shards, plus rows * blocks parity shards made by
// lc_fec_encode(). Lost shards that parity can't replace are asked for again
// in the reports.

#ifndef __RFB_VIDEOUDP_H__
#define __RFB_VIDEOUDP_H__

#include <stdint.h>

#include <deque>
#include <list>
#include <map>
#include <memory>
#include <vector>

#if defined(HAVE_VIDEO) && defined(HAVE_NETTLE)
#define HAVE_VIDEO_UDP 1
#endif

namespace rfb {

  const size_t videoUdpKeySize = 16;

  struct VideoUdpAddress {
    uint32_t ip;
    uint16_t port;
  };

  struct VideoUdpOffer {
    uint16_t port;
    uint32_t id;
    uint8_t serverKey[videoUdpKeySize];   // for what the server sends
    uint8_t clientKey[videoUdpKeySize];
    std::vector<VideoUdpAddress> direct; // ways around a VPN
  };

  // A position of the pointer. The same one is also sent over TCP, and
  // whichever is there first counts.
  struct VideoUdpPointer {
    uint32_t count;               // of pointer events on this connection
    uint32_t buttonsAt;           // the last of them with another mask
    uint16_t x, y, mask;
  };

#ifdef HAVE_VIDEO_UDP

  // The server's side of one connection. A thread does the actual work.
  class VideoUdpServer {
  public:
    // fd is the TCP socket of the RFB connection. UDP uses the same address
    // and port, if possible. Throws if there can't be any UDP.
    VideoUdpServer(int fd, double maxBitrate);
    ~VideoUdpServer();

    const VideoUdpOffer& offer() const;

    // ready() is true when packets make it in both directions
    bool ready();
    // send() queues a frame
    void send(uint32_t number, bool key, const std::vector<uint8_t>& data);
    // full() is true when another frame would just have to wait
    bool full();
    bool congested();
    // bitrate() is what the network can take for video
    double bitrate();

    // acked() is the last frame that the client can decode
    uint32_t acked();
    // epoch() is the last epoch that the client has reported
    uint32_t epoch();
    // sendSound() sends a piece of the sound right away
    void sendSound(const uint8_t* data, size_t length);
    // takePointer() gives out each new position once
    bool takePointer(VideoUdpPointer* pointer);
    // takeLost() is true, once, if the client misses a frame for good
    bool takeLost();

    struct Session;
  private:
    std::shared_ptr<Session> session;
  };

  // The client's side. Everything happens on the thread that calls it.
  class VideoUdpClient {
  public:
    // fd is the TCP socket of the RFB connection
    VideoUdpClient(int fd, const VideoUdpOffer& offer);
    ~VideoUdpClient();

    int getFd() const { return fd; }

    // receive() reads everything that has arrived
    void receive();

    // How much has arrived, which wraps around
    uint32_t received() const { return bytes; }
    // tick() should be called every 5 ms or so
    void tick();
    // next() gives out the finished frames, in order and without holes.
    // After a hole the next one is always a key frame.
    // made is when the server sent it, in ms of its own clock.
    bool next(std::vector<uint8_t>* data, uint32_t* number, double* made);
    // restart() forgets everything up to and including that frame
    void restart(uint32_t number);
    // needKeyFrame() is for when what was given out couldn't be decoded
    void needKeyFrame();

    void setEpoch(uint32_t value) { epoch = value; }

    void sendPointer(const VideoUdpPointer& pointer);
    // takeSound() gives out what has arrived, in order
    bool takeSound(std::vector<uint8_t>* data);

  private:
    struct Frame;
    struct Crypto;
    struct Addresses;

    void packet(const uint8_t* data, size_t len, double now);
    void finish(Frame* frame);
    void advance();
    void report();
    void send(const uint8_t* data, size_t len);
    void probe(double now);
    void usePath(int to);
    void addSound(uint32_t position, const uint8_t* data, size_t length);

    int fd;
    uint32_t id;
    std::unique_ptr<Crypto> crypto;
    uint64_t sendSeq;

    std::map<uint32_t, std::unique_ptr<Frame>> frames;
    struct Ready { uint32_t number; double made; std::vector<uint8_t> data; };
    std::deque<Ready> ready;
    uint32_t delivered;           // last frame that was given out
    bool needKey;
    uint32_t lost;
    uint32_t keyNumber;           // the newest key frame known to exist
    double waitingSince;
    uint32_t epoch;

    bool heard;
    double started, lastHello, lastReport, lastHeard;
    double rtt;
    bool reportNow;

    uint64_t highestSeq;
    uint32_t packets, bytes;
    uint32_t lastStamp;
    double lastStampAt;
    int64_t wideStamp;            // without wrapping around
    bool haveDelay;
    uint32_t delayOrigin;
    double delayMin, delayBase[2], delayBaseAt;

    std::unique_ptr<Addresses> addresses;
    int path;                     // the one in use, or -1
    double probedAt, pathAt;
    unsigned pathsTried;

    bool haveSound;
    uint32_t soundPosition;       // everything before it was given out
    std::vector<uint8_t> sound;
    std::map<uint32_t, std::vector<uint8_t>> soundAhead;
    double soundGapAt;

    unsigned total, repaired, asked, dropped;
  };

#endif

}

#endif
