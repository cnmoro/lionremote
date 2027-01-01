/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef __PASSWORDSTORE_H__
#define __PASSWORDSTORE_H__

#include <string>

// Keeps passwords between runs in the place the system has for that: the
// Credential Manager on Windows, the Keychain on macOS, and the keyring
// (libsecret) on other systems. Without a keyring they go to a file that only
// the user can read.

namespace PasswordStore {

  // The server is any name that stays the same, such as host:port. The user
  // is empty for servers that only ask for a password.

  bool load(const std::string& server, std::string* user,
            std::string* password);

  // Throws if it can't be stored
  void save(const std::string& server, const std::string& user,
            const std::string& password);

  void forget(const std::string& server);
  void forgetAll();

}

#endif
