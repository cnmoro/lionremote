/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef __RFB_FILESYSTEM_H__
#define __RFB_FILESYSTEM_H__

#include <stdint.h>
#include <stdio.h>

#include <stdexcept>
#include <string>
#include <vector>

#ifdef WIN32
#include <winsock2.h>
#include <windows.h>
#endif

// What file transfers need from the file system. Paths are in UTF-8 and use
// "/" on all systems. On Windows, "/" is the list of drives, and a path looks
// like "C:/Users". All of these throw on errors.

namespace rfb {

  namespace files {

    enum EntryType { EntryFile = 0, EntryDirectory = 1, EntryOther = 2 };

    struct Entry {
      std::string name;
      uint8_t type;
      // A link, with the type of what it points to
      bool link;
      uint64_t size;
      int64_t mtime;
      // Unix permissions, or 0
      uint32_t mode;
    };

    extern const bool isWindows;

    // Makes a path absolute, without "." and "..". It is the home directory
    // for an empty path.
    std::string absolute(const std::string& path);

    std::string join(const std::string& dir, const std::string& name);
    std::string parent(const std::string& path);
    std::string baseName(const std::string& path);

    // A name from the other side can't be trusted to stay in the directory
    bool validName(const std::string& name);
    // Replaces what a system doesn't allow in names
    std::string safeName(const std::string& name, bool windows);

    std::vector<Entry> list(const std::string& path);
    // Returns false if it doesn't exist
    bool stat(const std::string& path, Entry* entry);
    // It is fine if it is already there
    void makeDirectory(const std::string& path);
    // Includes everything in a directory, but doesn't follow links
    void remove(const std::string& path);
    void rename(const std::string& from, const std::string& to);

    // The Windows service has more rights than the user at the screen. While
    // one of these exists the thread has the rights of that user. Does nothing
    // on other systems.
    class AsUser {
    public:
      AsUser();
      ~AsUser();
    private:
      AsUser(const AsUser&);
#ifdef WIN32
      HANDLE token;
#endif
    };

    class InFile {
    public:
      InFile(const std::string& path);
      ~InFile();
      // Less than asked for only at the end of the file
      size_t read(uint8_t* data, size_t length);
      Entry entry;
    private:
      InFile(const InFile&);
#ifdef WIN32
      HANDLE handle;
#else
      int fd;
#endif
    };

    // Writes to a temporary file, which gets the real name in commit(). It is
    // deleted if that never happens.
    class OutFile {
    public:
      OutFile(const std::string& path, bool overwrite, uint32_t mode);
      ~OutFile();
      void write(const uint8_t* data, size_t length);
      void commit(int64_t mtime);
    private:
      OutFile(const OutFile&);
      std::string path, temporary;
      bool overwrite;
#ifdef WIN32
      HANDLE handle;
#else
      int fd;
#endif
    };

    // Thrown if something is in the way
    struct ExistsError : public std::runtime_error {
      ExistsError(const std::string& what) : std::runtime_error(what) {}
    };

  }

}

#endif
