/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// One connection. It has a thread of its own, and everything else talks to
// it through post() and Events.

#ifndef __CLIENT_H__
#define __CLIENT_H__

#include <stdint.h>

#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <rfb/CConnection.h>
#ifdef HAVE_DEVICES
#include <rfb/DeviceClient.h>
#endif
#include <rfb/FileTransfer.h>

namespace network { class Socket; }

class AudioPlayer;
class Display;
class FrameBuffer;
class DisplaySink;

struct Options {
  std::string host;
  int port;
  // Certificates are remembered for this name
  std::string serverName;
  bool shared, viewOnly, video, udp, audio;
  int frameRate;                  // of the screen, or 0
  int codec;                      // rfb::VideoCodec, or -1
  int quality, compression;       // 0 to 9, or -1
};

enum CloseReason {
  closeCancelled = 0,
  closeNotReached = 1,            // there is no connection
  closeRefused = 2,               // wrong password, or something like that
  closeFailed = 3,                // before there was a desktop
  closeLost = 4                   // after that
};

enum VerifyKind {
  verifyHostKey = 0,
  verifyNewCertificate = 1,
  verifyChangedCertificate = 2
};

// All of these are called on the thread of the connection

class Events {
public:
  virtual ~Events() {}

  virtual void connected(const char* name, int width, int height,
                         bool secure) = 0;
  virtual void resized(int width, int height) = 0;
  // This one is called on any thread
  virtual void frame() = 0;
  virtual void cursorMoved(int x, int y) = 0;
  virtual void cursorShape(int width, int height, int hotX, int hotY,
                           const uint8_t* rgba) = 0;
  virtual void bell() = 0;
  virtual void closed(CloseReason reason, const char* text) = 0;

  // These wait for the user. false is for cancelling everything.
  virtual bool askPassword(std::string* user, std::string* password) = 0;
  virtual bool verify(VerifyKind kind, unsigned problems,
                      const char* text) = 0;

  virtual void clipboardRequested() = 0;
  virtual void clipboard(const char* text) = 0;
  virtual void info(const char* text) = 0;

  virtual void filesAllowed(bool windows) = 0;
  virtual void fileList(int request, const std::string& error,
                        const std::string& path,
                        const std::vector<rfb::files::Entry>& entries) = 0;
  virtual void fileDone(int request, const std::string& error) = 0;
  virtual void fileChanged(const std::string& path) = 0;
  virtual void fileJobs(
    const std::vector<rfb::FileClient::JobPtr>& jobs) = 0;

#ifdef HAVE_DEVICES
  // problem is why there is no connection for them, or why the server can't
  // use them
  virtual void devices(rfb::DeviceClient::State state,
                       const std::string& problem,
                       const std::vector<rfb::DeviceForwarder::Device>&
                         devices) = 0;
#endif
};

class Client : public rfb::CConnection {
public:
  Client(const Options& options, std::shared_ptr<Display> display,
         std::unique_ptr<Events> events);
  ~Client();

  // run() returns when the connection is over
  void run();

  // From any thread

  void stop();
  void post(std::function<void()> f);
  void pointer(int x, int y, int mask);
  void screen(double refresh, double period, double lead);

  // Only from post()

  void key(bool down, int systemCode, uint32_t keyCode, uint32_t keySym);
  void resize(int width, int height);
  void askInfo();
  rfb::FileClient* files() { return fileClient.get(); }
#ifdef HAVE_DEVICES
  void connectDevices();
  void forwardDevice(bool start, const std::string& id);
#endif
  Events* listener() { return events.get(); }
  void jobsChanged() { jobsReport = true; }

protected:
  void getUserPasswd(std::string* user, std::string* password) override;
  bool verifyCertificate(unsigned status, const uint8_t* certificate,
                         size_t length) override;
  bool verifyHostKey(const uint8_t* key, size_t length,
                     const char* fingerprint) override;

  void initDone() override;
  void resizeFramebuffer() override;
  void setExtendedDesktopSize(unsigned reason, unsigned result, int w, int h,
                              const rfb::ScreenSet& layout) override;
  void setCursor(int width, int height, const core::Point& hotspot,
                 const uint8_t* data) override;
  void setCursorPos(const core::Point& pos) override;
  void bell() override;
  void framebufferUpdateEnd() override;
  bool dataRect(const core::Rect& r, int encoding) override;

  void handleClipboardRequest() override;
  void handleClipboardAnnounce(bool available) override;
  void handleClipboardData(const char* data) override;

  void handleAudioBegin() override;
  void handleAudioEnd() override;
  void handleAudioData(const uint8_t* data, size_t length) override;

  void videoUdpOffer(const rfb::VideoUdpOffer& offer) override;
  void fileMessage(const uint8_t* data, size_t length) override;
#ifdef HAVE_DEVICES
  void deviceOffer(const rfb::DeviceOffer& offer) override;
#endif

private:
  struct Command {
    std::function<void()> run;    // or else it is the pointer
    int x, y, mask;
  };

  void connect();
  void loop();
  void runCommands();
  bool wait(int timeout);
  void present();
  void tryResize();
  void reportJobs(double now);
#ifdef HAVE_DEVICES
  void reportDevices();
#endif

  Options options;
  std::shared_ptr<Display> display;
  std::unique_ptr<Events> events;
  std::unique_ptr<DisplaySink> videoSink;
  std::unique_ptr<network::Socket> sock;
  std::unique_ptr<AudioPlayer> audio;
  std::unique_ptr<rfb::FileClient> fileClient;
#ifdef HAVE_DEVICES
  std::unique_ptr<rfb::DeviceClient> deviceClient;
#endif
  FrameBuffer* framebuffer;       // owned by CConnection

  std::atomic<bool> quit;
  int wakeFd;
  std::mutex lock;
  std::deque<Command> commands;

  int buttons;
  int wantedWidth, wantedHeight, askedWidth, askedHeight;
  double resizedAt;

  double videoAt, tickAt;
  bool jobsReport;
  double jobsAt;

  int lastEncoding;
  unsigned frames, infoFrames;
  double infoAt;
  uint64_t infoBytes;
  uint32_t infoUdpBytes;
  bool touched;
};

#endif
