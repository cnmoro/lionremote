/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// The sound of a desktop, as Windows sends it to the speakers.

#ifndef __RFB_WIN32_WASAPISOURCE_H__
#define __RFB_WIN32_WASAPISOURCE_H__

#include <atomic>
#include <string>
#include <thread>

#include <rfb/AudioSource.h>

struct IMMDeviceEnumerator;

namespace rfb {

  namespace win32 {

    class WasapiSource : public AudioSource {
    public:
      WasapiSource() : quit(false) {}
      ~WasapiSource() { stop(); }

    protected:
      void start() override;
      void stop() override;

    private:
      void run();
      // Listens to one device until there is a reason not to
      bool listen(IMMDeviceEnumerator* devices);

      std::atomic<bool> quit;
      std::thread thread;
    };

  }

}

#endif
