#pragma GCC optimize("O2")  // hot rendering path (the framework builds with -Os)
#include "vt.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <esp_heap_caps.h>
#include <mbedtls/base64.h>

namespace term {

bool Vt::begin(View* view) {
  view_ = view;
  for (auto& g : palette_gray_) g = -1;
  rows_ = view->rows();
  cols_ = view->cols();
  vt_ = vterm_new(rows_, cols_);
  if (!vt_) return false;
  vterm_set_utf8(vt_, 1);
  vterm_output_set_callback(vt_, &Vt::cb_output, this);

  screen_ = vterm_obtain_screen(vt_);
  static VTermScreenCallbacks cbs;
  memset(&cbs, 0, sizeof(cbs));
  cbs.damage = &Vt::cb_damage;
  cbs.movecursor = &Vt::cb_movecursor;
  cbs.settermprop = &Vt::cb_settermprop;
  cbs.bell = &Vt::cb_bell;
  sb_ = (VTermScreenCell*)heap_caps_calloc(SB_LINES * MAX_COLS, sizeof(VTermScreenCell), MALLOC_CAP_SPIRAM);
  if (sb_) {
    cbs.sb_pushline = &Vt::cb_sb_pushline;
    cbs.sb_popline = &Vt::cb_sb_popline;
    cbs.sb_clear = &Vt::cb_sb_clear;
  }
  vterm_screen_set_callbacks(screen_, &cbs, this);
  static VTermStateFallbacks fb;
  memset(&fb, 0, sizeof(fb));
#if PT_SIXEL
  fb.dcs = &Vt::cb_dcs;
#endif
  fb.csi = &Vt::cb_csi;
#if PT_CLIPBOARD
  fb.osc = &Vt::cb_osc;
#endif
  vterm_screen_set_unrecognised_fallbacks(screen_, &fb, this);
  vterm_screen_set_damage_merge(screen_, VTERM_DAMAGE_CELL);
  vterm_screen_enable_altscreen(screen_, 1);
  vterm_screen_enable_reflow(screen_, true);

  // E-ink: black on white.
  VTermColor fg, bg;
  vterm_color_rgb(&fg, 0, 0, 0);
  vterm_color_rgb(&bg, 255, 255, 255);
  vterm_state_set_default_colors(vterm_obtain_state(vt_), &fg, &bg);

  vterm_screen_reset(screen_, 1);
  redraw_all();
  return true;
}

void Vt::reset() {
  vterm_screen_reset(screen_, 1);
  sb_count_ = 0;
  redraw_all();
}

void Vt::resize(int rows, int cols) {
  rows = std::max(1, std::min(rows, (int)MAX_ROWS));
  cols = std::max(1, std::min(cols, (int)MAX_COLS));
  if (rows == rows_ && cols == cols_) {
    redraw_all();
    return;
  }
  rows_ = rows;
  cols_ = cols;
  vterm_set_size(vt_, rows, cols);
  vterm_screen_flush_damage(screen_);
  redraw_all();
}

int Vt::cb_sb_pushline(int cols, const VTermScreenCell* cells, void* user) {
  auto* self = static_cast<Vt*>(user);
  VTermScreenCell* dst = self->sb_ + self->sb_head_ * MAX_COLS;
  int n = std::min(cols, (int)MAX_COLS);
  memcpy(dst, cells, n * sizeof(VTermScreenCell));
  for (int i = n; i < MAX_COLS; ++i) { dst[i] = cells[n - 1]; dst[i].chars[0] = 0; dst[i].width = 1; }
  self->sb_head_ = (self->sb_head_ + 1) % SB_LINES;
  if (self->sb_count_ < SB_LINES) ++self->sb_count_;
  return 1;
}

int Vt::cb_sb_popline(int cols, VTermScreenCell* cells, void* user) {
  auto* self = static_cast<Vt*>(user);
  if (self->sb_count_ == 0) return 0;
  self->sb_head_ = (self->sb_head_ + SB_LINES - 1) % SB_LINES;
  --self->sb_count_;
  const VTermScreenCell* src = self->sb_ + self->sb_head_ * MAX_COLS;
  for (int i = 0; i < cols; ++i) {
    cells[i] = src[std::min(i, (int)MAX_COLS - 1)];
    if (i >= MAX_COLS) cells[i].chars[0] = 0;
  }
  return 1;
}

void Vt::reply(const char* fmt, ...) {
  char buf[64];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n > 0 && out_) out_(buf, std::min<size_t>(n, sizeof(buf) - 1), out_user_);
}

#if PT_CLIPBOARD
// OSC 52 ; <targets> ; <base64> : the host sets the clipboard. Reading it back ("?") is refused,
// as in most terminals, so a remote program cannot pick up what was copied locally.
int Vt::cb_osc(int command, VTermStringFragment frag, void* user) {
  auto* self = static_cast<Vt*>(user);
  if (command != 52) return 0;
  if (frag.initial) self->osc_buf_ = "";
  if (self->osc_buf_.length() < 200000) self->osc_buf_.concat(frag.str, frag.len);
  if (!frag.final) return 1;
  int semi = self->osc_buf_.indexOf(';');
  String b64 = semi >= 0 ? self->osc_buf_.substring(semi + 1) : self->osc_buf_;
  self->osc_buf_ = "";
  if (b64 == "?" || !self->clip_) return 1;
  size_t n = 0;
  mbedtls_base64_decode(nullptr, 0, &n, (const unsigned char*)b64.c_str(), b64.length());
  auto* out = (unsigned char*)heap_caps_malloc(n + 1, MALLOC_CAP_SPIRAM);
  if (!out) return 1;
  if (mbedtls_base64_decode(out, n, &n, (const unsigned char*)b64.c_str(), b64.length()) == 0) {
    out[n] = 0;
    String text;
    text.concat((const char*)out, n);
    self->clip_(text);
  }
  heap_caps_free(out);
  return 1;
}
#endif  // PT_CLIPBOARD

bool Vt::in_selection(int row, int col) const {
  if (!sel_on_) return false;
  long p = (long)row * 10000 + col, a = (long)sel_a_.row * 10000 + sel_a_.col, b = (long)sel_b_.row * 10000 + sel_b_.col;
  if (a > b) std::swap(a, b);
  return p >= a && p <= b;
}

void Vt::select(VTermPos a, VTermPos b) {
  int r0 = std::min({a.row, b.row, sel_on_ ? sel_a_.row : a.row, sel_on_ ? sel_b_.row : a.row});
  int r1 = std::max({a.row, b.row, sel_on_ ? sel_a_.row : a.row, sel_on_ ? sel_b_.row : a.row});
  sel_on_ = true;
  sel_a_ = a;
  sel_b_ = b;
  for (int r = std::max(0, r0); r <= std::min(r1, rows_ - 1); ++r) damage(r, 0, cols_ - 1);
}

void Vt::clear_selection() {
  if (!sel_on_) return;
  int r0 = std::min(sel_a_.row, sel_b_.row), r1 = std::max(sel_a_.row, sel_b_.row);
  sel_on_ = false;
  for (int r = std::max(0, r0); r <= std::min(r1, rows_ - 1); ++r) damage(r, 0, cols_ - 1);
}

String Vt::selection_text() const {
  String out;
  if (!sel_on_) return out;
  VTermPos a = sel_a_, b = sel_b_;
  if (a.row > b.row || (a.row == b.row && a.col > b.col)) std::swap(a, b);
  static char buf[MAX_COLS * 4 + 8];
  for (int r = a.row; r <= b.row; ++r) {
    VTermRect rect = {r, r + 1, r == a.row ? a.col : 0, r == b.row ? b.col + 1 : cols_};
    size_t n = vterm_screen_get_text(screen_, buf, sizeof(buf) - 1, rect);
    while (n > 0 && buf[n - 1] == ' ') --n;  // trailing blanks
    out.concat(buf, n);
    if (r < b.row) out += "\n";
  }
  return out;
}

void Vt::paste(const String& text) {
  vterm_keyboard_start_paste(vt_);
  for (size_t i = 0; i < text.length();) {  // UTF-8 -> code points
    uint8_t c = text[i];
    uint32_t cp = c;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (extra) cp = c & (0x3F >> extra);
    for (int j = 1; j <= extra && i + j < text.length(); ++j) cp = (cp << 6) | (text[i + j] & 0x3F);
    i += 1 + extra;
    if (cp == '\n') cp = '\r';  // what the Enter key sends
    if (cp == '\r') vterm_keyboard_key(vt_, VTERM_KEY_ENTER, VTERM_MOD_NONE);
    else vterm_keyboard_unichar(vt_, cp, VTERM_MOD_NONE);
  }
  vterm_keyboard_end_paste(vt_);
}

int Vt::cb_csi(const char* leader, const long args[], int argcount, const char* intermed, char command, void* user) {
  auto* self = static_cast<Vt*>(user);
  if (command != 't' || leader || intermed || argcount < 1) return 0;
  const Font* f = self->view_->font();
  switch (CSI_ARG(args[0])) {
    case 14: self->reply("\x1b[4;%d;%dt", self->rows_ * f->h, self->cols_ * f->w); return 1;  // text area, px
    case 16: self->reply("\x1b[6;%d;%dt", f->h, f->w); return 1;                              // cell, px
    case 18: self->reply("\x1b[8;%d;%dt", self->rows_, self->cols_); return 1;               // text area, cells
  }
  return 0;
}

#if PT_SIXEL
int Vt::cb_dcs(const char* command, size_t commandlen, VTermStringFragment frag, void* user) {
  auto* self = static_cast<Vt*>(user);
  if (commandlen == 0 || command[commandlen - 1] != 'q') return 0;
  if (frag.initial) {
    if (self->sixel_pending_) self->paint_sixel();  // two images in one batch: show the first now
    self->sixel_active_ = self->sixel_.begin();
    self->sixel_pos_ = self->cursor_;  // the image's top-left goes at the cursor
  }
  if (!self->sixel_active_) return 1;
  self->sixel_.feed(frag.str, frag.len);
  if (frag.final) {
    self->sixel_.finish();
    self->sixel_active_ = false;
    // Move the text cursor down to the image's last text row, scrolling first if the image would
    // run off the bottom; the image then sits that many rows higher.
    int ch = self->view_->font()->h;
    int rows = (self->sixel_.height() + ch - 1) / ch;
    if (rows > 0) {
      int over = self->sixel_pos_.row + rows - self->rows_;
      vterm_state_linefeeds(vterm_obtain_state(self->vt_), rows - 1);
      if (over > 0) self->sixel_pos_.row -= over;
    }
    self->sixel_pending_ = true;  // painted after this batch's cells (see render())
  }
  return 1;
}

// Drawn straight into the canvas, after the damaged cells: the cells keep their text, so the
// picture stays until something changes those cells (e.g. the app clearing its preview pane).
void Vt::paint_sixel() {
  sixel_pending_ = false;
  int x, y;
  view_->cell_origin(sixel_pos_.row, sixel_pos_.col, x, y);
  view_->paste_image(x, y, sixel_.pixels(), sixel_.width(), sixel_.height(), sixel_.stride(),
                     SixelDecoder::TRANSPARENT);
}
#endif  // PT_SIXEL

int Vt::cb_sb_clear(void* user) {
  static_cast<Vt*>(user)->sb_count_ = 0;
  return 1;
}

void Vt::write(const char* data, size_t len) {
  if (mirror_) mirror_(data, len, mirror_user_);
  if (scroll_) { scroll_ = 0; redraw_all(); }  // new output: back to the live screen
  vterm_input_write(vt_, data, len);
  vterm_screen_flush_damage(screen_);
}

void Vt::print(const char* s) { write(s, strlen(s)); }

void Vt::printf(const char* fmt, ...) {
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n > 0) write(buf, std::min<size_t>(n, sizeof(buf) - 1));
}

void Vt::redraw_all() {
  for (int r = 0; r < rows_; ++r) { dmin_[r] = 0; dmax_[r] = cols_ - 1; }
  drawn_cursor_ = {-1, -1};
}

void Vt::damage(int row, int c0, int c1) {
  if (row < 0 || row >= rows_) return;
  if (c0 < dmin_[row]) dmin_[row] = c0;
  if (c1 > dmax_[row]) dmax_[row] = c1;
}

int Vt::cb_damage(VTermRect r, void* user) {
  auto* self = static_cast<Vt*>(user);
  for (int row = r.start_row; row < r.end_row; ++row) self->damage(row, r.start_col, r.end_col - 1);
  return 1;
}

int Vt::cb_movecursor(VTermPos pos, VTermPos old, int visible, void* user) {
  auto* self = static_cast<Vt*>(user);
  self->cursor_ = pos;
  self->cursor_visible_ = visible;
  return 1;
}

int Vt::cb_settermprop(VTermProp prop, VTermValue* val, void* user) {
  auto* self = static_cast<Vt*>(user);
  if (prop == VTERM_PROP_CURSORVISIBLE) self->cursor_visible_ = val->boolean;
  else if (prop == VTERM_PROP_MOUSE) self->mouse_ = val->number;
  else if (prop == VTERM_PROP_ALTSCREEN) {
    self->altscreen_ = val->boolean;
    if (self->scroll_) { self->scroll_ = 0; self->redraw_all(); }
  }
  return 1;
}

void Vt::wheel(int n) {
  int row = rows_ / 2, col = cols_ / 2;
  for (int i = 0; i < abs(n); ++i) {
    vterm_mouse_move(vt_, row, col, VTERM_MOD_NONE);
    vterm_mouse_button(vt_, n > 0 ? 4 : 5, true, VTERM_MOD_NONE);  // 4/5 = wheel up/down
  }
}

void Vt::scroll_view(int n) {
  int s = std::max(0, std::min(scroll_ + n, sb_count_));
  if (s == scroll_) return;
  scroll_ = s;
  redraw_all();
}

// One scrollback line (`back` = 1 for the newest) drawn at a display row.
void Vt::draw_sb(int display_row, int back) {
  const VTermScreenCell* line = sb_ + ((sb_head_ - back + SB_LINES) % SB_LINES) * MAX_COLS;
  for (int col = 0; col < cols_; ++col) {
    const VTermScreenCell& c = line[std::min(col, (int)MAX_COLS - 1)];
    if (c.chars[0] == (uint32_t)-1) continue;
    static const uint32_t blank[1] = {0};
    bool past = col >= MAX_COLS;
    view_->draw_cell(display_row, col, past ? blank : c.chars, past ? 1 : VTERM_MAX_CHARS_PER_CELL,
                     past ? 1 : std::max<int>(1, c.width), style_of(c, false));
  }
}

int Vt::cb_bell(void* user) {
  auto* self = static_cast<Vt*>(user);
  if (self->bell_) self->bell_();
  return 1;
}

void Vt::cb_output(const char* s, size_t len, void* user) {
  auto* self = static_cast<Vt*>(user);
  if (self->out_) self->out_(s, len, self->out_user_);
}

uint8_t Vt::gray_of(VTermColor c) {
  if (VTERM_COLOR_IS_INDEXED(&c)) {
    int16_t& g = palette_gray_[c.indexed.idx];
    if (g < 0) {
      VTermColor rgb = c;
      vterm_screen_convert_color_to_rgb(screen_, &rgb);
      g = (int16_t)((299 * rgb.rgb.red + 587 * rgb.rgb.green + 114 * rgb.rgb.blue) / 1000);
    }
    return (uint8_t)g;
  }
  vterm_screen_convert_color_to_rgb(screen_, &c);
  return (uint8_t)((299 * c.rgb.red + 587 * c.rgb.green + 114 * c.rgb.blue) / 1000);
}

// Colors become grays, arranged so that text stays legible in the 1-bit waveform (threshold at
// gray 128): whichever of fg/bg is darker ends up below the threshold and the other above it.
// The 16-gray redraw then shows the actual shades.
CellStyle Vt::style_of(const VTermScreenCell& c, bool cursor) {
  CellStyle st;
  uint8_t fg = VTERM_COLOR_IS_DEFAULT_FG(&c.fg) ? 0 : gray_of(c.fg);
  uint8_t bg = VTERM_COLOR_IS_DEFAULT_BG(&c.bg) ? 255 : gray_of(c.bg);
  bool rev = c.attrs.reverse ^ cursor;
  if (rev) std::swap(fg, bg);
  if (bg >= fg) {  // dark on light (the usual case)
    bg = std::max<uint8_t>(bg, 150);
    fg = std::min<uint8_t>(fg, 100);
  } else {         // light on dark (powerline segments, selections, reverse video)
    bg = std::min<uint8_t>(bg, 100);
    fg = std::max<uint8_t>(fg, 215);
  }
  st.fg = c.attrs.conceal ? bg : fg;
  st.bg = bg;
  st.bold = c.attrs.bold;
  st.underline = c.attrs.underline != 0;
  st.strike = c.attrs.strike;
  return st;
}

void Vt::draw(int row, int col) {
  VTermScreenCell c;
  VTermPos pos = {row, col};
  if (!vterm_screen_get_cell(screen_, pos, &c)) return;
  if (c.chars[0] == (uint32_t)-1) return;  // right half of a wide character: drawn with its left half
  bool cur = cursor_visible_ && cursor_.row == row && (cursor_.col == col || (c.width == 2 && cursor_.col == col + 1));
  view_->draw_cell(row, col, c.chars, VTERM_MAX_CHARS_PER_CELL, c.width, style_of(c, cur != in_selection(row, col)));
  ++cells_drawn;
}

void Vt::render() {
  // Cursor moves or visibility changes re-draw both cells.
  VTermPos want = cursor_visible_ ? cursor_ : VTermPos{-1, -1};
  if (want.row != drawn_cursor_.row || want.col != drawn_cursor_.col) {
    if (drawn_cursor_.row >= 0) damage(drawn_cursor_.row, drawn_cursor_.col, drawn_cursor_.col);
    if (want.row >= 0) damage(want.row, want.col, want.col);
    drawn_cursor_ = want;
  }
  if (scroll_) {  // history view: scrollback lines on top, the screen's first rows below
    for (int r = 0; r < rows_; ++r) {
      if (dmin_[r] > dmax_[r]) continue;
      if (r < scroll_) draw_sb(r, scroll_ - r);
      else
        for (int col = 0; col < cols_; ++col) {
          VTermScreenCell c;
          if (!vterm_screen_get_cell(screen_, VTermPos{r - scroll_, col}, &c) || c.chars[0] == (uint32_t)-1) continue;
          view_->draw_cell(r, col, c.chars, VTERM_MAX_CHARS_PER_CELL, c.width, style_of(c, false));
        }
      dmin_[r] = cols_;
      dmax_[r] = -1;
    }
    return;
  }
  for (int r = 0; r < rows_; ++r) {
    if (dmin_[r] > dmax_[r]) continue;
    int c0 = dmin_[r], c1 = std::min<int>(dmax_[r], cols_ - 1);
    // A damaged right half needs its wide character redrawn.
    if (c0 > 0) {
      VTermScreenCell c;
      if (vterm_screen_get_cell(screen_, VTermPos{r, c0}, &c) && c.chars[0] == (uint32_t)-1) --c0;
    }
    for (int col = c0; col <= c1; ++col) draw(r, col);
    dmin_[r] = cols_;
    dmax_[r] = -1;
  }
#if PT_SIXEL
  if (sixel_pending_) paint_sixel();
#endif
}

}  // namespace term
