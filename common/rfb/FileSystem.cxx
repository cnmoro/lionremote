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

#ifdef WIN32
#include <winsock2.h>
#include <windows.h>
#include <shlobj.h>
#include <wtsapi32.h>
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pwd.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#include <string.h>

#include <atomic>
#include <random>

#include <core/Exception.h>
#include <core/i18n.h>
#include <core/string.h>

#include <rfb/FileSystem.h>

using namespace rfb;

#ifdef WIN32
const bool files::isWindows = true;
#else
const bool files::isWindows = false;
#endif

// Lexical things, the same on all systems

// The part of an absolute path that ".." can't remove
static size_t rootLength(const std::string& path)
{
#ifdef WIN32
  if (path.size() >= 2 && path[1] == ':')
    return path.size() >= 3 ? 3 : 2;
  // \\server\share
  if (path.compare(0, 2, "//") == 0) {
    size_t pos = path.find('/', 2);
    if (pos != std::string::npos)
      pos = path.find('/', pos + 1);
    return pos == std::string::npos ? path.size() : pos + 1;
  }
#endif
  return path.empty() ? 0 : 1;
}

static std::string homeDirectory();

std::string files::absolute(const std::string& path_)
{
  std::string path(path_), out;
  size_t root, pos;

  if (path.find('\0') != std::string::npos)
    throw std::runtime_error(_("Invalid path"));

#ifdef WIN32
  for (char& c : path) {
    if (c == '\\')
      c = '/';
  }
#endif

  if (path.empty() || path == "~")
    path = homeDirectory();
  else if (path.compare(0, 2, "~/") == 0)
    path = homeDirectory() + path.substr(1);

#ifdef WIN32
  if (path.size() == 2 && path[1] == ':')
    path += '/';
  if (path[0] != '/' && (path.size() < 3 || path[1] != ':' || path[2] != '/'))
    throw std::runtime_error(_("The path isn't absolute"));
  // There is only one thing in the list of drives: drives
  if (path[0] == '/' && path[1] != '/') {
    size_t first = path.find_first_not_of('/');
    if (first == std::string::npos)
      return "/";
    return absolute(path.substr(first));
  }
#else
  if (path[0] != '/')
    throw std::runtime_error(_("The path isn't absolute"));
#endif

  root = rootLength(path);
  out = path.substr(0, root);
  if (out[out.size() - 1] != '/')
    out += '/';
  root = out.size();

  pos = root;
  while (pos < path.size()) {
    size_t end = path.find('/', pos);
    if (end == std::string::npos)
      end = path.size();
    std::string part = path.substr(pos, end - pos);
    pos = end + 1;
    if (part.empty() || part == ".")
      continue;
    if (part == "..") {
      size_t slash = out.rfind('/');
      out.resize(slash < root ? root : slash);
      continue;
    }
    if (out.size() > root)
      out += '/';
    out += part;
  }

  return out;
}

std::string files::join(const std::string& dir, const std::string& name)
{
  if (dir == "/" && name.size() == 2 && name[1] == ':')
    return name + "/";
  if (!dir.empty() && dir[dir.size() - 1] == '/')
    return dir + name;
  return dir + "/" + name;
}

std::string files::parent(const std::string& path)
{
  // Also works for paths of the other side
  bool drive = path.size() >= 2 && path[1] == ':';
  size_t slash;

  if (drive && path.size() <= 3)
    return "/";
  slash = path.rfind('/');
  if (slash == std::string::npos || slash == 0)
    return "/";
  if (drive && slash == 2)
    return path.substr(0, 3);
  return path.substr(0, slash);
}

std::string files::baseName(const std::string& path)
{
  size_t slash = path.rfind('/');
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool files::validName(const std::string& name)
{
  return !name.empty() && name != "." && name != ".." &&
         name.find('/') == std::string::npos &&
         name.find('\0') == std::string::npos;
}

std::string files::safeName(const std::string& name, bool windows)
{
  std::string out(name), upper;

  if (!windows)
    return out;

  for (char& c : out) {
    if ((unsigned char)c < 32 || strchr("<>:\"/\\|?*", c))
      c = '_';
  }
  while (!out.empty() && (out[out.size() - 1] == ' ' ||
                          out[out.size() - 1] == '.'))
    out[out.size() - 1] = '_';

  for (char c : out.substr(0, out.find('.')))
    upper += c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c;
  if (upper == "CON" || upper == "PRN" || upper == "AUX" || upper == "NUL" ||
      (upper.size() == 4 && upper[3] >= '0' && upper[3] <= '9' &&
       (upper.compare(0, 3, "COM") == 0 || upper.compare(0, 3, "LPT") == 0)))
    out = "_" + out;
  return out;
}

static std::string temporaryName(const std::string& path)
{
  static std::atomic<unsigned> counter(0);
  std::random_device random;
  return files::join(files::parent(path),
                     core::format(".lionremote-%08x%04x.part",
                                  (unsigned)random(), counter++ & 0xffff));
}

#ifdef WIN32

static core::win32_error fileError(const std::string& path, DWORD err)
{
  return core::win32_error(path, err);
}

static std::wstring native(const std::string& path)
{
  std::string s(path);
  for (char& c : s) {
    if (c == '/')
      c = '\\';
  }
  // This prefix allows long paths
  if (s.compare(0, 2, "\\\\") == 0)
    s = "\\\\?\\UNC" + s.substr(1);
  else
    s = "\\\\?\\" + s;
  return core::utf8ToUTF16(s.c_str(), s.size());
}

static int64_t fromFileTime(const FILETIME& t)
{
  int64_t v = ((int64_t)t.dwHighDateTime << 32) | t.dwLowDateTime;
  return v / 10000000 - 11644473600LL;
}

static FILETIME toFileTime(int64_t t)
{
  FILETIME out;
  int64_t v = (t + 11644473600LL) * 10000000;
  out.dwHighDateTime = (DWORD)(v >> 32);
  out.dwLowDateTime = (DWORD)v;
  return out;
}

// Whether we are the service, which nobody should get the rights of
static bool isSystem()
{
  static const bool result = [] {
    BYTE buffer[256], sid[SECURITY_MAX_SID_SIZE];
    DWORD length = sizeof(buffer), sidLength = sizeof(sid);
    HANDLE token;
    bool same = false;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
      return true;
    if (GetTokenInformation(token, TokenUser, buffer, length, &length) &&
        CreateWellKnownSid(WinLocalSystemSid, nullptr, sid, &sidLength))
      same = EqualSid(((TOKEN_USER*)buffer)->User.Sid, sid);
    CloseHandle(token);
    return same;
  }();
  return result;
}

files::AsUser::AsUser()
  : token(nullptr)
{
  if (!isSystem())
    return;
  if (!WTSQueryUserToken(WTS_CURRENT_SESSION, &token)) {
    token = nullptr;
    throw std::runtime_error(_("Nobody is logged in"));
  }
  if (!ImpersonateLoggedOnUser(token)) {
    DWORD err = GetLastError();
    CloseHandle(token);
    throw core::win32_error("ImpersonateLoggedOnUser", err);
  }
}

files::AsUser::~AsUser()
{
  if (!token)
    return;
  // Going on with the wrong rights is not an option
  if (!RevertToSelf())
    ExitProcess(1);
  CloseHandle(token);
}

static std::string homeDirectory()
{
  HANDLE token = nullptr;
  wchar_t* path = nullptr;
  std::string home;

  OpenThreadToken(GetCurrentThread(), TOKEN_QUERY | TOKEN_IMPERSONATE, TRUE,
                  &token);
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, token, &path)))
    home = core::utf16ToUTF8(path);
  CoTaskMemFree(path);
  if (token)
    CloseHandle(token);
  if (home.empty())
    return "/";
  for (char& c : home) {
    if (c == '\\')
      c = '/';
  }
  return home;
}

static files::Entry makeEntry(const std::string& name, DWORD attributes,
                              DWORD tag, DWORD sizeHigh, DWORD sizeLow,
                              const FILETIME& time)
{
  files::Entry entry;
  entry.name = name;
  entry.type = attributes & FILE_ATTRIBUTE_DIRECTORY ?
               files::EntryDirectory : files::EntryFile;
  // Others are things like files in a cloud, which are as good as normal
  entry.link = (attributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
               IsReparseTagNameSurrogate(tag);
  entry.size = entry.type == files::EntryDirectory ? 0 :
               ((uint64_t)sizeHigh << 32) | sizeLow;
  entry.mtime = fromFileTime(time);
  entry.mode = 0;
  return entry;
}

std::vector<files::Entry> files::list(const std::string& path)
{
  std::vector<Entry> entries;
  WIN32_FIND_DATAW data;
  HANDLE find;
  DWORD err;

  if (path == "/") {
    DWORD drives = GetLogicalDrives();
    for (int i = 0; i < 26; i++) {
      if (drives & (1 << i))
        entries.push_back({ std::string(1, 'A' + i) + ":", EntryDirectory,
                            false, 0, 0, 0 });
    }
    return entries;
  }

  find = FindFirstFileW(native(join(path, "*")).c_str(), &data);
  if (find == INVALID_HANDLE_VALUE) {
    err = GetLastError();
    // The root of an empty drive
    if (err == ERROR_FILE_NOT_FOUND)
      return entries;
    throw fileError(path, err);
  }
  do {
    std::string name = core::utf16ToUTF8(data.cFileName);
    if (name == "." || name == "..")
      continue;
    entries.push_back(makeEntry(name, data.dwFileAttributes, data.dwReserved0,
                                data.nFileSizeHigh, data.nFileSizeLow,
                                data.ftLastWriteTime));
  } while (FindNextFileW(find, &data));
  err = GetLastError();
  FindClose(find);
  if (err != ERROR_NO_MORE_FILES)
    throw fileError(path, err);
  return entries;
}

bool files::stat(const std::string& path, Entry* entry)
{
  WIN32_FIND_DATAW data;
  WIN32_FILE_ATTRIBUTE_DATA attributes;
  std::wstring name = native(path);
  DWORD tag = 0;

  if (!GetFileAttributesExW(name.c_str(), GetFileExInfoStandard,
                            &attributes)) {
    DWORD err = GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
      return false;
    throw fileError(path, err);
  }
  if (attributes.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
    HANDLE find = FindFirstFileW(name.c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
      tag = data.dwReserved0;
      FindClose(find);
    }
  }
  if (entry)
    *entry = makeEntry(baseName(path), attributes.dwFileAttributes, tag,
                       attributes.nFileSizeHigh, attributes.nFileSizeLow,
                       attributes.ftLastWriteTime);
  return true;
}

void files::makeDirectory(const std::string& path)
{
  if (!CreateDirectoryW(native(path).c_str(), nullptr)) {
    DWORD err = GetLastError();
    Entry entry;
    if (err == ERROR_ALREADY_EXISTS && stat(path, &entry) &&
        entry.type == EntryDirectory)
      return;
    throw fileError(path, err);
  }
}

static void removeNode(const std::string& path, bool directory)
{
  std::wstring name = native(path);
  BOOL ok = directory ? RemoveDirectoryW(name.c_str()) :
                        DeleteFileW(name.c_str());
  if (!ok && GetLastError() == ERROR_ACCESS_DENIED) {
    // Read-only ones have to be changed first
    SetFileAttributesW(name.c_str(), FILE_ATTRIBUTE_NORMAL);
    ok = directory ? RemoveDirectoryW(name.c_str()) :
                     DeleteFileW(name.c_str());
  }
  if (!ok)
    throw fileError(path, GetLastError());
}

void files::rename(const std::string& from, const std::string& to)
{
  if (!MoveFileExW(native(from).c_str(), native(to).c_str(),
                   MOVEFILE_COPY_ALLOWED)) {
    DWORD err = GetLastError();
    if (err == ERROR_ALREADY_EXISTS || err == ERROR_FILE_EXISTS)
      throw ExistsError(core::format(_("%s already exists"), to.c_str()));
    throw fileError(from, err);
  }
}

files::InFile::InFile(const std::string& path)
{
  if (!stat(path, &entry))
    throw fileError(path, ERROR_FILE_NOT_FOUND);
  if (entry.type != EntryFile)
    throw std::runtime_error(core::format(_("%s isn't a file"),
                                          path.c_str()));
  handle = CreateFileW(native(path).c_str(), GENERIC_READ,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN,
                       nullptr);
  if (handle == INVALID_HANDLE_VALUE)
    throw fileError(path, GetLastError());
}

files::InFile::~InFile()
{
  CloseHandle(handle);
}

size_t files::InFile::read(uint8_t* data, size_t length)
{
  size_t total = 0;
  while (total < length) {
    DWORD got;
    if (!ReadFile(handle, data + total, length - total, &got, nullptr))
      throw fileError(entry.name, GetLastError());
    if (got == 0)
      break;
    total += got;
  }
  return total;
}

files::OutFile::OutFile(const std::string& path_, bool overwrite_,
                        uint32_t /*mode*/)
  : path(path_), temporary(temporaryName(path_)), overwrite(overwrite_)
{
  if (stat(path, nullptr) && !overwrite)
    throw ExistsError(core::format(_("%s already exists"), path.c_str()));
  handle = CreateFileW(native(temporary).c_str(), GENERIC_WRITE,
                       FILE_SHARE_READ, nullptr, CREATE_NEW,
                       FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE)
    throw fileError(path, GetLastError());
}

files::OutFile::~OutFile()
{
  if (handle != INVALID_HANDLE_VALUE)
    CloseHandle(handle);
  if (!temporary.empty())
    DeleteFileW(native(temporary).c_str());
}

void files::OutFile::write(const uint8_t* data, size_t length)
{
  while (length > 0) {
    DWORD done;
    if (!WriteFile(handle, data, length, &done, nullptr))
      throw fileError(path, GetLastError());
    data += done;
    length -= done;
  }
}

void files::OutFile::commit(int64_t mtime)
{
  FILETIME time = toFileTime(mtime);
  BOOL ok;

  SetFileTime(handle, nullptr, nullptr, &time);
  ok = CloseHandle(handle);
  handle = INVALID_HANDLE_VALUE;
  if (!ok)
    throw fileError(path, GetLastError());
  if (!MoveFileExW(native(temporary).c_str(), native(path).c_str(),
                   overwrite ? MOVEFILE_REPLACE_EXISTING : 0)) {
    DWORD err = GetLastError();
    if (err == ERROR_ALREADY_EXISTS || err == ERROR_FILE_EXISTS)
      throw ExistsError(core::format(_("%s already exists"), path.c_str()));
    throw fileError(path, err);
  }
  temporary.clear();
}

#else

static core::posix_error fileError(const std::string& path, int err)
{
  return core::posix_error(path, err);
}

files::AsUser::AsUser()
{
}

files::AsUser::~AsUser()
{
}

static std::string homeDirectory()
{
  const char* home = getenv("HOME");
  if (home && home[0] == '/')
    return home;
  struct passwd* pw = getpwuid(getuid());
  return pw && pw->pw_dir && pw->pw_dir[0] == '/' ? pw->pw_dir : "/";
}

static files::Entry makeEntry(const std::string& name, const struct stat& st,
                              bool link)
{
  files::Entry entry;
  entry.name = name;
  entry.type = S_ISDIR(st.st_mode) ? files::EntryDirectory :
               S_ISREG(st.st_mode) ? files::EntryFile : files::EntryOther;
  entry.link = link;
  entry.size = S_ISREG(st.st_mode) ? st.st_size : 0;
  entry.mtime = st.st_mtime;
  entry.mode = st.st_mode & 0777;
  return entry;
}

bool files::stat(const std::string& path, Entry* entry)
{
  struct stat st, target;
  bool link;

  if (lstat(path.c_str(), &st) != 0) {
    if (errno == ENOENT || errno == ENOTDIR)
      return false;
    throw fileError(path, errno);
  }
  link = S_ISLNK(st.st_mode);
  // Without a target it is "other"
  if (link && ::stat(path.c_str(), &target) == 0)
    st = target;
  if (entry)
    *entry = makeEntry(baseName(path), st, link);
  return true;
}

std::vector<files::Entry> files::list(const std::string& path)
{
  std::vector<Entry> entries;
  struct dirent* item;
  DIR* dir = opendir(path.c_str());

  if (!dir)
    throw fileError(path, errno);
  while ((item = readdir(dir)) != nullptr) {
    Entry entry;
    if (strcmp(item->d_name, ".") == 0 || strcmp(item->d_name, "..") == 0)
      continue;
    try {
      if (stat(join(path, item->d_name), &entry))
        entries.push_back(entry);
    } catch (std::exception&) {
      // There can be things that we aren't allowed to look at
      entries.push_back({ item->d_name, EntryOther, false, 0, 0, 0 });
    }
  }
  closedir(dir);
  return entries;
}

void files::makeDirectory(const std::string& path)
{
  if (mkdir(path.c_str(), 0777) != 0) {
    int err = errno;
    Entry entry;
    if (err == EEXIST && stat(path, &entry) && entry.type == EntryDirectory)
      return;
    throw fileError(path, err);
  }
}

static void removeNode(const std::string& path, bool directory)
{
  if ((directory ? rmdir(path.c_str()) : unlink(path.c_str())) != 0)
    throw fileError(path, errno);
}

void files::rename(const std::string& from, const std::string& to)
{
  Entry a, b;
  // Only the case can be different on macOS, and then it is the same file
  if (stat(to, &b)) {
    struct stat sa, sb;
    if (lstat(from.c_str(), &sa) != 0 || lstat(to.c_str(), &sb) != 0 ||
        sa.st_dev != sb.st_dev || sa.st_ino != sb.st_ino)
      throw ExistsError(core::format(_("%s already exists"), to.c_str()));
  }
  if (::rename(from.c_str(), to.c_str()) != 0)
    throw fileError(from, errno);
}

files::InFile::InFile(const std::string& path)
{
  struct stat st;

  // Opening a pipe would wait for the other end
  fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0)
    throw fileError(path, errno);
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
    close(fd);
    throw std::runtime_error(core::format(_("%s isn't a file"),
                                          path.c_str()));
  }
  entry = makeEntry(baseName(path), st, false);
}

files::InFile::~InFile()
{
  close(fd);
}

size_t files::InFile::read(uint8_t* data, size_t length)
{
  size_t total = 0;
  while (total < length) {
    ssize_t got = ::read(fd, data + total, length - total);
    if (got < 0 && errno == EINTR)
      continue;
    if (got < 0)
      throw fileError(entry.name, errno);
    if (got == 0)
      break;
    total += got;
  }
  return total;
}

files::OutFile::OutFile(const std::string& path_, bool overwrite_,
                        uint32_t mode)
  : path(path_), overwrite(overwrite_), fd(-1)
{
  Entry old;
  bool exists = stat(path, &old);

  if (exists) {
    if (!overwrite)
      throw ExistsError(core::format(_("%s already exists"), path.c_str()));
    if (old.type == EntryDirectory)
      throw std::runtime_error(core::format(_("%s is a directory"),
                                            path.c_str()));
    // Replace what it points to, not the link
    if (old.link) {
      char* real = realpath(path.c_str(), nullptr);
      if (real) {
        path = real;
        free(real);
      }
    }
  }

  temporary = temporaryName(path);
  fd = open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC,
            0666 | (mode & 0111));
  if (fd < 0) {
    int err = errno;
    temporary.clear();
    throw fileError(path, err);
  }
  if (exists && old.mode && fchmod(fd, old.mode) != 0) {
    // Some file systems don't have permissions
  }
}

files::OutFile::~OutFile()
{
  if (fd >= 0)
    close(fd);
  if (!temporary.empty())
    unlink(temporary.c_str());
}

void files::OutFile::write(const uint8_t* data, size_t length)
{
  while (length > 0) {
    ssize_t done = ::write(fd, data, length);
    if (done < 0 && errno == EINTR)
      continue;
    if (done < 0)
      throw fileError(path, errno);
    data += done;
    length -= done;
  }
}

void files::OutFile::commit(int64_t mtime)
{
  struct timeval times[2];
  int ret;

  times[0].tv_sec = times[1].tv_sec = mtime;
  times[0].tv_usec = times[1].tv_usec = 0;
  ret = close(fd);
  fd = -1;
  if (ret != 0)
    throw fileError(path, errno);
  // It is good enough with the wrong time
  if (utimes(temporary.c_str(), times) != 0) {
  }
  if (!overwrite && stat(path, nullptr))
    throw ExistsError(core::format(_("%s already exists"), path.c_str()));
  if (::rename(temporary.c_str(), path.c_str()) != 0)
    throw fileError(path, errno);
  temporary.clear();
}

#endif

void files::remove(const std::string& path)
{
  Entry entry;

  if (parent(path) == "/" && path.size() <= 3 && isWindows)
    throw std::runtime_error(_("A drive can't be deleted"));
  if (path == "/")
    throw std::runtime_error(_("The root can't be deleted"));
  if (!stat(path, &entry))
    return;
  if (entry.type == EntryDirectory && !entry.link) {
    for (const Entry& child : list(path))
      remove(join(path, child.name));
  }
  // Links to directories are directories on Windows
  removeNode(path, entry.type == EntryDirectory &&
                   (isWindows || !entry.link));
}
