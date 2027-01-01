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

#include <aaudio/AAudio.h>

#include <core/LogWriter.h>

#include "AudioPlayer.h"

static core::LogWriter vlog("Audio");

static const int rate = 48000;
// Opening a device takes a while, so it is kept for the next sound. But it
// uses power, and there might not be one.
static const unsigned longestSilence = rate * 30;

static aaudio_data_callback_result_t fillBuffer(AAudioStream*, void* user,
                                                void* data, int32_t frames)
{
  ((AudioPlayer*)user)->fill((int16_t*)data, frames);
  if (((AudioPlayer*)user)->idle()) {
    ((AudioPlayer*)user)->lost();
    return AAUDIO_CALLBACK_RESULT_STOP;
  }
  return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static void streamError(AAudioStream*, void* user, aaudio_result_t)
{
  // Headphones came or went. It can't be closed from here.
  ((AudioPlayer*)user)->lost();
}

AudioPlayer::AudioPlayer()
  : stream(nullptr), broken(false), ring(rate * 2), silent(0)
{
  lc_player_init(&player);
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
  if (!stream)
    return;
  AAudioStream_close(stream);
  stream = nullptr;
  vlog.info("%u gaps in the sound, and %u times too much of it",
            player.gaps, player.skipped);
}

void AudioPlayer::start()
{
  {
    std::lock_guard<std::mutex> guard(lock);
    lc_player_begin(&player);
    rest.clear();
    silent = 0;
  }
  if (broken)
    close();
  if (!stream)
    open();
}

void AudioPlayer::stop()
{
  std::lock_guard<std::mutex> guard(lock);
  lc_player_end(&player);
}

void AudioPlayer::play(const uint8_t* data, size_t length)
{
  if (broken) {
    close();
    open();
  }
  if (!stream)
    return;

  std::lock_guard<std::mutex> guard(lock);
  rest.insert(rest.end(), data, data + length);
  // Little endian on the network, as well as here
  samples.resize(rest.size() / 4 * 2);
  memcpy(samples.data(), rest.data(), samples.size() * 2);
  rest.erase(rest.begin(), rest.begin() + samples.size() * 2);
  lc_player_put(&player, ring.data(), ring.size(),
                samples.data(), samples.size());
}

void AudioPlayer::fill(int16_t* out, int wanted)
{
  std::lock_guard<std::mutex> guard(lock);
  lc_player_take(&player, ring.data(), ring.size(), out, wanted * 2);
  silent = player.ending && !player.playing ? silent + wanted : 0;
}

bool AudioPlayer::idle()
{
  std::lock_guard<std::mutex> guard(lock);
  return silent > longestSilence;
}
