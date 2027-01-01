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

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <chrono>
#include <fstream>

#include <pulse/pulseaudio.h>

#include <core/LogWriter.h>
#include <core/string.h>

#include "PulseSource.h"

static core::LogWriter vlog("PulseSource");

static const char* sinkPrefix = "lionremote-";

static const pa_sample_spec format = { PA_SAMPLE_S16NE, 48000, 2 };

PulseSource::PulseSource(const char* display_)
  : display(display_ ? display_ : ""),
    sink(display.empty() ? "" : sinkPrefix + display),
    wanted(false), quit(false), mainloop(nullptr),
    context(nullptr), stream(nullptr), module(PA_INVALID_INDEX),
    sinkIndex(PA_INVALID_INDEX),
    sinkFound(false), sinkReady(false)
{
  sigset_t all, before;

  // Signals are for the main thread
  sigfillset(&all);
  pthread_sigmask(SIG_SETMASK, &all, &before);
  thread = std::thread(&PulseSource::run, this);
  pthread_sigmask(SIG_SETMASK, &before, nullptr);
}

PulseSource::~PulseSource()
{
  quit = true;
  wake();
  thread.join();
}

void PulseSource::start()
{
  wanted = true;
  wake();
}

void PulseSource::stop()
{
  wanted = false;
  wake();
}

void PulseSource::wake()
{
  std::lock_guard<std::mutex> lock(mutex);
  if (mainloop)
    pa_mainloop_wakeup(mainloop);
  condition.notify_all();
}

void PulseSource::run()
{
  bool complained = false;

  while (!quit) {
    bool worked = session();

    if (quit)
      break;
    if (!worked && !complained) {
      vlog.info("There is no sound server yet, so there is no sound");
      complained = true;
    }
    if (worked)
      complained = false;

    // It might be started later, or again
    std::unique_lock<std::mutex> lock(mutex);
    condition.wait_for(lock, std::chrono::seconds(5),
                       [this] { return quit.load(); });
  }
}

// Returns false if there was no connection
bool PulseSource::session()
{
  pa_mainloop* loop = pa_mainloop_new();
  pa_proplist* properties;
  std::string server;
  bool connected = false;

  {
    std::lock_guard<std::mutex> lock(mutex);
    mainloop = loop;
  }

  // A server that isn't started from a session doesn't know where to look
  if (!getenv("XDG_RUNTIME_DIR") && !getenv("PULSE_SERVER")) {
    std::string path = core::format("/run/user/%d/pulse/native",
                                    (int)geteuid());
    if (access(path.c_str(), W_OK) == 0)
      server = "unix:" + path;
  }

  properties = pa_proplist_new();
  pa_proplist_sets(properties, PA_PROP_APPLICATION_NAME, "LionRemote");
  pa_proplist_sets(properties, PA_PROP_APPLICATION_ICON_NAME, "lionremote");
  context = pa_context_new_with_proplist(pa_mainloop_get_api(loop),
                                         "LionRemote", properties);
  pa_proplist_free(properties);
  recorded.clear();
  defaultSink.clear();
  module = PA_INVALID_INDEX;
  sinkFound = sinkReady = false;

  pa_context_set_state_callback(context, stateChanged, this);
  if (pa_context_connect(context, server.empty() ? nullptr : server.c_str(),
                         PA_CONTEXT_NOAUTOSPAWN, nullptr) >= 0) {
    while (!quit && PA_CONTEXT_IS_GOOD(pa_context_get_state(context))) {
      if (pa_context_get_state(context) == PA_CONTEXT_READY) {
        connected = true;
        record(wanted && (sink.empty() ? !defaultSink.empty() :
                                         sinkReady));
      }
      if (pa_mainloop_iterate(loop, 1, nullptr) < 0)
        break;
    }
  }

  record(false);
  // Otherwise it would stay there forever
  if (module != PA_INVALID_INDEX &&
      pa_context_get_state(context) == PA_CONTEXT_READY) {
    pa_operation* o = pa_context_unload_module(context, module, nullptr,
                                               nullptr);
    // Nobody should have to wait for a sound server that hangs
    for (int i = 0; o && i < 50 &&
         pa_operation_get_state(o) == PA_OPERATION_RUNNING; i++) {
      if (pa_mainloop_prepare(loop, 20000) < 0 || pa_mainloop_poll(loop) < 0 ||
          pa_mainloop_dispatch(loop) < 0)
        break;
    }
    if (o)
      pa_operation_unref(o);
  }

  pa_context_set_state_callback(context, nullptr, nullptr);
  pa_context_disconnect(context);
  pa_context_unref(context);
  context = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex);
    mainloop = nullptr;
  }
  pa_mainloop_free(loop);
  return connected;
}

static void forget(pa_operation* operation)
{
  if (operation)
    pa_operation_unref(operation);
}

void PulseSource::stateChanged(pa_context* context, void* self_)
{
  PulseSource* self = (PulseSource*)self_;

  if (pa_context_get_state(context) != PA_CONTEXT_READY)
    return;

  if (!self->sink.empty()) {
    forget(pa_context_get_sink_info_by_name(context, self->sink.c_str(),
                                            sinkInfo, self));
    return;
  }
  // Headphones come and go
  pa_context_set_subscribe_callback(
    context, [](pa_context* c, pa_subscription_event_type_t, uint32_t,
                void* user) {
      forget(pa_context_get_server_info(c, serverInfo, user));
    }, self);
  forget(pa_context_subscribe(context, PA_SUBSCRIPTION_MASK_SERVER, nullptr,
                              nullptr));
  forget(pa_context_get_server_info(context, serverInfo, self));
}

void PulseSource::serverInfo(pa_context*, const pa_server_info* info,
                             void* self)
{
  ((PulseSource*)self)->defaultSink =
    info && info->default_sink_name ? info->default_sink_name : "";
}

void PulseSource::sinkInfo(pa_context*, const pa_sink_info* info, int end,
                           void* self_)
{
  PulseSource* self = (PulseSource*)self_;

  // One from before, if we were killed. It is ours to clean up again.
  if (info) {
    self->sinkFound = true;
    self->sinkIndex = info->index;
    self->module = info->owner_module;
    return;
  }
  if (end && self->sinkFound)
    self->watch();
  else if (end && self->module == PA_INVALID_INDEX)
    self->makeSink();
}

void PulseSource::makeSink()
{
  std::string arguments = core::format(
    "sink_name=%s rate=48000 channels=2 "
    "sink_properties=device.description=LionRemote-%s",
    sink.c_str(), display.c_str());

  forget(pa_context_load_module(context, "module-null-sink",
                                arguments.c_str(), sinkMade, this));
}

void PulseSource::sinkMade(pa_context* context, uint32_t index, void* self_)
{
  PulseSource* self = (PulseSource*)self_;

  if (index == PA_INVALID_INDEX) {
    vlog.error("Could not make an output for sound: %s",
               pa_strerror(pa_context_errno(context)));
    return;
  }
  self->module = index;
  forget(pa_context_get_sink_info_by_name(context, self->sink.c_str(),
                                          sinkInfo, self));
}

// The display that a process started with, as just the number. Some programs
// write over that, so their parents are asked as well.
static std::string displayOf(int pid)
{
  for (int i = 0; i < 10 && pid > 1; i++) {
    std::string path = core::format("/proc/%d/", pid);
    std::ifstream environment(path + "environ", std::ios::binary);
    std::ifstream stat(path + "stat");
    std::string line;

    while (std::getline(environment, line, '\0')) {
      if (line.compare(0, 8, "DISPLAY=") != 0)
        continue;
      size_t colon = line.rfind(':');
      if (colon == std::string::npos)
        return "";
      // Another computer
      if (colon != 8 && line.compare(8, colon - 8, "unix") != 0)
        return "";
      return line.substr(colon + 1, line.find('.', colon) - colon - 1);
    }

    // The name can have anything in it, but it ends with the last bracket
    std::getline(stat, line, '\0');
    size_t bracket = line.rfind(')');
    char state;
    pid = 0;
    if (bracket != std::string::npos)
      sscanf(line.c_str() + bracket + 1, " %c %d", &state, &pid);
  }
  return "";
}

// Brings the programs of our display to our output. They don't know about it,
// and the same sound server is used by all desktops of a user.
void PulseSource::watch()
{
  sinkReady = true;
  vlog.info("Programs in this desktop play sound on the output %s",
            sink.c_str());

  pa_context_set_subscribe_callback(
    context, [](pa_context* c, pa_subscription_event_type_t type,
                uint32_t index, void* user) {
      // A new one might not have an output yet, and then there is a change
      if ((type & PA_SUBSCRIPTION_EVENT_TYPE_MASK) !=
          PA_SUBSCRIPTION_EVENT_REMOVE)
        forget(pa_context_get_sink_input_info(c, index, inputInfo, user));
    }, this);
  forget(pa_context_subscribe(context, PA_SUBSCRIPTION_MASK_SINK_INPUT,
                              nullptr, nullptr));
  forget(pa_context_get_sink_input_info_list(context, inputInfo, this));
}

void PulseSource::inputInfo(pa_context* context,
                            const pa_sink_input_info* info, int,
                            void* self_)
{
  PulseSource* self = (PulseSource*)self_;
  const char* pid;
  std::string theirs, target;

  if (!info)
    return;
  pid = pa_proplist_gets(info->proplist, PA_PROP_APPLICATION_PROCESS_ID);
  theirs = pid ? displayOf(atoi(pid)) : "";
  if (theirs.empty())
    return;
  target = sinkPrefix + theirs;

  if (theirs == self->display) {
    if (info->sink == self->sinkIndex)
      return;
    vlog.debug("Program %s plays sound", pid);
    forget(pa_context_move_sink_input_by_name(context, info->index,
                                              target.c_str(), nullptr,
                                              nullptr));
    return;
  }

  // Sound servers remember where a program played, which isn't right if it
  // is in another desktop now
  if (info->sink != self->sinkIndex)
    return;
  struct Move { uint32_t index; };
  Move* move = new Move{ info->index };
  pa_operation* o = pa_context_move_sink_input_by_name(
    context, info->index, target.c_str(),
    [](pa_context* c, int success, void* user) {
      if (!success)
        forget(pa_context_move_sink_input_by_name(
          c, ((Move*)user)->index, "@DEFAULT_SINK@", nullptr, nullptr));
      delete (Move*)user;
    }, move);
  if (!o)
    delete move;
  forget(o);
}

void PulseSource::record(bool enable)
{
  std::string source;
  pa_buffer_attr buffer;

  if (enable)
    source = (sink.empty() ? defaultSink : sink) + ".monitor";
  if (stream && !PA_STREAM_IS_GOOD(pa_stream_get_state(stream))) {
    // Most likely the output is gone, and there will be news about that
    if (source == recorded)
      return;
  }
  if (source == recorded)
    return;

  if (stream) {
    pa_stream_set_read_callback(stream, nullptr, nullptr);
    pa_stream_disconnect(stream);
    pa_stream_unref(stream);
    stream = nullptr;
  }
  recorded = source;
  if (!enable)
    return;

  stream = pa_stream_new(context, "Remote desktop", &format, nullptr);
  if (!stream)
    return;
  pa_stream_set_read_callback(stream, dataReady, this);

  // In pieces of 5 ms
  memset(&buffer, 0xff, sizeof(buffer));
  buffer.fragsize = pa_usec_to_bytes(5000, &format);
  if (pa_stream_connect_record(stream, source.c_str(), &buffer,
                               (pa_stream_flags_t)
                               (PA_STREAM_ADJUST_LATENCY |
                                PA_STREAM_DONT_MOVE)) < 0)
    vlog.error("Could not listen to %s: %s", source.c_str(),
               pa_strerror(pa_context_errno(context)));
  else
    vlog.debug("Listening to %s", source.c_str());
}

void PulseSource::dataReady(pa_stream* stream, size_t, void* self)
{
  while (pa_stream_readable_size(stream) > 0) {
    const void* data;
    size_t length;

    if (pa_stream_peek(stream, &data, &length) < 0 || length == 0)
      return;
    // There is no data in a hole
    if (data)
      ((PulseSource*)self)->captured((const int16_t*)data, length / 4);
    pa_stream_drop(stream);
  }
}
