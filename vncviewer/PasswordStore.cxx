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

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <stdexcept>
#include <vector>

#ifdef WIN32
#include <windows.h>
#include <wincred.h>
#elif defined(__APPLE__)
#include <Security/Security.h>
#else
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fstream>
#include <map>
#endif

#include <core/Exception.h>
#include <core/LogWriter.h>
#include <core/i18n.h>
#include <core/string.h>
#include <core/xdgdirs.h>

#include "PasswordStore.h"

static core::LogWriter vlog("PasswordStore");

#ifdef WIN32

static const wchar_t prefix[] = L"LionRemote/";

static std::wstring widen(const std::string& s)
{
  std::wstring out;
  int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), s.size(), nullptr, 0);
  out.resize(len);
  MultiByteToWideChar(CP_UTF8, 0, s.data(), s.size(), &out[0], len);
  return out;
}

static std::string narrow(const wchar_t* s)
{
  std::string out;
  int len = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0,
                                nullptr, nullptr);
  if (len <= 1)
    return "";
  out.resize(len);
  WideCharToMultiByte(CP_UTF8, 0, s, -1, &out[0], len, nullptr, nullptr);
  out.resize(len - 1);
  return out;
}

bool PasswordStore::load(const std::string& server, std::string* user,
                         std::string* password)
{
  PCREDENTIALW cred;

  if (!CredReadW((prefix + widen(server)).c_str(), CRED_TYPE_GENERIC, 0,
                 &cred))
    return false;
  *user = cred->UserName ? narrow(cred->UserName) : "";
  password->assign((const char*)cred->CredentialBlob,
                   cred->CredentialBlobSize);
  SecureZeroMemory(cred->CredentialBlob, cred->CredentialBlobSize);
  CredFree(cred);
  return true;
}

void PasswordStore::save(const std::string& server, const std::string& user,
                         const std::string& password)
{
  std::wstring target = prefix + widen(server);
  std::wstring name = widen(user);
  CREDENTIALW cred;

  memset(&cred, 0, sizeof(cred));
  cred.Type = CRED_TYPE_GENERIC;
  cred.TargetName = &target[0];
  cred.UserName = &name[0];
  cred.CredentialBlob = (LPBYTE)password.data();
  cred.CredentialBlobSize = password.size();
  cred.Persist = CRED_PERSIST_LOCAL_MACHINE;
  if (!CredWriteW(&cred, 0))
    throw core::win32_error("CredWrite", GetLastError());
}

void PasswordStore::forget(const std::string& server)
{
  CredDeleteW((prefix + widen(server)).c_str(), CRED_TYPE_GENERIC, 0);
}

void PasswordStore::forgetAll()
{
  PCREDENTIALW* creds;
  DWORD count;

  if (!CredEnumerateW((std::wstring(prefix) + L"*").c_str(), 0, &count,
                      &creds))
    return;
  for (DWORD i = 0; i < count; i++)
    CredDeleteW(creds[i]->TargetName, creds[i]->Type, 0);
  CredFree(creds);
}

#elif defined(__APPLE__)

static CFStringRef makeString(const std::string& s)
{
  return CFStringCreateWithBytes(nullptr, (const UInt8*)s.data(), s.size(),
                                 kCFStringEncodingUTF8, false);
}

static CFMutableDictionaryRef makeQuery(const std::string* server)
{
  CFMutableDictionaryRef query =
    CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                              &kCFTypeDictionaryValueCallBacks);
  CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
  CFDictionarySetValue(query, kSecAttrService, CFSTR("LionRemote"));
  if (server) {
    CFStringRef account = makeString(*server);
    if (account) {
      CFDictionarySetValue(query, kSecAttrAccount, account);
      CFRelease(account);
    }
  }
  return query;
}

// The account is the server, so the user goes along with the password

bool PasswordStore::load(const std::string& server, std::string* user,
                         std::string* password)
{
  CFMutableDictionaryRef query = makeQuery(&server);
  CFTypeRef data = nullptr;
  OSStatus status;

  CFDictionarySetValue(query, kSecReturnData, kCFBooleanTrue);
  status = SecItemCopyMatching(query, &data);
  CFRelease(query);
  if (status != errSecSuccess || !data) {
    if (status != errSecItemNotFound)
      vlog.error(_("Could not read the saved password (%d)"), (int)status);
    return false;
  }

  std::string both((const char*)CFDataGetBytePtr((CFDataRef)data),
                   CFDataGetLength((CFDataRef)data));
  CFRelease(data);

  size_t split = both.find('\n');
  if (split == std::string::npos)
    return false;
  *user = both.substr(0, split);
  *password = both.substr(split + 1);
  return true;
}

void PasswordStore::save(const std::string& server, const std::string& user,
                         const std::string& password)
{
  std::string both = user + "\n" + password;
  CFMutableDictionaryRef query;
  CFDataRef data;
  OSStatus status;

  forget(server);

  query = makeQuery(&server);
  data = CFDataCreate(nullptr, (const UInt8*)both.data(), both.size());
  CFDictionarySetValue(query, kSecValueData, data);
  status = SecItemAdd(query, nullptr);
  CFRelease(data);
  CFRelease(query);
  if (status != errSecSuccess)
    throw std::runtime_error(core::format("SecItemAdd: %d", (int)status));
}

void PasswordStore::forget(const std::string& server)
{
  CFMutableDictionaryRef query = makeQuery(&server);
  SecItemDelete(query);
  CFRelease(query);
}

void PasswordStore::forgetAll()
{
  CFMutableDictionaryRef query = makeQuery(nullptr);
  CFDictionarySetValue(query, kSecMatchLimit, kSecMatchLimitAll);
  SecItemDelete(query);
  CFRelease(query);
}

#else

// libsecret is loaded when it is needed, so that the viewer works the same
// without it. These declarations are part of its stable interface.

namespace {

  struct SecretSchema {
    const char* name;
    int flags;
    struct {
      const char* name;
      int type;
    } attributes[32];
    int reserved;
    void* reserved1[7];
  };

  struct GError {
    uint32_t domain;
    int code;
    char* message;
  };

  const SecretSchema schema = {
    "io.github.cnmoro.lionremote", 0,
    { { "application", 0 }, { "server", 0 }, { nullptr, 0 } }, 0, {}
  };

  struct Keyring {
    int (*store)(const SecretSchema*, const char*, const char*, const char*,
                 void*, GError**, ...);
    char* (*lookup)(const SecretSchema*, void*, GError**, ...);
    int (*clear)(const SecretSchema*, void*, GError**, ...);
    void (*free)(char*);
    void (*freeError)(GError*);
    bool usable;

    Keyring() : usable(false)
    {
      void* lib = dlopen("libsecret-1.so.0", RTLD_NOW | RTLD_LOCAL);
      if (!lib)
        return;
      *(void**)&store = dlsym(lib, "secret_password_store_sync");
      *(void**)&lookup = dlsym(lib, "secret_password_lookup_sync");
      *(void**)&clear = dlsym(lib, "secret_password_clear_sync");
      *(void**)&free = dlsym(lib, "secret_password_free");
      *(void**)&freeError = dlsym(lib, "g_error_free");
      usable = store && lookup && clear && free && freeError;
    }

    // Returns true if there was an error
    bool check(GError* error)
    {
      if (!error)
        return false;
      vlog.info(_("The keyring can't be used: %s"), error->message);
      freeError(error);
      // Don't wait for it every time
      usable = false;
      return true;
    }
  };

}

static Keyring& keyring()
{
  static Keyring instance;
  return instance;
}

// The file has a line for every server: name, user and password in hex

typedef std::map<std::string, std::pair<std::string, std::string>> Entries;

static std::string fileName()
{
  const char* dir = core::getvncdatadir();
  if (!dir)
    throw std::runtime_error(_("Could not determine VNC data directory path"));
  return std::string(dir) + "/passwords";
}

static std::string toHex(const std::string& s)
{
  return "x" + core::binToHex((const uint8_t*)s.data(), s.size());
}

static std::string fromHex(const std::string& s)
{
  std::vector<uint8_t> data = core::hexToBin(s.c_str() + 1, s.size() - 1);
  return std::string(data.begin(), data.end());
}

static Entries readFile()
{
  Entries entries;
  std::ifstream file(fileName());
  std::string server, user, password;

  while (file >> server >> user >> password) {
    if (server[0] == 'x' && user[0] == 'x' && password[0] == 'x')
      entries[fromHex(server)] = { fromHex(user), fromHex(password) };
  }
  return entries;
}

static void writeFile(const Entries& entries)
{
  std::string name = fileName(), temporary = name + ".new", text;
  int fd;

  if (entries.empty()) {
    unlink(name.c_str());
    return;
  }

  for (const auto& entry : entries)
    text += toHex(entry.first) + " " + toHex(entry.second.first) + " " +
            toHex(entry.second.second) + "\n";

  if (core::mkdir_p(core::getvncdatadir(), 0755) == -1 && errno != EEXIST)
    throw core::posix_error(core::getvncdatadir(), errno);
  unlink(temporary.c_str());
  fd = open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
  if (fd < 0)
    throw core::posix_error(temporary, errno);
  if (write(fd, text.data(), text.size()) != (ssize_t)text.size() ||
      fsync(fd) != 0) {
    int err = errno;
    close(fd);
    unlink(temporary.c_str());
    throw core::posix_error(temporary, err);
  }
  close(fd);
  if (rename(temporary.c_str(), name.c_str()) != 0)
    throw core::posix_error(name, errno);
}

bool PasswordStore::load(const std::string& server, std::string* user,
                         std::string* password)
{
  if (keyring().usable) {
    GError* error = nullptr;
    char* value = keyring().lookup(&schema, nullptr, &error,
                                   "application", "lionremote",
                                   "server", server.c_str(), nullptr);
    if (!keyring().check(error) && value) {
      std::string both(value);
      keyring().free(value);
      size_t split = both.find('\n');
      if (split != std::string::npos) {
        *user = both.substr(0, split);
        *password = both.substr(split + 1);
        return true;
      }
    }
  }

  try {
    Entries entries = readFile();
    Entries::iterator entry = entries.find(server);
    if (entry == entries.end())
      return false;
    *user = entry->second.first;
    *password = entry->second.second;
    return true;
  } catch (std::exception& e) {
    vlog.error("%s", e.what());
    return false;
  }
}

void PasswordStore::save(const std::string& server, const std::string& user,
                         const std::string& password)
{
  forget(server);

  if (keyring().usable) {
    GError* error = nullptr;
    std::string both = user + "\n" + password;
    std::string label = "LionRemote: " + server;
    int ok = keyring().store(&schema, nullptr, label.c_str(), both.c_str(),
                             nullptr, &error,
                             "application", "lionremote",
                             "server", server.c_str(), nullptr);
    if (!keyring().check(error) && ok)
      return;
  }

  Entries entries = readFile();
  entries[server] = { user, password };
  writeFile(entries);
  vlog.info(_("The password was saved in %s"), fileName().c_str());
}

void PasswordStore::forget(const std::string& server)
{
  if (keyring().usable) {
    GError* error = nullptr;
    keyring().clear(&schema, nullptr, &error, "application", "lionremote",
                    "server", server.c_str(), nullptr);
    keyring().check(error);
  }

  Entries entries = readFile();
  if (entries.erase(server))
    writeFile(entries);
}

void PasswordStore::forgetAll()
{
  if (keyring().usable) {
    GError* error = nullptr;
    keyring().clear(&schema, nullptr, &error,
                    "application", "lionremote", nullptr);
    keyring().check(error);
  }
  writeFile({});
}

#endif
