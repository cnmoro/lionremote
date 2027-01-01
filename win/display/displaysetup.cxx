/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Sets up the virtual display that lets a viewer choose any size for the
// desktop. Windows only accepts the sizes that a display driver has in its
// list, so this takes a driver:
//
//   https://github.com/VirtualDrivers/Virtual-Display-Driver (MIT)
//
// The program installs the driver and itself, and then it is also the service
// that owns the display. There is only a display while a session uses it.
//
//   virtual-display-setup [install|remove] [-quiet]

#include <winsock2.h>
#include <windows.h>
#include <cfgmgr32.h>
#include <sddl.h>
#include <setupapi.h>
#include <shlobj.h>

#include <stdio.h>

#include <list>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "protocol.h"

static const wchar_t serviceName[] = L"LionRemoteDisplay";
static const wchar_t serviceTitle[] = L"LionRemote Virtual Display";
static const wchar_t hardwareId[] = L"Root\\MttVDD";
static const wchar_t driverKey[] =
  L"SOFTWARE\\MikeTheTech\\VirtualDisplayDriver";
static const wchar_t ourKey[] = L"SOFTWARE\\LionRemote\\VirtualDisplay";
static const GUID displayClass =
  { 0x4d36e968, 0xe325, 0x11ce,
    { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 } };

// The driver doesn't take more modes than 100
static const size_t sizesMax = 90;

typedef std::list<std::pair<int, int>> Sizes;

static std::string narrow(const std::wstring& s)
{
  std::string out(s.size() * 3 + 1, '\0');
  int len = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), s.size(), &out[0],
                                out.size(), nullptr, nullptr);
  out.resize(len);
  return out;
}

static std::runtime_error failure(const std::string& what,
                                  DWORD err = GetLastError())
{
  wchar_t* text = nullptr;
  std::string message = what;

  FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                 FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                 // The ones of SetupAPI
                 (err & 0x20000000) ? HRESULT_FROM_SETUPAPI(err) : err,
                 0, (LPWSTR)&text, 0, nullptr);
  message += ": ";
  if (text) {
    message += narrow(text);
    LocalFree(text);
  }
  char number[32];
  snprintf(number, sizeof(number), " (0x%lx)", err);
  return std::runtime_error(message + number);
}

// Not all versions of MinGW have a library for this DLL
template<typename T>
static T newdevFunction(const char* name)
{
  HMODULE newdev = LoadLibraryExW(L"newdev.dll", nullptr,
                                  LOAD_LIBRARY_SEARCH_SYSTEM32);
  void* function = newdev ? (void*)GetProcAddress(newdev, name) : nullptr;
  if (!function)
    throw failure(name);
  return (T)function;
}

static std::wstring installDir()
{
  wchar_t* path = nullptr;
  std::wstring dir;
  if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &path)))
    throw std::runtime_error("There is no Program Files directory");
  dir = std::wstring(path) + L"\\LionRemote";
  CoTaskMemFree(path);
  return dir;
}

static std::wstring configDir()
{
  return installDir() + L"\\display";
}

static std::wstring ownPath()
{
  wchar_t path[32768];
  DWORD len = GetModuleFileNameW(nullptr, path, 32768);
  if (len == 0 || len >= 32768)
    throw failure("GetModuleFileName");
  return path;
}

// Registry

static std::wstring readValue(const wchar_t* key, const wchar_t* name)
{
  wchar_t value[1024];
  DWORD size = sizeof(value);
  if (RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_SZ, nullptr,
                   value, &size) != ERROR_SUCCESS)
    return L"";
  return value;
}

static void writeValue(const wchar_t* key, const wchar_t* name,
                       const std::wstring& value)
{
  LONG err = RegSetKeyValueW(HKEY_LOCAL_MACHINE, key, name, REG_SZ,
                             value.c_str(),
                             (value.size() + 1) * sizeof(wchar_t));
  if (err != ERROR_SUCCESS)
    throw failure("RegSetKeyValue", err);
}

// The device

class Devices {
public:
  Devices(DWORD flags = 0)
  {
    set = SetupDiGetClassDevsW(&displayClass, nullptr, nullptr, flags);
    if (set == INVALID_HANDLE_VALUE)
      throw failure("SetupDiGetClassDevs");
  }
  ~Devices() { SetupDiDestroyDeviceInfoList(set); }

  // The next one with the virtual display, and the position after it
  bool next(DWORD* index, SP_DEVINFO_DATA* device)
  {
    while (true) {
      wchar_t ids[1024] = {};
      device->cbSize = sizeof(*device);
      if (!SetupDiEnumDeviceInfo(set, (*index)++, device))
        return false;
      if (!SetupDiGetDeviceRegistryPropertyW(set, device, SPDRP_HARDWAREID,
                                             nullptr, (BYTE*)ids,
                                             sizeof(ids) - 4, nullptr))
        continue;
      for (wchar_t* id = ids; *id; id += wcslen(id) + 1) {
        if (_wcsicmp(id, hardwareId) == 0)
          return true;
      }
    }
  }

  HDEVINFO set;
};

static bool findDevice(SP_DEVINFO_DATA* device)
{
  Devices devices;
  DWORD index = 0;
  return devices.next(&index, device);
}

static std::wstring instanceId(const SP_DEVINFO_DATA& device)
{
  wchar_t id[MAX_DEVICE_ID_LEN];
  if (CM_Get_Device_IDW(device.DevInst, id, MAX_DEVICE_ID_LEN, 0) !=
      CR_SUCCESS)
    return L"";
  return id;
}

static bool isDisabled(const SP_DEVINFO_DATA& device)
{
  ULONG status = 0, problem = 0;
  return CM_Get_DevNode_Status(&status, &problem, device.DevInst, 0) ==
           CR_SUCCESS &&
         (status & DN_HAS_PROBLEM) && problem == CM_PROB_DISABLED;
}

static void enableDevice(bool enable)
{
  SP_DEVINFO_DATA device;
  CONFIGRET ret = CR_SUCCESS;

  // This can fail while the device is still busy with starting
  for (int i = 0; i < 50; i++) {
    if (!findDevice(&device))
      throw std::runtime_error("The virtual display isn't installed");
    if (isDisabled(device) != enable)
      return;
    ret = enable ? CM_Enable_DevNode(device.DevInst, 0) :
                   CM_Disable_DevNode(device.DevInst, CM_DISABLE_UI_NOT_OK);
    if (ret != CR_SUCCESS || isDisabled(device) == enable)
      Sleep(100);
  }
  if (isDisabled(device) == enable)
    throw std::runtime_error(
      (enable ? "Could not enable the display: " :
                "Could not disable the display: ") + std::to_string(ret));
}

static void removeDevices()
{
  Devices devices;
  SP_DEVINFO_DATA device;
  DWORD index = 0;
  while (devices.next(&index, &device)) {
    if (!SetupDiCallClassInstaller(DIF_REMOVE, devices.set, &device))
      throw failure("Could not remove the device");
  }
}

static void createDevice(const std::wstring& inf)
{
  HDEVINFO set = SetupDiCreateDeviceInfoList(&displayClass, nullptr);
  SP_DEVINFO_DATA device;
  // A list, so there are two zeros at the end
  wchar_t ids[64] = {};
  BOOL reboot = FALSE;
  DWORD err = ERROR_SUCCESS;

  if (set == INVALID_HANDLE_VALUE)
    throw failure("SetupDiCreateDeviceInfoList");
  wcscpy(ids, hardwareId);
  device.cbSize = sizeof(device);
  if (!SetupDiCreateDeviceInfoW(set, L"Display", &displayClass,
                                L"LionRemote Virtual Display", nullptr,
                                DICD_GENERATE_ID, &device) ||
      !SetupDiSetDeviceRegistryPropertyW(set, &device, SPDRP_HARDWAREID,
                                         (BYTE*)ids,
                                         (wcslen(ids) + 2) *
                                           sizeof(wchar_t)) ||
      !SetupDiCallClassInstaller(DIF_REGISTERDEVICE, set, &device))
    err = GetLastError();
  SetupDiDestroyDeviceInfoList(set);
  if (err != ERROR_SUCCESS)
    throw failure("Could not create the device", err);

  typedef BOOL (WINAPI *Update)(HWND, LPCWSTR, LPCWSTR, DWORD, PBOOL);
  const DWORD force = 1;
  if (!newdevFunction<Update>("UpdateDriverForPlugAndPlayDevicesW")(
        nullptr, hardwareId, inf.c_str(), force, &reboot)) {
    err = GetLastError();
    try {
      removeDevices();
    } catch (std::exception&) {
    }
    throw failure("Could not install the driver", err);
  }
}

// What the driver reads when the device starts

static void writeSettings(const Sizes& sizes)
{
  std::wstring name = configDir() + L"\\vdd_settings.xml";
  std::wstring temporary = name + L".new";
  std::string xml =
    "<?xml version='1.0' encoding='utf-8'?>\n"
    "<vdd_settings>\n"
    "  <monitors><count>1</count></monitors>\n"
    "  <gpu><friendlyname>default</friendlyname></gpu>\n"
    "  <global><g_refresh_rate>60</g_refresh_rate></global>\n"
    "  <resolutions>\n";
  HANDLE file;
  DWORD done;
  bool ok;

  for (const std::pair<int, int>& size : sizes) {
    char line[256];
    snprintf(line, sizeof(line),
             "    <resolution><width>%d</width><height>%d</height>"
             "<refresh_rate>60</refresh_rate></resolution>\n",
             size.first, size.second);
    xml += line;
  }
  xml +=
    "  </resolutions>\n"
    "  <logging><SendLogsThroughPipe>false</SendLogsThroughPipe>"
    "<logging>false</logging><debuglogging>false</debuglogging></logging>\n"
    "  <colour><SDR10bit>false</SDR10bit><HDRPlus>false</HDRPlus>"
    "<ColourFormat>RGB</ColourFormat></colour>\n"
    "  <cursor><HardwareCursor>true</HardwareCursor>"
    "<CursorMaxX>128</CursorMaxX><CursorMaxY>128</CursorMaxY>"
    "<AlphaCursorSupport>true</AlphaCursorSupport>"
    "<XorCursorSupportLevel>2</XorCursorSupportLevel></cursor>\n"
    "  <edid><CustomEdid>false</CustomEdid>"
    "<PreventSpoof>false</PreventSpoof>"
    "<EdidCeaOverride>false</EdidCeaOverride></edid>\n"
    "</vdd_settings>\n";

  file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr,
                     CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE)
    throw failure("Could not write the settings");
  ok = WriteFile(file, xml.data(), xml.size(), &done, nullptr) &&
       done == xml.size();
  CloseHandle(file);
  if (!ok || !MoveFileExW(temporary.c_str(), name.c_str(),
                          MOVEFILE_REPLACE_EXISTING))
    throw failure("Could not write the settings");
}

// The service

static SERVICE_STATUS_HANDLE statusHandle;
static HANDLE stopEvent;

static void reportStatus(DWORD state)
{
  SERVICE_STATUS status;
  memset(&status, 0, sizeof(status));
  status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
  status.dwCurrentState = state;
  status.dwControlsAccepted = state == SERVICE_RUNNING ?
    SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
  status.dwWaitHint = state == SERVICE_RUNNING ||
                      state == SERVICE_STOPPED ? 0 : 10000;
  SetServiceStatus(statusHandle, &status);
}

static DWORD WINAPI handleControl(DWORD control, DWORD, void*, void*)
{
  switch (control) {
  case SERVICE_CONTROL_STOP:
  case SERVICE_CONTROL_SHUTDOWN:
    reportStatus(SERVICE_STOP_PENDING);
    SetEvent(stopEvent);
    return NO_ERROR;
  case SERVICE_CONTROL_INTERROGATE:
    return NO_ERROR;
  }
  return ERROR_CALL_NOT_IMPLEMENTED;
}

// Waits for something on the pipe. Returns false if that failed, or if the
// service has to stop.
static bool finish(HANDLE pipe, OVERLAPPED* overlapped, BOOL ok, DWORD* done)
{
  HANDLE events[] = { stopEvent, overlapped->hEvent };
  DWORD err = GetLastError();

  if (!ok && err == ERROR_PIPE_CONNECTED)
    return true;
  if (!ok && err != ERROR_IO_PENDING)
    return false;
  if (WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) {
    CancelIo(pipe);
    GetOverlappedResult(pipe, overlapped, done, TRUE);
    return false;
  }
  return GetOverlappedResult(pipe, overlapped, done, FALSE);
}

// Makes sure that there is a display that can have this size

static std::string useSize(const std::string& request, Sizes* sizes,
                           bool* enabled)
{
  int width, height;
  char rest;
  SP_DEVINFO_DATA device;

  if (sscanf(request.c_str(), "%5dx%5d%c", &width, &height, &rest) != 2 ||
      width < DISPLAY_MIN || width > DISPLAY_MAX_WIDTH ||
      height < DISPLAY_MIN || height > DISPLAY_MAX_HEIGHT)
    return "error Invalid size";

  try {
    std::pair<int, int> size(width, height);
    bool known = false;
    for (const std::pair<int, int>& other : *sizes)
      known = known || other == size;

    // The most recent ones are the first
    sizes->remove(size);
    sizes->push_front(size);
    if (sizes->size() > sizesMax)
      sizes->pop_back();

    if (!known) {
      writeSettings(*sizes);
      if (*enabled) {
        *enabled = false;
        enableDevice(false);
      }
    }
    if (!*enabled) {
      // It only reads the sizes when it starts
      enableDevice(false);
      enableDevice(true);
      *enabled = true;
    }
    if (!findDevice(&device))
      return "error The virtual display isn't installed";
    return "ok " + narrow(instanceId(device));
  } catch (std::exception& e) {
    return std::string("error ") + e.what();
  }
}

static void serve()
{
  SECURITY_ATTRIBUTES security = { sizeof(security), nullptr, FALSE };
  OVERLAPPED overlapped;
  HANDLE pipe;
  Sizes sizes;

  memset(&overlapped, 0, sizeof(overlapped));
  overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);

  // For the system, administrators, and those at the screen, but not from
  // the network. The last ones can use the pipe, but not create another one.
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
        L"D:(D;;GA;;;NU)(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x12019b;;;IU)",
        SDDL_REVISION_1, &security.lpSecurityDescriptor, nullptr))
    throw failure("ConvertStringSecurityDescriptor");
  pipe = CreateNamedPipeW(DISPLAY_PIPE,
                          PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED |
                            FILE_FLAG_FIRST_PIPE_INSTANCE,
                          PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE |
                            PIPE_REJECT_REMOTE_CLIENTS,
                          1, 1024, 1024, 0, &security);
  LocalFree(security.lpSecurityDescriptor);
  if (pipe == INVALID_HANDLE_VALUE)
    throw failure("CreateNamedPipe");

  // Sizes that are the same often don't need a restart of the device
  for (const std::pair<int, int>& size : std::initializer_list<
         std::pair<int, int>>{ { 1920, 1080 }, { 1280, 720 }, { 2560, 1440 },
                               { 3840, 2160 }, { 1366, 768 }, { 1600, 900 },
                               { 1920, 1200 }, { 1024, 768 } })
    sizes.push_back(size);
  writeSettings(sizes);

  while (WaitForSingleObject(stopEvent, 0) != WAIT_OBJECT_0) {
    bool enabled = false;
    DWORD done;

    // Nobody is using it, or not any more
    try {
      enableDevice(false);
    } catch (std::exception&) {
      // The next request tries it again
    }

    if (finish(pipe, &overlapped, ConnectNamedPipe(pipe, &overlapped),
               &done)) {
      while (true) {
        char buffer[64];
        std::string answer;
        if (!finish(pipe, &overlapped,
                    ReadFile(pipe, buffer, sizeof(buffer), nullptr,
                             &overlapped), &done))
          break;
        answer = useSize(std::string(buffer, done), &sizes, &enabled);
        if (!finish(pipe, &overlapped,
                    WriteFile(pipe, answer.data(), answer.size(), nullptr,
                              &overlapped), &done))
          break;
      }
    } else if (WaitForSingleObject(stopEvent, 1000) == WAIT_OBJECT_0) {
      break;
    }
    DisconnectNamedPipe(pipe);
  }

  try {
    enableDevice(false);
  } catch (std::exception&) {
  }
  CloseHandle(pipe);
  CloseHandle(overlapped.hEvent);
}

static void WINAPI serviceMain(DWORD, LPWSTR*)
{
  statusHandle = RegisterServiceCtrlHandlerExW(serviceName, handleControl,
                                               nullptr);
  if (!statusHandle)
    return;
  stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  reportStatus(SERVICE_RUNNING);
  try {
    serve();
  } catch (std::exception& e) {
    HANDLE log = RegisterEventSourceW(nullptr, serviceName);
    if (log) {
      const char* text = e.what();
      ReportEventA(log, EVENTLOG_ERROR_TYPE, 0, 0, nullptr, 1, 0, &text,
                   nullptr);
      DeregisterEventSource(log);
    }
  }
  reportStatus(SERVICE_STOPPED);
}

// Setup

static void stopService(SC_HANDLE service)
{
  SERVICE_STATUS status;

  ControlService(service, SERVICE_CONTROL_STOP, &status);
  for (int i = 0; i < 300; i++) {
    if (!QueryServiceStatus(service, &status) ||
        status.dwCurrentState == SERVICE_STOPPED)
      break;
    Sleep(100);
  }
}

static void removeService()
{
  SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
  SC_HANDLE service;

  if (!manager)
    throw failure("OpenSCManager");
  service = OpenServiceW(manager, serviceName, SERVICE_ALL_ACCESS);
  if (service) {
    stopService(service);
    DeleteService(service);
    CloseServiceHandle(service);
  }
  CloseServiceHandle(manager);
}

static void createService(const std::wstring& program)
{
  SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
  SC_HANDLE service;
  std::wstring command = L"\"" + program + L"\" service";
  SERVICE_DESCRIPTIONW description;
  wchar_t text[] = L"Gives the desktop the size of the window of the "
                   L"LionRemote viewer that is connected to it.";
  DWORD err = ERROR_SUCCESS;

  if (!manager)
    throw failure("OpenSCManager");
  service = CreateServiceW(manager, serviceName, serviceTitle,
                           SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS,
                           SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
                           command.c_str(), nullptr, nullptr, nullptr,
                           nullptr, nullptr);
  if (!service) {
    err = GetLastError();
  } else {
    description.lpDescription = text;
    ChangeServiceConfig2W(service, SERVICE_CONFIG_DESCRIPTION, &description);
    if (!StartServiceW(service, 0, nullptr))
      err = GetLastError();
    CloseServiceHandle(service);
  }
  CloseServiceHandle(manager);
  if (err != ERROR_SUCCESS)
    throw failure("Could not start the service", err);
}

static void copyFile(const std::wstring& from, const std::wstring& to)
{
  if (_wcsicmp(from.c_str(), to.c_str()) == 0)
    return;
  if (!CopyFileW(from.c_str(), to.c_str(), FALSE))
    throw failure("Could not copy " + narrow(from));
}

static void makeDirectory(const std::wstring& path)
{
  if (!CreateDirectoryW(path.c_str(), nullptr) &&
      GetLastError() != ERROR_ALREADY_EXISTS)
    throw failure("Could not create " + narrow(path));
}

static bool isInstalled()
{
  return !readValue(ourKey, L"Installed").empty();
}

static void install()
{
  std::wstring from = ownPath(), to = installDir(), config = configDir();
  std::wstring program = to + L"\\virtual-display-setup.exe";
  const wchar_t* files[] = { L"MttVDD.inf", L"MttVDD.cat", L"MttVDD.dll" };
  SP_DEVINFO_DATA device;

  from = from.substr(0, from.rfind(L'\\'));

  if (isInstalled()) {
    removeService();
    removeDevices();
  } else if (findDevice(&device)) {
    throw std::runtime_error(
      "Another program has installed the Virtual Display Driver. Remove it "
      "first, as both would change its settings.");
  }

  // A service must not run from a place where anybody can change it
  makeDirectory(to);
  makeDirectory(config);
  copyFile(ownPath(), program);
  for (const wchar_t* file : files)
    copyFile(from + L"\\display\\" + file, config + L"\\" + file);

  writeSettings({ { 1920, 1080 } });
  writeValue(driverKey, L"VDDPATH", config);
  writeValue(ourKey, L"Installed", L"1");

  try {
    createDevice(config + L"\\MttVDD.inf");
    createService(program);
  } catch (std::exception&) {
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, ourKey);
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, driverKey);
    throw;
  }
}

static void uninstall()
{
  std::wstring dir = installDir(), config = configDir();

  if (!isInstalled())
    throw std::runtime_error("The virtual display isn't installed");

  removeService();
  removeDevices();
  // This also removes it from the driver store
  typedef BOOL (WINAPI *Uninstall)(HWND, LPCWSTR, DWORD, PBOOL);
  newdevFunction<Uninstall>("DiUninstallDriverW")(
    nullptr, (config + L"\\MttVDD.inf").c_str(), 0, nullptr);
  RegDeleteTreeW(HKEY_LOCAL_MACHINE, driverKey);
  RegDeleteTreeW(HKEY_LOCAL_MACHINE, ourKey);

  for (const wchar_t* file : { L"MttVDD.inf", L"MttVDD.cat", L"MttVDD.dll",
                               L"vdd_settings.xml" })
    DeleteFileW((config + L"\\" + file).c_str());
  RemoveDirectoryW(config.c_str());
  // This can be the program that is running
  std::wstring program = dir + L"\\virtual-display-setup.exe";
  if (!DeleteFileW(program.c_str()))
    MoveFileExW(program.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
  RemoveDirectoryW(dir.c_str());
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int)
{
  static const wchar_t title[] = L"LionRemote Virtual Display";
  std::wstring command;
  bool quiet = false;
  int argc;
  wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);

  for (int i = 1; i < argc; i++) {
    if (wcscmp(argv[i], L"-quiet") == 0)
      quiet = true;
    else
      command = argv[i];
  }

  if (command == L"service") {
    SERVICE_TABLE_ENTRYW table[] = {
      { (LPWSTR)serviceName, serviceMain }, { nullptr, nullptr }
    };
    return StartServiceCtrlDispatcherW(table) ? 0 : 1;
  }

  if (command.empty()) {
    if (isInstalled()) {
      int answer = MessageBoxW(nullptr,
        L"The virtual display is installed. Do you want to remove it?\n\n"
        L"Without it, the desktop keeps the size of the real monitors.",
        title, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
      if (answer != IDYES)
        return 0;
      command = L"remove";
    } else {
      int answer = MessageBoxW(nullptr,
        L"This installs a virtual display, so that the desktop can have the "
        L"exact size of the window of the viewer.\n\n"
        L"While a viewer uses it, the real monitors are off. They come back "
        L"when the viewer disconnects.\n\n"
        L"It is the Virtual Display Driver by MikeTheTech, which is signed "
        L"by the SignPath Foundation. Do you want to go on?",
        title, MB_OKCANCEL | MB_ICONINFORMATION);
      if (answer != IDOK)
        return 0;
      command = L"install";
    }
  }

  try {
    if (command == L"install")
      install();
    else if (command == L"remove")
      uninstall();
    else
      throw std::runtime_error(
        "Usage: virtual-display-setup [install|remove] [-quiet]");
  } catch (std::exception& e) {
    if (quiet) {
      // For a log, if there is one
      HANDLE out = GetStdHandle(STD_ERROR_HANDLE);
      DWORD done;
      std::string text = std::string(e.what()) + "\n";
      if (out && out != INVALID_HANDLE_VALUE)
        WriteFile(out, text.data(), text.size(), &done, nullptr);
    } else {
      std::wstring text(strlen(e.what()) + 1, L'\0');
      MultiByteToWideChar(CP_UTF8, 0, e.what(), -1, &text[0], text.size());
      MessageBoxW(nullptr, text.c_str(), title, MB_OK | MB_ICONERROR);
    }
    return 1;
  }

  if (!quiet)
    MessageBoxW(nullptr, command == L"install" ?
      L"The virtual display is ready. The desktop changes its size with the "
      L"next viewer that connects." :
      L"The virtual display was removed.",
      title, MB_OK | MB_ICONINFORMATION);
  return 0;
}
