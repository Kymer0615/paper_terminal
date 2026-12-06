// xterm-compatible terminal state (libvterm) rendered into a View.
#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

#include "features.h"
#if PT_SIXEL
#include "sixel.h"
#endif
#include "view.h"
#include "vterm/vterm.h"

namespace term {

class Vt {
 public:
  // Bytes the terminal sends back to the host: replies to queries (cursor position, device
  // attributes) and encoded keys.
  using OutputFn = void (*)(const char* data, size_t len, void* user);

  bool begin(View* view);
  void set_output(OutputFn fn, void* user) { out_ = fn; out_user_ = user; }
  // Optional copy of everything written to the terminal (e.g. to USB serial).
  void set_mirror(OutputFn fn, void* user) { mirror_ = fn; mirror_user_ = user; }
  // Called on BEL (^G).
  void set_bell(void (*fn)()) { bell_ = fn; }
  // Called when the host puts text on the clipboard (OSC 52, e.g. tmux, nvim, a pcopy function).
  void set_clipboard_handler(void (*fn)(const String& text)) { clip_ = fn; }

  // Touch selection: cells from a to b (reading order, inclusive) drawn in reverse video.
  void select(VTermPos a, VTermPos b);
  void clear_selection();
  bool selecting() const { return sel_on_; }
  String selection_text() const;  // UTF-8, trailing blanks trimmed, rows joined with "\n"
  // Text pasted into the app (bracketed paste when the app asked for it).
  void paste(const String& text);

  void write(const char* data, size_t len);  // host -> terminal
  void print(const char* s);                 // convenience for local text
  void printf(const char* fmt, ...) __attribute__((format(printf, 2, 3)));

  void render();       // draws damaged cells into the view
  void redraw_all();   // damages every cell (after the view was used for something else)
  void reset();        // hard reset: fresh screen for a new session
  // Changes the grid size (touch keyboard shown/hidden, rotation, font size). Shrinking keeps the
  // cursor line visible by moving the top lines into a small scrollback, growing brings them
  // back; lines are re-wrapped when the width changes.
  void resize(int rows, int cols);
  int rows() const { return rows_; }
  int cols() const { return cols_; }

  bool cursor_visible() const { return cursor_visible_; }

  // Touch scrolling. The app asked for mouse reports (yazi, tmux, less --mouse, vim mouse=a) or
  // runs on the alternate screen (full-screen apps), else the shell's history can be paged back.
  bool mouse_reporting() const { return mouse_ != 0; }
  bool altscreen() const { return altscreen_; }
  // Mouse wheel events for the app: n > 0 = up (towards older content).
  void wheel(int n);
  // Local scrollback: n > 0 = further back. Back to the live screen on new output or input.
  void scroll_view(int n);
  bool scrolled() const { return scroll_ > 0; }

  VTerm* vterm() { return vt_; }
  uint32_t cells_drawn = 0;  // statistics

 private:
  static int cb_damage(VTermRect r, void* user);
  static int cb_movecursor(VTermPos pos, VTermPos old, int visible, void* user);
  static int cb_settermprop(VTermProp prop, VTermValue* val, void* user);
  static int cb_bell(void* user);
  static void cb_output(const char* s, size_t len, void* user);
  static int cb_sb_pushline(int cols, const VTermScreenCell* cells, void* user);
  static int cb_sb_popline(int cols, VTermScreenCell* cells, void* user);
  static int cb_sb_clear(void* user);
  // Sequences libvterm does not handle itself: Sixel images (DCS ... q) and window/cell size
  // queries (CSI 14/16/18 t), which yazi & co. use to find out that and how images can be shown.
#if PT_SIXEL
  static int cb_dcs(const char* command, size_t commandlen, VTermStringFragment frag, void* user);
#endif
#if PT_CLIPBOARD
  static int cb_osc(int command, VTermStringFragment frag, void* user);
#endif
  bool in_selection(int row, int col) const;
  void (*clip_)(const String&) = nullptr;
  String osc_buf_;
  bool sel_on_ = false;
  VTermPos sel_a_ = {0, 0}, sel_b_ = {0, 0};
  static int cb_csi(const char* leader, const long args[], int argcount, const char* intermed, char command,
                    void* user);
  void reply(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
#if PT_SIXEL
  SixelDecoder sixel_;
  bool sixel_active_ = false, sixel_pending_ = false;
  VTermPos sixel_pos_ = {0, 0};
  void paint_sixel();
#endif

  void damage(int row, int c0, int c1);
  void draw(int row, int col);
  CellStyle style_of(const VTermScreenCell& c, bool cursor);
  uint8_t gray_of(VTermColor c);
  int16_t palette_gray_[256];  // cache for indexed colors (-1 = not computed yet)

  View* view_ = nullptr;
  VTerm* vt_ = nullptr;
  VTermScreen* screen_ = nullptr;
  OutputFn out_ = nullptr, mirror_ = nullptr;
  void (*bell_)() = nullptr;
  void* out_user_ = nullptr;
  void* mirror_user_ = nullptr;
  int16_t dmin_[MAX_ROWS], dmax_[MAX_ROWS];  // damaged column range per row (dmin > dmax: clean)
  VTermPos cursor_ = {0, 0}, drawn_cursor_ = {-1, -1};
  bool cursor_visible_ = true;
  int rows_ = 0, cols_ = 0;
  int mouse_ = 0;          // VTERM_PROP_MOUSE_*
  bool altscreen_ = false;
  int scroll_ = 0;         // lines of scrollback shown above the screen
  void draw_sb(int display_row, int back);
  // Scrollback ring (PSRAM): SB_LINES lines of MAX_COLS cells, newest at sb_head_ - 1.
  static constexpr int SB_LINES = 256;  // ~1.2 MB of PSRAM at 120 columns
  VTermScreenCell* sb_ = nullptr;
  int sb_head_ = 0, sb_count_ = 0;
};

}  // namespace term
