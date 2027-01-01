/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef __RFB_FILETRANSFER_H__
#define __RFB_FILETRANSFER_H__

#include <stdint.h>
#include <sys/time.h>

#include <functional>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <rfb/FileSystem.h>

// File transfers between LionRemote programs, over the RFB connection.
//
// The client has pseudoEncodingLionFiles in its encodings. If the user may
// transfer files, the server then sends FileHello. That is the only thing
// that is sent without the client asking for it, so other programs never see
// any of this.
//
// Both directions use msgTypeLionFiles, a u32 length, and that many bytes:
// a u8 from FileMessage, a u32 with the id that the client chose for the
// operation, and what is said below. A string is a u16 length and UTF-8.
//
// Data doesn't get in the way of the session: each transfer only has a
// limited amount on the way, which shrinks when the delay grows, and nothing
// waits for a disk.

namespace rfb {

  enum FileMessage {
    // u8 version, u8 flags (1: Windows)
    FileHello = 1,
    // string path
    FileList = 2,
    // u8 1 if there are more, string path, u32 count, and for each:
    // u8 type, u8 link, u64 size, s64 mtime, u32 mode, string name
    FileEntries = 3,
    // string path
    FileMakeDirectory = 4,
    FileRemove = 5,
    // string from, string to
    FileRename = 6,
    // u8 from FileStatus, string error. The end of every operation but list.
    FileResult = 7,
    // string path
    FileGet = 8,
    // string path, u8 overwrite, u64 size, s64 mtime, u32 mode
    FilePut = 9,
    // u64 size, s64 mtime, u32 mode. The answer to get and put.
    FileStart = 10,
    // The content, from both sides
    FileData = 11,
    // u64 how much was written
    FileAck = 12,
    // u64 how much there was. The server answers it with a result.
    FileEnd = 13,
    FileCancel = 14
  };

  enum FileStatus { FileOk = 0, FileFailed = 1, FileExists = 2 };

  static const size_t fileMessageMax = 256 * 1024;

  typedef std::function<void(const uint8_t* data, size_t length)> FileOutput;

  // Does things in a thread, and gives the results to the thread of the owner

  class FileWorker {
  public:
    typedef std::function<void(FileStatus status,
                               const std::string& error)> Done;

    FileWorker();
    ~FileWorker();

    // Things are done in order. Neither may use something that could be gone
    // by then, but done is never called after the destructor.
    void run(std::function<void()> work, Done done);

    // Calls what is done. Has to be called regularly while busy() is true.
    void poll();
    bool busy();

    // Called when it gets busy
    std::function<void()> started;

  private:
    struct State;
    std::shared_ptr<State> state;
    size_t pending;
  };

  // The two ends of a transfer. They are the same on the client and server.

  class FileSender : public std::enable_shared_from_this<FileSender> {
  public:
    FileSender(uint32_t id, std::shared_ptr<files::InFile> file,
               FileWorker* worker, FileOutput output,
               std::function<void(const std::string& error)> failed);

    void start() { pump(); }
    void acked(uint64_t total);
    uint64_t done() const { return ackedBytes; }

    // Whether something more urgent needs the network
    std::function<bool()> crowded;

  private:
    void pump();
    void chunkRead(const std::vector<uint8_t>& data, size_t asked);
    size_t chunkSize() const;

    uint32_t id;
    std::shared_ptr<files::InFile> file;
    FileWorker* worker;
    FileOutput output;
    std::function<void(const std::string&)> failed;

    uint64_t asked, sent, ackedBytes;
    size_t window;
    int reads;
    bool ended;
    bool growFast;

    struct Sent { uint64_t end; struct timeval time; };
    std::list<Sent> onTheWay;
    unsigned minDelay, lastMinDelay;
    struct timeval minDelayTime, lastShrink;
  };

  class FileReceiver : public std::enable_shared_from_this<FileReceiver> {
  public:
    FileReceiver(uint32_t id, const std::string& path, bool overwrite,
                 const files::Entry& entry, FileWorker* worker,
                 FileOutput output, FileWorker::Done finished);
    ~FileReceiver();

    // Opens the file, and calls ready when that worked
    void start(std::function<void()> ready);
    void data(const uint8_t* data, size_t length);
    void end(uint64_t total);
    uint64_t done() const { return written; }

  private:
    void check(FileStatus status, const std::string& error);

    uint32_t id;
    std::string path;
    bool overwrite;
    files::Entry entry;
    std::shared_ptr<std::unique_ptr<files::OutFile>> file;
    FileWorker* worker;
    FileOutput output;
    FileWorker::Done finished;

    uint64_t received, written;
    bool finishedCalled;
  };

  // The server for one connection

  class FileServer {
  public:
    FileServer(FileOutput output);
    ~FileServer();

    void hello();
    void message(const uint8_t* data, size_t length);

    void poll() { worker.poll(); }
    bool busy() { return worker.busy(); }

    // For each FileSender
    std::function<bool()> crowded;

  private:
    void result(uint32_t id, FileStatus status, const std::string& error);

    FileOutput output;
    FileWorker worker;
    std::map<uint32_t, std::shared_ptr<FileSender>> senders;
    std::map<uint32_t, std::shared_ptr<FileReceiver>> receivers;
  };

  // The client, with the queue of transfers

  class FileClient {
  public:
    struct Job {
      enum State { Queued, Running, Asking, Done, Skipped, Failed, Cancelled };
      uint32_t id;
      bool upload, directory, overwrite;
      std::string from, to;
      uint64_t size, done;
      State state;
      std::string error;
    };
    typedef std::shared_ptr<Job> JobPtr;

    typedef std::function<void(const std::string& error,
                               const std::string& path,
                               const std::vector<files::Entry>& entries)>
      Listed;
    typedef std::function<void(const std::string& error)> Finished;

    FileClient(FileOutput output);
    ~FileClient();

    void message(const uint8_t* data, size_t length);
    void poll();
    bool busy();

    // Whether the server allows it
    bool available() const { return ready; }
    bool serverIsWindows() const { return windows; }

    // These are for both sides
    void list(bool remote, const std::string& path, Listed done);
    void makeDirectory(bool remote, const std::string& path, Finished done);
    void remove(bool remote, const std::string& path, Finished done);
    void rename(bool remote, const std::string& from, const std::string& to,
                Finished done);

    // The target is the directory it goes to
    void transfer(bool upload, const std::string& from,
                  const std::string& directory, const files::Entry& entry);
    void cancel(const JobPtr& job);
    void clearFinished();
    const std::vector<JobPtr>& jobs() const { return queue; }
    // The answer for a job in the state Asking
    void answer(const JobPtr& job, bool overwrite, bool always);

    // poll() has to be called from now on, until busy() is false
    void setStarted(std::function<void()> f) { worker.started = f; }
    // A transfer that ended has changed this directory
    std::function<void(bool remote, const std::string& path)> changed;
    // The server has said that it allows transfers
    std::function<void()> allowed;

  private:
    void request(uint32_t id, FileMessage type,
                 std::initializer_list<std::string> strings, Finished done);
    void startJobs();
    void startJob(const JobPtr& job);
    void startUpload(const JobPtr& job);
    void startDownload(const JobPtr& job);
    void startDirectory(const JobPtr& job);
    void finish(JobPtr job, FileStatus status,
                const std::string& error);

    FileOutput output;
    FileWorker worker;
    bool ready, windows;
    uint32_t nextId;

    struct Listing { Listed done; std::vector<files::Entry> entries; };
    std::map<uint32_t, Listing> listings;
    std::map<uint32_t, Finished> requests;

    std::vector<JobPtr> queue;
    size_t queuePos;
    std::map<uint32_t, JobPtr> running;
    std::map<uint32_t, std::shared_ptr<files::InFile>> sources;
    std::map<uint32_t, std::shared_ptr<FileSender>> senders;
    std::map<uint32_t, std::shared_ptr<FileReceiver>> receivers;
    bool overwriteAll, skipAll;
  };

}

#endif
