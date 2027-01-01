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

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <algorithm>

#include <FL/Fl.H>
#include <FL/Fl_Box.H>
#include <FL/Fl_Button.H>
#include <FL/Fl_Check_Button.H>
#include <FL/Fl_Group.H>
#include <FL/Fl_Input.H>
#include <FL/Fl_Table_Row.H>
#include <FL/fl_ask.H>
#include <FL/fl_draw.H>

#include <core/i18n.h>
#include <core/string.h>

#include <rfb/FileTransfer.h>

#include "FileWindow.h"
#include "fltk/layout.h"
#include "fltk/util.h"

using namespace rfb;

typedef FileClient::Job Job;

static const double UPDATE_INTERVAL = 0.2;
static const int ROW_HEIGHT = 22;

static std::string sizeText(uint64_t size)
{
  if (size < 1024)
    return core::format("%d B", (int)size);
  return core::iecPrefix(size, "B", 3);
}

static std::string timeText(int64_t t)
{
  time_t value = t;
  struct tm* tm;
  char buffer[64];

  if (t == 0 || (tm = localtime(&value)) == nullptr ||
      strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M", tm) == 0)
    return "";
  return buffer;
}

// A table with a cell drawn the same way everywhere

class TextTable : public Fl_Table_Row {
public:
  TextTable(int columns)
    : Fl_Table_Row(0, 0, 100, 100)
  {
    box(FL_THIN_DOWN_BOX);
    color(FL_BACKGROUND2_COLOR);
    cols(columns);
    col_header(1);
    col_header_height(ROW_HEIGHT);
    col_resize(1);
    row_height_all(ROW_HEIGHT);
    end();
  }

  void setRows(int count)
  {
    rows(count);
    row_height_all(ROW_HEIGHT);
  }

  // Gives the first column what the others leave
  void fit()
  {
    int left = w() - Fl::scrollbar_size() - 4;
    for (int i = 1; i < cols(); i++)
      left -= col_width(i);
    if (left < 80)
      left = 80;
    if (left != col_width(0))
      col_width(0, left);
  }

  void resize(int x, int y, int w, int h) override
  {
    Fl_Table_Row::resize(x, y, w, h);
    fit();
  }

  int handle(int event) override
  {
    int ret = Fl_Table_Row::handle(event);
    // It doesn't always get a partial redraw right
    if (event == FL_PUSH || event == FL_DRAG || event == FL_RELEASE ||
        event == FL_KEYBOARD || event == FL_MOUSEWHEEL)
      redraw();
    return ret;
  }

protected:
  virtual std::string header(int column) = 0;
  virtual std::string text(int row, int column) = 0;
  virtual Fl_Align alignment(int /*column*/) { return FL_ALIGN_LEFT; }
  virtual Fl_Font font(int /*row*/) { return FL_HELVETICA; }
  virtual double progress(int /*row*/, int /*column*/) { return -1; }

  void draw_cell(TableContext context, int row, int column,
                 int x, int y, int w, int h) override
  {
    std::string label;

    switch (context) {
    case CONTEXT_STARTPAGE:
      fl_font(FL_HELVETICA, FL_NORMAL_SIZE);
      break;

    case CONTEXT_COL_HEADER:
      fl_push_clip(x, y, w, h);
      fl_draw_box(FL_THIN_UP_BOX, x, y, w, h, FL_BACKGROUND_COLOR);
      fl_color(FL_FOREGROUND_COLOR);
      fl_font(FL_HELVETICA, FL_NORMAL_SIZE);
      label = header(column);
      fl_draw(label.c_str(), x + 5, y, w - 10, h, FL_ALIGN_LEFT, nullptr, 0);
      fl_pop_clip();
      break;

    case CONTEXT_CELL: {
      bool selected = row_selected(row);
      Fl_Color background = selected ? FL_SELECTION_COLOR : color();
      double done = progress(row, column);

      fl_push_clip(x, y, w, h);
      fl_color(background);
      fl_rectf(x, y, w, h);
      if (done >= 0) {
        fl_color(fl_color_average(FL_SELECTION_COLOR, background, 0.35));
        fl_rectf(x + 2, y + 3, (int)((w - 4) * done), h - 6);
      }
      fl_color(fl_contrast(FL_FOREGROUND_COLOR, background));
      fl_font(font(row), FL_NORMAL_SIZE);
      label = text(row, column);
      fl_draw(label.c_str(), x + 5, y, w - 10, h,
              alignment(column) | FL_ALIGN_CLIP, nullptr, 0);
      fl_pop_clip();
      break;
    }

    default:
      break;
    }
  }
};

// The files of one side

class FileTable : public TextTable {
public:
  FileTable(FilePane* pane_)
    : TextTable(3), sortColumn(0), sortDown(false), pane(pane_)
  {
    col_width(1, 80);
    col_width(2, 145);
    type(SELECT_MULTI);
    when(FL_WHEN_RELEASE);
    callback(handleEvent, this);
  }

  void set(const std::vector<files::Entry>& entries_)
  {
    entries = entries_;
    sort();
  }

  void sort();

  std::vector<files::Entry> entries;
  int sortColumn;
  bool sortDown;

protected:
  std::string header(int column) override
  {
    std::string label = column == 0 ? _("Name") :
                        column == 1 ? _("Size") : _("Changed");
    if (column == sortColumn)
      label += sortDown ? " \xe2\x96\xbe" : " \xe2\x96\xb4";
    return label;
  }

  std::string text(int row, int column) override
  {
    if (row >= (int)entries.size())
      return "";
    const files::Entry& entry = entries[row];
    switch (column) {
    case 0:
      return entry.type == files::EntryDirectory ? entry.name + "/" :
                                                   entry.name;
    case 1:
      return entry.type == files::EntryFile ? sizeText(entry.size) : "";
    default:
      return timeText(entry.mtime);
    }
  }

  Fl_Align alignment(int column) override
  {
    return column == 1 ? FL_ALIGN_RIGHT : FL_ALIGN_LEFT;
  }

  Fl_Font font(int row) override
  {
    return row < (int)entries.size() &&
           entries[row].type == files::EntryDirectory ?
           FL_HELVETICA_BOLD : FL_HELVETICA;
  }

  int handle(int event) override;

private:
  static void handleEvent(Fl_Widget*, void* data);

  FilePane* pane;
};

class FilePane : public Fl_Group {
public:
  FilePane(FileWindow* window_, FileClient* client_, bool remote_,
           const char* title_)
    : Fl_Group(0, 0, 100, 100), window(window_), client(client_),
      remote(remote_)
  {
    title = new Fl_Box(0, 0, 10, 10);
    title->copy_label(fltk_escape(title_).c_str());
    title->labelfont(FL_BOLD);
    title->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE | FL_ALIGN_CLIP);

    upButton = addButton(_("Up"), handleUp);
    homeButton = addButton(_("Home"), handleHome);
    path = new Fl_Input(0, 0, 10, 10);
    path->when(FL_WHEN_ENTER_KEY | FL_WHEN_NOT_CHANGED);
    path->callback(handlePath, this);
    refreshButton = addButton(_("Refresh"), handleRefresh);

    table = new FileTable(this);

    createButton = addButton(_("New folder"), handleCreate);
    renameButton = addButton(_("Rename"), handleRename);
    deleteButton = addButton(_("Delete"), handleDelete);
    status = new Fl_Box(0, 0, 10, 10);
    status->align(FL_ALIGN_RIGHT | FL_ALIGN_INSIDE | FL_ALIGN_CLIP);

    resizable(nullptr);
    end();
  }

  void resize(int x, int y, int w, int h) override
  {
    Fl_Widget::resize(x, y, w, h);

    title->resize(x, y, w, 20);
    y += 20 + TIGHT_MARGIN;
    h -= 20 + TIGHT_MARGIN;

    upButton->position(x, y);
    homeButton->position(upButton->x() + upButton->w() + TIGHT_MARGIN, y);
    refreshButton->position(x + w - refreshButton->w(), y);
    path->resize(homeButton->x() + homeButton->w() + TIGHT_MARGIN, y + 1,
                 refreshButton->x() - homeButton->x() - homeButton->w() -
                   TIGHT_MARGIN * 2, INPUT_HEIGHT);

    table->resize(x, y + BUTTON_HEIGHT + TIGHT_MARGIN, w,
                  h - BUTTON_HEIGHT * 2 - TIGHT_MARGIN * 2);

    y += h - BUTTON_HEIGHT;
    createButton->position(x, y);
    renameButton->position(createButton->x() + createButton->w() +
                           TIGHT_MARGIN, y);
    deleteButton->position(renameButton->x() + renameButton->w() +
                           TIGHT_MARGIN, y);
    int left = deleteButton->x() + deleteButton->w() + TIGHT_MARGIN;
    status->resize(left, y, x + w - left, BUTTON_HEIGHT);
    redraw();
  }

  int handle(int event) override
  {
    // Files that are dropped here from another program
    switch (event) {
    case FL_DND_ENTER:
    case FL_DND_DRAG:
    case FL_DND_LEAVE:
    case FL_DND_RELEASE:
      return remote;
    case FL_PASTE:
      if (!remote)
        return 0;
      dropped(Fl::event_text());
      return 1;
    }
    return Fl_Group::handle(event);
  }

  void open(const std::string& target)
  {
    client->list(remote, target,
                 [this](const std::string& error,
                                const std::string& real,
                                const std::vector<files::Entry>& entries) {
      if (!error.empty()) {
        showError(error);
        path->value(directory.c_str());
        return;
      }
      bool same = real == directory;
      int row = table->row_position();
      directory = real;
      path->value(directory.c_str());
      table->set(entries);
      table->row_position(same ? row : 0);
      updateStatus();
    });
  }

  void refresh() { open(directory); }

  std::vector<files::Entry> selected()
  {
    std::vector<files::Entry> out;
    for (size_t i = 0; i < table->entries.size(); i++) {
      if (table->row_selected(i))
        out.push_back(table->entries[i]);
    }
    return out;
  }

  // A double click
  void activate(int row)
  {
    if (row < 0 || row >= (int)table->entries.size())
      return;
    const files::Entry& entry = table->entries[row];
    if (entry.type == files::EntryDirectory)
      open(files::join(directory, entry.name));
    else
      window->transferFrom(this);
  }

  void updateStatus()
  {
    std::vector<files::Entry> chosen = selected();
    uint64_t size = 0;
    status->labelcolor(FL_FOREGROUND_COLOR);
    status->tooltip(nullptr);
    if (chosen.empty()) {
      status->copy_label(core::format(_("%d items"),
                                      (int)table->entries.size()).c_str());
      return;
    }
    for (const files::Entry& entry : chosen)
      size += entry.size;
    status->copy_label(core::format(_("%d selected, %s"), (int)chosen.size(),
                                    sizeText(size).c_str()).c_str());
  }

  void showError(const std::string& error)
  {
    // Not a dialog, as this can be in the middle of reading a message from
    // the server
    status->labelcolor(FL_RED);
    status->copy_label(fltk_escape(error).c_str());
    status->copy_tooltip(error.c_str());
  }

  void removeSelected()
  {
    std::vector<files::Entry> chosen = selected();
    std::string what;

    if (chosen.empty())
      return;
    what = chosen.size() == 1 ? "\"" + chosen[0].name + "\"" :
           core::format(_("%d items"), (int)chosen.size());
    fl_message_title(_("File transfer"));
    if (fl_choice(remote ?
                  _("Delete %s on the server? This can't be undone.") :
                  _("Delete %s on this computer? This can't be undone."),
                  nullptr, _("Cancel"), _("Delete"), what.c_str()) != 2)
      return;

    size_t left = chosen.size();
    for (const files::Entry& entry : chosen) {
      bool last = --left == 0;
      client->remove(remote, files::join(directory, entry.name),
                     [this, last](const std::string& error) {
                       if (!error.empty())
                         showError(error);
                       if (last)
                         refresh();
                     });
    }
  }

  std::string directory;

private:
  Fl_Button* addButton(const char* label, Fl_Callback* action)
  {
    Fl_Button* button = new Fl_Button(0, 0, gui_str_len(label) + 20,
                                      BUTTON_HEIGHT, label);
    button->callback(action, this);
    return button;
  }

  void dropped(const char* text);

  // Whether the name is fine for this side
  bool checkName(const char* name)
  {
    if (!name)
      return false;
    if (files::validName(name) &&
        files::safeName(name, remote ? client->serverIsWindows() :
                                       files::isWindows) == name)
      return true;
    showError(_("This name can't be used"));
    return false;
  }

  FileWindow* window;
  FileClient* client;
  bool remote;

  Fl_Box *title, *status;
  Fl_Button *upButton, *homeButton, *refreshButton;
  Fl_Button *createButton, *renameButton, *deleteButton;
  Fl_Input* path;
  FileTable* table;

  static void handleUp(Fl_Widget*, void* data)
  {
    FilePane* self = (FilePane*)data;
    self->open(files::parent(self->directory));
  }

  static void handleHome(Fl_Widget*, void* data)
  {
    ((FilePane*)data)->open("");
  }

  static void handlePath(Fl_Widget*, void* data)
  {
    FilePane* self = (FilePane*)data;
    self->open(self->path->value());
  }

  static void handleRefresh(Fl_Widget*, void* data)
  {
    ((FilePane*)data)->refresh();
  }

  static void handleCreate(Fl_Widget*, void* data)
  {
    FilePane* self = (FilePane*)data;
    fl_message_title(_("File transfer"));
    const char* name = fl_input("%s", "", _("Name of the new folder:"));
    if (!self->checkName(name))
      return;
    self->client->makeDirectory(self->remote,
                                files::join(self->directory, name),
                                self->finished());
  }

  static void handleRename(Fl_Widget*, void* data)
  {
    FilePane* self = (FilePane*)data;
    std::vector<files::Entry> chosen = self->selected();
    if (chosen.size() != 1) {
      self->showError(_("Select one file or folder to rename"));
      return;
    }
    fl_message_title(_("File transfer"));
    const char* name = fl_input("%s", chosen[0].name.c_str(),
                                _("New name:"));
    if (!self->checkName(name) || chosen[0].name == name)
      return;
    self->client->rename(self->remote,
                         files::join(self->directory, chosen[0].name),
                         files::join(self->directory, name),
                         self->finished());
  }

  static void handleDelete(Fl_Widget*, void* data)
  {
    ((FilePane*)data)->removeSelected();
  }

  FileClient::Finished finished()
  {
    return [this](const std::string& error) {
      if (!error.empty())
        showError(error);
      refresh();
    };
  }
};

// What a drop has differs: URIs on X11, and paths elsewhere

void FilePane::dropped(const char* text)
{
  for (std::string line : core::split(text, '\n')) {
    while (!line.empty() && (line[line.size() - 1] == '\r' ||
                             line[line.size() - 1] == '\0'))
      line.resize(line.size() - 1);
    if (line.compare(0, 7, "file://") == 0) {
      std::string path;
      size_t pos = line.find('/', 7);
      if (pos == std::string::npos)
        continue;
      for (; pos < line.size(); pos++) {
        unsigned value;
        if (line[pos] == '%' && pos + 2 < line.size() &&
            sscanf(line.c_str() + pos + 1, "%2x", &value) == 1) {
          path += (char)value;
          pos += 2;
        } else {
          path += line[pos];
        }
      }
      line = path;
    }
    if (!line.empty())
      window->upload(line);
  }
}

void FileTable::sort()
{
  int column = sortColumn;
  bool down = sortDown;

  std::sort(entries.begin(), entries.end(),
            [column, down](const files::Entry& a, const files::Entry& b) {
    bool aDir = a.type == files::EntryDirectory;
    bool bDir = b.type == files::EntryDirectory;
    if (aDir != bDir)
      return aDir;
    const files::Entry& x = down ? b : a;
    const files::Entry& y = down ? a : b;
    if (column == 1 && x.size != y.size)
      return x.size < y.size;
    if (column == 2 && x.mtime != y.mtime)
      return x.mtime < y.mtime;
    int order = fl_utf_strcasecmp(x.name.c_str(), y.name.c_str());
    return order != 0 ? order < 0 : x.name < y.name;
  });
  select_all_rows(0);
  setRows(entries.size());
  fit();
  redraw();
}

int FileTable::handle(int event)
{
  int ret;

  if (event == FL_KEYBOARD && Fl::focus() == this) {
    switch (Fl::event_key()) {
    case FL_Delete:
      pane->removeSelected();
      return 1;
    case FL_BackSpace:
      pane->open(files::parent(pane->directory));
      return 1;
    case FL_Enter:
    case FL_KP_Enter:
      for (int i = 0; i < rows(); i++) {
        if (row_selected(i)) {
          pane->activate(i);
          break;
        }
      }
      return 1;
    }
  }

  ret = TextTable::handle(event);
  if (event == FL_RELEASE || event == FL_DRAG || event == FL_KEYBOARD)
    pane->updateStatus();
  return ret;
}

void FileTable::handleEvent(Fl_Widget*, void* data)
{
  FileTable* self = (FileTable*)data;

  if (self->callback_context() == CONTEXT_COL_HEADER) {
    // The end of changing a width also gets here
    if (!Fl::event_is_click())
      return;
    int column = self->callback_col();
    self->sortDown = column == self->sortColumn && !self->sortDown;
    self->sortColumn = column;
    self->sort();
  } else if (self->callback_context() == CONTEXT_CELL &&
             Fl::event_button() == FL_LEFT_MOUSE && Fl::event_clicks()) {
    Fl::event_clicks(0);
    self->pane->activate(self->callback_row());
  }
}

// The transfers

class TransferTable : public TextTable {
public:
  TransferTable(FileClient* client_)
    : TextTable(3), client(client_)
  {
    col_width(1, 90);
    col_width(2, 220);
    type(SELECT_MULTI);
  }

protected:
  std::string header(int column) override
  {
    return column == 0 ? _("Transfer") : column == 1 ? _("Size") :
                                                       _("Progress");
  }

  std::string text(int row, int column) override
  {
    if (row >= (int)client->jobs().size())
      return "";
    const Job& job = *client->jobs()[row];
    switch (column) {
    case 0:
      return std::string(job.upload ? "\xe2\x86\x92 " : "\xe2\x86\x90 ") +
             job.to;
    case 1:
      return job.directory ? "" : sizeText(job.size);
    }
    switch (job.state) {
    case Job::Queued:
      return _("Waiting");
    case Job::Running:
      return job.size ? core::format("%d%%",
                                     (int)(job.done * 100 / job.size)) :
                        _("Starting");
    case Job::Asking:
      return _("Already exists");
    case Job::Done:
      return _("Done");
    case Job::Skipped:
      return core::format(_("Skipped: %s"), job.error.c_str());
    case Job::Cancelled:
      return _("Cancelled");
    default:
      return job.error;
    }
  }

  Fl_Align alignment(int column) override
  {
    return column == 1 ? FL_ALIGN_RIGHT : FL_ALIGN_LEFT;
  }

  double progress(int row, int column) override
  {
    if (column != 2 || row >= (int)client->jobs().size())
      return -1;
    const Job& job = *client->jobs()[row];
    if (job.state != Job::Running || !job.size)
      return -1;
    return std::min(1.0, (double)job.done / job.size);
  }

private:
  FileClient* client;
};

FileWindow::FileWindow(FileClient* client_, const char* server, bool secure)
  : Fl_Window(960, 640), client(client_), opened(false),
    localChanged(false), remoteChanged(false)
{
  std::string title = server;

  copy_label(core::format(_("Files - %s - LionRemote"), server).c_str());
  size_range(640, 420);

  // No passwords are at risk, but it is good to know
  if (!secure)
    title += std::string(" (") + _("not encrypted") + ")";

  local = new FilePane(this, client, false, _("This computer"));
  remote = new FilePane(this, client, true, title.c_str());

  sendButton = new Fl_Button(0, 0, 80, BUTTON_HEIGHT, _("Send @->"));
  sendButton->callback(handleSend, this);
  receiveButton = new Fl_Button(0, 0, 80, BUTTON_HEIGHT, _("@<- Receive"));
  receiveButton->callback(handleReceive, this);

  transfers = new TransferTable(client);

  question = new Fl_Group(0, 0, 100, BUTTON_HEIGHT);
  questionText = new Fl_Box(0, 0, 10, BUTTON_HEIGHT);
  questionText->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE | FL_ALIGN_CLIP);
  questionText->labelfont(FL_BOLD);
  allButton = new Fl_Check_Button(0, 0, gui_str_len(_("For all")) + 30,
                                  BUTTON_HEIGHT, _("For all"));
  overwriteButton = new Fl_Button(0, 0, gui_str_len(_("Overwrite")) + 20,
                                  BUTTON_HEIGHT, _("Overwrite"));
  overwriteButton->callback(handleAnswer, this);
  skipButton = new Fl_Button(0, 0, gui_str_len(_("Skip")) + 20,
                             BUTTON_HEIGHT, _("Skip"));
  skipButton->callback(handleAnswer, this);
  question->resizable(nullptr);
  question->end();
  question->hide();

  status = new Fl_Box(0, 0, 10, BUTTON_HEIGHT);
  status->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE | FL_ALIGN_CLIP);
  cancelButton = new Fl_Button(0, 0, gui_str_len(_("Cancel")) + 20,
                               BUTTON_HEIGHT, _("Cancel"));
  cancelButton->tooltip(_("Cancels the selected transfers, or all of them"));
  cancelButton->callback(handleCancel, this);
  clearButton = new Fl_Button(0, 0, gui_str_len(_("Clear finished")) + 20,
                              BUTTON_HEIGHT, _("Clear finished"));
  clearButton->callback(handleClear, this);

  resizable(nullptr);
  end();
  layout();

  client->changed = [this](bool remoteSide, const std::string& path) {
    setChanged(remoteSide, path);
  };
}

FileWindow::~FileWindow()
{
  client->changed = nullptr;
  Fl::remove_timeout(handleUpdate, this);
}

void FileWindow::show()
{
  Fl_Window::show();
  if (!opened) {
    opened = true;
    local->open("");
    remote->open("");
  }
  if (!Fl::has_timeout(handleUpdate, this))
    Fl::add_timeout(UPDATE_INTERVAL, handleUpdate, this);
}

int FileWindow::handle(int event)
{
  // Escape shouldn't close it by accident
  if (event == FL_SHORTCUT && Fl::event_key() == FL_Escape)
    return 1;
  return Fl_Window::handle(event);
}

void FileWindow::resize(int x, int y, int w, int h)
{
  Fl_Window::resize(x, y, w, h);
  layout();
}

void FileWindow::layout()
{
  const int middle = std::max(gui_str_len(_("Receive")), 60) + 40;
  int transfersHeight = h() / 4;
  int bottom = h() - INNER_MARGIN - BUTTON_HEIGHT;
  int transfersY = bottom - TIGHT_MARGIN - transfersHeight;
  int questionY = transfersY;
  int paneHeight, paneWidth;

  if (question->visible())
    questionY -= BUTTON_HEIGHT + TIGHT_MARGIN;
  paneHeight = questionY - INNER_MARGIN * 2;
  paneWidth = (w() - INNER_MARGIN * 4 - middle) / 2;

  local->resize(INNER_MARGIN, INNER_MARGIN, paneWidth, paneHeight);
  remote->resize(w() - INNER_MARGIN - paneWidth, INNER_MARGIN,
                 paneWidth, paneHeight);
  sendButton->resize(INNER_MARGIN * 2 + paneWidth,
                     INNER_MARGIN + paneHeight / 2 - BUTTON_HEIGHT,
                     middle, BUTTON_HEIGHT);
  receiveButton->resize(sendButton->x(),
                        sendButton->y() + BUTTON_HEIGHT + TIGHT_MARGIN,
                        middle, BUTTON_HEIGHT);

  question->resize(INNER_MARGIN, questionY, w() - INNER_MARGIN * 2,
                   BUTTON_HEIGHT);
  skipButton->position(w() - INNER_MARGIN - skipButton->w(), questionY);
  overwriteButton->position(skipButton->x() - TIGHT_MARGIN -
                            overwriteButton->w(), questionY);
  allButton->position(overwriteButton->x() - TIGHT_MARGIN - allButton->w(),
                      questionY);
  questionText->resize(INNER_MARGIN, questionY,
                       allButton->x() - INNER_MARGIN * 2, BUTTON_HEIGHT);

  transfers->resize(INNER_MARGIN, transfersY, w() - INNER_MARGIN * 2,
                    transfersHeight);

  clearButton->position(w() - INNER_MARGIN - clearButton->w(), bottom);
  cancelButton->position(clearButton->x() - TIGHT_MARGIN -
                         cancelButton->w(), bottom);
  status->resize(INNER_MARGIN, bottom, cancelButton->x() - INNER_MARGIN * 2,
                 BUTTON_HEIGHT);
  redraw();
}

void FileWindow::setChanged(bool remoteSide, const std::string& path)
{
  // Not for each of a thousand files, see update()
  if (remoteSide && path == remote->directory)
    remoteChanged = true;
  if (!remoteSide && path == local->directory)
    localChanged = true;
}

void FileWindow::transferFrom(FilePane* pane)
{
  FilePane* other = pane == local ? remote : local;
  std::vector<files::Entry> chosen = pane->selected();

  if (other->directory == "/" &&
      (other == remote ? client->serverIsWindows() : files::isWindows)) {
    other->showError(_("Open a drive first"));
    return;
  }
  for (const files::Entry& entry : chosen)
    client->transfer(pane == local, files::join(pane->directory, entry.name),
                     other->directory, entry);
  update();
}

void FileWindow::upload(const std::string& path)
{
  try {
    std::string real = files::absolute(path);
    files::Entry entry;
    if (files::stat(real, &entry))
      client->transfer(true, real, remote->directory, entry);
  } catch (std::exception& e) {
    remote->showError(e.what());
  }
  update();
}

void FileWindow::update()
{
  const std::vector<FileClient::JobPtr>& jobs = client->jobs();
  FileClient::JobPtr asking;
  size_t left = 0, failed = 0;
  uint64_t size = 0, done = 0;

  for (const FileClient::JobPtr& job : jobs) {
    if (job->state == Job::Asking && !asking)
      asking = job;
    if (job->state == Job::Failed)
      failed++;
    if (job->state < Job::Done) {
      left++;
      size += job->size;
      done += job->done;
    }
  }

  if (transfers->rows() != (int)jobs.size())
    transfers->setRows(jobs.size());
  transfers->redraw();

  std::string text;
  if (left)
    text = core::format(_("%d transfers left, %s of %s"), (int)left,
                        sizeText(done).c_str(), sizeText(size).c_str());
  else if (!jobs.empty())
    text = _("All transfers are done");
  if (failed)
    text += core::format(_(" (%d failed)"), (int)failed);
  if (!status->label() || text != status->label()) {
    status->copy_label(text.c_str());
    status->redraw();
  }

  if (asking) {
    std::string name = core::format(_("%s already exists"),
                                    fltk_escape(asking->to).c_str());
    if (!questionText->label() || name != questionText->label())
      questionText->copy_label(name.c_str());
  }
  if ((bool)asking != (bool)question->visible()) {
    if (asking)
      question->show();
    else
      question->hide();
    layout();
  }

  if (localChanged) {
    localChanged = false;
    local->refresh();
  }
  if (remoteChanged) {
    remoteChanged = false;
    remote->refresh();
  }
}

void FileWindow::handleUpdate(void* data)
{
  FileWindow* self = (FileWindow*)data;

  if (!self->shown())
    return;
  self->update();
  Fl::repeat_timeout(UPDATE_INTERVAL, handleUpdate, self);
}

void FileWindow::handleSend(Fl_Widget*, void* data)
{
  FileWindow* self = (FileWindow*)data;
  self->transferFrom(self->local);
}

void FileWindow::handleReceive(Fl_Widget*, void* data)
{
  FileWindow* self = (FileWindow*)data;
  self->transferFrom(self->remote);
}

void FileWindow::handleCancel(Fl_Widget*, void* data)
{
  FileWindow* self = (FileWindow*)data;
  std::vector<FileClient::JobPtr> jobs = self->client->jobs(), chosen;

  for (size_t i = 0; i < jobs.size(); i++) {
    if (self->transfers->row_selected(i) && jobs[i]->state < Job::Done)
      chosen.push_back(jobs[i]);
  }
  // From the end, so that none of them starts because of another one
  if (chosen.empty())
    chosen = jobs;
  for (size_t i = chosen.size(); i-- > 0;)
    self->client->cancel(chosen[i]);
  self->update();
}

void FileWindow::handleClear(Fl_Widget*, void* data)
{
  FileWindow* self = (FileWindow*)data;
  self->client->clearFinished();
  self->transfers->select_all_rows(0);
  self->update();
}

void FileWindow::handleAnswer(Fl_Widget* widget, void* data)
{
  FileWindow* self = (FileWindow*)data;

  for (const FileClient::JobPtr& job : self->client->jobs()) {
    if (job->state == Job::Asking) {
      self->client->answer(job, widget == self->overwriteButton,
                           self->allButton->value());
      break;
    }
  }
  self->update();
}
