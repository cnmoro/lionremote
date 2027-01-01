/* Copyright 2026 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef __TEXTTABLE_H__
#define __TEXTTABLE_H__

#include <string>

#include <FL/Fl.H>
#include <FL/Fl_Table_Row.H>
#include <FL/fl_draw.H>

// A table with a cell drawn the same way everywhere

class TextTable : public Fl_Table_Row {
public:
  static const int rowHeight = 22;

  TextTable(int columns)
    : Fl_Table_Row(0, 0, 100, 100)
  {
    box(FL_THIN_DOWN_BOX);
    color(FL_BACKGROUND2_COLOR);
    cols(columns);
    col_header(1);
    col_header_height(rowHeight);
    col_resize(1);
    row_height_all(rowHeight);
    end();
  }

  void setRows(int count)
  {
    rows(count);
    row_height_all(rowHeight);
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

#endif
