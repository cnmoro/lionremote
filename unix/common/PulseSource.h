/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// The sound of a desktop, from PulseAudio or from PipeWire, which speaks the
// same protocol.

#ifndef __PULSESOURCE_H__
#define __PULSESOURCE_H__

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#include <rfb/AudioSource.h>

struct pa_context;
struct pa_mainloop;
struct pa_server_info;
struct pa_sink_info;
struct pa_sink_input_info;
struct pa_stream;

class PulseSource : public rfb::AudioSource {
public:
  // Without a display this is what the speakers play. With the number of an
  // X server it is only what the programs in there play. Those get an output
  // of their own, which exists for as long as this does.
  PulseSource(const char* display=nullptr);
  ~PulseSource();

protected:
  void start() override;
  void stop() override;

private:
  void wake();
  void run();
  bool session();
  void record(bool enable);
  void makeSink();
  void watch();

  static void stateChanged(pa_context* context, void* self);
  static void serverInfo(pa_context* context, const pa_server_info* info,
                         void* self);
  static void sinkInfo(pa_context* context, const pa_sink_info* info,
                       int end, void* self);
  static void inputInfo(pa_context* context, const pa_sink_input_info* info,
                        int end, void* self);
  static void sinkMade(pa_context* context, uint32_t index, void* self);
  static void dataReady(pa_stream* stream, size_t length, void* self);

  std::string display, sink;
  std::atomic<bool> wanted, quit;

  std::mutex mutex;
  std::condition_variable condition;
  pa_mainloop* mainloop;            // changes with the mutex held

  // Only for the thread
  pa_context* context;
  pa_stream* stream;
  std::string recorded, defaultSink;
  uint32_t module, sinkIndex;
  bool sinkFound, sinkReady;
  std::thread thread;
};

#endif
