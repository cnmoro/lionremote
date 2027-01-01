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

#include <algorithm>

#include <rfb/Stripes.h>

using namespace rfb;

// Memory bandwidth is the limit beyond this
static const unsigned maxThreads = 4;

Stripes::Stripes()
  : work(nullptr), rows(0), generation(0), remaining(0), stop(false)
{
}

Stripes::~Stripes()
{
  {
    std::lock_guard<std::mutex> lock(mutex);
    stop = true;
  }
  wake.notify_all();
  for (std::thread& t : threads)
    t.join();
}

void Stripes::piece(unsigned index)
{
  unsigned count = threads.size() + 1;
  int first = (int)((int64_t)rows * index / count) & ~1;
  int last = index + 1 == count ? rows :
             (int)((int64_t)rows * (index + 1) / count) & ~1;
  if (first < last)
    (*work)(first, last);
}

void Stripes::run(int rows_, const std::function<void(int, int)>& work_)
{
  // Waking threads costs more than a small piece of work
  if (rows_ < 128) {
    work_(0, rows_);
    return;
  }

  if (threads.empty()) {
    unsigned cores = std::thread::hardware_concurrency();
    unsigned count = std::min(std::max(cores / 2, 1u), maxThreads);
    for (unsigned i = 1; i < count; i++)
      threads.push_back(std::thread(&Stripes::worker, this, i));
  }

  {
    std::lock_guard<std::mutex> lock(mutex);
    rows = rows_;
    work = &work_;
    remaining = threads.size();
    generation++;
  }
  wake.notify_all();
  piece(0);

  std::unique_lock<std::mutex> lock(mutex);
  finished.wait(lock, [this] { return remaining == 0; });
}

void Stripes::worker(unsigned index)
{
  unsigned seen = 0;
  std::unique_lock<std::mutex> lock(mutex);

  while (true) {
    wake.wait(lock, [&] { return stop || generation != seen; });
    if (stop)
      return;
    seen = generation;
    lock.unlock();
    piece(index);
    lock.lock();
    if (--remaining == 0)
      finished.notify_one();
  }
}
