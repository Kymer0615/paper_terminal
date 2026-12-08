#include "features.h"
#if PT_VIEW

#include "rd_layout.h"

#include <ctype.h>

#include <algorithm>
#include <new>

#include "font.h"
#include "rd_doc.h"
#include "rd_emoji.h"

extern "C" {
extern const uint8_t lgfx_efont_cn_16[];
extern const uint8_t lgfx_efont_cn_24[];
extern const uint8_t lgfx_efont_cn_24_b[];
}

namespace rd {

// ---------------------------------------------------------------------------
// u8g2 fonts (format: github.com/olikraus/u8g2/wiki/u8g2fontformat)

namespace {

struct Bits {
  const uint8_t* p;
  uint8_t pos;
  explicit Bits(const uint8_t* q) : p(q), pos(0) {}
  unsigned get(unsigned n) {
    unsigned v = *p >> pos;
    unsigned end = pos + n;
    if (end >= 8) {
      end -= 8;
      v |= p[1] << (8 - pos);
      ++p;
    }
    pos = end;
    return v & ((1u << n) - 1);
  }
  int sget(unsigned n) { return (int)get(n) - (1 << (n - 1)); }
};

}  // namespace

void U8g2Face::init(const uint8_t* f) {
  if (font_) return;
  em_ = f[10];  // max char height
  ascent_ = f[10] + (int8_t)f[12];
  ascii_ = (const uint8_t**)big_alloc(256 * sizeof(const uint8_t*));
  if (!ascii_) return;
  memset((void*)ascii_, 0, 256 * sizeof(const uint8_t*));
  const uint8_t* p = f + 23;
  for (; p[1]; p += p[1]) ascii_[p[0]] = p + 2;
  const uint8_t* uni = f + 23 + (f[21] << 8 | f[22]);
  const uint8_t* g = uni + (uni[0] << 8 | uni[1]);  // first group, after the jump table
  int n = 0;
  for (const uint8_t* q = g; (q[0] << 8 | q[1]) != 0; q += q[2]) ++n;
  cps_ = (uint16_t*)big_alloc(n * sizeof(uint16_t));
  offs_ = (uint32_t*)big_alloc(n * sizeof(uint32_t));
  if (!cps_ || !offs_) { n_ = 0; font_ = f; return; }
  for (const uint8_t* q = g; (q[0] << 8 | q[1]) != 0; q += q[2]) {
    cps_[n_] = (uint16_t)(q[0] << 8 | q[1]);
    offs_[n_] = (uint32_t)(q + 3 - f);
    ++n_;
  }
  font_ = f;
}

const uint8_t* U8g2Face::find(uint32_t cp) const {
  if (!font_) return nullptr;
  if (cp < 256) return ascii_ ? ascii_[cp] : nullptr;
  if (cp > 0xFFFF) return nullptr;
  int lo = 0, hi = n_ - 1;
  while (lo <= hi) {
    int mid = (lo + hi) >> 1;
    if (cps_[mid] == cp) return font_ + offs_[mid];
    if (cps_[mid] < cp) lo = mid + 1;
    else hi = mid - 1;
  }
  return nullptr;
}

bool U8g2Face::render(uint32_t cp, uint8_t* box) const {
  const uint8_t* g = find(cp);
  memset(box, 0, em_ * em_);
  if (!g) return false;
  const uint8_t* f = font_;
  Bits b(g);
  int w = b.get(f[4]), h = b.get(f[5]);
  int x = b.sget(f[6]), y = b.sget(f[7]);
  b.sget(f[8]);  // advance: CJK cells are one em
  int top = ascent_ - (y + h);
  int total = w * h, i = 0;
  if (!w) return true;
  while (i < total) {
    int zeros = b.get(f[2]), ones = b.get(f[3]);
    do {
      i += zeros;
      for (int k = 0; k < ones && i < total; ++k, ++i) {
        int px = x + i % w, py = top + i / w;
        if (px >= 0 && px < em_ && py >= 0 && py < em_) box[py * em_ + px] = 255;
      }
    } while (i < total && b.get(1));
  }
  return true;
}

// ---------------------------------------------------------------------------
// Glyph rendering

namespace {

// The next character at p: a code point, or a whole emoji sequence (EMOJI_BASE + its glyph).
inline uint32_t next_char(const char*& p, const char* e) {
  uint16_t g;
  if (size_t n = emoji_at(p, e, &g)) {
    p += n;
    return EMOJI_BASE + g;
  }
  return utf8_next(p, e);
}

U8g2Face g_cjk16, g_cjk24, g_cjk24b;
LatinFont g_latin[2];        // regular, bold (ASCII)
int g_base_num = 7, g_base_den = 8;  // baseline position in the em box (from efont)
constexpr int LATIN_EM = 44;  // FreeSerif 24pt: cap height 31 px; a bit larger than CJK looks even
constexpr int MAXPX = 64;     // largest glyph box (headings)
// Scratch for glyph rendering, in PSRAM: the whole firmware has ~60 KB of internal RAM to spare.
uint16_t* g_tmp = nullptr;  // MAXPX * MAXPX
uint8_t* g_src = nullptr;   // 64 * 64

// Box filter from sw x sh to dw x dh (coverage 0..255): exact pixel-area averaging.
void scale_box(const uint8_t* src, int sw, int sh, uint8_t* dst, int dw, int dh) {
  if (sw == dw && sh == dh) { memcpy(dst, src, sw * sh); return; }
  uint16_t* tmp = g_tmp;
  for (int y = 0; y < sh; ++y) {
    for (int x = 0; x < dw; ++x) {
      int a = x * sw * 256 / dw, b = (x + 1) * sw * 256 / dw;
      uint32_t sum = 0;
      for (int sx = a >> 8; sx <= (b - 1) >> 8 && sx < sw; ++sx) {
        int lo = std::max(a, sx * 256), hi = std::min(b, sx * 256 + 256);
        sum += src[y * sw + sx] * (hi - lo);
      }
      tmp[y * dw + x] = (uint16_t)(sum / (b - a));
    }
  }
  for (int y = 0; y < dh; ++y) {
    int a = y * sh * 256 / dh, b = (y + 1) * sh * 256 / dh;
    for (int x = 0; x < dw; ++x) {
      uint32_t sum = 0;
      for (int sy = a >> 8; sy <= (b - 1) >> 8 && sy < sh; ++sy) {
        int lo = std::max(a, sy * 256), hi = std::min(b, sy * 256 + 256);
        sum += tmp[sy * dw + x] * (hi - lo);
      }
      dst[y * dw + x] = (uint8_t)std::min<uint32_t>(255, sum / (b - a));
    }
  }
}

// The cell font to scale from for a pixel size: the exact one, else the next larger (shrinking
// keeps strokes crisper than enlarging), else the largest.
const term::Font* cell_font(int size) {
  int n;
  const term::Font* const* all = term::font_list(n);
  for (int i = 0; i < n; ++i)
    if (all[i]->h >= size) return all[i];
  return all[n - 1];
}

struct Glyph {
  int w = 0, h = 0;  // box
  int top = 0;       // box top below the em box top
  int left = 0;      // drawn at pen - left
  int adv = 0;
  uint8_t cov[MAXPX * MAXPX];
};

// Renders a glyph at `size` px into g. `wide`: one-em CJK cell from efont; `mono`: the
// terminal's cell font even for ASCII (code blocks).
void render_glyph(uint32_t cp, int size, bool bold, bool wide, bool mono, Glyph& g) {
  size = std::min(size, MAXPX);
  uint8_t* src = g_src;
  g.h = size;
  g.top = 0;
  g.left = 0;
  if (cp >= EMOJI_BASE) {
    g.w = g.adv = size;
    if (emoji_render((uint16_t)(cp - EMOJI_BASE), size, g.cov)) return;
    cp = 0xFFFD;
    wide = true;
  }
  const LatinFont& lf = g_latin[bold ? 1 : 0];
  if (!wide && !mono && lf.glyphs && cp >= lf.first && cp <= lf.last) {
    // Proportional serif, 1-bit at about twice the size: the area filter anti-aliases it.
    const GfxGlyph& gg = lf.glyphs[cp - lf.first];
    int sw = std::min<int>(gg.w, 64), sh = std::min<int>(gg.h, 64);
    const uint8_t* bits = lf.bitmap + gg.off;
    for (int i = 0; i < gg.w * gg.h; ++i) {
      int x = i % gg.w, y = i / gg.w;
      if (x < sw && y < sh) src[y * sw + x] = (bits[i >> 3] << (i & 7)) & 0x80 ? 255 : 0;
    }
    auto sc = [&](int v) { return (v * size + (v >= 0 ? LATIN_EM / 2 : -LATIN_EM / 2)) / LATIN_EM; };
    g.w = std::max(1, std::min(MAXPX, sc(sw) + 1));
    g.h = std::max(1, std::min(MAXPX, sc(sh) + 1));
    if (!sw || !sh) { g.w = g.h = 0; }
    else scale_box(src, sw, sh, g.cov, g.w, g.h);
    g.left = -sc(gg.xo);
    g.top = size * g_base_num / g_base_den + sc(gg.yo);
    g.adv = sc(gg.adv);
    return;
  }
  if (wide && (cp == 0x2014 || cp == 0x2026)) {
    // Chinese dash and ellipsis: a rule across the cell ("——" joins up) and three centred dots;
    // efont draws them small and low.
    g.w = g.adv = size;
    memset(g.cov, 0, size * size);
    int t = std::max(2, size / 14), y0 = size / 2 - t / 2;
    if (cp == 0x2014) {
      for (int y = y0; y < y0 + t; ++y) memset(g.cov + y * size, 255, size);
    } else {
      int d = std::max(2, size / 9);
      for (int k = 0; k < 3; ++k) {
        int cx = size * (2 * k + 1) / 6 - d / 2;
        for (int y = 0; y < d; ++y) memset(g.cov + (size / 2 - d / 2 + y) * size + cx, 255, d);
      }
    }
    return;
  }
  const term::Font* cf = wide ? nullptr : cell_font(size);
  const uint8_t* bm = cf ? cf->glyph(cp) : nullptr;
  if (!bm) {
    const U8g2Face& face = (size <= 16 && !bold) ? g_cjk16 : bold ? g_cjk24b : g_cjk24;
    int em = face.em();
    if (face.render(cp, src)) {
      g.w = size;
      g.adv = size;
      scale_box(src, em, em, g.cov, size, size);
      if (!wide) {  // narrow fallback (accented letters etc.): trim like the cell glyphs below
        int l = size, r = -1;
        for (int y = 0; y < size; ++y)
          for (int x = 0; x < size; ++x)
            if (g.cov[y * size + x] > 24) { l = std::min(l, x); r = std::max(r, x); }
        if (r < 0) { g.adv = size / 3; return; }
        g.left = l;
        g.adv = r - l + 1 + std::max(1, size / 10);
      }
      return;
    }
    if (wide && (cf = cell_font(size)) && (bm = cf->glyph(cp))) {
      // Fall through to the cell font below.
    } else {
      // Missing everywhere: a hollow box, like the terminal.
      g.w = g.adv = wide ? size : size / 2;
      memset(g.cov, 0, g.w * g.h);
      for (int y = size / 6; y < size - size / 6; ++y)
        for (int x = 2; x < g.w - 2; ++x)
          if (y == size / 6 || y == size - size / 6 - 1 || x == 2 || x == g.w - 3) g.cov[y * g.w + x] = 160;
      return;
    }
  }
  // Cell font: 4-bit coverage, high nibble = left pixel; bold = smeared 1 px right.
  int fw = cf->w, fh = cf->h;
  for (int y = 0; y < fh; ++y) {
    int prev = 0;
    for (int x = 0; x < fw; ++x) {
      uint8_t byte = bm[y * (fw / 2) + x / 2];
      int c = ((x & 1) ? byte & 15 : byte >> 4) * 17;
      src[y * fw + x] = (uint8_t)(bold && prev > c ? prev : c);
      prev = c;
    }
  }
  int dw = (fw * size + fh / 2) / fh;
  g.w = dw;
  scale_box(src, fw, fh, g.cov, dw, size);
  if (wide || mono) { g.adv = dw; return; }
  int l = dw, r = -1;
  for (int y = 0; y < size; ++y)
    for (int x = 0; x < dw; ++x)
      if (g.cov[y * dw + x] > 24) { l = std::min(l, x); r = std::max(r, x); }
  if (r < 0) {  // space-like
    g.adv = cp == ' ' ? (size * 3 + 5) / 10 : dw;
    return;
  }
  g.left = l;
  g.adv = r - l + 1 + std::max(1, (size + 4) / 9);
}

// Advance cache for proportional glyphs (pagination measures every character).
struct AdvSlot {
  uint32_t key = 0;
  int16_t adv = 0;
};
AdvSlot* g_adv = nullptr;
constexpr int ADV_SLOTS = 4096;
Glyph* g_glyph = nullptr;  // scratch

int narrow_adv(uint32_t cp, int size, bool bold, bool mono) {
  uint32_t key = (cp & 0x1FFFFF) | (uint32_t)(size & 63) << 21 | (bold ? 1u << 27 : 0) | (mono ? 1u << 28 : 0) | 1u << 31;
  AdvSlot& s = g_adv[(key * 2654435761u >> 18) % ADV_SLOTS];
  if (s.key == key) return s.adv;
  render_glyph(cp, size, bold, false, mono, *g_glyph);
  s.key = key;
  s.adv = (int16_t)g_glyph->adv;
  return s.adv;
}

void blit(Surface& s, const Glyph& g, int x, int y, uint8_t ink) {
  int k = 255 - ink;
  for (int r = 0; r < g.h; ++r) {
    int yy = y + g.top + r;
    if (yy < 0 || yy >= s.h) continue;
    const uint8_t* src = g.cov + r * g.w;
    uint8_t* dst = s.px + yy * s.w;
    for (int c = 0; c < g.w; ++c) {
      int xx = x + c;
      if (!src[c] || xx < 0 || xx >= s.w) continue;
      uint8_t v = (uint8_t)(255 - src[c] * k / 255);
      if (v < dst[xx]) dst[xx] = v;
    }
  }
}

bool no_start(uint32_t c) {  // must not begin a line
  switch (c) {
    case ',': case '.': case ';': case ':': case '!': case '?': case ')': case ']': case '}': case '%':
    case 0x3001: case 0x3002: case 0xFF0C: case 0xFF0E: case 0xFF1A: case 0xFF1B: case 0xFF1F: case 0xFF01:
    case 0xFF09: case 0x300D: case 0x300F: case 0x3011: case 0x300B: case 0x3009: case 0x3015: case 0xFF5D:
    case 0x201D: case 0x2019: case 0x2026: case 0x30FC: case 0xFF05: case 0x00BB: case 0x3017: case 0xFF3D:
      return true;
  }
  return false;
}

bool no_end(uint32_t c) {  // must not end a line
  switch (c) {
    case '(': case '[': case '{': case 0xFF08: case 0x300C: case 0x300E: case 0x3010: case 0x300A:
    case 0x3008: case 0x3014: case 0xFF5B: case 0x201C: case 0x2018: case 0x00AB: case 0x3016: case 0xFF3B:
      return true;
  }
  return false;
}

}  // namespace

// ---------------------------------------------------------------------------
// Layout

// Two-pixel steps around the usual reading sizes, larger steps beyond (efont is 16 and 24 px
// natively; the rest is area-filtered). 44 px headings (x1.5) stay within MAXPX.
static const int kSizes[] = {16, 18, 20, 22, 24, 26, 28, 30, 32, 36, 40, 44};
static const int kLines[] = {120, 130, 140, 150, 160, 170, 180, 200};
static const int kMargins[] = {8, 16, 24, 32, 40, 48, 64, 80};
const int* Layout::sizes(int& n) { n = sizeof(kSizes) / sizeof(kSizes[0]); return kSizes; }
const int* Layout::line_steps(int& n) { n = sizeof(kLines) / sizeof(kLines[0]); return kLines; }
const int* Layout::margin_steps(int& n) { n = sizeof(kMargins) / sizeof(kMargins[0]); return kMargins; }

void Layout::init_fonts(const LatinFont* regular, const LatinFont* bold) {
  if (regular) g_latin[0] = *regular;
  if (bold) g_latin[1] = *bold;
  g_cjk16.init(lgfx_efont_cn_16);
  g_cjk24.init(lgfx_efont_cn_24);
  g_cjk24b.init(lgfx_efont_cn_24_b);
  g_base_num = g_cjk24.ascent();
  g_base_den = g_cjk24.em();
  if (!g_adv) {
    g_adv = (AdvSlot*)big_alloc(sizeof(AdvSlot) * ADV_SLOTS);
    memset((void*)g_adv, 0, sizeof(AdvSlot) * ADV_SLOTS);
  }
  if (!g_glyph) g_glyph = new (big_alloc(sizeof(Glyph))) Glyph;
  if (!g_tmp) g_tmp = (uint16_t*)big_alloc(MAXPX * MAXPX * sizeof(uint16_t));
  if (!g_src) g_src = (uint8_t*)big_alloc(64 * 64);
}

bool Layout::wide(uint32_t cp) const {
  if (is_wide(cp) || cp >= EMOJI_BASE) return true;
  // In Chinese text these are full-width (the cell fonts draw them narrow, for terminals).
  return cjk_doc_ && (cp == 0x201C || cp == 0x201D || cp == 0x2018 || cp == 0x2019 || cp == 0x2026 ||
                      cp == 0x2014 || cp == 0x00B7);
}

int Layout::adv(uint32_t cp, int size, bool bold, bool mono) const {
  if (wide(cp)) return size;
  if (cp == 0x3000) return size;
  if (is_zero_width(cp)) return 0;
  // A code-font space is one cell wide (the cell font has no space glyph; the efont fallback
  // would make it a third of an em, which broke the columns of tables and code indentation).
  if (cp == ' ' || is_space(cp)) return mono ? narrow_adv('0', size, false, true) : narrow_adv(' ', size, bold, false);
  return narrow_adv(cp, size, bold, mono);
}

bool Layout::can_break(uint32_t a, uint32_t b) const {
  if (no_start(b) || no_end(a)) return false;
  if (wide(a) || wide(b)) return !(a == 0x2014 && b == 0x2014) && !(a == 0x2026 && b == 0x2026);
  if ((a == '-' || a == '/' || a == 0x2013) && b > ' ') return true;
  return false;
}

void Layout::set_doc(const char* text, uint32_t len) {
  text_ = text;
  len_ = len;
  // Chinese text? Sample the start: more wide characters than Latin letters.
  uint32_t wide_n = 0, latin = 0;
  const char* e = text + std::min<uint32_t>(len, 65536);
  for (const char* p = text; p < e;) {
    uint32_t c = utf8_next(p, e);
    if (is_wide(c)) ++wide_n;
    else if (c < 0x80 && isalpha((int)c)) ++latin;
  }
  cjk_doc_ = wide_n > latin / 3;
  starts_.clear();
}

void Layout::set_geometry(int w, int h, const Params& p) {
  w_ = w;
  h_ = h;
  size_ = std::max(12, std::min(p.size, MAXPX * 3 / 4));
  line_pct_ = p.line_pct > 0 ? std::max(100, std::min(p.line_pct, 250)) : (cjk_doc_ ? 160 : 140);
  margin_x_ = p.margin > 0 ? std::min(p.margin, w / 4) : std::max(size_, w / 22);
  top_ = std::max(16, size_ * 2 / 3);
  bottom_ = 36;  // footer band
  starts_.clear();
  frontier_ = 0;
  done_ = len_ == 0;
  if (done_) starts_.push_back(0);
}

Layout::Style Layout::para_style(uint32_t ps, uint32_t* text_start) const {
  Style st;
  int body = size_;
  st.size = body;
  uint32_t p = ps;
  char m = p < len_ ? text_[p] : 0;
  if (m == M_HEAD && p + 1 < len_) {
    int lvl = text_[p + 1] - '0';
    st.kind = M_HEAD;
    st.bold = true;
    st.size = std::min(MAXPX, lvl <= 1 ? body * 3 / 2 : lvl == 2 ? body * 5 / 4 : body);
    p += 2;
  } else if (m == M_PRE || m == M_TABLE || m == M_QUOTE) {
    st.kind = m == M_TABLE ? M_PRE : m;
    st.shade = m == M_PRE;
    if (m == M_QUOTE) st.indent = body * 3 / 2;
    if (st.kind == M_PRE) st.size = std::max(16, body * 5 / 6);
    p += 1;
  }
  st.pitch = st.kind == M_PRE ? st.size * 5 / 4 : st.kind == M_HEAD ? st.size * 3 / 2 : st.size * line_pct_ / 100;
  if (st.kind == 0 || st.kind == M_QUOTE) st.hang = hang_width(p, st);
  if (text_start) *text_start = p;
  return st;
}

// The width of a list item's marker ("• ", "12. ", "☐ ", after U+3000 nesting), 0 if the
// paragraph is not one.
int Layout::hang_width(uint32_t pos, const Style& st) const {
  const char* p = text_ + pos;
  const char* e = text_ + std::min<uint32_t>(len_, pos + 64);
  int x = 0;
  bool item = false;
  while (p < e && *p != '\n') {
    const char* q = p;
    uint32_t c = utf8_next(q, e);
    if (c == 0x3000) { x += st.size; p = q; continue; }
    if (c == 0x2022 || c == 0x2610 || c == 0x2611) {
      x += adv(c, st.size, false, false);
      p = q;
      item = true;
    } else if (c >= '0' && c <= '9' && !item) {
      const char* d = p;
      int w = 0;
      while (d < e && *d >= '0' && *d <= '9') w += adv((uint8_t)*d++, st.size, false, false);
      if (d + 1 >= e || (*d != '.' && *d != ')') || d[1] != ' ') return 0;
      x += w + adv((uint8_t)*d, st.size, false, false);
      p = d + 1;
      item = true;
    } else {
      break;
    }
    if (p < e && *p == ' ') { x += adv(' ', st.size, false, false); ++p; }
  }
  return item && x < (w_ - 2 * margin_x_) / 2 ? x : 0;
}

// One line from pos: greedy, breaking at spaces and between CJK characters, with closing
// punctuation allowed to hang into the right margin instead of starting the next line.
void Layout::line_at(uint32_t pos, const Style& st, bool bold, bool para_start, Line& ln) const {
  const int maxw = w_ - 2 * margin_x_ - st.indent;
  ln.bold_in = bold;
  const char* t = text_;
  const char* e = text_ + len_;
  const char* p = t + pos;
  if (!para_start && st.kind != M_PRE)
    while (p < e && *p == ' ') ++p;  // a wrapped line does not start with the space it broke at
  ln.start = (uint32_t)(p - t);
  // Chinese paragraphs start two characters in (EPUB/Markdown text loses its CSS text-indent).
  ln.x0 = para_start ? 0 : st.hang;
  if (para_start && cjk_doc_ && st.kind == 0 && p < e && *p != ' ' && *p != BOLD_ON) {
    const char* q = p;
    uint32_t c0 = utf8_next(q, e);
    if (c0 != 0x3000 && c0 != 0x2022 && !(c0 >= '0' && c0 <= '9')) ln.x0 = 2 * st.size;
  }
  int x = ln.x0;
  const char* brk_end = nullptr;  // best break so far: content end, next line start, width
  const char* brk_next = nullptr;
  int brk_w = 0;
  bool brk_bold = bold;
  uint32_t prev = 0;
  bool hanging = false;
  while (p < e && *p != '\n') {
    const char* q = p;
    uint32_t cp = next_char(q, e);
    if (cp == (uint8_t)BOLD_ON || cp == (uint8_t)BOLD_OFF) {
      bold = cp == (uint8_t)BOLD_ON;
      p = q;
      continue;
    }
    if (cp == ' ' && st.kind != M_PRE) {
      if (prev != ' ') { brk_end = p; brk_w = x; }
      brk_next = q;
      brk_bold = bold;
    } else if (prev && prev != ' ' && can_break(prev, cp)) {
      brk_end = brk_next = p;
      brk_w = x;
      brk_bold = bold;
    }
    int a = adv(cp, st.size, bold || st.bold, st.kind == M_PRE);
    if (x + a > maxw && x > ln.x0 && cp != ' ') {
      if (no_start(cp) && x + a <= maxw + st.size && st.kind != M_PRE) {
        // Hang it (and any closing punctuation right after it, "。」"); the line ends there.
        hanging = true;
        x += a;
        p = q;
        prev = cp;
        continue;
      }
      if (hanging && !(no_start(cp) && brk_end && brk_end > t + ln.start)) {
        ln.end = ln.next = (uint32_t)(p - t);
        ln.width = x;
      } else if (brk_end && brk_end > t + ln.start) {
        ln.end = (uint32_t)(brk_end - t);
        ln.next = (uint32_t)(brk_next - t);
        ln.width = brk_w;
        (void)brk_bold;
      } else {
        ln.end = ln.next = (uint32_t)(p - t);
        ln.width = x;
      }
      ln.para_end = false;
      return;
    }
    if (hanging && !no_start(cp)) {
      ln.end = ln.next = (uint32_t)(p - t);
      ln.width = x;
      ln.para_end = false;
      return;
    }
    x += a;
    p = q;
    prev = cp;
  }
  ln.end = (uint32_t)(p - t);
  ln.next = p < e ? ln.end + 1 : ln.end;
  ln.width = x;
  ln.para_end = true;
}

void Layout::draw_line(Surface* s, const Line& ln, const Style& st, int y, Hit* hit) const {
  const char* e = text_ + ln.end;
  const int maxw = w_ - 2 * margin_x_ - st.indent;
  // Justification: stretch the gaps of every line that wrapped; spaces in Latin text, every
  // break opportunity in CJK text. Not when it would open up huge holes.
  int gaps = 0, spaces = 0;
  uint32_t prev = 0;
  bool lead = true;
  for (const char* p = text_ + ln.start; p < e;) {
    uint32_t cp = next_char(p, e);
    if (cp == (uint8_t)BOLD_ON || cp == (uint8_t)BOLD_OFF) continue;
    if (cp == ' ') { if (!lead && prev != ' ') ++spaces; }
    else {
      if (prev && prev != ' ' && (wide(prev) || wide(cp))) ++gaps;
      lead = false;
    }
    prev = cp;
  }
  int extra = maxw - ln.width;  // width includes x0
  bool justify = !ln.para_end && st.kind != M_PRE && extra > 0;
  bool by_space = spaces > 0 && (gaps == 0 || spaces * 4 >= gaps);
  int slots = by_space ? spaces : gaps;
  if (justify && (slots == 0 || extra > slots * st.size / (by_space ? 1 : 3))) justify = false;

  if (s && st.shade) {  // code: a light gray band, joining the lines of a block
    int pad = st.size / 3;
    int x0 = std::max(0, margin_x_ + st.indent - pad), x1 = std::min(s->w, w_ - margin_x_ + pad);
    for (int yy = std::max(0, y); yy < std::min(s->h, y + st.pitch); ++yy)
      for (int xx = x0; xx < x1; ++xx) {
        uint8_t& v = s->px[yy * s->w + xx];
        if (v > 232) v = 232;
      }
  }
  int x = margin_x_ + st.indent + ln.x0;
  int gy = y + (st.pitch - st.size) / 2;
  bool bold = ln.bold_in;
  int slot = 0;
  prev = 0;
  lead = true;
  for (const char* p = text_ + ln.start; p < e;) {
    const char* at = p;
    uint32_t cp = next_char(p, e);
    if (cp == (uint8_t)BOLD_ON || cp == (uint8_t)BOLD_OFF) { bold = cp == (uint8_t)BOLD_ON; continue; }
    bool b = bold || st.bold;
    if (justify) {
      bool is_slot = by_space ? (cp == ' ' && !lead && prev != ' ')
                              : (cp != ' ' && prev && prev != ' ' && (wide(prev) || wide(cp)));
      if (is_slot) {
        x += extra * (slot + 1) / slots - extra * slot / slots;
        ++slot;
      }
    }
    if (cp != ' ') lead = false;
    prev = cp;
    int a = adv(cp, st.size, b, st.kind == M_PRE);
    if (hit && hit->x >= x && hit->x < x + a) hit->off = (uint32_t)(at - text_);
    if (s && cp != ' ' && cp != 0x3000 && cp >= 0x20 && !is_space(cp) && !is_zero_width(cp)) {
      render_glyph(cp, st.size, b, wide(cp), st.kind == M_PRE, *g_glyph);
      blit(*s, *g_glyph, x - g_glyph->left, gy, 0);
    }
    x += a;
  }
}

// Lays out one page from `start`; draws it when `draw` is set. Returns where the next page starts.
uint32_t Layout::page_end(uint32_t start, Surface* draw, Hit* hit) {
  const int bottom = h_ - bottom_;
  const int body = size_;
  int y = top_;
  bool first = true;
  uint32_t pos = start, para_pos = start;
  // Mid-paragraph start: recover the paragraph's style and bold state.
  uint32_t ps = pos;
  while (ps > 0 && text_[ps - 1] != '\n') --ps;
  bool at_para = ps == pos;
  uint32_t ts;
  Style st = para_style(ps, &ts);
  bool bold = false;
  if (!at_para)
    for (uint32_t i = ts; i < pos; ++i) {
      if (text_[i] == BOLD_ON) bold = true;
      else if (text_[i] == BOLD_OFF) bold = false;
    }
  while (pos < len_) {
    if (at_para) {
      char m = text_[pos];
      if (m == M_PAGE) {
        if (!first) return pos;
        pos += 2;
        continue;
      }
      if (m == M_RULE) {
        int h = body;
        if (y + h > bottom && !first) return pos;
        if (draw) {
          int w = (w_ - 2 * margin_x_) / 3, x0 = (w_ - w) / 2;
          for (int x = x0; x < x0 + w; ++x) draw->px[(y + h / 2) * draw->w + x] = 96;
        }
        y += h;
        pos += 2;
        first = false;
        continue;
      }
      if (m == '\n') {  // blank line
        if (!first) y += body * 4 / 5;
        ++pos;
        continue;
      }
      para_pos = pos;
      bool block = st.kind == M_PRE && !first, block_shade = st.shade;  // the paragraph before
      st = para_style(pos, &ts);
      bold = false;
      // Lines of one code block or table follow each other; the block itself is set off.
      bool same_block = block && st.kind == M_PRE && st.shade == block_shade;
      int gap = first || same_block ? 0 : st.kind == M_HEAD ? st.size : body * 2 / 5;
      // A heading needs room for itself and a line of what follows.
      int need = gap + st.pitch + (st.kind == M_HEAD ? body * 8 / 5 : 0);
      if (!first && y + need > bottom) return pos;
      y += gap;
      pos = ts;
    }
    Line ln;
    line_at(pos, st, bold, at_para, ln);
    if (!first && y + (st.pitch + st.size) / 2 > bottom) return at_para ? para_pos : pos;
    if (draw) draw_line(draw, ln, st, y);
    if (hit && hit->y >= y && hit->y < y + st.pitch) {
      draw_line(nullptr, ln, st, y, hit);
      return pos;
    }
    // Bold state carried to the next line.
    for (uint32_t i = ln.start; i < ln.next && i < len_; ++i) {
      if (text_[i] == BOLD_ON) bold = true;
      else if (text_[i] == BOLD_OFF) bold = false;
    }
    y += st.pitch;
    first = false;
    if (ln.next <= pos) ln.next = pos + 1;  // never stall
    pos = ln.next;
    at_para = ln.para_end;
  }
  return len_;
}

uint32_t Layout::norm(uint32_t pos) const {
  if (pos >= len_) return len_;
  while (pos > 0 && ((uint8_t)text_[pos] & 0xC0) == 0x80) --pos;  // character boundary
  // At a paragraph start: skip page breaks and blank lines, the page shows what follows.
  while (pos < len_ && (pos == 0 || text_[pos - 1] == '\n')) {
    if (text_[pos] == M_PAGE && pos + 1 < len_) pos += 2;
    else if (text_[pos] == '\n') pos += 1;
    else break;
  }
  return std::min(pos, len_);
}

bool Layout::extend(int max_pages) {
  for (int k = 0; k < max_pages && !done_; ++k) {
    uint32_t pos = norm(frontier_);
    if (pos >= len_) {
      done_ = true;
      if (starts_.empty()) starts_.push_back(0);
      break;
    }
    starts_.push_back(pos);
    uint32_t next = page_end(pos, nullptr);
    frontier_ = next > pos ? next : pos + 1;
  }
  if (frontier_ >= len_ && !done_) done_ = true;
  return done_;
}

int Layout::page_of(uint32_t off) const {
  auto it = std::upper_bound(starts_.begin(), starts_.end(), off);
  return it == starts_.begin() ? 0 : (int)(it - starts_.begin()) - 1;
}

int Layout::exact(uint32_t off) const {
  auto it = std::lower_bound(starts_.begin(), starts_.end(), off);
  return it != starts_.end() && *it == off ? (int)(it - starts_.begin()) : -1;
}

uint32_t Layout::render_at(uint32_t start, Surface* s) {
  start = norm(start);
  if (start >= len_) return len_;
  uint32_t next = page_end(start, s);
  return norm(next > start ? next : start + 1);
}

uint32_t Layout::hit(uint32_t start, int x, int y) {
  start = norm(start);
  if (start >= len_) return UINT32_MAX;
  Hit h;
  h.x = x;
  h.y = y;
  page_end(start, nullptr, &h);
  return h.off;
}

uint32_t Layout::prev_start(uint32_t start) {
  start = norm(start);
  if (start == 0 || len_ == 0) return 0;
  if (!starts_.empty() && (start < frontier_ || done_)) {
    int k = page_of(start);
    if (starts_[k] < start) return starts_[k];
    return k > 0 ? starts_[k - 1] : 0;
  }
  // Not in the page table yet: lay out a few pages forward from an earlier anchor and take the
  // last one that starts before `start`. The anchor is a chapter break (pages after it are exactly
  // the book's) or else a paragraph start about three pages back.
  uint32_t limit = start;  // before the page breaks and blank lines that precede `start`
  for (;;) {
    if (limit >= 2 && text_[limit - 1] == '\n' && text_[limit - 2] == M_PAGE && (limit == 2 || text_[limit - 3] == '\n')) limit -= 2;
    else if (limit >= 1 && text_[limit - 1] == '\n' && (limit == 1 || text_[limit - 2] == '\n')) limit -= 1;
    else break;
  }
  if (limit == 0) return 0;
  int lines = std::max(1, (h_ - top_ - bottom_) / std::max(1, size_ * line_pct_ / 100));
  int per_line = std::max(4, (w_ - 2 * margin_x_) / std::max(1, size_));
  uint32_t est = (uint32_t)(lines * per_line * (cjk_doc_ ? 3 : 2));
  uint32_t from = limit > 3 * est ? limit - 3 * est : 0;
  uint32_t anchor = from;
  for (uint32_t p = limit - 1; p > from; --p)
    if (text_[p] == M_PAGE && text_[p - 1] == '\n') { anchor = p; break; }
  if (anchor == from)
    while (anchor > 0 && text_[anchor - 1] != '\n' && from - anchor < 65536) --anchor;
  uint32_t pos = norm(anchor), last = pos;
  while (pos < limit) {
    last = pos;
    uint32_t next = render_at(pos, nullptr);
    if (next <= pos) break;
    pos = next;
  }
  return last < start ? last : 0;
}

int Layout::text_width(const char* s, int size, bool bold) {
  int x = 0;
  const char* e = s + strlen(s);
  while (s < e) {
    uint32_t cp = next_char(s, e);
    if (cp < 0x20 || is_zero_width(cp)) continue;
    if (is_space(cp)) cp = ' ';
    x += is_wide(cp) || cp >= EMOJI_BASE ? size : narrow_adv(cp, size, bold, false);
  }
  return x;
}

int Layout::draw_text(Surface& surf, int x, int y, const char* s, int size, bool bold, uint8_t ink) {
  const char* e = s + strlen(s);
  while (s < e) {
    uint32_t cp = next_char(s, e);
    if (cp < 0x20 || is_zero_width(cp)) continue;
    if (is_space(cp)) cp = ' ';
    bool w = is_wide(cp) || cp >= EMOJI_BASE;
    int a = w ? size : narrow_adv(cp, size, bold, false);
    if (cp != ' ') {
      render_glyph(cp, size, bold, w, false, *g_glyph);
      blit(surf, *g_glyph, x - g_glyph->left, y, ink);
    }
    x += a;
  }
  return x;
}

}  // namespace rd

#endif  // PT_VIEW
