/* Copyright 2027 The LionRemote authors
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
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <stdexcept>

#include <gnutls/x509.h>

#include <core/Exception.h>
#include <core/LogWriter.h>
#include <core/string.h>
#include <core/xdgdirs.h>

#include <network/TcpSocket.h>

#include <rdr/FdInStream.h>
#include <rdr/FdOutStream.h>

#include <rfb/CMsgWriter.h>
#include <rfb/CSecurity.h>
#include <rfb/Cursor.h>
#include <rfb/Exception.h>
#include <rfb/MediaCodecDecoder.h>
#include <rfb/PixelBuffer.h>
#include <rfb/ScreenSet.h>
#include <rfb/Security.h>
#include <rfb/VideoProtocol.h>
#include <rfb/VideoUdp.h>
#include <rfb/encodings.h>
#include <rfb/screenTypes.h>

#include "AudioPlayer.h"
#include "Client.h"
#include "Display.h"

static core::LogWriter vlog("Client");

static const int connectTimeoutMs = 10000;

static double nowMs()
{
  using namespace std::chrono;
  return duration<double, std::milli>(
    steady_clock::now().time_since_epoch()).count();
}

// Remembers what changed since the last time it was on the screen

class FrameBuffer : public rfb::ManagedPixelBuffer {
public:
  FrameBuffer(int width, int height, Display* display_, Events* events_)
    : ManagedPixelBuffer(rfb::PixelFormat(32, 24, false, true,
                                          255, 255, 255, 16, 8, 0),
                         width, height),
      display(display_), events(events_) {}

  void commitBufferRW(const core::Rect& r) override
  {
    ManagedPixelBuffer::commitBufferRW(r);
    std::lock_guard<std::mutex> guard(lock);
    damage.assign_union(r);
  }

  bool supportsPresentVideoYuv() const override
  {
    return display && display->videoYuvReady();
  }

  void videoFrameReady() override
  {
    if (events)
      events->frame();
  }

  bool presentVideoYuv(const uint8_t* y, int yStride,
                       const uint8_t* u, int uStride,
                       const uint8_t* v, int vStride,
                       int width, int height,
                       const core::Rect* rects, int count) override
  {
    if (!display)
      return false;
    if (!display->presentYuv(width, height, y, yStride, u, uStride, v, vStride,
                             rects, count))
      return false;
    if (events)
      events->frame();
    return true;
  }

  core::Region takeDamage()
  {
    std::lock_guard<std::mutex> guard(lock);
    core::Region out = damage;
    damage.clear();
    return out;
  }

private:
  Display* display;
  Events* events;
  std::mutex lock;
  core::Region damage;
};

// Brings video to the display. Only its address is known there.

class DisplaySink : public rfb::VideoSink {
public:
  DisplaySink(std::shared_ptr<Display> display_, Events* events_)
    : display(display_), events(events_) {}
  ~DisplaySink() { display->closeVideo(this); }

  ANativeWindow* open(int width, int height) override
  {
    Events* e = events;
    return display->openVideo(this, width, height, [e] { e->frame(); });
  }
  void expect(int64_t time, const core::Region& changed) override
  {
    display->expectVideo(this, time, changed);
  }


private:
  std::shared_ptr<Display> display;
  Events* events;
};

Client::Client(const Options& options_, std::shared_ptr<Display> display_,
               std::unique_ptr<Events> events_)
  : options(options_), display(display_), events(std::move(events_)),
    framebuffer(nullptr), quit(false),
    wakeFd(eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)), buttons(0),
    wantedWidth(0), wantedHeight(0), askedWidth(0), askedHeight(0),
    resizedAt(0), videoAt(0), tickAt(0), jobsReport(false), jobsAt(0),
    lastEncoding(-1), frames(0), infoFrames(0), infoAt(0), infoBytes(0),
    infoUdpBytes(0), touched(false)
{
  setShared(options.shared);

  supportsLocalCursor = true;
  supportsCursorPosition = true;
  supportsDesktopResize = true;
  supportsVideo = options.video;
  videoCodec = options.codec;
  supportsVideoUdp = options.udp;
  frameRate = options.frameRate;
  if (options.video && options.udp &&
      options.codec != rfb::videoCodecLCEVC) {
    videoSink.reset(new DisplaySink(display, events.get()));
    videoDirect.reset(new rfb::MediaCodecStream(videoSink.get()));
  }
  if (options.audio) {
    audio.reset(new AudioPlayer());
    supportsAudio = true;
  }

  supportsFiles = true;
  fileClient.reset(new rfb::FileClient(
    [this](const uint8_t* data, size_t length) {
      if (state() == RFBSTATE_NORMAL)
        writer()->writeFileMessage(data, length);
    }));
  fileClient->allowed = [this] {
    events->filesAllowed(fileClient->serverIsWindows());
  };
  fileClient->changed = [this](bool remote, const std::string& path) {
    if (remote)
      events->fileChanged(path);
  };

#ifdef HAVE_DEVICES
  supportsDevices = true;
  deviceClient.reset(new rfb::DeviceClient());
  deviceClient->changed = [this] { post([this] { reportDevices(); }); };
#endif

  setPreferredEncoding(rfb::encodingTight);
  setQualityLevel(options.quality);
  setCompressLevel(options.compression);
}

Client::~Client()
{
#ifdef HAVE_DEVICES
  deviceClient.reset();
#endif
  // It uses the connection
  fileClient.reset();
  // and this the sink
  videoDirect.reset();
  close();
  ::close(wakeFd);
}

void Client::stop()
{
  uint64_t one = 1;
  quit = true;
  if (write(wakeFd, &one, sizeof(one)) < 0) {}
}

void Client::post(std::function<void()> f)
{
  uint64_t one = 1;
  {
    std::lock_guard<std::mutex> guard(lock);
    commands.push_back({std::move(f), 0, 0, 0});
  }
  if (write(wakeFd, &one, sizeof(one)) < 0) {}
}

void Client::pointer(int x, int y, int mask)
{
  uint64_t one = 1;
  {
    std::lock_guard<std::mutex> guard(lock);
    // Only the last of several moves counts
    if (!commands.empty() && !commands.back().run &&
        commands.back().mask == mask) {
      commands.back().x = x;
      commands.back().y = y;
      return;
    }
    commands.push_back({nullptr, x, y, mask});
  }
  if (write(wakeFd, &one, sizeof(one)) < 0) {}
}

void Client::screen(double refresh, double period, double lead)
{
  post([this, refresh, period, lead] {
    if (videoDirect)
      videoDirect->setScreen(refresh, period, lead);
  });
}

void Client::runCommands()
{
  std::deque<Command> todo;
  uint64_t count;

  if (read(wakeFd, &count, sizeof(count)) < 0) {}
  {
    std::lock_guard<std::mutex> guard(lock);
    todo.swap(commands);
  }
  for (const Command& c : todo) {
    if (c.run) {
      c.run();
    } else if (state() == RFBSTATE_NORMAL && !options.viewOnly) {
      sendPointerEvent(core::Point(c.x, c.y), c.mask);
      buttons = c.mask;
    }
  }
}

// connect() of TcpSocket can take minutes, and can't be interrupted

void Client::connect()
{
  struct addrinfo hints, *list;
  int result, fd = -1, err = 0;

  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  result = getaddrinfo(options.host.c_str(),
                       std::to_string(options.port).c_str(), &hints, &list);
  if (result != 0)
    throw core::getaddrinfo_error("Failed to find the server", result);

  for (struct addrinfo* ai = list; ai && fd < 0 && !quit; ai = ai->ai_next) {
    fd = socket(ai->ai_family, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) {
      err = errno;
      continue;
    }
    err = ::connect(fd, ai->ai_addr, ai->ai_addrlen) == 0 ? 0 : errno;
    if (err == EINPROGRESS) {
      double end = nowMs() + connectTimeoutMs;
      err = ETIMEDOUT;
      while (!quit && nowMs() < end) {
        struct pollfd fds[2] = { { fd, POLLOUT, 0 }, { wakeFd, POLLIN, 0 } };
        uint64_t count;
        poll(fds, 2, (int)(end - nowMs()) + 1);
        if (fds[1].revents && read(wakeFd, &count, sizeof(count)) < 0) {}
        if (fds[0].revents) {
          socklen_t len = sizeof(err);
          getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
          break;
        }
      }
    }
    if (err != 0) {
      ::close(fd);
      fd = -1;
    }
  }
  freeaddrinfo(list);
  if (quit) {
    if (fd >= 0)
      ::close(fd);
    throw rfb::auth_cancelled();
  }
  if (fd < 0)
    throw core::socket_error("Failed to connect", err);

  fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
  // A phone changes networks without any goodbye. Find out soon.
  int on = 1, idle = 10, interval = 5, probes = 3, timeout = 20000;
  setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof(interval));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &probes, sizeof(probes));
  setsockopt(fd, IPPROTO_TCP, TCP_USER_TIMEOUT, &timeout, sizeof(timeout));

  sock.reset(new network::TcpSocket(fd));
}

void Client::run()
{
  CloseReason reason = closeNotReached;
  std::string text;

  try {
    connect();
    reason = closeFailed;
    setServerName(options.serverName.c_str());
    setStreams(&sock->inStream(), &sock->outStream());
    initialiseProtocol();
    loop();
    reason = closeCancelled;
  } catch (rfb::auth_cancelled&) {
    reason = closeCancelled;
  } catch (rfb::auth_error& e) {
    reason = closeRefused;
    text = e.what();
  } catch (std::exception& e) {
    if (state() == RFBSTATE_NORMAL)
      reason = closeLost;
    text = e.what();
  }
  if (quit)
    reason = closeCancelled;
  if (!text.empty())
    vlog.error("%s", text.c_str());

  videoUdp.reset();
  videoDirect.reset();
  if (audio)
    audio->stop();
  close();
  events->closed(reason, text.c_str());
}

void Client::loop()
{
  while (!quit) {
    bool more = false;
    double start = nowMs(), now;
    int timeout = -1;

    getOutStream()->cork(true);
    runCommands();
    for (;;) {
      sock->outStream().flush();
      more = processMsg();
      if (!more || quit || nowMs() - start > 4)
        break;
    }
    if (quit)
      break;

    now = nowMs();
    if (videoUdp) {
      bool active = now - videoAt < 500;
      if (now - tickAt >= (active ? 4.5 : 30)) {
        videoUdp->tick();
        tickAt = now;
      }
      playSound();
      if (drawVideo()) {
        videoAt = now;
        frames++;
        present();
      }
      // There is no need to keep the phone awake while nothing happens
      timeout = now - videoAt < 500 ? 5 : 40;
    }

    fileClient->poll();
    reportJobs(now);
    if (fileClient->busy())
      timeout = 2;
    else if (jobsReport)
      timeout = timeout < 0 ? 100 : timeout;

    if (wantedWidth) {
      tryResize();
      if (wantedWidth && server.supportsSetDesktopSize && timeout < 0)
        timeout = 100;
    }

    getOutStream()->cork(false);
    if (wait(more ? 0 : timeout))
      videoUdp->receive();
  }

  if (state() == RFBSTATE_NORMAL) {
    releaseAllKeys();
    if (buttons)
      sendPointerEvent(core::Point(0, 0), 0);
    sock->outStream().flush();
  }
}

// Returns true if there is something for UDP

bool Client::wait(int timeout)
{
  struct pollfd fds[3];
  int count = 2;

  fds[0].fd = sock->getFd();
  fds[0].events = POLLIN;
  if (sock->outStream().hasBufferedData())
    fds[0].events |= POLLOUT;
  fds[1].fd = wakeFd;
  fds[1].events = POLLIN;
  fds[2].revents = 0;
  if (videoUdp) {
    fds[2].fd = videoUdp->getFd();
    fds[2].events = POLLIN;
    count++;
  }
  if (poll(fds, count, timeout) <= 0)
    return false;
  return videoUdp && fds[2].revents != 0;
}

void Client::present()
{
  core::Region damage = framebuffer->takeDamage();

  if (damage.is_empty())
    return;
  display->update(damage, framebuffer);
  events->frame();
}

void Client::key(bool down, int systemCode, uint32_t keyCode, uint32_t keySym)
{
  if (state() != RFBSTATE_NORMAL || options.viewOnly)
    return;
  if (down)
    sendKeyPress(systemCode, keyCode, keySym);
  else
    sendKeyRelease(systemCode);
}

void Client::resize(int width, int height)
{
  wantedWidth = width;
  wantedHeight = height;
}

void Client::tryResize()
{
  rfb::ScreenSet layout;

  if (options.viewOnly) {
    wantedWidth = 0;
    return;
  }
  // It might just not have told us yet, so this stays
  if (state() != RFBSTATE_NORMAL || !server.supportsSetDesktopSize)
    return;
  if (nowMs() - resizedAt < 100)
    return;

  int w = wantedWidth, h = wantedHeight;
  wantedWidth = wantedHeight = 0;
  if ((w == server.width() && h == server.height()) ||
      (w == askedWidth && h == askedHeight))
    return;

  layout = server.screenLayout();
  if (layout.num_screens() == 0)
    layout.add_screen(rfb::Screen());
  while (layout.num_screens() > 1) {
    rfb::ScreenSet::iterator second = layout.begin();
    ++second;
    layout.remove_screen(second->id);
  }
  layout.begin()->dimensions = core::Rect(0, 0, w, h);
  askedWidth = w;
  askedHeight = h;
  resizedAt = nowMs();
  requestScreenLayout(w, h, layout);
}

void Client::askInfo()
{
  double now = nowMs();
  std::string text;
  uint64_t bytes;
  uint32_t udpBytes;
  bool video;

  if (state() != RFBSTATE_NORMAL)
    return;
  bytes = sock->inStream().pos();
  udpBytes = videoUdp ? videoUdp->received() : 0;
  video = videoUdp && now - videoAt < 3000;
  text = core::format("%s\n%d x %d\n%s\n%s\n", server.name(),
                      server.width(), server.height(),
                      rfb::secTypeName(csecurity->getType()),
                      video ? "Video" : lastEncoding < 0 ? "" :
                        rfb::encodingName(lastEncoding));
  text += video ? "UDP" : "TCP";
  text += core::format("\n%.0f\n%.0f",
                       (frames - infoFrames) * 1000 / (now - infoAt),
                       (bytes - infoBytes + (uint32_t)(udpBytes - infoUdpBytes)) *
                         8 / (now - infoAt));
  infoFrames = frames;
  infoBytes = bytes;
  infoUdpBytes = udpBytes;
  infoAt = now;
  events->info(text.c_str());
}

void Client::getUserPasswd(std::string* user, std::string* password)
{
  if (!events->askPassword(user, password))
    throw rfb::auth_cancelled();
}

bool Client::verifyCertificate(unsigned status, const uint8_t* certificate,
                               size_t length)
{
  const unsigned allowed =
    GNUTLS_CERT_INVALID | GNUTLS_CERT_SIGNER_NOT_FOUND |
    GNUTLS_CERT_SIGNER_NOT_CA | GNUTLS_CERT_NOT_ACTIVATED |
    GNUTLS_CERT_EXPIRED | GNUTLS_CERT_INSECURE_ALGORITHM |
    GNUTLS_CERT_UNEXPECTED_OWNER;
  gnutls_datum_t cert, text;
  gnutls_x509_crt_t crt;
  std::string path, info;
  int known;

  if (status & ~allowed)
    throw std::runtime_error("The certificate of the server is invalid");

  path = core::getvncstatedir();
  core::mkdir_p(path.c_str(), 0700);
  path += "/x509_known_hosts";
  cert.data = (uint8_t*)certificate;
  cert.size = length;
  known = gnutls_verify_stored_pubkey(path.c_str(), nullptr,
                                      getServerName(), nullptr,
                                      GNUTLS_CRT_X509, &cert, 0);
  if (known == GNUTLS_E_SUCCESS)
    return true;

  gnutls_x509_crt_init(&crt);
  if (gnutls_x509_crt_import(crt, &cert, GNUTLS_X509_FMT_DER) == 0 &&
      gnutls_x509_crt_print(crt, GNUTLS_CRT_PRINT_ONELINE, &text) == 0) {
    info = (const char*)text.data;
    gnutls_free(text.data);
  }
  gnutls_x509_crt_deinit(crt);

  if (!events->verify(known == GNUTLS_E_CERTIFICATE_KEY_MISMATCH ?
                        verifyChangedCertificate : verifyNewCertificate,
                      status, info.c_str()))
    throw rfb::auth_cancelled();

  if (gnutls_store_pubkey(path.c_str(), nullptr, getServerName(), nullptr,
                          GNUTLS_CRT_X509, &cert, 0, 0))
    vlog.error("Failed to remember the certificate");
  return true;
}

bool Client::verifyHostKey(const uint8_t* /*key*/, size_t /*length*/,
                           const char* fingerprint)
{
  if (!events->verify(::verifyHostKey, 0, fingerprint))
    throw rfb::auth_cancelled();
  return true;
}

void Client::initDone()
{
  if (display)
    display->clearVideo();
  resizeFramebuffer();
  setPF(framebuffer->getPF());
  infoAt = nowMs();
  events->connected(server.name(), server.width(), server.height(),
                    isSecure());
}

void Client::resizeFramebuffer()
{
  FrameBuffer* bigger;

  if (framebuffer && framebuffer->width() == server.width() &&
      framebuffer->height() == server.height())
    return;
  bigger = new FrameBuffer(server.width(), server.height(), display.get(), events.get());
  if (framebuffer) {
    core::Rect r = framebuffer->getRect().intersect(bigger->getRect());
    const uint8_t* data;
    int stride;
    data = framebuffer->getBuffer(r, &stride);
    bigger->imageRect(r, data, stride);
    bigger->takeDamage();
  }
  framebuffer = bigger;
  setFramebuffer(bigger);
  display->resize(server.width(), server.height());
  events->resized(server.width(), server.height());
}

void Client::setExtendedDesktopSize(unsigned reason, unsigned result, int w,
                                    int h, const rfb::ScreenSet& layout)
{
  CConnection::setExtendedDesktopSize(reason, result, w, h, layout);
  // Someone else has changed it, so what we asked for can be asked again
  if (reason != rfb::reasonClient)
    askedWidth = askedHeight = 0;
}

void Client::setCursor(int width, int height, const core::Point& hotspot,
                       const uint8_t* data)
{
  CConnection::setCursor(width, height, hotspot, data);
  display->setCursor(width, height, hotspot.x, hotspot.y, data);
  events->cursorShape(width, height, hotspot.x, hotspot.y, data);
  events->frame();
}

void Client::setCursorPos(const core::Point& pos)
{
  events->cursorMoved(pos.x, pos.y);
}

void Client::bell()
{
  events->bell();
}

void Client::framebufferUpdateEnd()
{
  CConnection::framebufferUpdateEnd();
  // There are empty ones, that only keep the connection going
  if (touched && nowMs() - videoAt > 500)
    frames++;
  touched = false;
  present();
}

bool Client::dataRect(const core::Rect& r, int encoding)
{
  if (encoding != rfb::encodingCopyRect)
    lastEncoding = encoding;
  touched = true;
  return CConnection::dataRect(r, encoding);
}

void Client::handleClipboardRequest()
{
  events->clipboardRequested();
}

void Client::handleClipboardAnnounce(bool available)
{
  if (available && !options.viewOnly)
    requestClipboard();
}

void Client::handleClipboardData(const char* data)
{
  events->clipboard(data);
}

void Client::handleAudioBegin()
{
  if (audio)
    audio->start();
}

void Client::handleAudioEnd()
{
  if (audio)
    audio->stop();
}

void Client::handleAudioData(const uint8_t* data, size_t length)
{
  if (audio)
    audio->play(data, length);
}

void Client::videoUdpOffer(const rfb::VideoUdpOffer& offer)
{
  if (!options.udp || videoUdp)
    return;
  try {
    videoUdp.reset(new rfb::VideoUdpClient(sock->getFd(), offer));
    videoUdp->tick();
    videoAt = nowMs();
  } catch (std::exception& e) {
    // It also works without
    vlog.info("%s", e.what());
  }
}

#ifdef HAVE_DEVICES
void Client::deviceOffer(const rfb::DeviceOffer& offer)
{
  deviceClient->setOffer(offer);
}

void Client::connectDevices()
{
  deviceClient->connect(sock->getFd());
  reportDevices();
}

void Client::forwardDevice(bool start, const std::string& id)
{
  std::shared_ptr<rfb::DeviceForwarder> forwarder = deviceClient->forwarder();

  if (!forwarder)
    return;
  if (start)
    forwarder->start(false, id);
  else
    forwarder->stop(false, id);
}

void Client::reportDevices()
{
  std::string problem;
  rfb::DeviceClient::State state = deviceClient->state(&problem);
  std::shared_ptr<rfb::DeviceForwarder> forwarder = deviceClient->forwarder();
  std::vector<rfb::DeviceForwarder::Device> devices;

  if (state == rfb::DeviceClient::Connected && forwarder) {
    rfb::DeviceForwarder::Side there = forwarder->side(true);
    devices = forwarder->side(false).devices;
    if (!there.receives)
      problem = there.receiveProblem;
  }
  events->devices(state, problem, devices);
}
#endif

void Client::fileMessage(const uint8_t* data, size_t length)
{
  fileClient->message(data, length);
}

void Client::reportJobs(double now)
{
  bool active = false;

  if (!jobsReport || now - jobsAt < 100)
    return;
  for (const rfb::FileClient::JobPtr& job : fileClient->jobs())
    active = active || job->state == rfb::FileClient::Job::Queued ||
             job->state == rfb::FileClient::Job::Running ||
             job->state == rfb::FileClient::Job::Asking;
  jobsAt = now;
  jobsReport = active;
  events->fileJobs(fileClient->jobs());
}
