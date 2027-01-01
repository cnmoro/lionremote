/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef __RFB_WIN32_VIRTUALDISPLAY_H__
#define __RFB_WIN32_VIRTUALDISPLAY_H__

#include <windows.h>

#include <string>

namespace rfb {

  namespace win32 {

    // A display that can have any size, see win/display/displaysetup.cxx.
    // While it is used it is the only one that is on.

    class VirtualDisplay {
    public:
      VirtualDisplay();
      ~VirtualDisplay();

      // Whether it is installed, and nobody else uses it
      bool open();
      // The real displays come back
      void close();

      // Throws if the desktop can't have that size
      void setSize(int width, int height);

    private:
      std::string request(const std::string& text);
      bool activate(const std::string& adapter, int width, int height,
                    std::string* error);

      HANDLE pipe, event;
      std::string current;
    };

  }

}

#endif
