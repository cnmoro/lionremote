/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef __DEVICEWINDOW_H__
#define __DEVICEWINDOW_H__

#include <functional>
#include <string>

#include <FL/Fl_Window.H>

class Fl_Box;
class Fl_Button;
class DeviceTable;

namespace rfb { class DeviceClient; }

// The window for USB devices: those of this computer above, and those of the
// server below

class DeviceWindow : public Fl_Window {
public:
  DeviceWindow(rfb::DeviceClient* client, const char* server);
  ~DeviceWindow();

  void show() override;
  void resize(int x, int y, int w, int h) override;
  int handle(int event) override;

  void toggle(bool remote);
  void update();

  // Asks for a connection to the server
  std::function<void()> connect;

private:
  void layout();
  void updateSide(bool remote);

  static void handleToggle(Fl_Widget* widget, void* data);
  static void handleRetry(Fl_Widget*, void* data);

  rfb::DeviceClient* client;
  std::string server;
  Fl_Box* titles[2];
  Fl_Box* problems[2];
  DeviceTable* tables[2];
  Fl_Button* buttons[2];
  Fl_Box* status;
  Fl_Button* retryButton;
};

#endif
