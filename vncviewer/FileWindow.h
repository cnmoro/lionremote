/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef __FILEWINDOW_H__
#define __FILEWINDOW_H__

#include <string>

#include <FL/Fl_Window.H>

class Fl_Box;
class Fl_Button;
class Fl_Check_Button;
class Fl_Group;

class FilePane;
class TransferTable;

namespace rfb { class FileClient; }

// The window for file transfers: the files here at the left, those of the
// server at the right, and the transfers below

class FileWindow : public Fl_Window {
public:
  FileWindow(rfb::FileClient* client, const char* server, bool secure);
  ~FileWindow();

  void show() override;
  void resize(int x, int y, int w, int h) override;
  int handle(int event) override;

  // Transfers what is selected in the pane to the directory of the other one
  void transferFrom(FilePane* pane);
  // Files from another program
  void upload(const std::string& path);
  void update();

private:
  void layout();
  void setChanged(bool remote, const std::string& path);

  static void handleSend(Fl_Widget*, void* data);
  static void handleReceive(Fl_Widget*, void* data);
  static void handleCancel(Fl_Widget*, void* data);
  static void handleClear(Fl_Widget*, void* data);
  static void handleAnswer(Fl_Widget* widget, void* data);
  static void handleUpdate(void* data);

  rfb::FileClient* client;
  bool opened;

  FilePane *local, *remote;
  Fl_Button *sendButton, *receiveButton;
  TransferTable* transfers;
  Fl_Box* status;
  Fl_Button *cancelButton, *clearButton;
  Fl_Group* question;
  Fl_Box* questionText;
  Fl_Button *overwriteButton, *skipButton;
  Fl_Check_Button* allButton;

  bool localChanged, remoteChanged;
};

#endif
