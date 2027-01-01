/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Forwards a gamepad that doesn't exist, from this computer to itself, and
// looks if the system has it and how long its reports take.
//
//   usbcheck [seconds]

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#ifdef WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <setupapi.h>
#include <hidsdi.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <stdexcept>

#include <core/LogWriter.h>
#include <core/Logger_stdio.h>

#include <network/Socket.h>

#include <rfb/DeviceForwarder.h>
#include <rfb/UsbEmulated.h>

using namespace rfb;

static void connectedPair(int* a, int* b)
{
  struct sockaddr_in address;
  socklen_t length = sizeof(address);
  int server = socket(AF_INET, SOCK_STREAM, 0);

  memset(&address, 0, sizeof(address));
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  *a = socket(AF_INET, SOCK_STREAM, 0);
  if (bind(server, (struct sockaddr*)&address, sizeof(address)) != 0 ||
      listen(server, 1) != 0 ||
      getsockname(server, (struct sockaddr*)&address, &length) != 0 ||
      connect(*a, (struct sockaddr*)&address, sizeof(address)) != 0)
    throw std::runtime_error("No connection");
  *b = accept(server, nullptr, nullptr);
  DeviceChannel::closeSocket(server);
}

// The reports of the gamepad, as a program would get them

#ifdef WIN32
static HANDLE openGamepad()
{
  GUID guid;
  HDEVINFO set;
  SP_DEVICE_INTERFACE_DATA data;
  HANDLE found = INVALID_HANDLE_VALUE;

  HidD_GetHidGuid(&guid);
  set = SetupDiGetClassDevsW(&guid, nullptr, nullptr,
                             DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
  memset(&data, 0, sizeof(data));
  data.cbSize = sizeof(data);
  for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &guid, i, &data);
       i++) {
    union {
      SP_DEVICE_INTERFACE_DETAIL_DATA_W detail;
      char room[2048];
    } u;
    u.detail.cbSize = sizeof(u.detail);
    if (SetupDiGetDeviceInterfaceDetailW(set, &data, &u.detail, sizeof(u),
                                         nullptr, nullptr) &&
        wcsstr(u.detail.DevicePath, L"vid_1209&pid_0001"))
      found = CreateFileW(u.detail.DevicePath, GENERIC_READ,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                          OPEN_EXISTING, 0, nullptr);
  }
  SetupDiDestroyDeviceInfoList(set);
  return found;
}
static bool isOpen(HANDLE h) { return h != INVALID_HANDLE_VALUE; }
static int readGamepad(HANDLE h, uint8_t* report)
{
  // The number of the report comes first
  uint8_t data[64];
  DWORD n = 0;
  if (!ReadFile(h, data, sizeof(data), &n, nullptr) || n != 10) {
    printf("%u bytes, error %u\n", (unsigned)n, (unsigned)GetLastError());
    return -1;
  }
  memcpy(report, data + 1, 9);
  return 9;
}
#elif defined(__linux__)
static int openGamepad()
{
  for (int i = 0; i < 64; i++) {
    char path[64];
    snprintf(path, sizeof(path), "/sys/class/hidraw/hidraw%d/device/uevent",
             i);
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
      if (line.find("HID_ID=0003:00001209:00000001") != 0)
        continue;
      snprintf(path, sizeof(path), "/dev/hidraw%d", i);
      return open(path, O_RDONLY);
    }
  }
  return -1;
}
static bool isOpen(int fd) { return fd >= 0; }
static int readGamepad(int fd, uint8_t* report)
{
  struct pollfd p = { fd, POLLIN, 0 };
  if (poll(&p, 1, 1000) <= 0)
    return -1;
  return read(fd, report, 9);
}
#else
static int openGamepad() { return -1; }
static bool isOpen(int) { return false; }
static int readGamepad(int, uint8_t*) { return -1; }
#endif

int main(int argc, char** argv)
{
  typedef std::chrono::steady_clock Clock;
  uint8_t keys[2][deviceKeySize] = { "server", "client" };
  int seconds = argc > 1 ? atoi(argv[1]) : 5, a, b;
  UsbGamepad* gamepad = nullptr;
  std::vector<double> delays;
  double took = 0;
  int opened = 0;

  core::initStdIOLoggers();
  core::LogWriter::setLogParams(getenv("USBCHECK_LOG") ?
                                getenv("USBCHECK_LOG") : "*:stderr:30");
  network::initSockets();

  try {
    usb::Emulation e;
    e.info = usb::Info();
    e.info.id = "check";
    e.info.name = "Gamepad for tests";
    e.info.vendor = 0x1209;
    e.info.product = 1;
    e.info.deviceClass = 3;
    e.info.speed = usb::SpeedFull;
    e.open = [&gamepad, e]() {
      gamepad = new UsbGamepad(e.info.name);
      return std::unique_ptr<usb::Source>(gamepad);
    };
    usb::setEmulations({ e });

    connectedPair(&a, &b);
    DeviceForwarder server(true, std::unique_ptr<DeviceChannel>(
      new DeviceChannel(a, keys[0], keys[1])));
    DeviceForwarder client(false, std::unique_ptr<DeviceChannel>(
      new DeviceChannel(b, keys[1], keys[0])));
    server.run();
    client.run();

    Clock::time_point start = Clock::now();
    while (client.side(true).devices.empty()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      if (Clock::now() - start > std::chrono::seconds(30))
        throw std::runtime_error("The other side says nothing");
    }
    if (!client.side(true).receives)
      throw std::runtime_error(client.side(true).receiveProblem);

    start = Clock::now();
    client.start(false, "check");
    auto pad = openGamepad();
    while (!isOpen(pad)) {
      for (const DeviceForwarder::Device& d : client.side(false).devices) {
        if (d.info.id == "check" && !d.error.empty())
          throw std::runtime_error(d.error);
      }
      if (Clock::now() - start > std::chrono::seconds(60))
        throw std::runtime_error("The system doesn't have the gamepad");
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      pad = openGamepad();
    }
    took = std::chrono::duration<double>(Clock::now() - start).count();
    printf("There after %.1f s\n", took);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    for (int i = 0; i < seconds * 125; i++) {
      UsbGamepad::State s = UsbGamepad::State();
      uint8_t report[9];
      s.hat = 8;
      s.buttons = i + 1;
      Clock::time_point sent = Clock::now();
      gamepad->set(s);
      do {
        if (readGamepad(pad, report) == 9)
          continue;
        // Windows starts a device again after it has set it up for the first
        // time
        if (i > 0 || ++opened > 10)
          throw std::runtime_error("No report");
        printf("It went away, and is opened again\n");
        std::this_thread::sleep_for(std::chrono::seconds(1));
        pad = openGamepad();
        report[7] = report[8] = 0;
        s.x = opened;
        sent = Clock::now();
        gamepad->set(s);
      } while ((report[7] | report[8] << 8) != s.buttons);
      delays.push_back(std::chrono::duration<double, std::milli>(
        Clock::now() - sent).count());
      std::this_thread::sleep_until(sent + std::chrono::milliseconds(8));
    }
    client.stop(false, "check");
    std::this_thread::sleep_for(std::chrono::seconds(1));
  } catch (std::exception& e) {
    printf("Failed: %s\n", e.what());
    return 1;
  }

  std::sort(delays.begin(), delays.end());
  printf("%d reports, median %.2f ms, 99%% %.2f ms, worst %.2f ms\n",
         (int)delays.size(), delays[delays.size() / 2],
         delays[delays.size() * 99 / 100], delays.back());
  return 0;
}
