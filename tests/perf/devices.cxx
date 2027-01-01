/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Forwards USB devices between two computers without a session, to measure
// it and to see if it works.
//
//   devices serve <port>
//   devices connect <address> <port> [take|give <vendor:product>]...
//
// The keys are always the same, so this is only for tests.

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <string>

#include <core/LogWriter.h>
#include <core/Logger_stdio.h>

#include <rfb/DeviceForwarder.h>

using namespace rfb;

static void print(DeviceForwarder* forwarder)
{
  for (int remote = 0; remote < 2; remote++) {
    DeviceForwarder::Side side = forwarder->side(remote);
    printf("%s: %s %s\n", remote ? "there" : "here",
           side.sends ? "sends" : side.sendProblem.c_str(),
           side.receives ? "receives" : side.receiveProblem.c_str());
    for (const DeviceForwarder::Device& d : side.devices)
      printf("  %-7s %04x:%04x class %02x speed %d %-10s %s %s\n",
             d.info.id.c_str(), d.info.vendor, d.info.product,
             d.info.deviceClass, d.info.speed,
             d.state == DeviceForwarder::Device::Active ? "active" :
             d.state == DeviceForwarder::Device::Starting ? "starting" : "-",
             d.info.name.c_str(),
             (d.info.problem + d.error).c_str());
  }
  fflush(stdout);
}

int main(int argc, char** argv)
{
  uint8_t keys[2][16] = { "server", "client" };
  bool server = argc > 2 && strcmp(argv[1], "serve") == 0;
  struct sockaddr_in address = sockaddr_in();
  int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;

  if (argc < 3)
    return 1;
  core::initStdIOLoggers();
  core::LogWriter::setLogParams("*:stderr:30");
  address.sin_family = AF_INET;
  address.sin_port = htons(atoi(argv[server ? 2 : 3]));
  address.sin_addr.s_addr = server ? INADDR_ANY : inet_addr(argv[2]);
  if (server) {
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (bind(fd, (struct sockaddr*)&address, sizeof(address)) != 0 ||
        listen(fd, 1) != 0)
      return 1;
    fd = accept(fd, nullptr, nullptr);
  } else if (connect(fd, (struct sockaddr*)&address, sizeof(address)) != 0) {
    perror("connect");
    return 1;
  }

  DeviceForwarder forwarder(server, std::unique_ptr<DeviceChannel>(
    new DeviceChannel(fd, keys[server ? 0 : 1], keys[server ? 1 : 0])));
  forwarder.changed = [&forwarder]() { print(&forwarder); };
  forwarder.run();
  sleep(3);

  for (int i = 4; !server && i + 1 < argc; i += 2) {
    bool remote = strcmp(argv[i], "take") == 0;
    unsigned vendor, product;
    sscanf(argv[i + 1], "%x:%x", &vendor, &product);
    for (const DeviceForwarder::Device& d : forwarder.side(remote).devices) {
      if (d.info.vendor == vendor && d.info.product == product)
        forwarder.start(remote, d.info.id);
    }
  }

  // Ends with its input
  char c;
  while (forwarder.connected() && read(0, &c, 1) > 0)
    ;
  return 0;
}
