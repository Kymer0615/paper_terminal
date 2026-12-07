#pragma GCC optimize("O2")  // hot rendering path (the framework builds with -Os)
#include "view.h"

#include "../epd/epd_blit.h"
#include <esp_heap_caps.h>

namespace term {

static constexpr uint32_t COALESCE_MS = 4;       // flush once no new cell arrived for this long
static constexpr uint32_t MAX_LATENCY_MS = 30;   // ...or once the oldest change is this old
static constexpr uint32_t UPGRADE_IDLE_MS = 2500;  // long enough not to hit pauses while typing
static constexpr uint32_t UPGRADE_AREA = PANEL_W * PANEL_H / 3;  // accumulated fast-updated px
// A screen that never goes quiet (nvitop, htop, a clock in byobu's status line) would never get the
// redraw: without keys or touches for UPGRADE_IDLE_MS, areas waiting this long are redrawn anyway,
// in a gap between two updates.
static constexpr uint32_t UPGRADE_MAX_WAIT_MS = 6000;
static constexpr uint32_t UPGRADE_GAP_MS = 150;

bool View::begin(lgfx::PaperEPD* epd, const Font* font) {
  epd_ = epd;
  font_ = font;
  for (int v = 0; v < 256; ++v) to_level_[v] = (uint8_t)((v * 15 + 127) / 255);
  canvas_.setColorDepth(lgfx::color_depth_t::grayscale_8bit);
  canvas_.setPsram(true);
  if (!canvas_.createSprite(PANEL_W, PANEL_H)) return false;
  stage_ = (uint8_t*)heap_caps_malloc(PANEL_W * PANEL_H, MALLOC_CAP_SPIRAM);
  if (!stage_) return false;
  cjk_ = new CjkGlyph[CJK_SLOTS];
  auto* cjk_px = (uint8_t*)heap_caps_calloc(CJK_SLOTS, CJK_MAX * CJK_MAX, MALLOC_CAP_SPIRAM);
  if (!cjk_px) return false;
  for (int i = 0; i < CJK_SLOTS; ++i) cjk_[i].px = cjk_px + i * CJK_MAX * CJK_MAX;
  scratch_.setColorDepth(lgfx::color_depth_t::grayscale_8bit);
  scratch_.setPsram(false);
  if (!scratch_.createSprite(CJK_MAX, CJK_MAX)) return false;
  scratch_.setTextDatum(textdatum_t::top_left);
  scratch_.setTextWrap(false);
  canvas_.setTextDatum(textdatum_t::top_left);
  canvas_.setTextWrap(false);
  canvas_.fillScreen(canvas_.color888(255, 255, 255));
  update_grid();
  return true;
}

void View::set_orientation(Orient o) {
  if (o == orient_) return;
  orient_ = o;
  bool portrait = o == O_PORT || o == O_PORT_FLIP;
  w_ = portrait ? PANEL_H : PANEL_W;
  h_ = portrait ? PANEL_W : PANEL_H;
  // Same byte count: reuse the buffer with the new shape.
  canvas_.deleteSprite();
  canvas_.createSprite(w_, h_);
  canvas_.setTextDatum(textdatum_t::top_left);
  canvas_.setTextWrap(false);
  term_h_ = h_;
  dirty_.clear();
  dirty_ui_.clear();
  lowq_.clear();
  lowq_area_ = 0;
  fill(255);
  update_grid();
}

void View::set_font(const Font* f) {
  font_ = f;
  update_grid();
}

void View::set_term_area(int top, int bottom) {
  top_ = std::max(0, std::min(top, h_));
  term_h_ = std::max(top_, std::min(bottom, h_));
  update_grid();
}

void View::update_grid() {
  cols_ = std::min(w_ / font_->w, (int)MAX_COLS);
  rows_ = std::max(1, std::min((term_h_ - top_) / font_->h, (int)MAX_ROWS));
  ox_ = (w_ - cols_ * font_->w) / 2;
  oy_ = top_ + std::max(0, (term_h_ - top_ - rows_ * font_->h) / 2);
}

void View::panel_to_canvas(int px, int py, int& x, int& y) const {
  switch (orient_) {
    case O_LAND: x = px; y = py; break;
    case O_PORT: x = PANEL_H - 1 - py; y = px; break;
    case O_LAND_FLIP: x = PANEL_W - 1 - px; y = PANEL_H - 1 - py; break;
    case O_PORT_FLIP: x = py; y = PANEL_W - 1 - px; break;
  }
}

static bool near(const View::Rect& a, const View::Rect& b, int slack) {
  return a.x0 <= b.x1 + slack && b.x0 <= a.x1 + slack && a.y0 <= b.y1 + slack && b.y0 <= a.y1 + slack;
}

static View::Rect merged(const View::Rect& a, const View::Rect& b) {
  View::Rect m = a;
  m.x0 = std::min(a.x0, b.x0); m.y0 = std::min(a.y0, b.y0);
  m.x1 = std::max(a.x1, b.x1); m.y1 = std::max(a.y1, b.y1);
  return m;
}

void View::RectList::add(Rect a, int slack) {
  for (bool again = true; again;) {  // absorb every rectangle that touches the new one
    again = false;
    for (int i = 0; i < n; ++i) {
      if (near(r[i], a, slack)) {
        a = merged(a, r[i]);
        r[i] = r[--n];
        again = true;
        break;
      }
    }
  }
  if (n < N) { r[n++] = a; return; }
  int best = 0, best_cost = INT32_MAX;
  for (int i = 0; i < n; ++i) {
    int cost = merged(r[i], a).area() - r[i].area();
    if (cost < best_cost) { best_cost = cost; best = i; }
  }
  r[best] = merged(r[best], a);
}

void View::mark_dirty(int x, int y, int w, int h, bool ui) {
  uint32_t now = millis();
  if (dirty_.empty() && dirty_ui_.empty()) first_dirty_ms_ = now;
  last_draw_ms_ = now;
  Rect r;
  r.add(std::max(0, x), std::max(0, y), w, h);
  r.x1 = std::min(r.x1, w_ - 1);
  r.y1 = std::min(r.y1, h_ - 1);
  if (r.empty()) return;
  (ui ? dirty_ui_ : dirty_).add(r, 4);
}

const View::CjkGlyph& View::cjk_glyph(uint32_t cp, bool bold, int fh) {
  uint32_t key = cp | (bold ? 1u << 24 : 0) | (fh >= 24 ? 1u << 25 : 0) | 1u << 31;
  uint32_t h = key * 2654435761u;
  CjkGlyph& e = cjk_[(h >> 16) % CJK_SLOTS];
  if (e.key == key) return e;
  e.key = key;
  e.w = 0;
  memset(e.px, 0, CJK_MAX * CJK_MAX);
  if (cp >= 0x10000) return e;
  char u8[4] = {0};
  if (cp < 0x800) { u8[0] = 0xC0 | (cp >> 6); u8[1] = 0x80 | (cp & 0x3F); }
  else { u8[0] = 0xE0 | (cp >> 12); u8[1] = 0x80 | ((cp >> 6) & 0x3F); u8[2] = 0x80 | (cp & 0x3F); }
  scratch_.fillScreen(scratch_.color888(0, 0, 0));
  scratch_.setFont(fh >= 24 ? (bold ? &fonts::efontCN_24_b : &fonts::efontCN_24)
                             : (bold ? &fonts::efontCN_16_b : &fonts::efontCN_16));
  scratch_.setTextColor(scratch_.color888(255, 255, 255));
  // drawString honours the top-left datum (drawChar would treat y as the baseline).
  int adv = scratch_.drawString(u8, 0, 0);
  e.w = (uint8_t)std::max(0, std::min(adv, (int)CJK_MAX));
  memcpy(e.px, scratch_.getBuffer(), CJK_MAX * CJK_MAX);
  return e;
}

void View::draw_cell(int row, int col, const uint32_t* chars, int n, int width, const CellStyle& st) {
  if (row < 0 || row >= rows_ || col < 0 || col >= cols_) return;
  const int cw = font_->w, ch = font_->h;
  int x = ox_ + col * cw, y = oy_ + row * ch;
  int w = width * cw;
  if (col + width > cols_) w = (cols_ - col) * cw;
  uint32_t fg = canvas_.color888(st.fg, st.fg, st.fg);
  auto* buf = (uint8_t*)canvas_.getBuffer();
  for (int r = 0; r < ch; ++r) memset(buf + (y + r) * w_ + x, st.bg, w);  // background
  uint32_t cp = n > 0 ? chars[0] : 0;
  if (cp > ' ' && cp != 0x7F) {
    if (const uint8_t* g = font_->glyph(cp)) {
      // Anti-aliased bitmap: blend fg over bg by coverage (16-entry table); bold = coverage smeared
      // 1 px right. Each row is assembled in internal RAM and copied to the PSRAM canvas at once.
      bool bold = st.bold && !font_is_geometric(cp);
      int gx = x + (w - cw) / 2;  // centred in a wide cell
      uint8_t lvl[16];
      int dfg = (int)st.fg - (int)st.bg;
      for (int k = 0; k < 16; ++k) lvl[k] = (uint8_t)(st.bg + dfg * k / 15);
      int span = std::min(cw + (bold ? 1 : 0), x + w - gx);
      uint8_t row[40];
      const int half = cw / 2;
      for (int r = 0; r < ch; ++r) {
        const uint8_t* src = g + r * half;
        uint8_t* dst = buf + (y + r) * w_ + gx;
        if (!bold && span == cw) {  // common case: two pixels per source byte, no smear
          for (int i = 0; i < half; ++i) {
            uint8_t b = src[i];
            row[2 * i] = lvl[b >> 4];
            row[2 * i + 1] = lvl[b & 15];
          }
        } else {
          int prev = 0;
          for (int c = 0; c < span; ++c) {
            int cov = c < cw ? ((c & 1) ? src[c >> 1] & 15 : src[c >> 1] >> 4) : 0;
            row[c] = lvl[bold && prev > cov ? prev : cov];
            prev = cov;
          }
        }
        memcpy(dst, row, span);
      }
    } else {
      // CJK and anything else: M5GFX's efont through the glyph cache, else a hollow box.
      int fh = ch >= 24 ? 24 : 16;
      const CjkGlyph& e = cjk_glyph(cp, st.bold, fh);
      if (e.w) {
        int gw = std::min<int>(e.w, w);
        int gx = x + (w - gw) / 2, gy = y + (ch - fh) / 2;
        int dfg = (int)st.fg - (int)st.bg;
        for (int r = 0; r < fh; ++r) {
          const uint8_t* src = e.px + r * CJK_MAX;
          uint8_t* dst = buf + (gy + r) * w_ + gx;
          for (int c = 0; c < gw; ++c)
            if (src[c]) dst[c] = (uint8_t)(st.bg + dfg * src[c] / 255);
        }
      } else {
        canvas_.drawRect(x + 2, y + 4, w - 4, ch - 8, fg);
      }
    }
  }
  if (st.underline) memset(buf + (y + ch - 2) * w_ + x, st.fg, w);
  if (st.strike) memset(buf + (y + ch / 2) * w_ + x, st.fg, w);
  mark_dirty(x, y, w, ch);
}

void View::paste_image(int x, int y, const uint8_t* px, int w, int h, int stride, uint8_t transparent) {
  static constexpr int8_t bayer[4][4] = {{-8, 0, -6, 2}, {4, -4, 6, -2}, {-5, 3, -7, 1}, {7, -1, 5, -3}};
  int x0 = std::max(0, x), y0 = std::max(top_, y);
  int x1 = std::min(x + w, w_), y1 = std::min(y + h, std::min(term_h_, oy_ + rows_ * font_->h));
  if (x0 >= x1 || y0 >= y1) return;
  auto* buf = (uint8_t*)canvas_.getBuffer();
  for (int yy = y0; yy < y1; ++yy) {
    const uint8_t* src = px + (yy - y) * stride + (x0 - x);
    uint8_t* dst = buf + yy * w_ + x0;
    const int8_t* bm = bayer[yy & 3];
    for (int xx = x0; xx < x1; ++xx, ++src, ++dst) {
      if (*src == transparent) continue;
      // 16 levels are 17 apart: a +-8 offset before rounding spreads the error spatially.
      int v = *src + bm[xx & 3];
      v = (std::max(0, std::min(255, v)) + 8) / 17 * 17;
      *dst = (uint8_t)v;
    }
  }
  mark_dirty(x0, y0, x1 - x0, y1 - y0);
}

void View::fill(uint8_t gray) {
  canvas_.fillScreen(canvas_.color888(gray, gray, gray));
  mark_dirty(0, 0, w_, h_);
}

void View::push(const Rect& r, uint8_t mode, const uint8_t* to_level) {
  if (!to_level) to_level = to_level_;
  const uint8_t* src = (const uint8_t*)canvas_.getBuffer();
  int w = r.x1 - r.x0 + 1, h = r.y1 - r.y0 + 1;
  if (orient_ == O_LAND) {
    pt_epd::update(*epd_, src, PANEL_W, r.x0, r.y0, w, h, to_level, mode, false);
    return;
  }
  // Rotate the rectangle into native panel coordinates (X, Y) through the staging buffer.
  int X0, Y0, PW, PH;
  if (orient_ == O_LAND_FLIP) { X0 = PANEL_W - 1 - r.x1; Y0 = PANEL_H - 1 - r.y1; PW = w; PH = h; }
  else if (orient_ == O_PORT) { X0 = r.y0; Y0 = PANEL_H - 1 - r.x1; PW = h; PH = w; }
  else { X0 = PANEL_W - 1 - r.y1; Y0 = r.x0; PW = h; PH = w; }
  for (int Y = Y0; Y < Y0 + PH; ++Y) {
    uint8_t* dst = stage_ + Y * PANEL_W;
    switch (orient_) {
      case O_LAND_FLIP: {  // x = W-1-X, y = H-1-Y
        const uint8_t* s = src + (PANEL_H - 1 - Y) * w_ + (PANEL_W - 1 - X0);
        for (int i = 0; i < PW; ++i) dst[X0 + i] = s[-i];
        break;
      }
      case O_PORT: {  // x = 539-Y, y = X
        const uint8_t* s = src + X0 * w_ + (PANEL_H - 1 - Y);
        for (int i = 0; i < PW; ++i) dst[X0 + i] = s[i * w_];
        break;
      }
      default: {  // O_PORT_FLIP: x = Y, y = 959-X
        const uint8_t* s = src + (PANEL_W - 1 - X0) * w_ + Y;
        for (int i = 0; i < PW; ++i) dst[X0 + i] = s[-i * w_];
        break;
      }
    }
  }
  pt_epd::update(*epd_, stage_, PANEL_W, X0, Y0, PW, PH, to_level, mode, false);
}

bool View::has_gray(const Rect& r) {
  auto buf = (const uint8_t*)canvas_.getBuffer();
  for (int y = r.y0; y <= r.y1; ++y) {
    const uint8_t* p = buf + y * w_;
    for (int x = r.x0; x <= r.x1; ++x) {
      uint8_t l = to_level_[p[x]];
      if (l != 0 && l != 15) return true;
    }
  }
  return false;
}

void View::flush() {
  for (int i = 0; i < dirty_ui_.n; ++i) push(dirty_ui_.r[i], pt_epd::MODE_FASTEST);
  for (int i = 0; i < dirty_.n; ++i) {
    const Rect& r = dirty_.r[i];
    push(r, pt_epd::MODE_FASTEST);
    if (lowq_.empty()) lowq_since_ms_ = millis();
    lowq_.add(r, 24);
    lowq_area_ += r.area();
  }
  dirty_.clear();
  dirty_ui_.clear();
}

void View::tick() {
  uint32_t now = millis();
  bool pending = !dirty_.empty() || !dirty_ui_.empty();
  if (pending && (now - last_draw_ms_ >= COALESCE_MS || now - first_dirty_ms_ >= MAX_LATENCY_MS)) {
    flush();
    pending = false;
  }
  // Once the screen has been quiet: redraw the fast-updated areas in 16 grays where they show gray
  // content (drawn black/white by the 1-bit waveform), or all of them once they have been hammered
  // enough to ghost.
  const bool quiet = now - last_draw_ms_ >= UPGRADE_IDLE_MS;
  const bool overdue = now - last_input_ms_ >= UPGRADE_IDLE_MS && now - lowq_since_ms_ >= UPGRADE_MAX_WAIT_MS &&
                       now - last_draw_ms_ >= UPGRADE_GAP_MS;
  if (!pending && !lowq_.empty() && (quiet || overdue)) {
    bool all = lowq_area_ >= UPGRADE_AREA;
    for (int i = 0; i < lowq_.n; ++i)
      if (all || has_gray(lowq_.r[i])) push(lowq_.r[i], pt_epd::MODE_TEXT);
    lowq_.clear();
    lowq_area_ = 0;
  }
}

void View::clean_refresh() {
  static uint8_t black[256], white[256];  // to_level tables that override the content
  for (int i = 0; i < 256; ++i) { black[i] = 0; white[i] = 15; }
  Rect all;
  all.add(0, 0, w_, h_);
  epd_->waitDisplay();
  push(all, pt_epd::MODE_FASTEST, black);
  epd_->waitDisplay();
  push(all, pt_epd::MODE_FASTEST, white);
  epd_->waitDisplay();
  push(all, pt_epd::MODE_QUALITY);
  dirty_.clear();
  dirty_ui_.clear();
  lowq_.clear();
  lowq_area_ = 0;
}

}  // namespace term
