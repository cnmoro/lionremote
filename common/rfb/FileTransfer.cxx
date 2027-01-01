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

#include <string.h>

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

#include <core/LogWriter.h>
#include <core/i18n.h>
#include <core/string.h>
#include <core/time.h>

#include <rfb/Exception.h>
#include <rfb/FileTransfer.h>

using namespace rfb;

static core::LogWriter vlog("FileTransfer");

static const uint8_t version = 1;
static const uint8_t flagWindows = 1;

// How many files at a time, which is what makes many small ones fast
static const size_t jobsMax = 4;
// What a server accepts from a client
static const size_t transfersMax = 32;

static const size_t windowMin = 16 * 1024;
static const size_t windowMax = 4 * 1024 * 1024;
static const size_t chunkMin = 4 * 1024;
static const size_t chunkMax = 64 * 1024;
static const int readsMax = 32;
// How much longer things may take because of us, in ms
static const unsigned delayMax = 10;

// Messages

namespace {

  class Output {
  public:
    Output(FileMessage type, uint32_t id)
    {
      u8(type);
      u32(id);
    }

    Output& u8(uint8_t v) { buffer.push_back(v); return *this; }
    Output& u16(uint16_t v) { return u8(v >> 8).u8(v); }
    Output& u32(uint32_t v) { return u16(v >> 16).u16(v); }
    Output& u64(uint64_t v) { return u32(v >> 32).u32(v); }
    Output& string(const std::string& s)
    {
      if (s.size() > 65535)
        throw std::runtime_error(_("The name is too long"));
      u16(s.size());
      return bytes((const uint8_t*)s.data(), s.size());
    }
    Output& bytes(const uint8_t* data, size_t length)
    {
      buffer.insert(buffer.end(), data, data + length);
      return *this;
    }

    void send(const FileOutput& output)
    {
      output(buffer.data(), buffer.size());
    }

    std::vector<uint8_t> buffer;
  };

  class Input {
  public:
    Input(const uint8_t* data, size_t length)
      : ptr(data), left(length) {}

    const uint8_t* bytes(size_t length)
    {
      const uint8_t* p = ptr;
      if (length > left)
        throw protocol_error(_("Invalid file transfer message"));
      ptr += length;
      left -= length;
      return p;
    }
    uint8_t u8() { return bytes(1)[0]; }
    uint16_t u16() { uint16_t v = u8() << 8; return v | u8(); }
    uint32_t u32() { uint32_t v = (uint32_t)u16() << 16; return v | u16(); }
    uint64_t u64() { uint64_t v = (uint64_t)u32() << 32; return v | u32(); }
    std::string string()
    {
      size_t length = u16();
      return std::string((const char*)bytes(length), length);
    }

    const uint8_t* ptr;
    size_t left;
  };

}

// FileWorker

struct FileWorker::State {
  struct Task {
    std::function<void()> work;
    Done done;
    FileStatus status;
    std::string error;
  };

  std::mutex mutex;
  std::condition_variable wake;
  std::deque<Task> waiting, finished;
  bool quit, ended;

  State() : quit(false), ended(false) {}

  static void run(std::shared_ptr<State> state)
  {
    std::unique_lock<std::mutex> lock(state->mutex);

    while (true) {
      state->wake.wait(lock, [&] {
        return state->quit || !state->waiting.empty();
      });
      if (state->quit)
        break;

      Task task = std::move(state->waiting.front());
      state->waiting.pop_front();
      lock.unlock();

      try {
        files::AsUser user;
        task.work();
        // This can be the last thing that has a file, so do it here
        task.work = nullptr;
      } catch (files::ExistsError& e) {
        task.status = FileExists;
        task.error = e.what();
      } catch (std::exception& e) {
        task.status = FileFailed;
        task.error = e.what();
      }
      task.work = nullptr;

      lock.lock();
      if (!state->quit)
        state->finished.push_back(std::move(task));
    }

    // Files that weren't finished are deleted here
    std::deque<Task> dropped;
    dropped.swap(state->waiting);
    lock.unlock();
    try {
      files::AsUser user;
      dropped.clear();
    } catch (std::exception&) {
      dropped.clear();
    }
    lock.lock();
    state->ended = true;
    state->wake.notify_all();
  }
};

FileWorker::FileWorker()
  : pending(0)
{
}

FileWorker::~FileWorker()
{
  if (!state)
    return;

  std::deque<State::Task> dropped;
  std::unique_lock<std::mutex> lock(state->mutex);
  state->quit = true;
  dropped.swap(state->finished);
  state->wake.notify_all();
  // A disk can take forever, and then the thread ends on its own later
  state->wake.wait_for(lock, std::chrono::milliseconds(200),
                       [&] { return state->ended; });
}

void FileWorker::run(std::function<void()> work, Done done)
{
  // Most connections never need the thread
  if (!state) {
    state = std::make_shared<State>();
    std::thread(State::run, state).detach();
  }

  {
    std::lock_guard<std::mutex> lock(state->mutex);
    state->waiting.push_back({ work, done, FileOk, "" });
    state->wake.notify_all();
  }
  if (pending++ == 0 && started)
    started();
}

bool FileWorker::busy()
{
  return pending > 0;
}

void FileWorker::poll()
{
  std::deque<State::Task> finished;

  if (!state)
    return;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    finished.swap(state->finished);
  }
  for (State::Task& task : finished) {
    pending--;
    if (task.done)
      task.done(task.status, task.error);
  }
}

// FileSender

FileSender::FileSender(uint32_t id_, std::shared_ptr<files::InFile> file_,
                       FileWorker* worker_, FileOutput output_,
                       std::function<void(const std::string&)> failed_)
  : id(id_), file(file_), worker(worker_), output(output_), failed(failed_),
    asked(0), sent(0), ackedBytes(0), window(windowMin), reads(0),
    ended(false), growFast(true), minDelay(-1), lastMinDelay(-1)
{
  gettimeofday(&minDelayTime, nullptr);
  lastShrink = minDelayTime;
}

size_t FileSender::chunkSize() const
{
  // Small ones on slow networks, as nothing else can be sent during one
  size_t size = window / 8;
  return size < chunkMin ? chunkMin : size > chunkMax ? chunkMax : size;
}

void FileSender::pump()
{
  std::weak_ptr<FileSender> self = shared_from_this();

  while (!ended && reads < readsMax && asked - ackedBytes < window) {
    std::shared_ptr<files::InFile> source = file;
    std::shared_ptr<std::vector<uint8_t>> data =
      std::make_shared<std::vector<uint8_t>>();
    size_t size = chunkSize();

    asked += size;
    reads++;
    worker->run([source, data, size] {
      data->resize(size);
      data->resize(source->read(data->data(), size));
    }, [self, data, size](FileStatus status, const std::string& error) {
      std::shared_ptr<FileSender> sender = self.lock();
      if (!sender || sender->ended)
        return;
      sender->reads--;
      if (status != FileOk) {
        sender->ended = true;
        sender->failed(error);
        return;
      }
      sender->chunkRead(*data, size);
    });
  }
}

void FileSender::chunkRead(const std::vector<uint8_t>& data, size_t size)
{
  if (!data.empty()) {
    Sent item;
    Output(FileData, id).bytes(data.data(), data.size()).send(output);
    sent += data.size();
    item.end = sent;
    gettimeofday(&item.time, nullptr);
    onTheWay.push_back(item);
  }
  if (data.size() < size) {
    ended = true;
    Output(FileEnd, id).u64(sent).send(output);
    return;
  }
  pump();
}

void FileSender::acked(uint64_t total)
{
  struct timeval now;
  unsigned delay = -1;
  uint64_t bytes;

  if (total > sent || total < ackedBytes)
    throw protocol_error(_("Invalid file transfer message"));

  bytes = total - ackedBytes;
  ackedBytes = total;
  while (!onTheWay.empty() && onTheWay.front().end <= total) {
    delay = core::msSince(&onTheWay.front().time);
    onTheWay.pop_front();
  }

  if (delay != (unsigned)-1) {
    // The network can change, so the best delay is a recent one
    gettimeofday(&now, nullptr);
    if (core::msBetween(&minDelayTime, &now) > 10000) {
      lastMinDelay = minDelay;
      minDelay = -1;
      minDelayTime = now;
    }
    if (delay < minDelay)
      minDelay = delay;

    unsigned best = minDelay < lastMinDelay ? minDelay : lastMinDelay;
    if (delay <= best + delayMax && !(crowded && crowded())) {
      // Twice as much after each round trip, until that was too much
      window += growFast ? bytes : bytes * chunkMax / 2 / window + 1;
      if (window > windowMax)
        window = windowMax;
    } else if (core::msBetween(&lastShrink, &now) > delay) {
      // Once per round trip, as it takes that long to see the effect
      growFast = false;
      window = window * 3 / 4;
      if (window < windowMin)
        window = windowMin;
      lastShrink = now;
    }
  }

  pump();
}

// FileReceiver

FileReceiver::FileReceiver(uint32_t id_, const std::string& path_,
                           bool overwrite_, const files::Entry& entry_,
                           FileWorker* worker_, FileOutput output_,
                           FileWorker::Done finished_)
  : id(id_), path(path_), overwrite(overwrite_), entry(entry_),
    file(std::make_shared<std::unique_ptr<files::OutFile>>()),
    worker(worker_), output(output_), finished(finished_),
    received(0), written(0), finishedCalled(false)
{
}

FileReceiver::~FileReceiver()
{
  // Deletes what there is of the file
  std::shared_ptr<std::unique_ptr<files::OutFile>> target = file;
  worker->run([target] { target->reset(); }, nullptr);
}

void FileReceiver::check(FileStatus status, const std::string& error)
{
  if (status != FileOk && !finishedCalled) {
    finishedCalled = true;
    finished(status, error);
  }
}

void FileReceiver::start(std::function<void()> ready)
{
  std::weak_ptr<FileReceiver> self = shared_from_this();
  std::shared_ptr<std::unique_ptr<files::OutFile>> target = file;
  std::string name = path;
  bool over = overwrite;
  uint32_t mode = entry.mode;

  worker->run([target, name, over, mode] {
    target->reset(new files::OutFile(name, over, mode));
  }, [self, ready](FileStatus status, const std::string& error) {
    std::shared_ptr<FileReceiver> receiver = self.lock();
    if (!receiver)
      return;
    receiver->check(status, error);
    if (status == FileOk && ready)
      ready();
  });
}

void FileReceiver::data(const uint8_t* bytes, size_t length)
{
  std::weak_ptr<FileReceiver> self = shared_from_this();
  std::shared_ptr<std::unique_ptr<files::OutFile>> target = file;
  std::shared_ptr<std::vector<uint8_t>> data =
    std::make_shared<std::vector<uint8_t>>(bytes, bytes + length);

  if (finishedCalled)
    return;

  received += length;
  // The other side knows how much it may send
  if (received - written > windowMax * 4)
    throw protocol_error(_("Invalid file transfer message"));

  worker->run([target, data] {
    if (*target) {
      try {
        (*target)->write(data->data(), data->size());
      } catch (std::exception&) {
        target->reset();
        throw;
      }
    }
  }, [self, length](FileStatus status, const std::string& error) {
    std::shared_ptr<FileReceiver> receiver = self.lock();
    if (!receiver)
      return;
    receiver->check(status, error);
    if (receiver->finishedCalled)
      return;
    receiver->written += length;
    Output(FileAck, receiver->id).u64(receiver->written)
      .send(receiver->output);
  });
}

void FileReceiver::end(uint64_t total)
{
  std::weak_ptr<FileReceiver> self = shared_from_this();
  std::shared_ptr<std::unique_ptr<files::OutFile>> target = file;
  int64_t mtime = entry.mtime;

  if (finishedCalled)
    return;
  if (total != received)
    throw protocol_error(_("Invalid file transfer message"));

  worker->run([target, mtime] {
    std::unique_ptr<files::OutFile> out(std::move(*target));
    if (out)
      out->commit(mtime);
  }, [self](FileStatus status, const std::string& error) {
    std::shared_ptr<FileReceiver> receiver = self.lock();
    if (!receiver || receiver->finishedCalled)
      return;
    receiver->finishedCalled = true;
    receiver->finished(status, error);
  });
}

// FileServer

FileServer::FileServer(FileOutput output_)
  : output(output_)
{
}

FileServer::~FileServer()
{
}

void FileServer::hello()
{
  Output(FileHello, 0).u8(version).u8(files::isWindows ? flagWindows : 0)
    .send(output);
}

void FileServer::result(uint32_t id, FileStatus status,
                        const std::string& error)
{
  Output(FileResult, id).u8(status).string(error.substr(0, 4096))
    .send(output);
}

void FileServer::message(const uint8_t* bytes, size_t length)
{
  Input input(bytes, length);
  uint8_t type = input.u8();
  uint32_t id = input.u32();

  FileWorker::Done finished =
    [this, id](FileStatus status, const std::string& error) {
      result(id, status, error);
    };

  switch (type) {
  case FileList: {
    std::string name = input.string();
    std::shared_ptr<std::string> path = std::make_shared<std::string>();
    std::shared_ptr<std::vector<files::Entry>> entries =
      std::make_shared<std::vector<files::Entry>>();
    worker.run([name, path, entries] {
      *path = files::absolute(name);
      *entries = files::list(*path);
    }, [this, id, path, entries](FileStatus status, const std::string& error) {
      size_t pos = 0;
      if (status != FileOk) {
        result(id, status, error);
        return;
      }
      do {
        Output items(FileEntries, id);
        uint32_t count = 0;
        size_t size = 0;
        // Small enough to let other things through in between
        size_t start = pos;
        while (pos < entries->size() && size < 32768)
          size += 24 + (*entries)[pos++].name.size();
        count = pos - start;
        items.u8(pos < entries->size()).string(*path).u32(count);
        for (size_t i = start; i < pos; i++) {
          const files::Entry& entry = (*entries)[i];
          items.u8(entry.type).u8(entry.link).u64(entry.size)
            .u64(entry.mtime).u32(entry.mode).string(entry.name);
        }
        items.send(output);
      } while (pos < entries->size());
    });
    break;
  }

  case FileMakeDirectory: {
    std::string path = input.string();
    vlog.info(_("Creating directory %s"), path.c_str());
    worker.run([path] { files::makeDirectory(files::absolute(path)); },
               finished);
    break;
  }

  case FileRemove: {
    std::string path = input.string();
    vlog.info(_("Deleting %s"), path.c_str());
    worker.run([path] { files::remove(files::absolute(path)); }, finished);
    break;
  }

  case FileRename: {
    std::string from = input.string();
    std::string to = input.string();
    vlog.info(_("Renaming %s to %s"), from.c_str(), to.c_str());
    worker.run([from, to] {
      files::rename(files::absolute(from), files::absolute(to));
    }, finished);
    break;
  }

  case FileGet: {
    std::string path = input.string();
    std::shared_ptr<std::shared_ptr<files::InFile>> file =
      std::make_shared<std::shared_ptr<files::InFile>>();
    vlog.info(_("Sending %s"), path.c_str());
    worker.run([path, file] {
      file->reset(new files::InFile(files::absolute(path)));
    }, [this, id, file](FileStatus status, const std::string& error) {
      if (status != FileOk) {
        result(id, status, error);
        return;
      }
      if (senders.size() >= transfersMax || senders.count(id)) {
        result(id, FileFailed, _("Too many transfers"));
        return;
      }
      const files::Entry& entry = (*file)->entry;
      Output(FileStart, id).u64(entry.size).u64(entry.mtime).u32(entry.mode)
        .send(output);
      // Goes away when the client says that it is done
      senders[id] = std::make_shared<FileSender>(id, *file, &worker, output,
        [this, id](const std::string& failure) {
          result(id, FileFailed, failure);
        });
      senders[id]->crowded = crowded;
      senders[id]->start();
    });
    break;
  }

  case FilePut: {
    std::string path = input.string();
    bool overwrite = input.u8();
    files::Entry entry;
    entry.type = files::EntryFile;
    entry.link = false;
    entry.size = input.u64();
    entry.mtime = input.u64();
    entry.mode = input.u32();
    if (receivers.size() >= transfersMax || receivers.count(id)) {
      result(id, FileFailed, _("Too many transfers"));
      break;
    }
    vlog.info(_("Receiving %s"), path.c_str());
    std::shared_ptr<FileReceiver> receiver;
    try {
      receiver = std::make_shared<FileReceiver>(
        id, files::absolute(path), overwrite, entry, &worker, output,
        [this, id](FileStatus status, const std::string& error) {
          result(id, status, error);
          receivers.erase(id);
        });
    } catch (std::exception& e) {
      result(id, FileFailed, e.what());
      break;
    }
    receivers[id] = receiver;
    receiver->start([this, id] {
      Output(FileStart, id).u64(0).u64(0).u32(0).send(output);
    });
    break;
  }

  case FileData:
    if (receivers.count(id))
      receivers[id]->data(input.ptr, input.left);
    break;

  case FileAck: {
    uint64_t total = input.u64();
    if (senders.count(id))
      senders[id]->acked(total);
    break;
  }

  case FileEnd: {
    uint64_t total = input.u64();
    if (receivers.count(id))
      receivers[id]->end(total);
    break;
  }

  case FileCancel:
    senders.erase(id);
    receivers.erase(id);
    break;

  default:
    throw protocol_error(_("Unknown file transfer message"));
  }
}

// FileClient

FileClient::FileClient(FileOutput output_)
  : output(output_), ready(false), windows(false), nextId(1), queuePos(0),
    overwriteAll(false), skipAll(false)
{
}

FileClient::~FileClient()
{
}

bool FileClient::busy()
{
  return worker.busy();
}

void FileClient::poll()
{
  worker.poll();
}

void FileClient::message(const uint8_t* bytes, size_t length)
{
  Input input(bytes, length);
  uint8_t type = input.u8();
  uint32_t id = input.u32();

  switch (type) {
  case FileHello:
    input.u8();
    windows = input.u8() & flagWindows;
    if (!ready) {
      ready = true;
      if (allowed)
        allowed();
    }
    break;

  case FileEntries: {
    bool more = input.u8();
    std::string path = input.string();
    uint32_t count = input.u32();
    std::map<uint32_t, Listing>::iterator listing = listings.find(id);
    if (listing == listings.end())
      break;
    while (count--) {
      files::Entry entry;
      entry.type = input.u8();
      entry.link = input.u8();
      entry.size = input.u64();
      entry.mtime = input.u64();
      entry.mode = input.u32();
      entry.name = input.string();
      if (files::validName(entry.name))
        listing->second.entries.push_back(entry);
    }
    if (!more) {
      Listing done = std::move(listing->second);
      listings.erase(listing);
      done.done("", path, done.entries);
    }
    break;
  }

  case FileResult: {
    FileStatus status = (FileStatus)input.u8();
    std::string error = input.string();
    if (status != FileOk && error.empty())
      error = _("Unknown error");
    if (listings.count(id)) {
      Listed done = listings[id].done;
      listings.erase(id);
      done(error, "", {});
    } else if (requests.count(id)) {
      Finished done = requests[id];
      requests.erase(id);
      done(status == FileOk ? "" : error);
    } else if (running.count(id)) {
      finish(running[id], status, error);
    }
    break;
  }

  case FileStart: {
    files::Entry entry;
    entry.type = files::EntryFile;
    entry.link = false;
    entry.size = input.u64();
    entry.mtime = input.u64();
    entry.mode = input.u32();
    if (!running.count(id) || senders.count(id) || receivers.count(id))
      break;
    JobPtr job = running[id];
    if (job->upload) {
      senders[id] = std::make_shared<FileSender>(id, sources[id], &worker,
        output, [this, job](const std::string& error) {
          finish(job, FileFailed, error);
        });
      sources.erase(id);
      senders[id]->start();
    } else {
      job->size = entry.size;
      receivers[id] = std::make_shared<FileReceiver>(
        id, job->to, job->overwrite, entry, &worker, output,
        [this, job](FileStatus status, const std::string& error) {
          finish(job, status, error);
        });
      receivers[id]->start(nullptr);
    }
    break;
  }

  case FileData:
    if (receivers.count(id)) {
      receivers[id]->data(input.ptr, input.left);
    }
    break;

  case FileAck: {
    uint64_t total = input.u64();
    if (senders.count(id)) {
      senders[id]->acked(total);
      running[id]->done = total;
    }
    break;
  }

  case FileEnd: {
    uint64_t total = input.u64();
    if (receivers.count(id))
      receivers[id]->end(total);
    break;
  }

  default:
    throw protocol_error(_("Unknown file transfer message"));
  }

  for (std::pair<const uint32_t, std::shared_ptr<FileReceiver>>& receiver :
         receivers)
    running[receiver.first]->done = receiver.second->done();
}

// Browsing

void FileClient::request(uint32_t id, FileMessage type,
                         std::initializer_list<std::string> strings,
                         Finished done)
{
  Output message(type, id);
  for (const std::string& s : strings)
    message.string(s);
  requests[id] = done;
  message.send(output);
}

void FileClient::list(bool remote, const std::string& path, Listed done)
{
  if (remote) {
    uint32_t id = nextId++;
    Output message(FileList, id);
    message.string(path);
    listings[id].done = done;
    message.send(output);
    return;
  }

  std::shared_ptr<std::string> real = std::make_shared<std::string>();
  std::shared_ptr<std::vector<files::Entry>> entries =
    std::make_shared<std::vector<files::Entry>>();
  worker.run([path, real, entries] {
    *real = files::absolute(path);
    *entries = files::list(*real);
  }, [done, real, entries](FileStatus, const std::string& error) {
    done(error, *real, *entries);
  });
}

void FileClient::makeDirectory(bool remote, const std::string& path,
                               Finished done)
{
  if (remote)
    request(nextId++, FileMakeDirectory, { path }, done);
  else
    worker.run([path] { files::makeDirectory(files::absolute(path)); },
               [done](FileStatus, const std::string& error) { done(error); });
}

void FileClient::remove(bool remote, const std::string& path, Finished done)
{
  if (remote)
    request(nextId++, FileRemove, { path }, done);
  else
    worker.run([path] { files::remove(files::absolute(path)); },
               [done](FileStatus, const std::string& error) { done(error); });
}

void FileClient::rename(bool remote, const std::string& from,
                        const std::string& to, Finished done)
{
  if (remote)
    request(nextId++, FileRename, { from, to }, done);
  else
    worker.run([from, to] {
      files::rename(files::absolute(from), files::absolute(to));
    }, [done](FileStatus, const std::string& error) { done(error); });
}

// Transfers

void FileClient::transfer(bool upload, const std::string& from,
                          const std::string& directory,
                          const files::Entry& entry)
{
  JobPtr job = std::make_shared<Job>();

  job->id = nextId++;
  job->upload = upload;
  job->directory = entry.type == files::EntryDirectory;
  job->overwrite = false;
  job->from = from;
  job->to = files::join(directory,
                        files::safeName(entry.name, upload ? windows :
                                                    files::isWindows));
  job->size = entry.size;
  job->done = 0;
  job->state = Job::Queued;
  if (entry.type == files::EntryOther) {
    job->state = Job::Skipped;
    job->error = _("Not a file");
  }
  queue.push_back(job);
  startJobs();
}

void FileClient::startJobs()
{
  // The answer to this question can be for all of them
  while (queuePos < queue.size() && running.size() < jobsMax) {
    JobPtr job = queue[queuePos++];
    if (job->state == Job::Queued)
      startJob(job);
  }
}

void FileClient::startJob(const JobPtr& job)
{
  // An old transfer could still get messages for the old one
  job->id = nextId++;
  job->state = Job::Running;
  job->done = 0;
  running[job->id] = job;
  if (job->directory)
    startDirectory(job);
  else if (job->upload)
    startUpload(job);
  else
    startDownload(job);
}

void FileClient::startUpload(const JobPtr& job)
{
  uint32_t id = job->id;
  std::string from = job->from;
  std::shared_ptr<std::shared_ptr<files::InFile>> file =
    std::make_shared<std::shared_ptr<files::InFile>>();

  worker.run([from, file] {
    file->reset(new files::InFile(from));
  }, [this, id, job, file](FileStatus status, const std::string& error) {
    if (!running.count(id))
      return;
    if (status != FileOk) {
      finish(job, FileFailed, error);
      return;
    }
    const files::Entry& entry = (*file)->entry;
    job->size = entry.size;
    sources[id] = *file;
    Output(FilePut, id).string(job->to).u8(job->overwrite || overwriteAll)
      .u64(entry.size).u64(entry.mtime).u32(entry.mode).send(output);
  });
}

void FileClient::startDownload(const JobPtr& job)
{
  uint32_t id = job->id;
  std::string to = job->to;

  job->overwrite = job->overwrite || overwriteAll;
  bool overwrite = job->overwrite;
  worker.run([to, overwrite] {
    if (!overwrite && files::stat(to, nullptr))
      throw files::ExistsError(core::format(_("%s already exists"),
                                            to.c_str()));
  }, [this, id, job](FileStatus status, const std::string& error) {
    if (!running.count(id))
      return;
    if (status != FileOk)
      finish(job, status, error);
    else
      Output(FileGet, id).string(job->from).send(output);
  });
}

// Everything in a directory is a new transfer

void FileClient::startDirectory(const JobPtr& job)
{
  uint32_t id = job->id;

  makeDirectory(job->upload, job->to, [this, id, job](const std::string& e) {
    if (!running.count(id))
      return;
    if (!e.empty()) {
      finish(job, FileFailed, e);
      return;
    }
    list(!job->upload, job->from,
         [this, id, job](const std::string& error, const std::string&,
                         const std::vector<files::Entry>& entries) {
      if (!running.count(id))
        return;
      // Don't start anything until this is off the list
      size_t pos = queuePos;
      queuePos = queue.size() + entries.size();
      for (const files::Entry& entry : entries) {
        transfer(job->upload, files::join(job->from, entry.name), job->to,
                 entry);
        // These can go in circles
        if (entry.link && entry.type == files::EntryDirectory) {
          queue.back()->state = Job::Skipped;
          queue.back()->error = _("A link to a directory");
        }
      }
      queuePos = pos;
      finish(job, error.empty() ? FileOk : FileFailed, error);
    });
  });
}

void FileClient::finish(JobPtr job, FileStatus status,
                        const std::string& error)
{
  uint32_t id = job->id;
  bool remoteRunning = running.count(id) && !job->directory;

  if (!running.erase(id))
    return;
  sources.erase(id);
  senders.erase(id);
  receivers.erase(id);

  if (status == FileOk) {
    job->state = Job::Done;
    job->done = job->size;
    if (changed)
      changed(job->upload, files::parent(job->to));
  } else if (status == FileExists && !job->directory) {
    if (skipAll) {
      job->state = Job::Skipped;
      job->error = _("Already exists");
    } else if (overwriteAll && !job->overwrite) {
      job->overwrite = true;
      startJob(job);
    } else {
      job->state = Job::Asking;
    }
  } else {
    job->state = Job::Failed;
    job->error = error;
  }

  // The server doesn't know what happened to the file here
  if (remoteRunning && !job->upload)
    Output(FileCancel, id).send(output);
  else if (remoteRunning && status != FileOk)
    Output(FileCancel, id).send(output);

  startJobs();
}

void FileClient::answer(const JobPtr& job, bool overwrite, bool always)
{
  if (always) {
    overwriteAll = overwrite;
    skipAll = !overwrite;
    // Includes those that are waiting for an answer already
    for (size_t i = 0; i < queue.size(); i++) {
      JobPtr other = queue[i];
      if (other != job && other->state == Job::Asking)
        answer(other, overwrite, false);
    }
  }

  if (job->state != Job::Asking)
    return;
  if (overwrite) {
    job->overwrite = true;
    startJob(job);
  } else {
    job->state = Job::Skipped;
    job->error = _("Already exists");
  }
}

void FileClient::cancel(const JobPtr& job)
{
  uint32_t id = job->id;

  if (job->state >= Job::Done)
    return;
  job->state = Job::Cancelled;
  if (!running.erase(id))
    return;
  sources.erase(id);
  senders.erase(id);
  receivers.erase(id);
  if (!job->directory)
    Output(FileCancel, id).send(output);
  startJobs();
}

void FileClient::clearFinished()
{
  std::vector<JobPtr> left;
  size_t pos = 0;

  for (size_t i = 0; i < queue.size(); i++) {
    if (queue[i]->state >= Job::Done)
      continue;
    left.push_back(queue[i]);
    if (i < queuePos)
      pos++;
  }
  queue.swap(left);
  queuePos = pos;

  // A new batch of files deserves a new question
  if (queue.empty())
    overwriteAll = skipAll = false;
}
