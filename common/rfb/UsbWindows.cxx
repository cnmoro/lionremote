/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Windows has no way to take a device from its driver, or to make a virtual
// one, without a driver of one's own. Both exist as free programs with drivers
// that Microsoft has signed, which talk USB/IP:
//
//   usbipd-win   gives out devices of this computer, as a service
//   usbip-win2   has a virtual controller for devices of others
//
// Both are only asked to talk to this program, on this computer.

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <winsock2.h>
#include <windows.h>
#include <setupapi.h>
#include <shellapi.h>

#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>

#include <core/LogWriter.h>
#include <core/i18n.h>
#include <core/string.h>

#include <rfb/UsbIp.h>

using namespace rfb;

static core::LogWriter vlog("UsbWindows");

static const int usbipdPort = 3240;

static std::wstring wide(const std::string& text)
{
  std::wstring out(text.size() + 1, L'\0');
  int n = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, &out[0],
                              out.size());
  out.resize(n > 0 ? n - 1 : 0);
  return out;
}

static std::string narrow(const wchar_t* text)
{
  std::string out(wcslen(text) * 3 + 1, '\0');
  int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, &out[0], out.size(),
                              nullptr, nullptr);
  out.resize(n > 0 ? n - 1 : 0);
  return out;
}

static std::wstring findProgram(const wchar_t* name)
{
  // The second one is for a 32-bit program
  static const wchar_t* const variables[] = { L"ProgramW6432",
                                              L"ProgramFiles" };

  for (const wchar_t* variable : variables) {
    wchar_t base[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(variable, base, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
      continue;
    std::wstring path = std::wstring(base) + name;
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES)
      return path;
  }
  return L"";
}

static std::wstring usbipd()
{
  return findProgram(L"\\usbipd-win\\usbipd.exe");
}

static std::wstring usbip()
{
  return findProgram(L"\\USBip\\usbip.exe");
}

// A program without a window. The arguments are ours, and need no quotes.

namespace {
  class Program {
  public:
    Program(const std::wstring& path, const std::string& arguments);
    ~Program();
    // Returns false if it still runs after that time
    bool wait(int ms);
    // Once it has ended
    int code();
    std::string output;

  private:
    void read();
    HANDLE process, pipe;
  };
}

Program::Program(const std::wstring& path, const std::string& arguments)
  : process(nullptr), pipe(nullptr)
{
  SECURITY_ATTRIBUTES security = SECURITY_ATTRIBUTES();
  STARTUPINFOW startup = STARTUPINFOW();
  PROCESS_INFORMATION info = PROCESS_INFORMATION();
  std::wstring line = L"\"" + path + L"\" " + wide(arguments);
  HANDLE end = nullptr;

  security.nLength = sizeof(security);
  security.bInheritHandle = TRUE;
  if (!CreatePipe(&pipe, &end, &security, 1 << 20))
    throw std::runtime_error("CreatePipe");
  SetHandleInformation(pipe, HANDLE_FLAG_INHERIT, 0);
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdOutput = startup.hStdError = end;
  if (!CreateProcessW(path.c_str(), &line[0], nullptr, nullptr, TRUE,
                      CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info)) {
    CloseHandle(end);
    CloseHandle(pipe);
    throw std::runtime_error(core::format(_("Can't start %s"),
                                          narrow(path.c_str()).c_str()));
  }
  CloseHandle(end);
  CloseHandle(info.hThread);
  process = info.hProcess;
}

Program::~Program()
{
  CloseHandle(pipe);
  CloseHandle(process);
}

void Program::read()
{
  DWORD there = 0, n;

  while (PeekNamedPipe(pipe, nullptr, 0, nullptr, &there, nullptr) &&
         there > 0) {
    char buffer[4096];
    if (!ReadFile(pipe, buffer, sizeof(buffer), &n, nullptr) || n == 0)
      break;
    output.append(buffer, n);
  }
}

bool Program::wait(int ms)
{
  ULONGLONG end = GetTickCount64() + ms;

  while (true) {
    bool ended = WaitForSingleObject(process, 20) == WAIT_OBJECT_0;
    read();
    if (ended)
      return true;
    if (GetTickCount64() >= end)
      return false;
  }
}

int Program::code()
{
  DWORD value = 1;
  GetExitCodeProcess(process, &value);
  return value;
}

static std::string run(const std::wstring& path, const std::string& arguments,
                       int ms)
{
  Program program(path, arguments);

  if (!program.wait(ms))
    throw std::runtime_error(core::format(_("%s doesn't answer"),
                                          narrow(path.c_str()).c_str()));
  if (program.code() != 0)
    throw std::runtime_error(program.output.empty() ?
                             narrow(path.c_str()) : program.output);
  return program.output;
}

// The little of JSON that "usbipd state" needs: objects of strings

static std::string jsonString(const std::string& text, size_t* at)
{
  std::string out;

  for (size_t i = *at + 1; i < text.size(); i++) {
    if (text[i] == '"') {
      *at = i + 1;
      return out;
    }
    if (text[i] != '\\' || i + 1 >= text.size()) {
      out += text[i];
      continue;
    }
    i++;
    switch (text[i]) {
    case 'b': case 'f': case 'n': case 'r': case 't':
      out += ' ';
      break;
    case 'u':
      if (i + 4 < text.size()) {
        wchar_t c[2] = { (wchar_t)strtoul(text.substr(i + 1, 4).c_str(),
                                          nullptr, 16), 0 };
        out += narrow(c);
        i += 4;
      }
      break;
    default:
      out += text[i];
    }
  }
  *at = text.size();
  return out;
}

static std::vector<std::map<std::string, std::string>>
parseState(const std::string& text)
{
  std::vector<std::map<std::string, std::string>> devices;
  size_t at = text.find('[');

  while (at < text.size() && text[at] != ']') {
    if (text[at] == '{') {
      devices.push_back(std::map<std::string, std::string>());
      at++;
    } else if (text[at] == '"' && !devices.empty()) {
      std::string name = jsonString(text, &at);
      at = text.find_first_not_of(" \t\r\n:", at);
      if (at != std::string::npos && text[at] == '"') {
        devices.back()[name] = jsonString(text, &at);
      } else if (at != std::string::npos) {
        // null, true, false and numbers
        size_t end = text.find_first_of(",}] \r\n", at);
        std::string value = text.substr(at, end - at);
        if (value == "true")
          devices.back()[name] = value;
        at = end;
      }
    } else {
      at++;
    }
  }
  return devices;
}

// What Windows knows, by the name of the instance. For a composite device,
// its parts have names of their own.

static std::map<std::string, std::string> presentDevices()
{
  std::map<std::string, std::string> devices;
  SP_DEVINFO_DATA data;
  HDEVINFO set = SetupDiGetClassDevsW(nullptr, L"USB", nullptr,
                                      DIGCF_ALLCLASSES | DIGCF_PRESENT);

  if (set == INVALID_HANDLE_VALUE)
    return devices;
  memset(&data, 0, sizeof(data));
  data.cbSize = sizeof(data);
  for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &data); i++) {
    wchar_t name[256], ids[1024] = L"";
    std::string all;
    if (!SetupDiGetDeviceInstanceIdW(set, &data, name, 256, nullptr))
      continue;
    if (SetupDiGetDeviceRegistryPropertyW(set, &data, SPDRP_COMPATIBLEIDS,
                                          nullptr, (BYTE*)ids,
                                          sizeof(ids) - 4, nullptr)) {
      for (const wchar_t* id = ids; *id; id += wcslen(id) + 1)
        all += narrow(id) + " ";
    }
    devices[narrow(name)] = all;
  }
  SetupDiDestroyDeviceInfoList(set);
  return devices;
}

static uint8_t findClass(const std::map<std::string, std::string>& present,
                         const std::string& instance)
{
  // The most telling ones first
  static const uint8_t order[] = { 0x0e, 0x01, 0x08, 0x07, 0x06, 0x0b, 0xe0,
                                   0x02, 0x0a, 0x03 };
  std::string start = instance.substr(0, 21);   // USB\VID_xxxx&PID_xxxx
  std::set<int> classes;

  for (const auto& p : present) {
    size_t at = p.second.find("USB\\Class_");
    if (at == std::string::npos ||
        (p.first != instance && p.first.compare(0, 25, start + "&MI_") != 0))
      continue;
    classes.insert(strtol(p.second.substr(at + 10, 2).c_str(), nullptr, 16));
  }
  for (uint8_t c : order) {
    if (classes.count(c))
      return c;
  }
  return 0xff;
}

static uint16_t hexAfter(const std::string& text, const char* what)
{
  size_t at = text.find(what);
  if (at == std::string::npos)
    return 0;
  return strtol(text.substr(at + strlen(what), 4).c_str(), nullptr, 16);
}

static std::mutex stateMutex;
static std::vector<usb::Info> known;
static std::map<std::string, std::string> knownPresent;
static std::set<std::string> bound, lent;
static ULONGLONG knownSince;

static void forget()
{
  std::lock_guard<std::mutex> lock(stateMutex);
  knownSince = 0;
}

bool usb::canSend(std::string* reason)
{
  if (usbipd().empty()) {
    *reason = _("To use its devices elsewhere, this computer needs "
                "usbipd-win: winget install usbipd");
    return false;
  }
  return true;
}

std::vector<usb::Info> usb::list()
{
  std::map<std::string, std::string> present = presentDevices();
  std::wstring program = usbipd();
  ULONGLONG now = GetTickCount64();

  if (program.empty())
    return std::vector<Info>();

  std::lock_guard<std::mutex> lock(stateMutex);
  // Starting a program each second would be too much
  if (knownSince != 0 && now - knownSince < 15000 && present == knownPresent)
    return known;

  try {
    std::string state = run(program, "state", 10000);
    std::vector<Info> devices;
    bound.clear();
    for (std::map<std::string, std::string>& d : parseState(state)) {
      Info info;
      if (d["BusId"].empty())
        continue;
      info.id = d["BusId"];
      info.name = d["Description"];
      info.vendor = hexAfter(d["InstanceId"], "VID_");
      info.product = hexAfter(d["InstanceId"], "PID_");
      info.deviceClass = findClass(present, d["InstanceId"]);
      info.speed = SpeedUnknown;
      if (!d["ClientIPAddress"].empty() && !lent.count(info.id))
        info.problem = _("Another program uses it with usbipd");
      if (!d["PersistedGuid"].empty())
        bound.insert(info.id);
      devices.push_back(info);
    }
    known = devices;
  } catch (std::exception& e) {
    vlog.error("usbipd: %s", e.what());
  }
  knownPresent = present;
  knownSince = now;
  return known;
}

static bool isElevated()
{
  TOKEN_ELEVATION elevation = TOKEN_ELEVATION();
  HANDLE token;
  DWORD size;
  bool result;

  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
    return false;
  result = GetTokenInformation(token, TokenElevation, &elevation,
                               sizeof(elevation), &size) &&
           elevation.TokenIsElevated;
  CloseHandle(token);
  return result;
}

// Windows asks the user first, if this program isn't an administrator
static void bindDevice(const std::wstring& program, const std::string& id)
{
  std::string arguments = "bind --busid " + id;

  if (isElevated()) {
    run(program, arguments, 30000);
    return;
  }

  std::wstring parameters = wide(arguments);
  SHELLEXECUTEINFOW info = SHELLEXECUTEINFOW();
  DWORD code = 1;
  info.cbSize = sizeof(info);
  info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC |
               SEE_MASK_FLAG_NO_UI;
  info.lpVerb = L"runas";
  info.lpFile = program.c_str();
  info.lpParameters = parameters.c_str();
  info.nShow = SW_HIDE;
  if (!ShellExecuteExW(&info) || info.hProcess == nullptr)
    throw std::runtime_error(_("An administrator has to allow it"));
  if (WaitForSingleObject(info.hProcess, 60000) == WAIT_OBJECT_0)
    GetExitCodeProcess(info.hProcess, &code);
  CloseHandle(info.hProcess);
  if (code != 0)
    throw std::runtime_error(_("usbipd can't give out the device"));
}

std::unique_ptr<usb::Source> usb::open(const std::string& id)
{
  std::wstring program = usbipd();
  bool ours = false, there = false;

  if (program.empty())
    throw std::runtime_error("usbipd-win");
  // It can be a wish of the other side, and becomes part of a command
  list();
  {
    std::lock_guard<std::mutex> lock(stateMutex);
    for (const Info& i : known)
      there = there || i.id == id;
    ours = !bound.count(id);
  }
  if (!there || id.find_first_not_of("0123456789-.") != std::string::npos)
    throw std::runtime_error(_("The device is gone"));
  if (ours)
    bindDevice(program, id);

  {
    std::lock_guard<std::mutex> lock(stateMutex);
    lent.insert(id);
    knownSince = 0;
  }
  std::function<void()> closed = [program, id, ours]() {
    {
      std::lock_guard<std::mutex> lock(stateMutex);
      lent.erase(id);
    }
    // As it was before. Otherwise it stays shared, and the next time there is
    // no question.
    if (ours && isElevated()) {
      try {
        run(program, "unbind --busid " + id, 15000);
      } catch (std::exception& e) {
        vlog.error("usbipd: %s", e.what());
      }
    }
    forget();
  };
  try {
    return usbIpOpen(usbipdPort, id, closed);
  } catch (...) {
    closed();
    throw;
  }
}

bool usb::canReceive(std::string* reason)
{
  if (usbip().empty()) {
    *reason = _("To use devices of other computers, this one needs "
                "usbip-win2: github.com/vadimgrn/usbip-win2");
    return false;
  }
  return true;
}

// It says where the device is once the driver is done with it. That can take
// until the first transfers are done, so nobody waits for it.
static std::mutex clientMutex;
static std::map<int, std::shared_ptr<Program>> clients;

int usb::plug(uint8_t speed, const std::vector<uint8_t>& deviceDescriptor,
              const std::vector<std::vector<uint8_t>>& configurations,
              const std::string&)
{
  std::shared_ptr<Program> client;
  int fd;

  fd = usbIpOffer(speed, deviceDescriptor, configurations,
    [&client](int tcpPort, const std::string& busId) {
      client.reset(new Program(usbip(), core::format(
        "--tcp-port %d attach --remote 127.0.0.1 --bus-id %s --once --terse",
        tcpPort, busId.c_str())));
    },
    [&client]() -> std::string {
      if (!client->wait(0))
        return "";
      return client->output.empty() ? "usbip" : client->output;
    });

  std::lock_guard<std::mutex> lock(clientMutex);
  clients[fd] = client;
  return fd;
}

// Else the driver would try to connect again
void usb::unplug(int fd)
{
  std::wstring program = usbip();
  std::shared_ptr<Program> client;
  int port;

  {
    std::lock_guard<std::mutex> lock(clientMutex);
    client = clients[fd];
    clients.erase(fd);
  }
  if (!client || program.empty() || !client->wait(3000))
    return;
  port = atoi(client->output.c_str());
  if (port <= 0)
    return;
  try {
    run(program, core::format("detach --port %d", port), 10000);
  } catch (std::exception& e) {
    vlog.debug("usbip: %s", e.what());
  }
}
