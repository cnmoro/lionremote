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

#include <string.h>

#include <atomic>
#include <thread>

#include <d3d11.h>
#include <dxgi1_2.h>

#include <core/LogWriter.h>
#include <core/i18n.h>
#include <core/string.h>

#include <rfb_win32/SDisplayCoreDXGI.h>

using namespace core;
using namespace rfb;
using namespace rfb::win32;

static LogWriter vlog("SDisplayCoreDXGI");

// Old versions of MinGW don't come with __uuidof for all of these
static const GUID iidFactory1 = { 0x770aae78, 0xf26f, 0x4dba,
  { 0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87 } };
static const GUID iidOutput1 = { 0x00cddea8, 0x939b, 0x4b83,
  { 0xa3, 0x40, 0xa6, 0x85, 0x22, 0x66, 0x66, 0xcc } };
static const GUID iidTexture2D = { 0x6f15aaf2, 0xd208, 0x4e89,
  { 0x9a, 0xb4, 0x48, 0x95, 0x35, 0xd3, 0x4f, 0x9c } };

typedef HRESULT (WINAPI* CreateFactory)(REFIID, void**);

template<class T> static void release(T** object)
{
  if (*object)
    (*object)->Release();
  *object = nullptr;
}

// One monitor. A thread waits for the GPU to present something, and copies
// what changed to normal memory.
class SDisplayCoreDXGI::Output {
public:
  Output(HANDLE event, IDXGIAdapter1* adapter, IDXGIOutput* output);
  ~Output();

  std::mutex mutex;
  Region changed;               // screen coordinates
  Rect area;
  std::vector<uint8_t> pixels;
  std::atomic<bool> failed;

private:
  void worker();
  bool capture();
  void copy(ID3D11Texture2D* frame, const std::vector<Rect>& rects);
  void copyFromGDI();

  HANDLE event;
  ID3D11Device* device;
  ID3D11DeviceContext* context;
  IDXGIOutputDuplication* duplication;
  ID3D11Texture2D* staging;
  std::vector<uint8_t> metadata;
  bool first;
  std::atomic<bool> stop;
  std::thread thread;
};

SDisplayCoreDXGI::Output::Output(HANDLE event_, IDXGIAdapter1* adapter,
                                 IDXGIOutput* output)
  : failed(false), event(event_), device(nullptr), context(nullptr),
    duplication(nullptr), staging(nullptr), first(true), stop(false)
{
  DXGI_OUTPUT_DESC desc;
  DXGI_OUTDUPL_DESC dupl;
  D3D11_TEXTURE2D_DESC tex;
  IDXGIOutput1* output1 = nullptr;
  HRESULT hr;

  output->GetDesc(&desc);
  area = { desc.DesktopCoordinates.left, desc.DesktopCoordinates.top,
           desc.DesktopCoordinates.right, desc.DesktopCoordinates.bottom };

  hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                         D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                         D3D11_SDK_VERSION, &device, nullptr, &context);
  if (SUCCEEDED(hr))
    hr = output->QueryInterface(iidOutput1, (void**)&output1);
  if (SUCCEEDED(hr))
    hr = output1->DuplicateOutput(device, &duplication);
  release(&output1);

  if (SUCCEEDED(hr)) {
    // The format in here is the one of the monitor, which is something else
    // in HDR and 10 bit modes. We still get frames with 8 bits.
    duplication->GetDesc(&dupl);
    if (((dupl.Rotation != DXGI_MODE_ROTATION_IDENTITY) &&
         (dupl.Rotation != DXGI_MODE_ROTATION_UNSPECIFIED)) ||
        ((int)dupl.ModeDesc.Width != area.width()) ||
        ((int)dupl.ModeDesc.Height != area.height()))
      hr = DXGI_ERROR_UNSUPPORTED;
  }

  if (SUCCEEDED(hr)) {
    memset(&tex, 0, sizeof(tex));
    tex.Width = area.width();
    tex.Height = area.height();
    tex.MipLevels = tex.ArraySize = 1;
    tex.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    tex.SampleDesc.Count = 1;
    tex.Usage = D3D11_USAGE_STAGING;
    tex.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    hr = device->CreateTexture2D(&tex, nullptr, &staging);
  }

  if (FAILED(hr)) {
    release(&duplication);
    release(&context);
    release(&device);
    throw std::runtime_error(
      core::format(_("Desktop duplication is not available (0x%08lx)"),
                   (unsigned long)hr));
  }

  pixels.resize((size_t)area.width() * area.height() * 4);

  // The first frame is the whole desktop. Wait for it here, or the
  // client starts with a black screen.
  for (int i = 0; i < 20 && first && !failed; i++)
    capture();
  if (failed) {
    release(&staging);
    release(&duplication);
    release(&context);
    release(&device);
    throw std::runtime_error(_("Desktop duplication does not work"));
  }
  // Nothing is presented while the monitor sleeps
  if (first)
    copyFromGDI();

  thread = std::thread(&Output::worker, this);
}

SDisplayCoreDXGI::Output::~Output()
{
  stop = true;
  if (thread.joinable())
    thread.join();
  release(&staging);
  release(&duplication);
  release(&context);
  release(&device);
}

void SDisplayCoreDXGI::Output::worker()
{
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

  while (!stop && !failed) {
    if (capture())
      SetEvent(event);
  }
  // The main thread finds out in flushUpdates()
  if (failed)
    SetEvent(event);
}

// Returns true if there is something new, which may be just the pointer
bool SDisplayCoreDXGI::Output::capture()
{
  DXGI_OUTDUPL_FRAME_INFO info;
  IDXGIResource* resource = nullptr;
  ID3D11Texture2D* frame = nullptr;
  std::vector<Rect> rects;
  Rect whole(0, 0, area.width(), area.height());
  HRESULT hr;

  hr = duplication->AcquireNextFrame(50, &info, &resource);
  if (hr == DXGI_ERROR_WAIT_TIMEOUT)
    return false;
  if (FAILED(hr)) {
    failed = true;
    return false;
  }

  if (info.LastPresentTime.QuadPart != 0) {
    UINT size = 0;

    if (first || info.TotalMetadataBufferSize == 0) {
      rects.push_back(whole);
    } else {
      metadata.resize(info.TotalMetadataBufferSize);

      hr = duplication->GetFrameMoveRects(
             metadata.size(), (DXGI_OUTDUPL_MOVE_RECT*)metadata.data(),
             &size);
      if (SUCCEEDED(hr)) {
        DXGI_OUTDUPL_MOVE_RECT* moves =
          (DXGI_OUTDUPL_MOVE_RECT*)metadata.data();
        for (UINT i = 0; i < size / sizeof(*moves); i++) {
          const RECT& r = moves[i].DestinationRect;
          rects.push_back({(int)r.left, (int)r.top,
                           (int)r.right, (int)r.bottom});
        }
        hr = duplication->GetFrameDirtyRects(
               metadata.size(), (RECT*)metadata.data(), &size);
      }
      if (SUCCEEDED(hr)) {
        RECT* dirty = (RECT*)metadata.data();
        for (UINT i = 0; i < size / sizeof(*dirty); i++)
          rects.push_back({(int)dirty[i].left, (int)dirty[i].top,
                           (int)dirty[i].right, (int)dirty[i].bottom});
      } else {
        rects.clear();
        rects.push_back(whole);
      }
    }

    if (SUCCEEDED(resource->QueryInterface(iidTexture2D, (void**)&frame)))
      copy(frame, rects);
    release(&frame);
    first = false;
  }

  release(&resource);
  if (FAILED(duplication->ReleaseFrame()))
    failed = true;

  return true;
}

void SDisplayCoreDXGI::Output::copy(ID3D11Texture2D* frame,
                                    const std::vector<Rect>& rects)
{
  D3D11_MAPPED_SUBRESOURCE map;
  D3D11_TEXTURE2D_DESC desc;
  Rect whole(0, 0, area.width(), area.height());

  frame->GetDesc(&desc);
  if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) {
    vlog.error(_("Unexpected format of the desktop: %d"), (int)desc.Format);
    failed = true;
    return;
  }

  for (const Rect& r_ : rects) {
    Rect r = r_.intersect(whole);
    D3D11_BOX box;
    if (r.is_empty())
      continue;
    box.left = r.tl.x;
    box.top = r.tl.y;
    box.right = r.br.x;
    box.bottom = r.br.y;
    box.front = 0;
    box.back = 1;
    context->CopySubresourceRegion(staging, 0, r.tl.x, r.tl.y, 0,
                                   frame, 0, &box);
  }

  // Waits for the GPU, so do it before taking the lock
  if (FAILED(context->Map(staging, 0, D3D11_MAP_READ, 0, &map))) {
    failed = true;
    return;
  }

  {
    std::lock_guard<std::mutex> lock(mutex);
    size_t stride = (size_t)area.width() * 4;
    for (const Rect& r_ : rects) {
      Rect r = r_.intersect(whole);
      if (r.is_empty())
        continue;
      for (int y = r.tl.y; y < r.br.y; y++)
        memcpy(&pixels[y * stride + (size_t)r.tl.x * 4],
               (uint8_t*)map.pData + (size_t)y * map.RowPitch + r.tl.x * 4,
               r.width() * 4);
      changed.assign_union(r.translate(area.tl));
    }
  }

  context->Unmap(staging, 0);
}

void SDisplayCoreDXGI::Output::copyFromGDI()
{
  BITMAPINFO info;
  void* bits = nullptr;
  HDC screen, memory;
  HBITMAP bitmap;

  memset(&info, 0, sizeof(info));
  info.bmiHeader.biSize = sizeof(info.bmiHeader);
  info.bmiHeader.biWidth = area.width();
  info.bmiHeader.biHeight = -area.height();
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;

  screen = GetDC(nullptr);
  memory = CreateCompatibleDC(screen);
  bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (memory && bitmap) {
    HGDIOBJ old = SelectObject(memory, bitmap);
    if (BitBlt(memory, 0, 0, area.width(), area.height(), screen,
               area.tl.x, area.tl.y, SRCCOPY | CAPTUREBLT)) {
      GdiFlush();
      memcpy(pixels.data(), bits, pixels.size());
    }
    SelectObject(memory, old);
  }
  if (bitmap)
    DeleteObject(bitmap);
  if (memory)
    DeleteDC(memory);
  ReleaseDC(nullptr, screen);
}

// -=- SDisplayCoreDXGI

SDisplayCoreDXGI::SDisplayCoreDXGI(SDisplay* display_, UpdateTracker* ut,
                                   const Rect& rect)
  : display(display_), updateTracker(ut)
{
  open(rect);
}

SDisplayCoreDXGI::~SDisplayCoreDXGI()
{
  close();
}

void SDisplayCoreDXGI::close()
{
  outputs.clear();
}

void SDisplayCoreDXGI::open(const Rect& rect)
{
  static HMODULE dxgi = LoadLibraryA("dxgi.dll");
  CreateFactory create;
  IDXGIFactory1* factory = nullptr;
  IDXGIAdapter1* adapter = nullptr;
  Region covered;

  close();
  screenRect = rect;

  create = dxgi ? (CreateFactory)(void*)GetProcAddress(dxgi,
                                                       "CreateDXGIFactory1")
                : nullptr;
  if (!create || FAILED(create(iidFactory1, (void**)&factory)))
    throw std::runtime_error(_("DXGI is not available"));

  try {
    for (UINT a = 0; SUCCEEDED(factory->EnumAdapters1(a, &adapter)); a++) {
      IDXGIOutput* output = nullptr;
      for (UINT o = 0; SUCCEEDED(adapter->EnumOutputs(o, &output)); o++) {
        DXGI_OUTPUT_DESC desc;
        output->GetDesc(&desc);
        if (desc.AttachedToDesktop)
          outputs.emplace_back(new Output(display->getUpdateEvent(),
                                          adapter, output));
        release(&output);
      }
      release(&adapter);
    }
  } catch (...) {
    release(&adapter);
    release(&factory);
    close();
    throw;
  }
  release(&factory);

  if (outputs.empty())
    throw std::runtime_error(_("No monitor to capture"));

  // A wrong area means that we are being lied to about DPI
  for (const std::unique_ptr<Output>& output : outputs)
    covered.assign_union(output->area);
  if (covered.get_bounding_rect().intersect(screenRect) != screenRect) {
    close();
    throw std::runtime_error(_("The monitors don't match the desktop"));
  }
}

void SDisplayCoreDXGI::setScreenRect(const Rect& rect)
{
  if (rect != screenRect)
    open(rect);
}

void SDisplayCoreDXGI::flushUpdates()
{
  for (const std::unique_ptr<Output>& output : outputs) {
    Region changed;
    if (output->failed)
      throw std::runtime_error(_("Lost access to the desktop"));
    {
      std::lock_guard<std::mutex> lock(output->mutex);
      changed = output->changed;
      output->changed.clear();
    }
    if (!changed.is_empty())
      updateTracker->add_changed(changed);
  }
}

bool SDisplayCoreDXGI::grab(const Rect& screen, uint8_t* dst, int stride)
{
  // Anything between the monitors is black
  for (int y = 0; y < screen.height(); y++)
    memset(dst + (size_t)y * stride, 0, screen.width() * 4);

  for (const std::unique_ptr<Output>& output : outputs) {
    Rect r = screen.intersect(output->area);
    if (r.is_empty())
      continue;
    std::lock_guard<std::mutex> lock(output->mutex);
    size_t from = (size_t)output->area.width() * 4;
    for (int y = r.tl.y; y < r.br.y; y++)
      memcpy(dst + (size_t)(y - screen.tl.y) * stride +
               (r.tl.x - screen.tl.x) * 4,
             &output->pixels[(y - output->area.tl.y) * from +
                             (r.tl.x - output->area.tl.x) * 4],
             r.width() * 4);
  }
  return true;
}
