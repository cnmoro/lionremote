/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Splits work on a picture over a few threads that are kept around.

#ifndef __RFB_STRIPES_H__
#define __RFB_STRIPES_H__

#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace rfb {

  class Stripes {
  public:
    Stripes();
    ~Stripes();

    // run() calls work(first, last) for pieces of 0..rows, in parallel,
    // and returns when everything is done. Pieces start at a multiple
    // of two.
    void run(int rows, const std::function<void(int, int)>& work);
    // runTasks() runs independent tasks work(i, i + 1), in parallel, even
    // when there are fewer than 128 of them.
    void runTasks(int tasks, const std::function<void(int, int)>& work);

  private:
    void worker(unsigned index);
    void piece(unsigned index);

    std::vector<std::thread> threads;
    std::mutex mutex;
    std::condition_variable wake, finished;
    const std::function<void(int, int)>* work;
    int rows;
    unsigned generation, remaining;
    bool stop;
    bool taskMode;
  };

}

#endif
