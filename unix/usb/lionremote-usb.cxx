/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// The part of USB forwarding that needs to be root, which is as little as
// possible: it opens a device, or makes a virtual one, and gives the file
// descriptor to who has asked. systemd starts it for each connection, with
// the connection as its standard input. Only root and the group lionremote
// get something.

#include <errno.h>
#include <fcntl.h>
#include <linux/usbdevice_fs.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

#include <rfb/UsbLinux.h>

static const char controller[] = "/sys/devices/platform/vhci_hcd.0";

static void answer(const std::string& text, int fd)
{
  struct msghdr message = msghdr();
  struct iovec iov;
  union { struct cmsghdr header; char data[CMSG_SPACE(sizeof(int))]; } control;

  iov.iov_base = (void*)text.data();
  iov.iov_len = text.size();
  message.msg_iov = &iov;
  message.msg_iovlen = 1;
  if (fd >= 0) {
    struct cmsghdr* c;
    memset(&control, 0, sizeof(control));
    message.msg_control = control.data;
    message.msg_controllen = sizeof(control.data);
    c = CMSG_FIRSTHDR(&message);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &fd, sizeof(int));
  }
  sendmsg(0, &message, MSG_NOSIGNAL);
}

static int openDevice(int bus, int address)
{
  char path[64];
  std::string problem;
  struct stat st;
  int fd;

  if (bus < 1 || bus > 999 || address < 1 || address > 999)
    throw std::runtime_error("No such device");
  problem = rfb::usbProblem(bus, address);
  if (!problem.empty())
    throw std::runtime_error(problem);
  snprintf(path, sizeof(path), "/dev/bus/usb/%03d/%03d", bus, address);
  fd = open(path, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0)
    throw std::runtime_error(strerror(errno));
  if (fstat(fd, &st) != 0 || !S_ISCHR(st.st_mode))
    throw std::runtime_error("Not a device");
  return fd;
}

// When the program was killed, the drivers of this computer don't have the
// device again. So this waits for its end, which is also that of the
// connection, and then does what the program had to do.
static void guardDevice(int fd)
{
  struct timeval forever = { 0, 0 };
  char c;

  setsockopt(0, SOL_SOCKET, SO_RCVTIMEO, &forever, sizeof(forever));
  while (recv(0, &c, 1, 0) > 0)
    ;
  // Fails for those that were released, and that is fine. First all of them, as
  // one driver can want more than one.
  for (unsigned int i = 0; i < 32; i++)
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &i);
  for (int i = 0; i < 32; i++) {
    struct usbdevfs_ioctl connect = usbdevfs_ioctl();
    connect.ifno = i;
    connect.ioctl_code = USBDEVFS_CONNECT;
    ioctl(fd, USBDEVFS_IOCTL, &connect);
  }
}

static void loadModule()
{
  pid_t pid;

  if (access(controller, F_OK) == 0)
    return;
  pid = fork();
  if (pid == 0) {
    execl("/sbin/modprobe", "modprobe", "vhci-hcd", (char*)nullptr);
    _exit(1);
  }
  if (pid > 0)
    waitpid(pid, nullptr, 0);
  if (access(controller, F_OK) != 0)
    throw std::runtime_error("The kernel module vhci-hcd isn't there. On "
                             "Ubuntu it is in linux-modules-extra.");
}

static int plug(int speed)
{
  bool super = speed >= 5;
  int pair[2];

  if (speed < 1 || speed > 6)
    throw std::runtime_error("Bad speed");
  loadModule();
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0)
    throw std::runtime_error(strerror(errno));
  // Else the kernel waits after a few transfers of a camera
  for (int i = 0; i < 2; i++) {
    int size = 4 * 1024 * 1024;
    setsockopt(pair[i], SOL_SOCKET, SO_SNDBUFFORCE, &size, sizeof(size));
  }

  // Somebody else can be faster, and then the next one is tried
  for (int attempt = 0; attempt < 10; attempt++) {
    std::ifstream status((std::string(controller) + "/status").c_str());
    std::string line, hub;
    int port = -1;

    while (std::getline(status, line)) {
      std::istringstream in(line);
      int number, state;
      // hub port sta spd dev sockfd local_busid
      if (!(in >> hub >> number >> state) || state != 4 ||
          (hub == "ss") != super)
        continue;
      port = number;
      break;
    }
    if (port < 0)
      throw std::runtime_error("No free port for another USB device");

    std::ostringstream request;
    // What it is called is up to us, but must not be 0
    request << port << " " << pair[1] << " " << (1 << 16 | (port + 1)) << " "
            << speed;
    int fd = open((std::string(controller) + "/attach").c_str(), O_WRONLY);
    if (fd < 0)
      throw std::runtime_error(strerror(errno));
    ssize_t n = write(fd, request.str().data(), request.str().size());
    int error = errno;
    close(fd);
    if (n >= 0) {
      close(pair[1]);
      return pair[0];
    }
    if (error != EBUSY)
      throw std::runtime_error(std::string("vhci-hcd: ") + strerror(error));
  }
  throw std::runtime_error("No free port for another USB device");
}

int main(int, char**)
{
  char buffer[256];
  struct timeval timeout = { 5, 0 };
  struct ucred peer;
  socklen_t length = sizeof(peer);
  ssize_t n;

  setsockopt(0, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  n = recv(0, buffer, sizeof(buffer) - 1, 0);
  if (n <= 0)
    return 1;
  buffer[n] = '\0';
  try {
    if (getsockopt(0, SOL_SOCKET, SO_PEERCRED, &peer, &length) != 0 ||
        !rfb::usbAllowed(peer.uid))
      throw std::runtime_error(rfb::usbNotAllowed);
    std::istringstream in(buffer);
    std::string command;
    int a = 0, b = 0;
    in >> command >> a >> b;
    if (command == "open") {
      int fd = openDevice(a, b);
      answer("ok", fd);
      guardDevice(fd);
    } else if (command == "plug")
      answer("ok", plug(a));
    else
      answer("Unknown request", -1);
  } catch (std::exception& e) {
    answer(e.what(), -1);
  }
  return 0;
}
