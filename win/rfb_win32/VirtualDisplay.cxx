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

#include <ctype.h>
#include <string.h>

#include <stdexcept>
#include <vector>

#include <core/Exception.h>
#include <core/LogWriter.h>
#include <core/i18n.h>
#include <core/string.h>

#include <rfb_win32/VirtualDisplay.h>

#include "../display/protocol.h"

using namespace rfb;
using namespace rfb::win32;

static core::LogWriter vlog("VirtualDisplay");

// The driver has to start, which takes a second or two
static const DWORD REQUEST_TIMEOUT = 15000;
static const DWORD ACTIVATE_TIMEOUT = 8000;

VirtualDisplay::VirtualDisplay()
  : pipe(INVALID_HANDLE_VALUE),
    event(CreateEventW(nullptr, TRUE, FALSE, nullptr))
{
}

VirtualDisplay::~VirtualDisplay()
{
  close();
  CloseHandle(event);
}

bool VirtualDisplay::open()
{
  DWORD mode = PIPE_READMODE_MESSAGE;

  if (pipe != INVALID_HANDLE_VALUE)
    return true;

  // The other side must not be able to use our rights
  pipe = CreateFileW(DISPLAY_PIPE, GENERIC_READ | FILE_WRITE_DATA |
                       FILE_WRITE_ATTRIBUTES,
                     0, nullptr, OPEN_EXISTING,
                     FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT |
                       SECURITY_IDENTIFICATION, nullptr);
  if (pipe == INVALID_HANDLE_VALUE) {
    DWORD err = GetLastError();
    if (err == ERROR_FILE_NOT_FOUND)
      vlog.info(_("The desktop can only change its size with the virtual "
                  "display, which virtual-display-setup.exe installs"));
    else if (err == ERROR_PIPE_BUSY)
      vlog.error(_("Another program is using the virtual display"));
    else
      vlog.error("%s", core::win32_error(_("Could not connect to the virtual "
                                           "display"), err).what());
    return false;
  }
  if (!SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr)) {
    vlog.error("%s", core::win32_error("SetNamedPipeHandleState",
                                       GetLastError()).what());
    close();
    return false;
  }
  return true;
}

void VirtualDisplay::close()
{
  if (pipe == INVALID_HANDLE_VALUE)
    return;
  CloseHandle(pipe);
  pipe = INVALID_HANDLE_VALUE;
  current.clear();
}

std::string VirtualDisplay::request(const std::string& text)
{
  char buffer[1024];
  OVERLAPPED overlapped;
  DWORD done, err = ERROR_SUCCESS;

  for (int i = 0; i < 2 && err == ERROR_SUCCESS; i++) {
    BOOL ok;
    memset(&overlapped, 0, sizeof(overlapped));
    overlapped.hEvent = event;
    ok = i == 0 ? WriteFile(pipe, text.data(), text.size(), nullptr,
                            &overlapped) :
                  ReadFile(pipe, buffer, sizeof(buffer), nullptr,
                           &overlapped);
    if (!ok && GetLastError() != ERROR_IO_PENDING) {
      err = GetLastError();
      break;
    }
    if (WaitForSingleObject(event, REQUEST_TIMEOUT) != WAIT_OBJECT_0)
      CancelIo(pipe);
    if (!GetOverlappedResult(pipe, &overlapped, &done, TRUE))
      err = GetLastError();
  }
  if (err != ERROR_SUCCESS) {
    close();
    throw core::win32_error(_("The virtual display doesn't answer"), err);
  }
  return std::string(buffer, done);
}

static std::string currentSize()
{
  return core::format("%dx%d", GetSystemMetrics(SM_CXVIRTUALSCREEN),
                      GetSystemMetrics(SM_CYVIRTUALSCREEN));
}

// Makes the virtual display the only one. None of this is saved, so Windows
// goes back to what there was before when the display is gone.

bool VirtualDisplay::activate(const std::string& adapter, int width,
                              int height, std::string* error)
{
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  LONG err;

  do {
    UINT32 pathCount = 0, modeCount = 0;
    err = GetDisplayConfigBufferSizes(QDC_ALL_PATHS, &pathCount, &modeCount);
    if (err != ERROR_SUCCESS)
      break;
    paths.resize(pathCount);
    modes.resize(modeCount);
    err = QueryDisplayConfig(QDC_ALL_PATHS, &pathCount, paths.data(),
                             &modeCount, modes.data(), nullptr);
    paths.resize(err == ERROR_SUCCESS ? pathCount : 0);
  } while (err == ERROR_INSUFFICIENT_BUFFER);
  if (err != ERROR_SUCCESS) {
    *error = core::win32_error("QueryDisplayConfig", err).what();
    return false;
  }

  *error = _("The virtual display didn't start");
  for (const DISPLAYCONFIG_PATH_INFO& candidate : paths) {
    DISPLAYCONFIG_ADAPTER_NAME name;
    DISPLAYCONFIG_PATH_INFO path;
    DISPLAYCONFIG_MODE_INFO mode;
    std::string device;

    if (!candidate.targetInfo.targetAvailable)
      continue;

    memset(&name, 0, sizeof(name));
    name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME;
    name.header.size = sizeof(name);
    name.header.adapterId = candidate.targetInfo.adapterId;
    if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS)
      continue;
    // This is an instance id with "#", such as
    // \\?\ROOT#DISPLAY#0000#{5b45201d-...}
    device = core::utf16ToUTF8(name.adapterDevicePath);
    for (char& c : device)
      c = c == '#' ? '\\' : toupper(c);
    if (device.find(adapter + "\\") == std::string::npos)
      continue;

    memset(&path, 0, sizeof(path));
    path.sourceInfo.adapterId = candidate.sourceInfo.adapterId;
    path.sourceInfo.id = candidate.sourceInfo.id;
    path.sourceInfo.modeInfoIdx = 0;
    path.targetInfo.adapterId = candidate.targetInfo.adapterId;
    path.targetInfo.id = candidate.targetInfo.id;
    path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
    path.targetInfo.outputTechnology = candidate.targetInfo.outputTechnology;
    path.targetInfo.rotation = DISPLAYCONFIG_ROTATION_IDENTITY;
    path.targetInfo.scaling = DISPLAYCONFIG_SCALING_IDENTITY;
    path.targetInfo.scanLineOrdering =
      DISPLAYCONFIG_SCANLINE_ORDERING_UNSPECIFIED;
    path.flags = DISPLAYCONFIG_PATH_ACTIVE;

    memset(&mode, 0, sizeof(mode));
    mode.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
    mode.adapterId = candidate.sourceInfo.adapterId;
    mode.id = candidate.sourceInfo.id;
    mode.sourceMode.width = width;
    mode.sourceMode.height = height;
    mode.sourceMode.pixelFormat = DISPLAYCONFIG_PIXELFORMAT_32BPP;

    err = SetDisplayConfig(1, &path, 1, &mode,
                           SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG |
                             SDC_ALLOW_CHANGES);
    if (err != ERROR_SUCCESS) {
      *error = core::win32_error("SetDisplayConfig", err).what();
      continue;
    }
    if (currentSize() == core::format("%dx%d", width, height))
      return true;
    *error = core::format(_("Windows chose %s"), currentSize().c_str());
  }
  return false;
}

void VirtualDisplay::setSize(int width, int height)
{
  std::string size = core::format("%dx%d", width, height);
  std::string answer, adapter, error;
  ULONGLONG start;

  if (size == current && size == currentSize())
    return;

  if (!open())
    throw std::runtime_error(_("There is no virtual display"));

  answer = request(size);
  if (answer.compare(0, 3, "ok ") != 0)
    throw std::runtime_error(answer);
  adapter = answer.substr(3);
  for (char& c : adapter)
    c = toupper(c);

  // It isn't there immediately after the driver has started
  start = GetTickCount64();
  while (!activate(adapter, width, height, &error)) {
    if (GetTickCount64() - start > ACTIVATE_TIMEOUT)
      throw std::runtime_error(error);
    Sleep(100);
  }
  current = size;
  vlog.info(_("The virtual display has %dx%d pixels now"), width, height);
}
