// Character-cell framebuffer on the e-ink panel.
//
// Cells are drawn into an 8-bit gray canvas (PSRAM) in the current orientation and pushed to the
// panel through PaperEPD (rotated in software for the three non-native orientations). Refresh
// policy: every change goes out at once in the 1-bit "fastest" waveform (~30 ms for a keystroke);
// after the screen has been quiet for a while, areas that were updated that way are redrawn once
// in the 16-gray "text" waveform when they contain gray or have accumulated enough fast updates to
// show ghosting.
//
// Geometry: the terminal grid uses the top `term_h` pixels (the touch keyboard may take the rest),
// with cells of the current font's size.
#pragma once

#include <M5Unified.h>

#include "../epd/paper_epd.h"
#include "font.h"

namespace term {

constexpr int PANEL_W = 960, PANEL_H = 540;  // native landscape, USB-C on the left
constexpr int MAX_COLS = PANEL_W / 8, MAX_ROWS = PANEL_W / 16;  // smallest font, either orientation

// Clockwise quarter turns from the native landscape.
enum Orient : uint8_t { O_LAND = 0, O_PORT = 1, O_LAND_FLIP = 2, O_PORT_FLIP = 3 };

struct CellStyle {
  uint8_t fg = 0, bg = 255;  // 8-bit gray
  bool bold = false, underline = false, strike = false;
};

class View {
 public:
  bool begin(lgfx::PaperEPD* epd, const Font* font);

  // Changing the orientation clears the canvas; the caller redraws everything.
  void set_orientation(Orient o);
  void set_font(const Font* f);
  void set_term_height(int h) { set_term_area(top_, h); }  // grid bottom edge (px)
  // The terminal grid between y = top (below the status bar) and y = bottom (above the keyboard).
  void set_term_area(int top, int bottom);
  int term_top() const { return top_; }

  Orient orientation() const { return orient_; }
  const Font* font() const { return font_; }
  int width() const { return w_; }
  int height() const { return h_; }
  int cols() const { return cols_; }
  int rows() const { return rows_; }

  // Touch panel coordinates (native landscape) -> canvas coordinates.
  void panel_to_canvas(int px, int py, int& x, int& y) const;

  // Draws one cell (`width` 1 or 2 columns) and marks it dirty. chars: up to `n` code points
  // (base + combining marks), 0-terminated if shorter.
  void draw_cell(int row, int col, const uint32_t* chars, int n, int width, const CellStyle& st);
  void fill(uint8_t gray);  // whole canvas, marked dirty
  // Pixel position of a cell's top-left corner.
  void cell_origin(int row, int col, int& x, int& y) const { x = ox_ + col * font_->w; y = oy_ + row * font_->h; }
  // The cell under a canvas point, clamped to the grid.
  void cell_at(int x, int y, int& row, int& col) const {
    row = std::max(0, std::min(rows_ - 1, (y - oy_) / font_->h));
    col = std::max(0, std::min(cols_ - 1, (x - ox_) / font_->w));
  }
  // Draws an 8-bit gray image (pixels equal to `transparent` are skipped) with its top-left at
  // (x, y), clipped to the terminal area, ordered-dithered to the panel's 16 levels.
  void paste_image(int x, int y, const uint8_t* px, int w, int h, int stride, uint8_t transparent);
  // `ui`: pure black/white interface (touch keyboard) that never needs the 16-gray redraw.
  void mark_dirty(int x, int y, int w, int h, bool ui = false);
  // A key or a touch just now: the 16-gray redraw waits until the user has stopped for a while.
  void note_input() { last_input_ms_ = millis(); }

  // Pushes pending changes; call frequently from the UI loop.
  void tick();
  // Pushes everything now, without waiting for the coalescing delay.
  void flush();
  // Flashing 16-gray redraw of the whole screen (wipes ghosting).
  void clean_refresh();
  // Waits until the panel has finished every pending waveform (before cutting the power).
  void wait() { epd_->waitDisplay(); }

  M5Canvas& canvas() { return canvas_; }

 public:
  struct Rect {  // public for the helpers in view.cpp
    int x0 = INT16_MAX, y0 = INT16_MAX, x1 = -1, y1 = -1;  // inclusive
    bool empty() const { return x1 < x0; }
    void add(int x, int y, int w, int h) {
      x0 = std::min(x0, x); y0 = std::min(y0, y);
      x1 = std::max(x1, x + w - 1); y1 = std::max(y1, y + h - 1);
    }
    void clear() { *this = Rect(); }
    int area() const { return empty() ? 0 : (x1 - x0 + 1) * (y1 - y0 + 1); }
  };
  // A few separate rectangles: a keystroke at the top and a key highlight at the bottom must not
  // become one huge update (that slows every frame and drags the 16-gray redraw over the line
  // being typed).
  struct RectList {
    static constexpr int N = 6;
    Rect r[N];
    int n = 0;
    bool empty() const { return n == 0; }
    void clear() { n = 0; }
    void add(Rect a, int slack);
  };

 private:
  // Glyphs missing from the cell font (CJK etc.) come from M5GFX's efont, whose lookup costs
  // ~30 ms per character; each one is rendered once and kept here.
  struct CjkGlyph {
    uint32_t key = 0;  // code point | flags, 0 = empty slot
    uint8_t w = 0;     // advance in pixels, 0 = efont has no such glyph
    uint8_t* px = nullptr;  // CJK_MAX x CJK_MAX coverage (0..255)
  };
  static constexpr int CJK_SLOTS = 512, CJK_MAX = 24;
  const CjkGlyph& cjk_glyph(uint32_t cp, bool bold, int fh);
  void push(const Rect& r, uint8_t mode, const uint8_t* to_level = nullptr);
  bool has_gray(const Rect& r);
  void update_grid();

  lgfx::PaperEPD* epd_ = nullptr;
  M5Canvas canvas_;
  uint8_t* stage_ = nullptr;  // native-landscape copy for the rotated orientations
  CjkGlyph* cjk_ = nullptr;
  M5Canvas scratch_;  // efont rendering target for the cache
  uint8_t to_level_[256];
  RectList dirty_, dirty_ui_, lowq_;
  uint32_t first_dirty_ms_ = 0, last_draw_ms_ = 0;
  uint32_t last_input_ms_ = 0, lowq_since_ms_ = 0;  // lowq_since_ms_: oldest area waiting for 16 grays
  uint32_t lowq_area_ = 0;
  Orient orient_ = O_LAND;
  const Font* font_ = nullptr;
  int w_ = PANEL_W, h_ = PANEL_H, term_h_ = PANEL_H, top_ = 0;
  int cols_ = 0, rows_ = 0, ox_ = 0, oy_ = 0;
};

}  // namespace term
