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

#include <algorithm>

#include <aaudio/AAudio.h>

#include <core/LogWriter.h>

#include "AudioPlayer.h"

static core::LogWriter vlog("Audio");

static const int rate = 48000;
// Samples arrive unevenly over a network. This much is kept back for that,
// and what goes over the maximum is thrown away to not fall behind.
static const size_t reserve = rate * 50 / 1000;
static const size_t maximum = rate * 200 / 1000;

static aaudio_data_callback_result_t fillBuffer(AAudioStream*, void* user,
                                                void* data, int32_t frames)
{
  ((AudioPlayer*)user)->fill((int16_t*)data, frames);
  return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static void streamError(AAudioStream*, void* user, aaudio_result_t)
{
  // Headphones came or went. It can't be closed from here.
  ((AudioPlayer*)user)->lost();
}

AudioPlayer::AudioPlayer()
  : stream(nullptr), broken(false), ring(rate * 2), readPos(0), used(0),
    playing(false)
{
}

AudioPlayer::~AudioPlayer()
{
  close();
}

void AudioPlayer::open()
{
  AAudioStreamBuilder* builder;
  aaudio_result_t result;

  broken = false;
  if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK)
    return;
  AAudioStreamBuilder_setSampleRate(builder, rate);
  AAudioStreamBuilder_setChannelCount(builder, 2);
  AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
  AAudioStreamBuilder_setUsage(builder, AAUDIO_USAGE_MEDIA);
  AAudioStreamBuilder_setPerformanceMode(builder,
                                         AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
  AAudioStreamBuilder_setDataCallback(builder, fillBuffer, this);
  AAudioStreamBuilder_setErrorCallback(builder, streamError, this);
  result = AAudioStreamBuilder_openStream(builder, &stream);
  AAudioStreamBuilder_delete(builder);
  if (result == AAUDIO_OK)
    result = AAudioStream_requestStart(stream);
  if (result != AAUDIO_OK) {
    vlog.error("No audio: %s", AAudio_convertResultToText(result));
    close();
  }
}

void AudioPlayer::close()
{
  if (stream)
    AAudioStream_close(stream);
  stream = nullptr;
}

void AudioPlayer::start()
{
  {
    std::lock_guard<std::mutex> guard(lock);
    used = 0;
    playing = false;
    rest.clear();
  }
  close();
  open();
}

void AudioPlayer::stop()
{
  // What is left is less than the reserve, and not worth a wait
  close();
}

void AudioPlayer::play(const uint8_t* data, size_t length)
{
  const size_t frames = ring.size() / 2;

  if (broken) {
    close();
    open();
  }
  if (!stream)
    return;

  std::lock_guard<std::mutex> guard(lock);
  rest.insert(rest.end(), data, data + length);
  size_t count = rest.size() / 4;
  for (size_t i = 0; i < count; i++) {
    size_t pos = (readPos + used) % frames;
    if (used == frames)
      break;
    // Little endian on the network, as well as here
    memcpy(&ring[pos * 2], &rest[i * 4], 4);
    used++;
  }
  rest.erase(rest.begin(), rest.begin() + count * 4);
  if (used > maximum) {
    readPos = (readPos + used - reserve) % frames;
    used = reserve;
  }
}

void AudioPlayer::fill(int16_t* out, int wanted)
{
  std::lock_guard<std::mutex> guard(lock);
  const size_t frames = ring.size() / 2;
  size_t count;

  if (!playing && used >= reserve)
    playing = true;
  count = playing ? std::min(used, (size_t)wanted) : 0;
  for (size_t i = 0; i < count; i++)
    memcpy(&out[i * 2], &ring[(readPos + i) % frames * 2], 4);
  memset(&out[count * 2], 0, (wanted - count) * 4);
  readPos = (readPos + count) % frames;
  used -= count;
  if (count < (size_t)wanted)
    playing = false;
}
