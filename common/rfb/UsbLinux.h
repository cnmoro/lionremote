/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// What Linux needs for USB devices. Also used by lionremote-usb.

#ifndef __RFB_USBLINUX_H__
#define __RFB_USBLINUX_H__

#include <sys/types.h>

#include <string>

namespace rfb {

  // lionremote-usb listens here. A request is one packet of text:
  //   open <bus> <address>     for a device that the user may not open
  //   plug <speed>             for a virtual device
  // The answer is "ok" with a file descriptor, or what went wrong. After
  // "open", the connection stays for as long as the device is in use.
  static const char usbHelperPath[] = "/run/lionremote-usb.sock";

  std::string usbName(int bus, int address);
  // Whether it is on the virtual controller
  bool usbIsVirtual(int bus);
  // Says if this computer depends on the device, such as for a file system
  std::string usbProblem(int bus, int address);

  // Whether lionremote-usb does something for the user, and what to say if not
  bool usbAllowed(uid_t uid);
  extern const char usbNotAllowed[];

  // Throws if it isn't possible. When guard isn't -1, lionremote-usb gives the
  // device back to this computer once guard is closed, whatever has happened
  // to this program.
  int usbOpen(int bus, int address, int* guard);

}

#endif
