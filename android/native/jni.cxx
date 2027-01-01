/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// What io.github.cnmoro.lionremote.core.Native declares

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <map>
#include <thread>

#include <android/bitmap.h>
#include <android/log.h>
#include <jni.h>

#include <core/Exception.h>
#include <core/LogWriter.h>
#include <core/Logger.h>
#include <core/string.h>

#include <rfb/MediaCodecDecoder.h>
#include <rfb/VideoProtocol.h>

#include "Client.h"
#include "Display.h"

static JavaVM* vm;

class AndroidLogger : public core::Logger {
public:
  AndroidLogger() : Logger("android") { registerLogger(); }
  void write(int level, const char* name, const char* text) override
  {
    __android_log_print(level <= core::LogWriter::LEVEL_ERROR ?
                          ANDROID_LOG_ERROR : ANDROID_LOG_INFO,
                        "LionRemote", "%s: %s", name, text);
  }
};

// JNI has its own idea of UTF-8, which isn't good for anything beyond the
// first 65536 characters

static jstring toJava(JNIEnv* env, const std::string& text)
{
  std::vector<jchar> out;
  size_t i = 0;

  while (i < text.size()) {
    unsigned ucs;
    size_t len = core::utf8ToUCS4(text.data() + i, text.size() - i, &ucs);
    if (len == 0)
      break;
    i += len;
    if (ucs >= 0x10000) {
      out.push_back(0xd800 + ((ucs - 0x10000) >> 10));
      out.push_back(0xdc00 + ((ucs - 0x10000) & 0x3ff));
    } else {
      out.push_back(ucs);
    }
  }
  out.push_back(0);
  return env->NewString(out.data(), out.size() - 1);
}

static std::string fromJava(JNIEnv* env, jstring text)
{
  std::string out;
  const jchar* chars;
  jsize len;

  if (!text)
    return out;
  len = env->GetStringLength(text);
  chars = env->GetStringChars(text, nullptr);
  for (jsize i = 0; i < len; i++) {
    unsigned ucs = chars[i];
    char buffer[5];
    if (ucs >= 0xd800 && ucs < 0xdc00 && i + 1 < len) {
      ucs = 0x10000 + ((ucs - 0xd800) << 10) + (chars[i + 1] - 0xdc00);
      i++;
    }
    core::ucs4ToUTF8(ucs, buffer);
    out += buffer;
  }
  env->ReleaseStringChars(text, chars);
  return out;
}

// Java has to know every thread that calls it, until the thread ends

static JNIEnv* threadEnv()
{
  struct Attached {
    bool done = false;
    ~Attached() { if (done) vm->DetachCurrentThread(); }
  };
  static thread_local Attached attached;
  JNIEnv* env = nullptr;

  if (vm->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK) {
    vm->AttachCurrentThread(&env, nullptr);
    attached.done = true;
  }
  return env;
}

// Calls the methods of a Java object that has to be a core.NativeEvents

class JavaEvents : public Events {
public:
  JavaEvents(JNIEnv* env_, jobject object_)
    : env(nullptr), object(env_->NewGlobalRef(object_))
  {
    jclass c = env_->GetObjectClass(object_);
    strings = (jclass)env_->NewGlobalRef(env_->FindClass("java/lang/String"));
    mConnected = env_->GetMethodID(c, "onConnected", "(Ljava/lang/String;IIZ)V");
    mResized = env_->GetMethodID(c, "onResized", "(II)V");
    mFrame = env_->GetMethodID(c, "onFrame", "()V");
    mCursorMoved = env_->GetMethodID(c, "onCursorMoved", "(II)V");
    mCursorShape = env_->GetMethodID(c, "onCursorShape", "([IIIII)V");
    mBell = env_->GetMethodID(c, "onBell", "()V");
    mClosed = env_->GetMethodID(c, "onClosed", "(ILjava/lang/String;)V");
    mAskPassword = env_->GetMethodID(c, "askPassword", "(Z)[Ljava/lang/String;");
    mVerify = env_->GetMethodID(c, "verify", "(IILjava/lang/String;)Z");
    mClipboardRequested = env_->GetMethodID(c, "onClipboardRequested", "()V");
    mClipboard = env_->GetMethodID(c, "onClipboard", "(Ljava/lang/String;)V");
    mInfo = env_->GetMethodID(c, "onInfo", "(Ljava/lang/String;)V");
    mFilesAllowed = env_->GetMethodID(c, "onFilesAllowed", "(Z)V");
    mFileList = env_->GetMethodID(c, "onFileList",
      "(ILjava/lang/String;Ljava/lang/String;[Ljava/lang/String;[I[J)V");
    mFileDone = env_->GetMethodID(c, "onFileDone", "(ILjava/lang/String;)V");
    mFileChanged = env_->GetMethodID(c, "onFileChanged", "(Ljava/lang/String;)V");
    mFileJobs = env_->GetMethodID(c, "onFileJobs", "([J[Ljava/lang/String;)V");
    mDevices = env_->GetMethodID(c, "onDevices",
      "(ILjava/lang/String;[Ljava/lang/String;[I[Ljava/lang/String;)V");
  }

  ~JavaEvents()
  {
    JNIEnv* e = env;
    bool attached = false;
    if (vm->GetEnv((void**)&e, JNI_VERSION_1_6) != JNI_OK) {
      vm->AttachCurrentThread(&e, nullptr);
      attached = true;
    }
    e->DeleteGlobalRef(object);
    e->DeleteGlobalRef(strings);
    if (attached)
      vm->DetachCurrentThread();
  }


  void setEnv(JNIEnv* env_) { env = env_; }

  void connected(const char* name, int width, int height,
                 bool secure) override
  {
    Frame frame(env);
    env->CallVoidMethod(object, mConnected, toJava(env, name), width, height,
                        (jboolean)secure);
    check();
  }
  void resized(int width, int height) override
  {
    env->CallVoidMethod(object, mResized, width, height);
    check();
  }
  void frame() override
  {
    JNIEnv* e = threadEnv();
    e->CallVoidMethod(object, mFrame);
    if (e->ExceptionCheck())
      e->ExceptionClear();
  }
  void cursorMoved(int x, int y) override
  {
    env->CallVoidMethod(object, mCursorMoved, x, y);
    check();
  }
  void cursorShape(int width, int height, int hotX, int hotY,
                   const uint8_t* rgba) override
  {
    Frame frame(env);
    std::vector<jint> pixels((size_t)width * height);
    jintArray array = env->NewIntArray(pixels.size());
    for (size_t i = 0; i < pixels.size(); i++)
      pixels[i] = (uint32_t)rgba[i * 4 + 3] << 24 | rgba[i * 4] << 16 |
                  rgba[i * 4 + 1] << 8 | rgba[i * 4 + 2];
    env->SetIntArrayRegion(array, 0, pixels.size(), pixels.data());
    env->CallVoidMethod(object, mCursorShape, array, width, height, hotX,
                        hotY);
    check();
  }
  void bell() override
  {
    env->CallVoidMethod(object, mBell);
    check();
  }
  void closed(CloseReason reason, const char* text) override
  {
    Frame frame(env);
    env->CallVoidMethod(object, mClosed, (jint)reason, toJava(env, text));
    check();
  }

  bool askPassword(std::string* user, std::string* password) override
  {
    Frame frame(env);
    jobjectArray answer = (jobjectArray)env->CallObjectMethod(
      object, mAskPassword, (jboolean)(user != nullptr));
    check();
    if (!answer)
      return false;
    if (user)
      *user = fromJava(env, (jstring)env->GetObjectArrayElement(answer, 0));
    *password = fromJava(env, (jstring)env->GetObjectArrayElement(answer, 1));
    return true;
  }
  bool verify(VerifyKind kind, unsigned problems, const char* text) override
  {
    Frame frame(env);
    bool ok = env->CallBooleanMethod(object, mVerify, (jint)kind,
                                     (jint)problems, toJava(env, text));
    check();
    return ok;
  }

  void clipboardRequested() override
  {
    env->CallVoidMethod(object, mClipboardRequested);
    check();
  }
  void clipboard(const char* text) override
  {
    Frame frame(env);
    env->CallVoidMethod(object, mClipboard, toJava(env, text));
    check();
  }
  void info(const char* text) override
  {
    Frame frame(env);
    env->CallVoidMethod(object, mInfo, toJava(env, text));
    check();
  }

  void filesAllowed(bool windows) override
  {
    env->CallVoidMethod(object, mFilesAllowed, (jboolean)windows);
    check();
  }
  void fileList(int request, const std::string& error,
                const std::string& path,
                const std::vector<rfb::files::Entry>& entries) override
  {
    Frame frame(env);
    jsize count = entries.size();
    jobjectArray names = env->NewObjectArray(count, strings, nullptr);
    jintArray modes = env->NewIntArray(count * 2);
    jlongArray sizes = env->NewLongArray(count * 2);
    for (jsize i = 0; i < count; i++) {
      jstring name = toJava(env, entries[i].name);
      jint mode[2] = { entries[i].type, (jint)entries[i].mode };
      jlong size[2] = { (jlong)entries[i].size, (jlong)entries[i].mtime };
      env->SetObjectArrayElement(names, i, name);
      env->SetIntArrayRegion(modes, i * 2, 2, mode);
      env->SetLongArrayRegion(sizes, i * 2, 2, size);
      env->DeleteLocalRef(name);
    }
    env->CallVoidMethod(object, mFileList, request, toJava(env, error),
                        toJava(env, path), names, modes, sizes);
    check();
  }
  void fileDone(int request, const std::string& error) override
  {
    Frame frame(env);
    env->CallVoidMethod(object, mFileDone, request, toJava(env, error));
    check();
  }
  void fileChanged(const std::string& path) override
  {
    Frame frame(env);
    env->CallVoidMethod(object, mFileChanged, toJava(env, path));
    check();
  }
#ifdef HAVE_DEVICES
  void devices(rfb::DeviceClient::State state, const std::string& problem,
               const std::vector<rfb::DeviceForwarder::Device>& list) override
  {
    Frame frame(env);
    jobjectArray ids = env->NewObjectArray(list.size(), strings, nullptr);
    jobjectArray errors = env->NewObjectArray(list.size(), strings, nullptr);
    jintArray states = env->NewIntArray(list.size());

    for (size_t i = 0; i < list.size(); i++) {
      jint value = list[i].state;
      jstring id = toJava(env, list[i].info.id);
      jstring error = toJava(env, list[i].error);
      env->SetObjectArrayElement(ids, i, id);
      env->SetObjectArrayElement(errors, i, error);
      env->SetIntArrayRegion(states, i, 1, &value);
      env->DeleteLocalRef(id);
      env->DeleteLocalRef(error);
    }
    env->CallVoidMethod(object, mDevices, (jint)state, toJava(env, problem),
                        ids, states, errors);
    check();
  }
#endif

  void fileJobs(const std::vector<rfb::FileClient::JobPtr>& jobs) override
  {
    Frame frame(env);
    jsize count = jobs.size();
    jlongArray numbers = env->NewLongArray(count * 5);
    jobjectArray texts = env->NewObjectArray(count * 3, strings, nullptr);
    for (jsize i = 0; i < count; i++) {
      const rfb::FileClient::Job& job = *jobs[i];
      jlong n[5] = { (jlong)job.id, job.state,
                     (job.upload ? 1 : 0) | (job.directory ? 2 : 0),
                     (jlong)job.size, (jlong)job.done };
      const std::string* t[3] = { &job.from, &job.to, &job.error };
      env->SetLongArrayRegion(numbers, i * 5, 5, n);
      for (int j = 0; j < 3; j++) {
        jstring text = toJava(env, *t[j]);
        env->SetObjectArrayElement(texts, i * 3 + j, text);
        env->DeleteLocalRef(text);
      }
    }
    env->CallVoidMethod(object, mFileJobs, numbers, texts);
    check();
  }

private:
  // Nobody else frees local references on a thread that isn't Java's
  struct Frame {
    Frame(JNIEnv* env_) : env(env_) { env->PushLocalFrame(16); }
    ~Frame() { env->PopLocalFrame(nullptr); }
    JNIEnv* env;
  };

  void check()
  {
    if (env->ExceptionCheck()) {
      env->ExceptionDescribe();
      env->ExceptionClear();
    }
  }

  JNIEnv* env;
  jobject object;
  jclass strings;
  jmethodID mConnected, mResized, mFrame, mCursorMoved, mCursorShape, mBell, mClosed,
    mAskPassword, mVerify, mClipboardRequested, mClipboard, mInfo,
    mFilesAllowed, mFileList, mFileDone, mFileChanged, mFileJobs, mDevices;
};

// Java has numbers instead of pointers. One that is too old does nothing.

static std::mutex tablesLock;
static std::map<jint, std::shared_ptr<Client>> clients;
static std::map<jint, std::shared_ptr<Display>> displays;
static jint nextId = 1;

static std::shared_ptr<Client> findClient(jint id)
{
  std::lock_guard<std::mutex> guard(tablesLock);
  auto i = clients.find(id);
  return i == clients.end() ? nullptr : i->second;
}

static std::shared_ptr<Display> findDisplay(jint id)
{
  std::lock_guard<std::mutex> guard(tablesLock);
  auto i = displays.find(id);
  return i == displays.end() ? nullptr : i->second;
}

// Runs something on the thread of the connection, while there is one
static void post(jint id, std::function<void(Client*)> f)
{
  std::shared_ptr<Client> client = findClient(id);
  Client* c = client.get();
  if (c)
    c->post([c, f] {
      if (c->state() == rfb::CConnection::RFBSTATE_NORMAL)
        f(c);
    });
}

#define NATIVE(type, name) \
  extern "C" JNIEXPORT type JNICALL \
  Java_io_github_cnmoro_lionremote_core_Native_##name

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm_, void*)
{
  vm = vm_;
  new AndroidLogger();
  core::LogWriter::setLogParams("*:android:30");
  signal(SIGPIPE, SIG_IGN);
  return JNI_VERSION_1_6;
}

NATIVE(void, setup)(JNIEnv* env, jobject, jstring home, jstring avc,
                    jstring hevc)
{
  setenv("HOME", fromJava(env, home).c_str(), 1);
  rfb::MediaCodecDecoder::setHardware(rfb::videoCodecH264,
                                      fromJava(env, avc).c_str());
  rfb::MediaCodecDecoder::setHardware(rfb::videoCodecHEVC,
                                      fromJava(env, hevc).c_str());
}

NATIVE(jint, createDisplay)(JNIEnv*, jobject)
{
  std::lock_guard<std::mutex> guard(tablesLock);
  displays[nextId] = std::make_shared<Display>();
  return nextId++;
}

NATIVE(void, destroyDisplay)(JNIEnv*, jobject, jint id)
{
  std::lock_guard<std::mutex> guard(tablesLock);
  displays.erase(id);
}

NATIVE(jboolean, contextCreated)(JNIEnv*, jobject, jint id)
{
  std::shared_ptr<Display> display = findDisplay(id);
  return !display || display->contextCreated();
}

NATIVE(void, render)(JNIEnv*, jobject, jint id, jint width, jint height,
                     jfloat x, jfloat y, jfloat scale, jboolean cursor,
                     jfloat cursorX, jfloat cursorY, jfloat cursorScale)
{
  std::shared_ptr<Display> display = findDisplay(id);
  Display::View view = { width, height, x, y, scale, cursorX, cursorY,
                         cursorScale, (bool)cursor };
  if (display)
    display->render(view);
}

NATIVE(jboolean, snapshot)(JNIEnv* env, jobject, jint id, jobject bitmap)
{
  std::shared_ptr<Display> display = findDisplay(id);
  AndroidBitmapInfo info;
  void* pixels;
  bool ok;

  if (!display || AndroidBitmap_getInfo(env, bitmap, &info) != 0 ||
      info.format != ANDROID_BITMAP_FORMAT_RGBA_8888 ||
      AndroidBitmap_lockPixels(env, bitmap, &pixels) != 0)
    return false;
  ok = display->snapshot((uint8_t*)pixels, info.width, info.height,
                         info.stride);
  AndroidBitmap_unlockPixels(env, bitmap);
  return ok;
}

NATIVE(jint, connect)(JNIEnv* env, jobject, jint displayId, jobject listener,
                      jstring host, jint port, jstring serverName,
                      jboolean shared, jboolean viewOnly, jboolean video,
                      jboolean udp, jboolean audio, jint codec, jint quality,
                      jint compression, jint frameRate)
{
  std::shared_ptr<Display> display = findDisplay(displayId);
  JavaEvents* events = new JavaEvents(env, listener);
  std::shared_ptr<Client> client;
  Options o;
  jint id;

  o.host = fromJava(env, host);
  o.port = port;
  o.serverName = fromJava(env, serverName);
  o.shared = shared;
  o.viewOnly = viewOnly;
  o.video = video;
  o.udp = udp;
  o.audio = audio;
  o.codec = codec;
  o.quality = quality;
  o.compression = compression;
  o.frameRate = frameRate;
  client = std::make_shared<Client>(o, display,
                                    std::unique_ptr<Events>(events));
  {
    std::lock_guard<std::mutex> guard(tablesLock);
    id = nextId++;
    clients[id] = client;
  }

  std::thread([client, events, id]() mutable {
    JNIEnv* threadEnv;
    vm->AttachCurrentThread(&threadEnv, nullptr);
    events->setEnv(threadEnv);
    client->run();
    {
      std::lock_guard<std::mutex> guard(tablesLock);
      clients.erase(id);
    }
    client.reset();
    vm->DetachCurrentThread();
  }).detach();
  return id;
}

NATIVE(void, screen)(JNIEnv*, jobject, jint id, jlong refresh, jlong period,
                     jlong lead)
{
  std::shared_ptr<Client> client = findClient(id);
  if (client)
    client->screen(refresh / 1e6, period / 1e6, lead / 1e6);
}

NATIVE(void, disconnect)(JNIEnv*, jobject, jint id)
{
  std::shared_ptr<Client> client = findClient(id);
  if (client)
    client->stop();
}

NATIVE(void, pointer)(JNIEnv*, jobject, jint id, jint x, jint y, jint mask)
{
  std::shared_ptr<Client> client = findClient(id);
  if (client)
    client->pointer(x, y, mask);
}

NATIVE(void, key)(JNIEnv*, jobject, jint id, jboolean down, jint systemCode,
                  jint keyCode, jint keySym)
{
  bool press = down;
  post(id, [=](Client* c) { c->key(press, systemCode, keyCode, keySym); });
}

NATIVE(void, releaseKeys)(JNIEnv*, jobject, jint id)
{
  post(id, [](Client* c) { c->releaseAllKeys(); });
}

NATIVE(void, resize)(JNIEnv*, jobject, jint id, jint width, jint height)
{
  // This may come before the connection is ready
  std::shared_ptr<Client> client = findClient(id);
  Client* c = client.get();
  if (c)
    c->post([=] { c->resize(width, height); });
}

NATIVE(void, refresh)(JNIEnv*, jobject, jint id)
{
  post(id, [](Client* c) { c->refreshFramebuffer(); });
}

NATIVE(void, askInfo)(JNIEnv*, jobject, jint id)
{
  post(id, [](Client* c) { c->askInfo(); });
}

NATIVE(void, announceClipboard)(JNIEnv*, jobject, jint id,
                                jboolean available)
{
  bool is = available;
  post(id, [is](Client* c) { c->announceClipboard(is); });
}

NATIVE(void, sendClipboard)(JNIEnv* env, jobject, jint id, jstring text)
{
  std::string data = core::convertLF(fromJava(env, text).c_str());
  post(id, [data](Client* c) { c->sendClipboardData(data.c_str()); });
}

// USB devices. Java has to ask the user for each, and to open it.

static std::mutex openedLock;
static std::map<std::string, int> opened;

NATIVE(void, setUsbDevices)(JNIEnv* env, jobject, jobjectArray ids,
                            jobjectArray names, jintArray numbers)
{
#ifdef HAVE_DEVICES
  std::vector<rfb::usb::Info> devices(env->GetArrayLength(ids));
  std::vector<jint> values(env->GetArrayLength(numbers));

  if (values.size() != devices.size() * 3)
    return;
  env->GetIntArrayRegion(numbers, 0, values.size(), values.data());
  for (size_t i = 0; i < devices.size(); i++) {
    jstring id = (jstring)env->GetObjectArrayElement(ids, i);
    jstring name = (jstring)env->GetObjectArrayElement(names, i);
    devices[i].id = fromJava(env, id);
    devices[i].name = fromJava(env, name);
    devices[i].vendor = values[i * 3];
    devices[i].product = values[i * 3 + 1];
    devices[i].deviceClass = values[i * 3 + 2];
    devices[i].speed = rfb::usb::SpeedUnknown;
    env->DeleteLocalRef(id);
    env->DeleteLocalRef(name);
  }
  rfb::usb::setDevices(devices, [](const std::string& id) {
    std::lock_guard<std::mutex> guard(openedLock);
    int fd = opened.count(id) ? opened[id] : -1;
    opened.erase(id);
    return fd;
  });
#endif
}

NATIVE(void, connectDevices)(JNIEnv*, jobject, jint id)
{
#ifdef HAVE_DEVICES
  post(id, [](Client* c) { c->connectDevices(); });
#endif
}

NATIVE(void, startDevice)(JNIEnv* env, jobject, jint id, jstring device,
                          jint fd)
{
#ifdef HAVE_DEVICES
  std::string d = fromJava(env, device);
  {
    // Java closes its own
    std::lock_guard<std::mutex> guard(openedLock);
    if (opened.count(d))
      close(opened[d]);
    opened[d] = fcntl(fd, F_DUPFD_CLOEXEC, 0);
  }
  post(id, [d](Client* c) { c->forwardDevice(true, d); });
#endif
}

NATIVE(void, stopDevice)(JNIEnv* env, jobject, jint id, jstring device)
{
#ifdef HAVE_DEVICES
  std::string d = fromJava(env, device);
  post(id, [d](Client* c) { c->forwardDevice(false, d); });
#endif
}

// Files. The answers have the number of the request.

NATIVE(void, listFiles)(JNIEnv* env, jobject, jint id, jint request,
                        jstring path)
{
  std::string p = fromJava(env, path);
  post(id, [request, p](Client* c) {
    c->files()->list(true, p,
      [c, request](const std::string& error, const std::string& real,
                   const std::vector<rfb::files::Entry>& entries) {
        c->listener()->fileList(request, error, real, entries);
      });
  });
}

NATIVE(void, makeDirectory)(JNIEnv* env, jobject, jint id, jint request,
                            jstring path)
{
  std::string p = fromJava(env, path);
  post(id, [request, p](Client* c) {
    c->files()->makeDirectory(true, p, [c, request](const std::string& e) {
      c->listener()->fileDone(request, e);
    });
  });
}

NATIVE(void, removeFile)(JNIEnv* env, jobject, jint id, jint request,
                         jstring path)
{
  std::string p = fromJava(env, path);
  post(id, [request, p](Client* c) {
    c->files()->remove(true, p, [c, request](const std::string& e) {
      c->listener()->fileDone(request, e);
    });
  });
}

NATIVE(void, renameFile)(JNIEnv* env, jobject, jint id, jint request,
                         jstring from, jstring to)
{
  std::string f = fromJava(env, from), t = fromJava(env, to);
  post(id, [request, f, t](Client* c) {
    c->files()->rename(true, f, t, [c, request](const std::string& e) {
      c->listener()->fileDone(request, e);
    });
  });
}

NATIVE(void, transfer)(JNIEnv* env, jobject, jint id, jboolean upload,
                       jstring from, jstring directory, jstring name,
                       jint type, jint mode, jlong size, jlong mtime)
{
  std::string f = fromJava(env, from), d = fromJava(env, directory);
  rfb::files::Entry entry;
  bool up = upload;

  entry.name = fromJava(env, name);
  entry.type = type;
  entry.link = false;
  entry.size = size;
  entry.mtime = mtime;
  entry.mode = mode;
  post(id, [=](Client* c) {
    c->files()->transfer(up, f, d, entry);
    c->jobsChanged();
  });
}

static void withJob(jint id, jlong job,
                    std::function<void(Client*,
                                       const rfb::FileClient::JobPtr&)> f)
{
  post(id, [=](Client* c) {
    for (const rfb::FileClient::JobPtr& j : c->files()->jobs()) {
      if (j->id == (uint32_t)job) {
        rfb::FileClient::JobPtr keep = j;
        f(c, keep);
        break;
      }
    }
    c->jobsChanged();
  });
}

NATIVE(void, cancelJob)(JNIEnv*, jobject, jint id, jlong job)
{
  withJob(id, job, [](Client* c, const rfb::FileClient::JobPtr& j) {
    c->files()->cancel(j);
  });
}

NATIVE(void, answerJob)(JNIEnv*, jobject, jint id, jlong job,
                        jboolean overwrite, jboolean always)
{
  bool o = overwrite, a = always;
  withJob(id, job, [o, a](Client* c, const rfb::FileClient::JobPtr& j) {
    c->files()->answer(j, o, a);
  });
}

NATIVE(void, clearJobs)(JNIEnv*, jobject, jint id)
{
  post(id, [](Client* c) {
    c->files()->clearFinished();
    c->jobsChanged();
  });
}
