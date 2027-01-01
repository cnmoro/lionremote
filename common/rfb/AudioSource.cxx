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

#include <lioncore.h>

#include <rfb/AudioSource.h>

using namespace rfb;

AudioFeed::AudioFeed()
  : feed(new lioncore_Feed), ring(48000 * 2)
{
  lc_feed_init(feed.get());
}

AudioFeed::~AudioFeed()
{
}

bool AudioFeed::setFormat(unsigned format, unsigned channels, unsigned rate)
{
  std::lock_guard<std::mutex> lock(mutex);
  return lc_feed_format(feed.get(), format, channels, rate);
}

void AudioFeed::put(const int16_t* samples, size_t frames)
{
  std::lock_guard<std::mutex> lock(mutex);
  lc_feed_put(feed.get(), ring.data(), ring.size(), samples, frames * 2);
}

bool AudioFeed::take(std::vector<uint8_t>* data)
{
  std::lock_guard<std::mutex> lock(mutex);

  // Enough for the most that it waits with, in the largest format
  data->resize(7200 * 2 * 4 * 2 + 64);
  data->resize(lc_feed_take(feed.get(), ring.data(), ring.size(),
                            data->data(), data->size()));
  return feed->active != 0;
}

void AudioSource::add(AudioFeed* feed)
{
  bool first;

  {
    std::lock_guard<std::mutex> lock(mutex);
    first = feeds.empty();
    feeds.push_back(feed);
  }
  if (first)
    start();
}

void AudioSource::remove(AudioFeed* feed)
{
  bool last;

  {
    std::lock_guard<std::mutex> lock(mutex);
    last = !feeds.empty();
    feeds.remove(feed);
    last = last && feeds.empty();
  }
  if (last)
    stop();
}

void AudioSource::captured(const int16_t* samples, size_t frames)
{
  std::lock_guard<std::mutex> lock(mutex);
  for (AudioFeed* feed : feeds)
    feed->put(samples, frames);
}
