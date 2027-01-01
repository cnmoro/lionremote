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

#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <list>
#include <vector>

#include <core/Configuration.h>
#include <core/Exception.h>
#include <core/LogWriter.h>
#include <core/Logger_stdio.h>
#include <core/Timer.h>

#include <network/TcpSocket.h>

#include <rdr/FdOutStream.h>

#include <rfb/SSecurityVncAuth.h>
#include <rfb/ServerCore.h>
#include <rfb/VNCServerST.h>

#include "MacDesktop.h"

static core::LogWriter vlog("main");

static core::IntParameter rfbport
("rfbport", "TCP port to listen for RFB protocol", 5900, 0, 65535);
static core::BoolParameter localhostOnly
("localhost", "Only allow connections from this computer", false);
static core::StringParameter interface
("interface", "Listen on the specified network address", "all");
static core::StringParameter desktopName
("desktop", "Name of the desktop", "");
static core::StringParameter hosts
("hosts", "A list of networks that may connect, such as "
 "+192.168.0.0/255.255.0.0,-", "");

static volatile sig_atomic_t quit = 0;

static void onSignal(int)
{
  quit = 1;
}

static void usage(const char* name)
{
  fprintf(stderr, "LionRemote server for macOS %s, built %s\n\n"
          "Usage: %s [<parameters>]\n\n"
          "Parameters can be turned on with -<param> or off with "
          "-<param>=0\nParameters which take a value can be specified as "
          "-<param> <value>\n\n", PACKAGE_VERSION, BUILD_TIMESTAMP, name);
  core::Configuration::listParams(79, 14);
  exit(1);
}

static void askForPermissions()
{
  if (!CGPreflightScreenCaptureAccess()) {
    vlog.error("macOS doesn't let this program see the screen yet. Allow it "
               "in System Settings, Privacy & Security, Screen Recording, "
               "and start it again.");
    CGRequestScreenCaptureAccess();
  }

  NSDictionary* options =
    @{(__bridge NSString*)kAXTrustedCheckOptionPrompt: @YES};
  if (!AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)options))
    vlog.error("macOS doesn't let this program use the keyboard and mouse "
               "yet. Allow it in System Settings, Privacy & Security, "
               "Accessibility.");
}

static void serve(rfb::VNCServerST* server, MacDesktop* desktop, int wake,
                  const std::list<network::SocketListener*>& listeners)
{
  while (!quit) {
    std::vector<struct pollfd> fds;
    std::list<network::Socket*> sockets;
    int timeout;

    fds.push_back({wake, POLLIN, 0});
    for (network::SocketListener* l : listeners)
      fds.push_back({l->getFd(), POLLIN, 0});

    server->getSockets(&sockets);
    for (std::list<network::Socket*>::iterator i = sockets.begin();
         i != sockets.end();) {
      network::Socket* s = *i;
      if (s->isShutdownRead()) {
        server->removeSocket(s);
        delete s;
        i = sockets.erase(i);
        continue;
      }
      short events = POLLIN;
      if (s->outStream().hasBufferedData())
        events |= POLLOUT;
      fds.push_back({s->getFd(), events, 0});
      i++;
    }

    timeout = core::Timer::checkTimeouts();
    if (poll(fds.data(), fds.size(), timeout) < 0) {
      if (errno == EINTR)
        continue;
      throw core::posix_error("poll", errno);
    }

    size_t n = 0;
    if (fds[n++].revents) {
      char buffer[256];
      while (read(wake, buffer, sizeof(buffer)) == sizeof(buffer))
        ;
      desktop->processEvents();
    }

    for (network::SocketListener* l : listeners) {
      if (!fds[n++].revents)
        continue;
      network::Socket* s = l->accept();
      if (s) {
        if (!server->addSocket(s))
          delete s;
      } else
        vlog.info("Client connection rejected");
    }

    for (network::Socket* s : sockets) {
      short events = fds[n++].revents;
      if (events & (POLLIN | POLLHUP | POLLERR))
        server->processSocketReadEvent(s);
      if (events & POLLOUT)
        server->processSocketWriteEvent(s);
    }
  }
}

int main(int argc, char** argv)
{
  std::list<network::SocketListener*> listeners;
  int pipes[2];

  core::initStdIOLoggers();
  core::LogWriter::setLogParams("*:stderr:30");

  // The size of a physical display is not ours to change
  core::Configuration::removeParam("AcceptSetDesktopSize");
  // The capture only reports real changes
  rfb::Server::compareFB.setParam(0);
  // At a login screen these would be the files of root
  if (geteuid() == 0)
    rfb::Server::fileTransfer.setParam(false);

  for (int i = 1; i < argc;) {
    int used = core::Configuration::handleParamArg(argc, argv, i);
    if (used <= 0)
      usage(argv[0]);
    i += used;
  }

  signal(SIGINT, onSignal);
  signal(SIGTERM, onSignal);
  signal(SIGHUP, onSignal);
  signal(SIGPIPE, SIG_IGN);

  @autoreleasepool {
    // Connects to the window server, without a Dock icon
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
    askForPermissions();
  }

  if (pipe(pipes) < 0) {
    perror("pipe");
    return 1;
  }
  fcntl(pipes[0], F_SETFL, O_NONBLOCK);
  fcntl(pipes[1], F_SETFL, O_NONBLOCK);

  try {
    std::string name = desktopName.getValueStr();
    std::string address = interface.getValueStr();
    char host[256];

    if (localhostOnly)
      network::createLocalTcpListeners(&listeners, (int)rfbport);
    else
      network::createTcpListeners(&listeners,
                                  address == "all" ? nullptr
                                                   : address.c_str(),
                                  (int)rfbport);
    if (!hosts.getValueStr().empty()) {
      for (network::SocketListener* l : listeners)
        l->setFilter(new network::TcpFilter(hosts.getValueStr().c_str()));
    }
    vlog.info("Listening on port %d", (int)rfbport);

    if (name.empty() && gethostname(host, sizeof(host)) == 0)
      name = host;

    MacDesktop desktop(pipes[1]);
    rfb::VNCServerST server(name.c_str(), &desktop);
    serve(&server, &desktop, pipes[0], listeners);
  } catch (std::exception& e) {
    vlog.error("%s", e.what());
    return 1;
  }

  for (network::SocketListener* l : listeners)
    delete l;
  return 0;
}
