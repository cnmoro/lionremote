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

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <vector>

#include <rfb/Usb.h>
#include <rfb/UsbLinux.h>

using namespace rfb;

static std::string readLine(const std::string& path)
{
  std::ifstream in(path.c_str());
  std::string line;
  std::getline(in, line);
  while (!line.empty() && isspace((unsigned char)line[line.size() - 1]))
    line.erase(line.size() - 1);
  return line;
}

static std::vector<std::string> entries(const std::string& path)
{
  std::vector<std::string> names;
  DIR* dir = opendir(path.c_str());

  if (dir == nullptr)
    return names;
  while (struct dirent* e = readdir(dir)) {
    if (e->d_name[0] != '.')
      names.push_back(e->d_name);
  }
  closedir(dir);
  return names;
}

static std::string realPath(const std::string& path)
{
  char buffer[PATH_MAX];
  return realpath(path.c_str(), buffer) ? buffer : "";
}

static std::string findDevice(int bus, int address)
{
  static const std::string base = "/sys/bus/usb/devices/";

  for (const std::string& name : entries(base)) {
    if (atoi(readLine(base + name + "/busnum").c_str()) == bus &&
        atoi(readLine(base + name + "/devnum").c_str()) == address)
      return realPath(base + name);
  }
  return "";
}

std::string rfb::usbName(int bus, int address)
{
  std::string path = findDevice(bus, address);
  std::string maker, product;

  if (path.empty())
    return "";
  maker = readLine(path + "/manufacturer");
  product = readLine(path + "/product");
  if (product.empty() || maker.empty() ||
      product.compare(0, maker.size(), maker) == 0)
    return product.empty() ? maker : product;
  return maker + " " + product;
}

bool rfb::usbIsVirtual(int bus)
{
  std::ostringstream path;
  path << "/sys/bus/usb/devices/usb" << bus;
  return realPath(path.str()).find("/vhci_hcd") != std::string::npos;
}

// inUse() is for a disk or partition, and all that is built on top of it

static std::string inUse(const std::string& name, int depth)
{
  std::string path = "/sys/class/block/" + name;
  std::string number = readLine(path + "/dev"), line;
  std::ifstream mounts("/proc/self/mountinfo"), swaps("/proc/swaps");

  while (std::getline(mounts, line)) {
    std::istringstream in(line);
    std::string skip, device, root, where;
    in >> skip >> skip >> device >> root >> where;
    if (device == number)
      return "This computer is using it: " + where + ". Unmount it first.";
    // btrfs and others have numbers of their own
    size_t at = line.find(" - ");
    if (at != std::string::npos) {
      std::istringstream rest(line.substr(at + 3));
      rest >> skip >> device;
      if (device == "/dev/" + name)
        return "This computer is using it: " + where + ". Unmount it first.";
    }
  }
  while (std::getline(swaps, line)) {
    if (line.compare(0, name.size() + 6, "/dev/" + name + " ") == 0)
      return "This computer is using it for swap";
  }

  if (depth < 8) {
    for (const std::string& holder : entries(path + "/holders")) {
      std::string problem = inUse(holder, depth + 1);
      if (!problem.empty())
        return problem;
    }
  }
  return "";
}

std::string rfb::usbProblem(int bus, int address)
{
  std::string path = findDevice(bus, address);

  if (path.empty())
    return "The device is gone";
  path += "/";
  for (const std::string& name : entries("/sys/class/block")) {
    if (realPath("/sys/class/block/" + name).compare(0, path.size(),
                                                     path) != 0)
      continue;
    std::string problem = inUse(name, 0);
    if (!problem.empty())
      return problem;
  }
  return "";
}

// ask() gets a file descriptor from lionremote-usb

static int ask(const std::string& request, int* connection)
{
  struct sockaddr_un address = sockaddr_un();
  struct timeval timeout = { 10, 0 };
  struct msghdr message = msghdr();
  struct iovec iov;
  char text[512];
  union { struct cmsghdr header; char data[CMSG_SPACE(sizeof(int))]; } control;
  ssize_t n;
  int fd, result = -1;

  fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  if (fd < 0)
    throw std::runtime_error(strerror(errno));
  address.sun_family = AF_UNIX;
  strcpy(address.sun_path, usbHelperPath);
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  if (connect(fd, (struct sockaddr*)&address, sizeof(address)) != 0 ||
      send(fd, request.data(), request.size(), MSG_NOSIGNAL) < 0) {
    int error = errno;
    close(fd);
    if (error == ENOENT || error == ECONNREFUSED)
      throw std::runtime_error("The service lionremote-usb isn't running: "
                               "sudo systemctl enable --now "
                               "lionremote-usb.socket");
    throw std::runtime_error(std::string("lionremote-usb: ") +
                             strerror(error));
  }

  iov.iov_base = text;
  iov.iov_len = sizeof(text);
  message.msg_iov = &iov;
  message.msg_iovlen = 1;
  message.msg_control = control.data;
  message.msg_controllen = sizeof(control.data);
  n = recvmsg(fd, &message, MSG_CMSG_CLOEXEC);
  if (n <= 0) {
    close(fd);
    throw std::runtime_error("lionremote-usb doesn't answer");
  }
  for (struct cmsghdr* c = CMSG_FIRSTHDR(&message); c != nullptr;
       c = CMSG_NXTHDR(&message, c)) {
    if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
      memcpy(&result, CMSG_DATA(c), sizeof(int));
  }
  if (result >= 0 && connection != nullptr)
    *connection = fd;
  else
    close(fd);
  if (result < 0)
    throw std::runtime_error(std::string(text, n));
  return result;
}

int rfb::usbOpen(int bus, int address, int* guard)
{
  std::ostringstream request;
  char path[64];
  int fd;

  *guard = -1;
  request << "open " << bus << " " << address;
  if (access(usbHelperPath, F_OK) == 0 && usbAllowed(getuid()))
    return ask(request.str(), guard);

  snprintf(path, sizeof(path), "/dev/bus/usb/%03d/%03d", bus, address);
  fd = open(path, O_RDWR | O_CLOEXEC);
  if (fd >= 0)
    return fd;
  if (errno != EACCES && errno != EPERM)
    throw std::runtime_error(strerror(errno));
  // For what it says about that
  return ask(request.str(), guard);
}

const char rfb::usbNotAllowed[] =
  "Only for the group lionremote: sudo usermod -aG lionremote $USER";

bool rfb::usbAllowed(uid_t uid)
{
  struct group* group;
  struct passwd* user;
  gid_t wanted;
  std::vector<gid_t> groups(64);
  int count = groups.size();

  if (uid == 0)
    return true;
  group = getgrnam("lionremote");
  if (group == nullptr)
    return false;
  wanted = group->gr_gid;
  user = getpwuid(uid);
  if (user == nullptr)
    return false;
  if (getgrouplist(user->pw_name, user->pw_gid, groups.data(), &count) < 0) {
    groups.resize(count);
    if (getgrouplist(user->pw_name, user->pw_gid, groups.data(), &count) < 0)
      return false;
  }
  groups.resize(count);
  return std::find(groups.begin(), groups.end(), wanted) != groups.end();
}

bool usb::canReceive(std::string* reason)
{
  struct stat st;

  if (stat(usbHelperPath, &st) != 0) {
    *reason = "The service lionremote-usb isn't running";
    return false;
  }
  if (!usbAllowed(getuid())) {
    *reason = usbNotAllowed;
    return false;
  }
  return true;
}

// The controller sees the end of the connection
void usb::unplug(int)
{
}

int usb::plug(uint8_t speed, const std::vector<uint8_t>&,
              const std::vector<std::vector<uint8_t>>&, const std::string&)
{
  std::ostringstream request;
  request << "plug " << (int)speed;
  return ask(request.str(), nullptr);
}
