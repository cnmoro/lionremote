/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef __AUDIOPLAYER_H__
#define __AUDIOPLAYER_H__

#include <stddef.h>
#include <stdint.h>

#include <atomic>
#include <mutex>
#include <vector>

#include <lioncore.h>

struct AAudioStreamStruct;

// Plays 48 kHz 16 bit stereo, which is what CConnection asks the server for

class AudioPlayer {
public:
  AudioPlayer();
  ~AudioPlayer();

  void start();
  void stop();
  void play(const uint8_t* data, size_t length);

  // Called by AAudio, in a thread of its own
  void fill(int16_t* out, int frames);
  bool idle();
  void lost() { broken = true; }

private:
  void open();
  void close();

  AAudioStreamStruct* stream;
  std::atomic<bool> broken;

  std::mutex lock;
  lioncore_Player player;
  std::vector<int16_t> ring;      // both channels of every frame
  std::vector<int16_t> samples;
  std::vector<uint8_t> rest;      // of a frame that was cut in two
  unsigned silent;                // since the end of the last stream
};

#endif
