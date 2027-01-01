/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// This uses the real store of the system, with a name that no server has

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdlib.h>

#include <string>

#include <gtest/gtest.h>

#include "PasswordStore.h"

static std::string testServer()
{
  static std::string name;
  if (name.empty()) {
    srand(time(nullptr));
    name = "lionremote-test-" + std::to_string(rand()) + ".invalid:5900";
  }
  return name;
}

class Store : public ::testing::Test {
protected:
  void TearDown() override { PasswordStore::forget(testServer()); }
  std::string user, password;
};

TEST_F(Store, savesAndForgets)
{
  EXPECT_FALSE(PasswordStore::load(testServer(), &user, &password));

  PasswordStore::save(testServer(), "", "secret");
  ASSERT_TRUE(PasswordStore::load(testServer(), &user, &password));
  EXPECT_EQ(user, "");
  EXPECT_EQ(password, "secret");
  EXPECT_FALSE(PasswordStore::load(testServer() + "1", &user, &password));

  PasswordStore::forget(testServer());
  EXPECT_FALSE(PasswordStore::load(testServer(), &user, &password));
}

TEST_F(Store, replaces)
{
  PasswordStore::save(testServer(), "", "first");
  PasswordStore::save(testServer(), "lion", "p\xc3\xa3o \"'=\\ ");
  ASSERT_TRUE(PasswordStore::load(testServer(), &user, &password));
  EXPECT_EQ(user, "lion");
  EXPECT_EQ(password, "p\xc3\xa3o \"'=\\ ");
}
