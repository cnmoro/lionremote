/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Devices on this computer, through libusb

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <string.h>
#ifndef WIN32
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <condition_variable>
#include <stdexcept>
#include <thread>

#include <libusb.h>

#include <core/LogWriter.h>
#include <core/i18n.h>
#include <core/string.h>

#include <rfb/Usb.h>
#ifdef __linux__
#include <rfb/UsbLinux.h>
#endif

using namespace rfb;

static core::LogWriter vlog("Usb");

static int toStatus(libusb_transfer_status status)
{
  switch (status) {
  case LIBUSB_TRANSFER_COMPLETED: return usb::StatusOk;
  case LIBUSB_TRANSFER_TIMED_OUT: return usb::StatusTimeout;
  case LIBUSB_TRANSFER_CANCELLED: return usb::StatusCancelled;
  case LIBUSB_TRANSFER_STALL:     return usb::StatusStall;
  case LIBUSB_TRANSFER_NO_DEVICE: return usb::StatusNoDevice;
  case LIBUSB_TRANSFER_OVERFLOW:  return usb::StatusOverflow;
  default:                        return usb::StatusProtocol;
  }
}

static int fromError(int error)
{
  switch (error) {
  case 0:                         return usb::StatusOk;
  case LIBUSB_ERROR_NO_DEVICE:    return usb::StatusNoDevice;
  case LIBUSB_ERROR_PIPE:         return usb::StatusStall;
  case LIBUSB_ERROR_NOT_FOUND:    return usb::StatusStall;
  case LIBUSB_ERROR_TIMEOUT:      return usb::StatusTimeout;
  default:                        return usb::StatusProtocol;
  }
}

static uint8_t findSpeed(libusb_device* device)
{
  switch (libusb_get_device_speed(device)) {
  case LIBUSB_SPEED_LOW:        return usb::SpeedLow;
  case LIBUSB_SPEED_FULL:       return usb::SpeedFull;
  case LIBUSB_SPEED_HIGH:       return usb::SpeedHigh;
  case LIBUSB_SPEED_SUPER:      return usb::SpeedSuper;
  case LIBUSB_SPEED_SUPER_PLUS: return usb::SpeedSuperPlus;
  default:                      return usb::SpeedHigh;
  }
}

namespace {

  class LibusbSource : public usb::Source {
  public:
    LibusbSource(libusb_context* context, libusb_device_handle* handle,
                 int fd, int guard);
    ~LibusbSource();

    void submit(std::shared_ptr<usb::Transfer> transfer) override;
    void cancel(const std::shared_ptr<usb::Transfer>& transfer) override;
    int setConfiguration(int value) override;
    int setInterface(int number, int alternate) override;
    int clearHalt(uint8_t endpoint) override;

  private:
    struct Job {
      LibusbSource* self;
      std::shared_ptr<usb::Transfer> transfer;
      std::vector<uint8_t> buffer;
      libusb_transfer* handle;
      int error;
    };

    static void LIBUSB_CALL done(libusb_transfer* handle);
    void finish(Job* job);
    void describe();
    void claim();
    void release(bool attach);
    void close();
    void events();

    libusb_context* context;
    libusb_device_handle* handle;
    int fd, guard;
    std::vector<int> claimed;
    std::thread thread;
    std::atomic<bool> stop;

    std::mutex mutex;
    std::condition_variable empty;
    std::map<usb::Transfer*, Job*> jobs;
    std::vector<Job*> failed;
  };

}

LibusbSource::LibusbSource(libusb_context* context_,
                           libusb_device_handle* handle_, int fd_,
                           int guard_)
  : context(context_), handle(handle_), fd(fd_), guard(guard_), stop(false)
{
  try {
    describe();
    claim();
  } catch (std::exception&) {
    close();
    throw;
  }
  thread = std::thread([this]() { events(); });
}

void LibusbSource::describe()
{
  libusb_device* device = libusb_get_device(handle);
  libusb_device_descriptor d;
  uint8_t raw[18];

  speed = findSpeed(device);

  // As the device says it, and not what libusb makes of it
  if (libusb_get_device_descriptor(device, &d) != 0 ||
      libusb_get_descriptor(handle, LIBUSB_DT_DEVICE, 0, raw, 18) != 18)
    throw std::runtime_error("The device doesn't answer");
  deviceDescriptor.assign(raw, raw + 18);
  for (int i = 0; i < d.bNumConfigurations; i++) {
    std::vector<uint8_t> c(9);
    if (libusb_get_descriptor(handle, LIBUSB_DT_CONFIG, i, c.data(), 9) != 9)
      throw std::runtime_error("The device doesn't answer");
    c.resize(std::max(9, c[2] | c[3] << 8));
    int n = libusb_get_descriptor(handle, LIBUSB_DT_CONFIG, i, c.data(),
                                  c.size());
    if (n < 9)
      throw std::runtime_error("The device doesn't answer");
    c.resize(n);
    configurations.push_back(c);
  }
}

LibusbSource::~LibusbSource()
{
  {
    std::unique_lock<std::mutex> lock(mutex);
    for (const auto& j : jobs)
      libusb_cancel_transfer(j.second->handle);
    if (!empty.wait_for(lock, std::chrono::seconds(3),
                        [this]() { return jobs.empty(); }))
      vlog.error("The device doesn't give back its transfers");
  }
  stop = true;
  libusb_interrupt_event_handler(context);
  thread.join();
  release(true);
  close();
}

void LibusbSource::close()
{
  libusb_close(handle);
  libusb_exit(context);
#ifndef WIN32
  if (fd >= 0)
    ::close(fd);
  if (guard >= 0)
    ::close(guard);
#endif
}

void LibusbSource::claim()
{
  libusb_config_descriptor* config;
  std::string error;

  if (libusb_get_active_config_descriptor(libusb_get_device(handle),
                                          &config) != 0)
    return;
  for (int i = 0; i < config->bNumInterfaces; i++) {
    int number, result;

    if (config->interface[i].num_altsetting < 1)
      continue;
    number = config->interface[i].altsetting[0].bInterfaceNumber;
    libusb_detach_kernel_driver(handle, number);
    result = libusb_claim_interface(handle, number);
    if (result != 0)
      error = libusb_error_name(result);
    else
      claimed.push_back(number);
  }
  libusb_free_config_descriptor(config);

  if (!error.empty()) {
    release(true);
#ifdef __APPLE__
    throw std::runtime_error("macOS is using this device. It only lets go of "
                             "it if LionRemote runs as root.");
#else
    throw std::runtime_error("Another program is using this device (" +
                             error + ")");
#endif
  }
}

void LibusbSource::release(bool attach)
{
  for (int number : claimed)
    libusb_release_interface(handle, number);
  if (attach) {
    // The drivers here should find it as if it had just been plugged in
    if (!claimed.empty())
      libusb_reset_device(handle);
    for (int number : claimed)
      libusb_attach_kernel_driver(handle, number);
  }
  claimed.clear();
}

void LibusbSource::events()
{
  while (!stop) {
    struct timeval tv = { 1, 0 };
    std::vector<Job*> gone;

    libusb_handle_events_timeout_completed(context, &tv, nullptr);
    {
      std::lock_guard<std::mutex> lock(mutex);
      gone.swap(failed);
    }
    for (Job* job : gone) {
      job->transfer->status = fromError(job->error);
      finish(job);
    }
  }
}

void LibusbSource::submit(std::shared_ptr<usb::Transfer> t)
{
  Job* job = new Job();
  libusb_transfer* h;
  size_t setup = t->type == usb::Control ? 8 : 0;

  job->self = this;
  job->transfer = t;
  job->handle = h = libusb_alloc_transfer(t->packets.size());
  job->buffer.resize(setup + t->length);
  if (setup)
    memcpy(job->buffer.data(), t->setup, 8);
  if (!t->in() && !t->data.empty())
    memcpy(job->buffer.data() + setup, t->data.data(),
           std::min(t->data.size(), (size_t)t->length));

  h->dev_handle = handle;
  h->endpoint = t->type == usb::Control ? 0 : t->endpoint;
  h->type = t->type;
  h->timeout = 0;
  h->buffer = job->buffer.data();
  h->length = job->buffer.size();
  h->user_data = job;
  h->callback = done;
  h->num_iso_packets = t->packets.size();
  for (size_t i = 0; i < t->packets.size(); i++)
    h->iso_packet_desc[i].length = t->packets[i].length;
#ifdef __linux__
  if ((t->flags & usb::ZeroPacket) && t->type == usb::Bulk && !t->in())
    h->flags |= LIBUSB_TRANSFER_ADD_ZERO_PACKET;
#endif

  {
    std::lock_guard<std::mutex> lock(mutex);
    jobs[t.get()] = job;
    job->error = libusb_submit_transfer(h);
    if (job->error == 0)
      return;
    failed.push_back(job);
  }
  libusb_interrupt_event_handler(context);
}

void LibusbSource::cancel(const std::shared_ptr<usb::Transfer>& t)
{
  std::lock_guard<std::mutex> lock(mutex);
  std::map<usb::Transfer*, Job*>::iterator it = jobs.find(t.get());

  if (it != jobs.end())
    libusb_cancel_transfer(it->second->handle);
}

void LIBUSB_CALL LibusbSource::done(libusb_transfer* h)
{
  Job* job = (Job*)h->user_data;
  usb::Transfer* t = job->transfer.get();

  t->status = toStatus(h->status);
  if (t->packets.empty()) {
    size_t setup = t->type == usb::Control ? 8 : 0;

    t->actual = h->actual_length;
    if (t->in())
      t->data.assign(job->buffer.begin() + setup,
                     job->buffer.begin() + setup + h->actual_length);
  } else {
    size_t offset = 0;

    t->actual = 0;
    if (t->in())
      t->data.clear();
    for (size_t i = 0; i < t->packets.size(); i++) {
      usb::Packet& p = t->packets[i];
      p.actual = h->iso_packet_desc[i].actual_length;
      p.status = toStatus(h->iso_packet_desc[i].status);
      if (p.actual > p.length)
        p.actual = p.length;
      if (t->in())
        t->data.insert(t->data.end(), job->buffer.begin() + offset,
                       job->buffer.begin() + offset + p.actual);
      offset += p.length;
      t->actual += p.actual;
    }
  }

  job->self->finish(job);
}

void LibusbSource::finish(Job* job)
{
  std::shared_ptr<usb::Transfer> t = job->transfer;

  // completed() may submit it again right away
  {
    std::lock_guard<std::mutex> lock(mutex);
    jobs.erase(t.get());
  }
  libusb_free_transfer(job->handle);
  delete job;
  if (completed)
    completed(t);
  std::lock_guard<std::mutex> lock(mutex);
  empty.notify_all();
}

int LibusbSource::setConfiguration(int value)
{
  int current = -1;

  libusb_get_configuration(handle, &current);
  // Most devices only have one. To set it again would reset it, and
  // needs all the interfaces.
  if (current == value)
    return 0;
  release(false);
  int result = libusb_set_configuration(handle, value);
  try {
    claim();
  } catch (std::exception& e) {
    vlog.error("%s", e.what());
    return usb::StatusProtocol;
  }
  return fromError(result);
}

int LibusbSource::setInterface(int number, int alternate)
{
  return fromError(libusb_set_interface_alt_setting(handle, number,
                                                    alternate));
}

int LibusbSource::clearHalt(uint8_t endpoint)
{
  return fromError(libusb_clear_halt(handle, endpoint));
}

#ifndef __linux__
static std::string text(libusb_device_handle* handle, uint8_t index)
{
  unsigned char data[128];
  int n = index ? libusb_get_string_descriptor_ascii(handle, index, data,
                                                     sizeof(data)) : 0;
  return n > 0 ? std::string((char*)data, n) : std::string();
}
#endif

// The class of an interface says more than that of the device, if that one
// says to look there
static uint8_t findClass(libusb_device* device,
                         const libusb_device_descriptor& d)
{
  libusb_config_descriptor* config;
  uint8_t best = d.bDeviceClass;

  if (best != 0 && best != 0xef && best != 0xff)
    return best;
  if (libusb_get_active_config_descriptor(device, &config) != 0)
    return best;
  for (int i = 0; i < config->bNumInterfaces; i++) {
    uint8_t c;
    if (config->interface[i].num_altsetting < 1)
      continue;
    c = config->interface[i].altsetting[0].bInterfaceClass;
    // A camera with a microphone is a camera, and a headset with buttons
    // is for sound
    if (c == 0x0e || best == 0 || best == 0xef || best == 0xff ||
        (c == 0x01 && best == 0x03))
      best = c;
  }
  libusb_free_config_descriptor(config);
  return best;
}

#ifndef __ANDROID__

bool usb::canSend(std::string*)
{
  return true;
}

std::vector<usb::Info> usb::list()
{
  // Names are only asked for once
  static std::mutex mutex;
  static std::map<std::string, std::string> names;
  static libusb_context* context;
  std::lock_guard<std::mutex> lock(mutex);
  std::map<std::string, std::string> newNames;
  std::vector<Info> infos;
  libusb_device** devices;
  ssize_t count;

  if (context == nullptr && libusb_init(&context) != 0)
    return infos;
  count = libusb_get_device_list(context, &devices);
  for (ssize_t i = 0; i < count; i++) {
    libusb_device_descriptor d;
    libusb_device_handle* handle;
    Info info;
    std::string key;

    if (libusb_get_device_descriptor(devices[i], &d) != 0 ||
        d.bDeviceClass == LIBUSB_CLASS_HUB)
      continue;
    info.id = core::format("%d-%d", libusb_get_bus_number(devices[i]),
                           libusb_get_device_address(devices[i]));
    info.vendor = d.idVendor;
    info.product = d.idProduct;
    info.deviceClass = findClass(devices[i], d);
    info.speed = findSpeed(devices[i]);

    key = core::format("%s %04x:%04x", info.id.c_str(), d.idVendor,
                       d.idProduct);
    if (names.count(key)) {
      info.name = names[key];
    } else {
#ifdef __linux__
      info.name = usbName(libusb_get_bus_number(devices[i]),
                          libusb_get_device_address(devices[i]));
      (void)handle;
#else
      if (libusb_open(devices[i], &handle) == 0) {
        std::string maker = text(handle, d.iManufacturer);
        info.name = text(handle, d.iProduct);
        if (!maker.empty() && info.name.compare(0, maker.size(), maker) != 0)
          info.name = maker + " " + info.name;
        libusb_close(handle);
      }
#endif
      if (info.name.empty())
        info.name = core::format("USB %04x:%04x", d.idVendor, d.idProduct);
    }
    newNames[key] = info.name;
#ifdef __linux__
    // This one is from forwarding, and would go around in circles
    if (usbIsVirtual(libusb_get_bus_number(devices[i])))
      continue;
    info.problem = usbProblem(libusb_get_bus_number(devices[i]),
                              libusb_get_device_address(devices[i]));
#endif
    infos.push_back(info);
  }
  if (count >= 0)
    libusb_free_device_list(devices, 1);
  names.swap(newNames);
  return infos;
}

#endif

#ifdef __linux__

static std::unique_ptr<usb::Source> wrap(int fd, int guard)
{
  libusb_context* context;
  libusb_device_handle* handle;
  int result;

  // Only that one device is of interest, and Android doesn't allow more
  struct libusb_init_option option = libusb_init_option();
  option.option = LIBUSB_OPTION_NO_DEVICE_DISCOVERY;
  result = libusb_init_context(&context, &option, 1);
  if (result == 0) {
    result = libusb_wrap_sys_device(context, (intptr_t)fd, &handle);
    if (result != 0)
      libusb_exit(context);
  }
  if (result != 0) {
    ::close(fd);
    if (guard >= 0)
      ::close(guard);
    throw std::runtime_error(libusb_error_name(result));
  }
  return std::unique_ptr<usb::Source>(new LibusbSource(context, handle, fd,
                                                       guard));
}

#endif

#ifdef __ANDROID__

static std::mutex androidMutex;
static std::vector<usb::Info> androidDevices;
static std::function<int(const std::string&)> androidOpen;

void usb::setDevices(const std::vector<Info>& devices,
                     std::function<int(const std::string& id)> open)
{
  std::lock_guard<std::mutex> lock(androidMutex);
  androidDevices = devices;
  androidOpen = open;
}

bool usb::canSend(std::string*)
{
  return true;
}

std::vector<usb::Info> usb::list()
{
  std::lock_guard<std::mutex> lock(androidMutex);
  return androidDevices;
}

std::unique_ptr<usb::Source> usb::open(const std::string& id)
{
  std::function<int(const std::string&)> get;
  int fd;

  {
    std::lock_guard<std::mutex> lock(androidMutex);
    get = androidOpen;
  }
  fd = get ? get(id) : -1;
  if (fd < 0)
    throw std::runtime_error("Android didn't allow it");
  return wrap(fd, -1);
}

#elif defined(__linux__)

std::unique_ptr<usb::Source> usb::open(const std::string& id)
{
  int bus, address, fd, guard;
  std::string problem;

  if (sscanf(id.c_str(), "%d-%d", &bus, &address) != 2)
    throw std::runtime_error("No such device");
  problem = usbProblem(bus, address);
  if (!problem.empty())
    throw std::runtime_error(problem);
  fd = usbOpen(bus, address, &guard);
  return wrap(fd, guard);
}

#else

std::unique_ptr<usb::Source> usb::open(const std::string& id)
{
  libusb_context* context;
  libusb_device_handle* handle = nullptr;
  libusb_device** devices;
  ssize_t count;
  int result;

  result = libusb_init(&context);
  if (result != 0)
    throw std::runtime_error(libusb_error_name(result));
  result = LIBUSB_ERROR_NO_DEVICE;
  count = libusb_get_device_list(context, &devices);
  for (ssize_t i = 0; i < count; i++) {
    if (id == core::format("%d-%d", libusb_get_bus_number(devices[i]),
                           libusb_get_device_address(devices[i])))
      result = libusb_open(devices[i], &handle);
  }
  if (count >= 0)
    libusb_free_device_list(devices, 1);
  if (result != 0) {
    libusb_exit(context);
    throw std::runtime_error(libusb_error_name(result));
  }
  return std::unique_ptr<Source>(new LibusbSource(context, handle, -1,
                                                  -1));
}

#endif

#if defined(__APPLE__) || defined(__ANDROID__)

// A virtual device would need a driver, which neither of them lets in

bool usb::canReceive(std::string* reason)
{
#ifdef __ANDROID__
  *reason = _("Android can't use devices of other computers");
#else
  *reason = _("macOS can't use devices of other computers");
#endif
  return false;
}

int usb::plug(uint8_t, const std::vector<uint8_t>&,
              const std::vector<std::vector<uint8_t>>&, const std::string&)
{
  throw std::runtime_error("Not possible on this system");
}

void usb::unplug(int)
{
}

#endif
