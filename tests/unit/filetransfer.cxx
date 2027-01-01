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

#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <deque>
#include <fstream>
#include <sstream>

#include <gtest/gtest.h>

#include <rfb/FileTransfer.h>

using namespace rfb;

typedef FileClient::Job Job;

static std::string read(const std::string& path)
{
  std::ifstream file(path, std::ios::binary);
  std::stringstream content;
  content << file.rdbuf();
  return content.str();
}

static void write(const std::string& path, const std::string& content)
{
  std::ofstream(path, std::ios::binary) << content;
}

// A client and a server with a perfect network in between

class FileTransfer : public testing::Test {
protected:
  typedef std::deque<std::vector<uint8_t>> Queue;

  FileTransfer()
    : client([this](const uint8_t* d, size_t n) {
        toServer.emplace_back(d, d + n);
      }),
      server([this](const uint8_t* d, size_t n) {
        toClient.emplace_back(d, d + n);
      })
  {
    const char* temporary = getenv("TEMP");
    root = files::join(files::absolute(temporary ? temporary : "/tmp"),
                       "filetransfer" + std::to_string(getpid()) + "-" +
                       std::to_string(rand()));
    files::makeDirectory(root);
    here = root + "/here";
    there = root + "/there";
    files::makeDirectory(here);
    files::makeDirectory(there);
    server.hello();
  }

  ~FileTransfer()
  {
    files::remove(root);
  }

  bool step()
  {
    client.poll();
    server.poll();
    if (!toServer.empty()) {
      std::vector<uint8_t> message = toServer.front();
      toServer.pop_front();
      server.message(message.data(), message.size());
      return true;
    }
    if (!toClient.empty()) {
      std::vector<uint8_t> message = toClient.front();
      toClient.pop_front();
      client.message(message.data(), message.size());
      return true;
    }
    if (client.busy() || server.busy()) {
      usleep(100);
      return true;
    }
    return false;
  }

  void finish()
  {
    while (step())
      ;
  }

  void transfer(bool upload, const std::string& name)
  {
    files::Entry entry;
    std::string from = (upload ? here : there) + "/" + name;
    ASSERT_TRUE(files::stat(from, &entry));
    client.transfer(upload, from, upload ? there : here, entry);
  }

  Job::State last() { return client.jobs().back()->state; }

  // There should never be parts of a file left
  void expectNames(const std::string& dir, size_t count)
  {
    EXPECT_EQ(files::list(dir).size(), count);
  }

  std::string root, here, there;
  Queue toServer, toClient;
  FileClient client;
  FileServer server;
};

TEST_F(FileTransfer, bothWays)
{
  std::string big;
  for (int i = 0; i < 3000000; i++)
    big += (char)(rand() >> 7);

  finish();
  EXPECT_TRUE(client.available());

  write(here + "/up", big);
  write(there + "/down", big + "x");
  write(here + "/empty", "");
#ifndef WIN32
  chmod((here + "/up").c_str(), 0755);
#endif
  transfer(true, "up");
  transfer(false, "down");
  transfer(true, "empty");
  finish();

  for (const FileClient::JobPtr& job : client.jobs())
    EXPECT_EQ(job->state, Job::Done) << job->error;
  EXPECT_TRUE(read(there + "/up") == big);
  EXPECT_TRUE(read(here + "/down") == big + "x");
  EXPECT_TRUE(files::stat(there + "/empty", nullptr));

  files::Entry a, b;
  files::stat(here + "/up", &a);
  files::stat(there + "/up", &b);
  EXPECT_EQ(a.mtime, b.mtime);
#ifndef WIN32
  EXPECT_TRUE(b.mode & 0100);
#endif
  expectNames(here, 3);
  expectNames(there, 3);
}

TEST_F(FileTransfer, directories)
{
  for (int i = 0; i < 5; i++) {
    std::string dir = there + "/tree/" + std::to_string(i);
    files::makeDirectory(there + "/tree");
    files::makeDirectory(dir);
    for (int j = 0; j < 50; j++)
      write(dir + "/" + std::to_string(j), std::to_string(i * j));
  }
  files::makeDirectory(there + "/tree/empty");
#ifndef WIN32
  ASSERT_EQ(symlink("..", (there + "/tree/loop").c_str()), 0);
#endif

  transfer(false, "tree");
  finish();

  EXPECT_EQ(read(here + "/tree/4/49"), "196");
  expectNames(here + "/tree", 6);
  for (int i = 0; i < 5; i++)
    expectNames(here + "/tree/" + std::to_string(i), 50);

  client.clearFinished();
  EXPECT_TRUE(client.jobs().empty());

  transfer(true, "tree");
  finish();
  size_t asking = 0;
  for (const FileClient::JobPtr& job : client.jobs())
    asking += job->state == Job::Asking;
  // The first of these has to be answered for the others
  EXPECT_GT(asking, 0u);
  for (const FileClient::JobPtr& job : client.jobs()) {
    if (job->state == Job::Asking) {
      client.answer(job, false, true);
      break;
    }
  }
  finish();
  for (const FileClient::JobPtr& job : client.jobs())
    EXPECT_EQ(job->state, job->directory ? Job::Done : Job::Skipped);

  // The link, not what it points to
  client.remove(true, there + "/tree", [](const std::string& error) {
    EXPECT_EQ(error, "");
  });
  finish();
  expectNames(there, 0);
}

TEST_F(FileTransfer, existing)
{
  write(here + "/file", "new");
  write(there + "/file", "old");

  transfer(true, "file");
  finish();
  ASSERT_EQ(last(), Job::Asking);
  client.answer(client.jobs().back(), false, false);
  finish();
  EXPECT_EQ(last(), Job::Skipped);
  EXPECT_EQ(read(there + "/file"), "old");

  transfer(false, "file");
  finish();
  ASSERT_EQ(last(), Job::Asking);
  client.cancel(client.jobs().back());
  EXPECT_EQ(read(here + "/file"), "new");

  transfer(true, "file");
  finish();
  client.answer(client.jobs().back(), true, false);
  finish();
  EXPECT_EQ(last(), Job::Done);
  EXPECT_EQ(read(there + "/file"), "new");
  expectNames(there, 1);
}

TEST_F(FileTransfer, cancel)
{
  write(here + "/file", std::string(20000000, 'x'));
  transfer(true, "file");
  while (client.jobs().back()->done == 0)
    step();
  expectNames(there, 1);
  client.cancel(client.jobs().back());
  finish();
  expectNames(there, 0);

  // Also when the connection is gone
  write(there + "/big", std::string(20000000, 'x'));
  {
    Queue out, in;
    FileServer server2([&](const uint8_t* d, size_t n) {
      in.emplace_back(d, d + n);
    });
    FileClient client2([&](const uint8_t* d, size_t n) {
      out.emplace_back(d, d + n);
    });
    files::Entry entry;
    files::stat(there + "/big", &entry);
    client2.transfer(false, there + "/big", here, entry);
    while (client2.jobs().back()->done == 0) {
      client2.poll();
      server2.poll();
      if (!out.empty()) {
        server2.message(out.front().data(), out.front().size());
        out.pop_front();
      }
      if (!in.empty()) {
        client2.message(in.front().data(), in.front().size());
        in.pop_front();
      }
    }
    expectNames(here, 2);
  }
  expectNames(here, 1);
}

TEST_F(FileTransfer, errors)
{
  std::string error;
  auto done = [&](const std::string& e) { error = e; };

  write(there + "/file", "x");
  client.makeDirectory(true, there + "/file", done);
  finish();
  EXPECT_NE(error, "");
  client.rename(true, there + "/file", there + "/other", done);
  finish();
  EXPECT_EQ(error, "");
  client.rename(true, there + "/file", there + "/other", done);
  finish();
  EXPECT_NE(error, "");
  client.list(true, there + "/nothing",
              [&](const std::string& e, const std::string&,
                  const std::vector<files::Entry>&) { error = e; });
  error = "";
  finish();
  EXPECT_NE(error, "");

  files::Entry entry = { "nothing", files::EntryFile, false, 5, 0, 0 };
  client.transfer(false, there + "/nothing", here, entry);
  finish();
  EXPECT_EQ(last(), Job::Failed);
  client.transfer(true, here + "/nothing", there, entry);
  finish();
  EXPECT_EQ(last(), Job::Failed);
  entry.name = "other";
  client.transfer(false, there + "/other", root + "/missing", entry);
  finish();
  EXPECT_EQ(last(), Job::Failed);
  client.transfer(true, there + "/other", root + "/missing", entry);
  finish();
  EXPECT_EQ(last(), Job::Failed);
}

TEST_F(FileTransfer, hostileServer)
{
  std::vector<files::Entry> got;
  client.list(true, "", [&](const std::string&, const std::string&,
                            const std::vector<files::Entry>& e) { got = e; });
  ASSERT_EQ(toServer.size(), 1u);
  // The names are "../x", "..", "" and "a"
  std::vector<uint8_t> message = { FileEntries };
  message.insert(message.end(), toServer[0].begin() + 1,
                 toServer[0].begin() + 5);
  message.insert(message.end(), { 0, 0, 1, '/', 0, 0, 0, 4 });
  for (std::string name : { "../x", "..", "", "a" }) {
    message.insert(message.end(), 22, 0);
    message.push_back(0);
    message.push_back(name.size());
    message.insert(message.end(), name.begin(), name.end());
  }
  client.message(message.data(), message.size());
  ASSERT_EQ(got.size(), 1u);
  EXPECT_EQ(got[0].name, "a");

  for (size_t size = 0; size < message.size(); size++) {
    client.list(true, "", [&](const std::string&, const std::string&,
                              const std::vector<files::Entry>&) {});
    std::vector<uint8_t> part(message.begin(), message.begin() + size);
    if (size > 4)
      part[4]++;
    try {
      client.message(part.data(), part.size());
    } catch (std::exception&) {
    }
  }
}

TEST(FilePaths, lexical)
{
#ifdef WIN32
  EXPECT_EQ(files::absolute("C:\\a\\.\\b\\..\\c\\"), "C:/a/c");
  EXPECT_EQ(files::absolute("C:/../.."), "C:/");
  EXPECT_EQ(files::absolute("C:"), "C:/");
  EXPECT_EQ(files::absolute("/C:/a"), "C:/a");
  EXPECT_EQ(files::absolute("//server/share/a/../.."), "//server/share/");
  EXPECT_THROW(files::absolute("a"), std::runtime_error);
  EXPECT_FALSE(files::list("/").empty());
#else
  EXPECT_EQ(files::absolute("/a/./b//../c/"), "/a/c");
  EXPECT_EQ(files::absolute("/../.."), "/");
#endif
  EXPECT_FALSE(files::list(files::absolute("")).empty());
  EXPECT_EQ(files::parent("/a/b"), "/a");
  EXPECT_EQ(files::parent("/a"), "/");
  EXPECT_EQ(files::parent("C:/a"), "C:/");
  EXPECT_EQ(files::parent("C:/"), "/");
  EXPECT_EQ(files::join("/", "C:"), "C:/");
  EXPECT_EQ(files::join("C:/", "a"), "C:/a");
  EXPECT_EQ(files::join("/", "a"), "/a");
  EXPECT_EQ(files::safeName("a:b?.txt. ", true), "a_b_.txt._");
  EXPECT_EQ(files::safeName("con.txt", true), "_con.txt");
  EXPECT_EQ(files::safeName("a:b", false), "a:b");
}
