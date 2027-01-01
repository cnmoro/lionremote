/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef __AUDIOOUTPUTMAC_H__
#define __AUDIOOUTPUTMAC_H__

#include <AudioToolbox/AudioToolbox.h>

#include <mutex>
#include <vector>

#include <lioncore.h>

#include "AudioOutput.h"

class AudioOutputMac : public AudioOutput
{
public:
  AudioOutputMac();
  ~AudioOutputMac();

  bool isAvailable() { return unit != nullptr; }

  void start() override;
  void stop() override;
  void play(const uint8_t* samples, size_t length) override;

private:
  static OSStatus render(void* self, AudioUnitRenderActionFlags* flags,
                         const AudioTimeStamp* time, UInt32 bus,
                         UInt32 frames, AudioBufferList* buffers);

  AudioUnit unit;
  bool running;

  std::mutex mutex;
  lioncore_Player player;
  std::vector<int16_t> ring, samples;
  std::vector<uint8_t> rest;
};

#endif
