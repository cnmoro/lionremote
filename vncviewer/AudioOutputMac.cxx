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

#include <string.h>

#include <core/LogWriter.h>

#include "AudioOutputMac.h"

static core::LogWriter vlog("AudioOutputMac");

static_assert(audioSampleFormat == rfb::qemuAudioFormatS16 &&
              audioChannels == 2 && audioFrequency == 48000,
              "sound.blood only plays 48 kHz stereo");

AudioOutputMac::AudioOutputMac()
  : unit(nullptr), running(false), ring(48000 * 2)
{
  AudioComponentDescription description;
  AudioStreamBasicDescription format;
  AURenderCallbackStruct callback;
  AudioComponent component;
  OSStatus status;

  lc_player_init(&player);

  // This one follows the user to other speakers by itself
  memset(&description, 0, sizeof(description));
  description.componentType = kAudioUnitType_Output;
  description.componentSubType = kAudioUnitSubType_DefaultOutput;
  description.componentManufacturer = kAudioUnitManufacturer_Apple;
  component = AudioComponentFindNext(nullptr, &description);
  if (!component || AudioComponentInstanceNew(component, &unit) != noErr) {
    unit = nullptr;
    return;
  }

  memset(&format, 0, sizeof(format));
  format.mSampleRate = audioFrequency;
  format.mFormatID = kAudioFormatLinearPCM;
  format.mFormatFlags = kAudioFormatFlagIsSignedInteger |
                        kAudioFormatFlagIsPacked;
  format.mChannelsPerFrame = audioChannels;
  format.mBitsPerChannel = 16;
  format.mFramesPerPacket = 1;
  format.mBytesPerFrame = format.mBytesPerPacket = audioChannels * 2;
  callback.inputProc = render;
  callback.inputProcRefCon = this;

  status = AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat,
                                kAudioUnitScope_Input, 0, &format,
                                sizeof(format));
  if (status == noErr)
    status = AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback,
                                  kAudioUnitScope_Input, 0, &callback,
                                  sizeof(callback));
  if (status == noErr)
    status = AudioUnitInitialize(unit);
  if (status != noErr) {
    vlog.error("Could not open the speakers: %d", (int)status);
    AudioComponentInstanceDispose(unit);
    unit = nullptr;
  }
}

AudioOutputMac::~AudioOutputMac()
{
  if (!unit)
    return;
  AudioOutputUnitStop(unit);
  AudioUnitUninitialize(unit);
  AudioComponentInstanceDispose(unit);
}

void AudioOutputMac::start()
{
  {
    std::lock_guard<std::mutex> lock(mutex);
    lc_player_begin(&player);
    rest.clear();
  }
  if (!running)
    running = AudioOutputUnitStart(unit) == noErr;
}

void AudioOutputMac::stop()
{
  // What there is still has to be played, and silence costs next to nothing
  std::lock_guard<std::mutex> lock(mutex);
  lc_player_end(&player);
}

void AudioOutputMac::play(const uint8_t* data, size_t length)
{
  std::lock_guard<std::mutex> lock(mutex);

  rest.insert(rest.end(), data, data + length);
  samples.resize(rest.size() / 4 * 2);
  memcpy(samples.data(), rest.data(), samples.size() * 2);
  rest.erase(rest.begin(), rest.begin() + samples.size() * 2);
  lc_player_put(&player, ring.data(), ring.size(),
                samples.data(), samples.size());
}

OSStatus AudioOutputMac::render(void* self_, AudioUnitRenderActionFlags*,
                                const AudioTimeStamp*, UInt32,
                                UInt32 frames, AudioBufferList* buffers)
{
  AudioOutputMac* self = (AudioOutputMac*)self_;
  std::lock_guard<std::mutex> lock(self->mutex);

  lc_player_take(&self->player, self->ring.data(), self->ring.size(),
                 (int16_t*)buffers->mBuffers[0].mData, frames * 2);
  return noErr;
}
