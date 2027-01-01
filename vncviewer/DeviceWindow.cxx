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

#include <vector>

#include <FL/Fl.H>
#include <FL/Fl_Box.H>
#include <FL/Fl_Button.H>

#include <core/i18n.h>
#include <core/string.h>

#include <rfb/DeviceClient.h>

#include "DeviceWindow.h"
#include "TextTable.h"
#include "fltk/layout.h"
#include "fltk/util.h"

using namespace rfb;

typedef DeviceForwarder::Device Device;

static std::string kindText(const Device& device)
{
  switch (device.info.deviceClass) {
  case 0x01: return _("Sound");
  case 0x02:
  case 0x0a: return _("Communication");
  case 0x03: return _("Input");
  case 0x06: return _("Photos");
  case 0x07: return _("Printer");
  case 0x08: return _("Storage");
  case 0x09: return _("Hub");
  case 0x0b: return _("Smart card");
  case 0x0e: return _("Camera");
  case 0xe0: return _("Wireless");
  default: return core::format("%04x:%04x", device.info.vendor,
                               device.info.product);
  }
}

class DeviceTable : public TextTable {
public:
  DeviceTable(DeviceWindow* window_, bool remote_)
    : TextTable(3), window(window_), remote(remote_)
  {
    col_width(1, 110);
    col_width(2, 300);
    type(SELECT_SINGLE);
  }

  const Device* selected()
  {
    for (size_t i = 0; i < devices.size(); i++) {
      if (row_selected(i))
        return &devices[i];
    }
    return nullptr;
  }

  // The selection stays with the device
  void set(const std::vector<Device>& now)
  {
    const Device* old = selected();
    std::string id = old ? old->info.id : "";

    devices = now;
    if (rows() != (int)devices.size())
      setRows(devices.size());
    select_all_rows(0);
    for (size_t i = 0; i < devices.size(); i++) {
      if (devices[i].info.id == id)
        select_row(i, 1);
    }
    redraw();
  }

protected:
  std::string header(int column) override
  {
    return column == 0 ? _("Device") : column == 1 ? _("Kind") : _("State");
  }

  std::string text(int row, int column) override
  {
    if (row >= (int)devices.size())
      return "";
    const Device& device = devices[row];
    switch (column) {
    case 0:
      return device.info.name;
    case 1:
      return kindText(device);
    default:
      if (device.state == Device::Active)
        return remote ? _("Used here") : _("Used on the server");
      if (device.state == Device::Starting)
        return _("Connecting...");
      return !device.error.empty() ? device.error : device.info.problem;
    }
  }

  Fl_Font font(int row) override
  {
    return row < (int)devices.size() &&
           devices[row].state == Device::Active ?
           FL_HELVETICA_BOLD : FL_HELVETICA;
  }

  // Not with a callback, as that comes before the selection
  int handle(int event) override
  {
    int ret = TextTable::handle(event);
    if (event == FL_RELEASE && Fl::event_clicks()) {
      Fl::event_clicks(0);
      if (Fl::event_y() > y() + col_header_height())
        window->toggle(remote);
    } else if (event == FL_RELEASE || event == FL_KEYBOARD) {
      window->update();
    }
    return ret;
  }

private:

  DeviceWindow* window;
  bool remote;
  std::vector<Device> devices;
};

DeviceWindow::DeviceWindow(DeviceClient* client_, const char* server_)
  : Fl_Window(720, 480), client(client_), server(server_)
{
  copy_label(core::format(_("Devices - %s - LionRemote"), server_).c_str());
  size_range(560, 360);

  for (int side = 0; side < 2; side++) {
    titles[side] = new Fl_Box(0, 0, 10, 20);
    titles[side]->copy_label(side == 0 ? _("This computer") :
                                   fltk_escape(server_).c_str());
    titles[side]->labelfont(FL_BOLD);
    titles[side]->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE | FL_ALIGN_CLIP);
    tables[side] = new DeviceTable(this, side == 1);
    problems[side] = new Fl_Box(0, 0, 10, BUTTON_HEIGHT);
    problems[side]->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE | FL_ALIGN_CLIP |
                       FL_ALIGN_WRAP);
    buttons[side] = new Fl_Button(0, 0, 150, BUTTON_HEIGHT);
    buttons[side]->callback(handleToggle, this);
  }

  status = new Fl_Box(0, 0, 10, BUTTON_HEIGHT);
  status->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE | FL_ALIGN_CLIP);
  retryButton = new Fl_Button(0, 0, gui_str_len(_("Try again")) + 20,
                              BUTTON_HEIGHT, _("Try again"));
  retryButton->callback(handleRetry, this);

  resizable(nullptr);
  end();
  layout();
}

DeviceWindow::~DeviceWindow()
{
}

void DeviceWindow::show()
{
  if (connect)
    connect();
  update();
  Fl_Window::show();
}

int DeviceWindow::handle(int event)
{
  // Escape shouldn't close it by accident
  if (event == FL_SHORTCUT && Fl::event_key() == FL_Escape)
    return 1;
  return Fl_Window::handle(event);
}

void DeviceWindow::resize(int x, int y, int w, int h)
{
  Fl_Window::resize(x, y, w, h);
  layout();
}

void DeviceWindow::layout()
{
  const int width = w() - INNER_MARGIN * 2;
  const int bottom = h() - INNER_MARGIN - BUTTON_HEIGHT;
  const int part = (bottom - INNER_MARGIN) / 2;

  for (int side = 0; side < 2; side++) {
    int y = INNER_MARGIN + part * side;
    int buttonY = y + part - INNER_MARGIN - BUTTON_HEIGHT;

    titles[side]->resize(INNER_MARGIN, y, width, 20);
    y += 20 + TIGHT_MARGIN;
    tables[side]->resize(INNER_MARGIN, y, width, buttonY - TIGHT_MARGIN - y);
    buttons[side]->position(w() - INNER_MARGIN - buttons[side]->w(), buttonY);
    problems[side]->resize(INNER_MARGIN, buttonY,
                        buttons[side]->x() - INNER_MARGIN * 2, BUTTON_HEIGHT);
  }
  retryButton->position(w() - INNER_MARGIN - retryButton->w(), bottom);
  status->resize(INNER_MARGIN, bottom, retryButton->x() - INNER_MARGIN * 2,
                 BUTTON_HEIGHT);
  redraw();
}

static void setLabel(Fl_Widget* widget, const std::string& text)
{
  if (widget->label() && text == widget->label())
    return;
  widget->copy_label(text.c_str());
  widget->parent()->redraw();
}

static void setActive(Fl_Widget* widget, bool active)
{
  if (active)
    widget->activate();
  else
    widget->deactivate();
}

void DeviceWindow::update()
{
  std::string text;
  DeviceClient::State state = client->state(&text);

  updateSide(false);
  updateSide(true);

  switch (state) {
  case DeviceClient::Connecting:
    text = _("Connecting...");
    break;
  case DeviceClient::Connected:
    text = _("A device can only be used by one computer at a time.");
    break;
  case DeviceClient::Failed:
    break;
  default:
    text = _("Not connected");
  }
  setLabel(status, fltk_escape(text.c_str()));
  if (state == DeviceClient::Failed)
    retryButton->show();
  else
    retryButton->hide();
}

void DeviceWindow::updateSide(bool remote)
{
  std::shared_ptr<DeviceForwarder> forwarder = client->forwarder();
  DeviceForwarder::Side side, other;
  bool connected = forwarder && forwarder->connected(), possible;
  std::string problem;
  const Device* device;

  if (connected) {
    side = forwarder->side(remote);
    other = forwarder->side(!remote);
  }
  tables[remote]->set(side.devices);

  possible = connected && side.sends && other.receives;
  if (connected && !side.sends)
    problem = side.sendProblem;
  else if (connected && !other.receives)
    problem = other.receiveProblem;
  setLabel(problems[remote], fltk_escape(problem.c_str()));
  problems[remote]->copy_tooltip(problem.c_str());

  device = tables[remote]->selected();
  if (device && device->state != Device::Idle) {
    setLabel(buttons[remote], _("Give back"));
    setActive(buttons[remote], connected);
  } else {
    setLabel(buttons[remote], remote ? _("Use here") : _("Use on the server"));
    setActive(buttons[remote],
              possible && device && device->info.problem.empty());
  }
}

void DeviceWindow::toggle(bool remote)
{
  std::shared_ptr<DeviceForwarder> forwarder = client->forwarder();

  update();
  const Device* device = tables[remote]->selected();
  if (!forwarder || !device || !buttons[remote]->active())
    return;
  std::string id = device->info.id;
  if (device->state != Device::Idle)
    forwarder->stop(remote, id);
  else
    forwarder->start(remote, id);
  update();
}

void DeviceWindow::handleToggle(Fl_Widget* widget, void* data)
{
  DeviceWindow* self = (DeviceWindow*)data;
  self->toggle(widget == self->buttons[1]);
}

void DeviceWindow::handleRetry(Fl_Widget*, void* data)
{
  DeviceWindow* self = (DeviceWindow*)data;
  if (self->connect)
    self->connect();
  self->update();
}
