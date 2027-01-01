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

#include <winsock2.h>
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>

#include <algorithm>
#include <vector>

#include <core/LogWriter.h>

#include <rfb_win32/WasapiSource.h>

using namespace rfb;
using namespace rfb::win32;

static core::LogWriter vlog("WasapiSource");

#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif

// Without the need for a library that has them
static const CLSID enumeratorClass =
  { 0xbcde0395, 0xe52f, 0x467c,
    { 0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e } };
static const IID enumeratorId =
  { 0xa95664d2, 0x9614, 0x4f35,
    { 0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6 } };
static const IID clientId =
  { 0x1cb9ad4c, 0xdbfa, 0x4c32,
    { 0xb1, 0x78, 0xc2, 0xf5, 0x68, 0xa7, 0x03, 0xb2 } };
static const IID captureId =
  { 0xc8adbd64, 0xe71e, 0x48a0,
    { 0xa4, 0xde, 0x18, 0x5c, 0x39, 0x5c, 0xd3, 0x17 } };

// Releases what COM gives us
template<class T> class Com {
public:
  Com() : p(nullptr) {}
  ~Com() { if (p) p->Release(); }
  T* operator->() const { return p; }
  T** put() { return &p; }
  T* p;
private:
  Com(const Com&) = delete;
  Com& operator=(const Com&) = delete;
};

static std::wstring idOf(IMMDevice* device)
{
  LPWSTR text = nullptr;
  std::wstring id;

  if (device && SUCCEEDED(device->GetId(&text))) {
    id = text;
    CoTaskMemFree(text);
  }
  return id;
}

static double nowMs()
{
  LARGE_INTEGER count, frequency;
  QueryPerformanceCounter(&count);
  QueryPerformanceFrequency(&frequency);
  return count.QuadPart * 1000.0 / frequency.QuadPart;
}

void WasapiSource::start()
{
  if (thread.joinable())
    return;
  quit = false;
  thread = std::thread(&WasapiSource::run, this);
}

void WasapiSource::stop()
{
  quit = true;
  if (thread.joinable())
    thread.join();
}

void WasapiSource::run()
{
  HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  bool complained = false;

  {
    Com<IMMDeviceEnumerator> devices;

    if (FAILED(CoCreateInstance(enumeratorClass, nullptr, CLSCTX_ALL,
                                enumeratorId, (void**)devices.put())))
      vlog.error("Windows has no sound");

    while (devices.p && !quit) {
      if (!listen(devices.p) && !complained) {
        vlog.info("There is no sound device to listen to");
        complained = true;
      }
      // There could be another one now
      for (int i = 0; i < 10 && !quit; i++)
        Sleep(50);
    }
  }

  if (SUCCEEDED(result))
    CoUninitialize();
}

bool WasapiSource::listen(IMMDeviceEnumerator* devices)
{
  Com<IMMDevice> device;
  Com<IAudioClient> client;
  Com<IAudioCaptureClient> capture;
  WAVEFORMATEX format;
  std::wstring id;
  std::vector<int16_t> silence(480 * 2);
  double heard, looked;
  HRESULT result;

  if (FAILED(devices->GetDefaultAudioEndpoint(eRender, eConsole,
                                              device.put())))
    return false;
  id = idOf(device.p);

  memset(&format, 0, sizeof(format));
  format.wFormatTag = WAVE_FORMAT_PCM;
  format.nChannels = 2;
  format.nSamplesPerSec = 48000;
  format.wBitsPerSample = 16;
  format.nBlockAlign = 4;
  format.nAvgBytesPerSec = 48000 * 4;

  result = device->Activate(clientId, CLSCTX_ALL, nullptr,
                            (void**)client.put());
  if (SUCCEEDED(result))
    result = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                AUDCLNT_STREAMFLAGS_LOOPBACK |
                                AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                1000000, 0, &format, nullptr);
  if (SUCCEEDED(result))
    result = client->GetService(captureId, (void**)capture.put());
  if (SUCCEEDED(result))
    result = client->Start();
  if (FAILED(result)) {
    vlog.error("Could not listen to the speakers: 0x%08lx",
               (unsigned long)result);
    return false;
  }
  vlog.info("Listening to what the speakers play");

  heard = looked = nowMs();
  while (!quit) {
    double now;
    UINT32 frames;

    Sleep(4);
    now = nowMs();

    while (SUCCEEDED(result = capture->GetNextPacketSize(&frames)) &&
           frames > 0) {
      BYTE* data;
      DWORD flags;

      result = capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
      if (FAILED(result))
        break;
      if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
        silence.assign(std::max(silence.size(), (size_t)frames * 2), 0);
        captured(silence.data(), frames);
      } else {
        captured((const int16_t*)data, frames);
      }
      capture->ReleaseBuffer(frames);
      heard = now;
    }
    if (FAILED(result))
      break;

    // Nothing at all comes when no program plays anything
    while (now - heard > 40) {
      captured(silence.data(), 480);
      heard += 10;
    }

    // Headphones come and go
    if (now - looked > 1000) {
      Com<IMMDevice> current;

      looked = now;
      if (FAILED(devices->GetDefaultAudioEndpoint(eRender, eConsole,
                                                  current.put())) ||
          idOf(current.p) != id)
        break;
    }
  }

  client->Stop();
  return true;
}
