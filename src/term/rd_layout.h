// Text layout for the e-book viewer: fonts, line breaking (CJK rules, hanging punctuation,
// justification) and pagination of an rd_doc document into an 8-bit gray buffer. Pagination is
// lazy: any page can be drawn from a byte offset at once, while the page table (for page numbers)
// is built in the background.
//
// Fonts: Latin, Greek, Cyrillic and symbols come from the terminal's anti-aliased cell fonts (set
// proportionally: each glyph is trimmed to its ink), CJK from M5GFX's efont (already in flash for
// the terminal). Sizes between the native ones are scaled with an area filter, which gives the
// 1-bit efont glyphs anti-aliased edges. Glyphs are looked up through an index built once per
// face, so the ~30 ms efont search per character of M5GFX's own drawString is avoided.
#pragma once

#include <stdint.h>

#include <vector>

#include "rd_mem.h"

namespace rd {

// Proportional Latin face: an Adafruit GFX font (M5GFX's FreeSerif 24pt), same layout as
// lgfx::GFXglyph.
struct GfxGlyph {
  uint32_t off;
  uint8_t w, h, adv;
  int8_t xo, yo;
};
struct LatinFont {
  const uint8_t* bitmap = nullptr;
  const GfxGlyph* glyphs = nullptr;
  uint16_t first = 0, last = 0;
};

struct Surface {  // 8-bit gray, 0 = black, row stride = w
  uint8_t* px;
  int w, h;
};

// One em-sized glyph face from an u8g2 font (efont): sorted index of code points.
class U8g2Face {
 public:
  void init(const uint8_t* font);
  bool ready() const { return font_ != nullptr; }
  int em() const { return em_; }
  int ascent() const { return ascent_; }
  // Renders the glyph into an em x em coverage box (0 / 255); false if the font lacks it.
  bool render(uint32_t cp, uint8_t* box) const;
  bool has(uint32_t cp) const { return find(cp) != nullptr; }

 private:
  const uint8_t* find(uint32_t cp) const;
  const uint8_t* font_ = nullptr;
  const uint8_t** ascii_ = nullptr;  // 256 entries (PSRAM: internal RAM is scarce)
  uint16_t* cps_ = nullptr;
  uint32_t* offs_ = nullptr;
  int n_ = 0, em_ = 0, ascent_ = 0;
};

class Layout {
 public:
  // Body text sizes offered by the viewer, in pixels (smallest first).
  static const int* sizes(int& n);
  // Line pitch in percent of the text size and side margins in pixels, as offered by the viewer.
  static const int* line_steps(int& n);
  static const int* margin_steps(int& n);

  // Fonts are global; call once (the CJK indexes take ~400 KB of PSRAM).
  static void init_fonts(const LatinFont* regular, const LatinFont* bold);

  struct Params {
    int size = 24;     // body text, pixels
    int line_pct = 0;  // line pitch in % of the size; 0 = default (160 for Chinese, 140 otherwise)
    int margin = 0;    // left/right margin in pixels; 0 = default (depends on size and width)
  };

  void set_doc(const char* text, uint32_t len);
  // Page size and text settings; forgets the page table (the caller keeps reading positions as
  // byte offsets, which survive any change).
  void set_geometry(int w, int h, const Params& p);
  int line_pct() const { return line_pct_; }  // effective values
  int margin() const { return margin_x_; }
  int size() const { return size_; }
  bool cjk() const { return cjk_doc_; }

  // The page table is built incrementally from the start of the book (extend() lays out up to
  // `max_pages` more; true once the whole book is done). Any page can be shown before that:
  // render_at() lays out one page from an arbitrary offset, prev_start() finds the page before
  // an offset with a short local layout.
  bool extend(int max_pages);
  bool done() const { return done_; }
  uint32_t frontier() const { return frontier_; }  // page table complete up to here
  int pages() const { return (int)starts_.size(); }  // laid out so far
  uint32_t page_start(int i) const { return starts_[i]; }
  int page_of(uint32_t offset) const;  // among the pages laid out so far
  int exact(uint32_t offset) const;    // page index starting exactly there, else -1
  // Draws (when `s` is given) the page starting at `start`; returns where the next one starts.
  uint32_t render_at(uint32_t start, Surface* s);
  uint32_t prev_start(uint32_t start);
  // The document offset of the character drawn at (x, y) on the page starting at `start`, or
  // UINT32_MAX (for tapping links).
  uint32_t hit(uint32_t start, int x, int y);
  // A page start for an offset: past page breaks and blank lines, at a character boundary.
  uint32_t norm(uint32_t offset) const;
  uint32_t length() const { return len_; }

  // Single-line strings for the viewer's own chrome (footer, menu).
  static int text_width(const char* utf8, int size, bool bold = false);
  static int draw_text(Surface& s, int x, int y, const char* utf8, int size, bool bold = false, uint8_t ink = 0);

 private:
  struct Style {
    int size = 24, pitch = 38, indent = 0;
    char kind = 0;  // 0 body, M_HEAD, M_PRE (also tables), M_QUOTE
    bool bold = false;
    bool shade = false;  // code: a light gray band behind the lines
    int hang = 0;        // list items: wrapped lines start under the text, after the bullet
  };
  struct Line {
    uint32_t start, end, next;
    int width, x0;  // x0: first-line indent (included in width)
    bool para_end, bold_in;
  };
  struct Hit {  // hit test: a point on the page -> the character drawn there
    int x, y;
    uint32_t off = UINT32_MAX;
  };
  uint32_t page_end(uint32_t start, Surface* draw, Hit* hit = nullptr);
  Style para_style(uint32_t para_start, uint32_t* text_start) const;
  void line_at(uint32_t pos, const Style& st, bool bold, bool para_start, Line& ln) const;
  void draw_line(Surface* s, const Line& ln, const Style& st, int y, Hit* hit = nullptr) const;
  int adv(uint32_t cp, int size, bool bold, bool mono) const;
  bool can_break(uint32_t a, uint32_t b) const;
  bool wide(uint32_t cp) const;
  int hang_width(uint32_t p, const Style& st) const;

  const char* text_ = nullptr;
  uint32_t len_ = 0;
  bool cjk_doc_ = false;  // quotes, dashes and ellipses are full width in Chinese text
  int w_ = 540, h_ = 960, size_ = 24, line_pct_ = 160;
  int margin_x_ = 24, top_ = 20, bottom_ = 40;
  std::vector<uint32_t> starts_;
  uint32_t frontier_ = 0;
  bool done_ = false;
};

}  // namespace rd
