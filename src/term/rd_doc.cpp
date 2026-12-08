#include "features.h"
#if PT_VIEW

#include "rd_doc.h"
#include "rd_emoji.h"

#include <ctype.h>
#include <stdio.h>
#include <strings.h>

#include <algorithm>
#include <vector>

namespace rd {

extern const uint16_t kGbkTable[126 * 191];

bool is_wide(uint32_t cp) {
  return (cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0x303E) || (cp >= 0x3041 && cp <= 0x33FF) ||
         (cp >= 0x3400 && cp <= 0x4DBF) || (cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0xA000 && cp <= 0xA4CF) ||
         (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFE30 && cp <= 0xFE4F) ||
         (cp >= 0xFF00 && cp <= 0xFF60) || (cp >= 0xFFE0 && cp <= 0xFFE6);
}

bool is_zero_width(uint32_t cp) {
  return cp == 0xAD || cp == 0x34F || cp == 0x61C || cp == 0x180E || (cp >= 0x200B && cp <= 0x200F) ||
         (cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2060 && cp <= 0x206F) || cp == 0xFEFF ||
         (cp >= 0xFE00 && cp <= 0xFE0F) || (cp >= 0xFFF0 && cp <= 0xFFFB && cp != 0xFFFD) ||
         (cp >= 0xE0000 && cp <= 0xE01EF) || (cp >= 0x80 && cp < 0xA0);
}

bool is_space(uint32_t cp) {
  return cp == 0xA0 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 || cp == 0x202F ||
         cp == 0x205F || cp == 0x1680 || cp == 0x3164 || cp == 0xFFA0;
}

bool is_utf8(const char* s, size_t n) {
  const char* e = s + n;
  while (s < e) {
    uint8_t c = (uint8_t)*s;
    if (c < 0x80) { ++s; continue; }
    int k = c >= 0xF0 && c < 0xF5 ? 3 : c >= 0xE0 ? 2 : c >= 0xC2 && c < 0xE0 ? 1 : -1;
    if (c >= 0xF5) k = -1;
    if (k < 0) return false;
    if (e - s <= k) return e - s > 0 && s + k >= e;  // a sequence cut off at the very end is fine
    for (int i = 1; i <= k; ++i)
      if (((uint8_t)s[i] & 0xC0) != 0x80) return false;
    s += k + 1;
  }
  return true;
}

// ---------------------------------------------------------------------------
// Paragraph writer: whitespace collapsing, no spaces between CJK characters (HTML and re-flowed
// text put line breaks there), and empty paragraphs dropped.

namespace {

struct Para {
  Buf& out;
  size_t start = 0;     // where the current paragraph's marker begins
  size_t content = 0;   // first byte after the marker
  bool open = false, space = false, pre = false;
  bool join_cjk = true;  // drop collapsed whitespace between CJK characters (not in plain text)
  uint32_t prev = 0;

  explicit Para(Buf& o) : out(o) {}

  void begin(char marker = 0, char level = 0) {
    end();
    start = out.n;
    if (marker) out.put(marker);
    if (level) out.put(level);
    content = out.n;
    open = true;
    space = false;
    pre = marker == M_PRE || marker == M_TABLE;
    prev = 0;
  }
  void end() {
    if (!open) return;
    open = false;
    if (!has_text()) { out.n = start; return; }
    while (out.n > content && out.p[out.n - 1] == ' ' && !pre) --out.n;
    out.put('\n');
  }
  bool has_text() const {  // anything but spaces (also U+3000), bold markers
    for (size_t i = content; i < out.n; ++i) {
      if (out.p[i] == ' ' || out.p[i] == BOLD_ON || out.p[i] == BOLD_OFF) continue;
      if (i + 2 < out.n && memcmp(out.p + i, "\xE3\x80\x80", 3) == 0) { i += 2; continue; }
      return true;
    }
    return false;
  }
  void ws() {
    if (open && prev) space = true;
  }
  void cp(uint32_t c) {
    if (is_zero_width(c) && !emoji_part(c)) return;  // emoji_part: the layout joins emoji sequences
    if (is_space(c)) c = ' ';
    if (!open) begin();
    if (c == ' ' || c == '\t') {
      if (pre) { put_cp(c == '\t' ? ' ' : c); if (c == '\t') { put_cp(' '); put_cp(' '); put_cp(' '); } }
      else ws();
      return;
    }
    if (c < 0x20 || c == 0x7F) return;  // would collide with the markers
    if (space) {
      space = false;
      if (!join_cjk || !(is_wide(prev) && is_wide(c))) put_cp(' ');
    }
    put_cp(c);
  }
  void put_cp(uint32_t c) {
    char u[4];
    out.put(u, utf8_put(u, c));
    prev = c;
  }
  void mark(char m) {  // inline marker (bold)
    if (!open) begin();
    if (m == BOLD_ON && space && !(join_cjk && is_wide(prev))) {  // "a **b**": the space stays outside
      space = false;
      put_cp(' ');
    }
    out.put(m);
  }
  void special(char m) {  // rule / page break paragraph
    end();
    if (m == M_PAGE && (out.n == 0 || (out.n >= 2 && out.p[out.n - 2] == M_PAGE))) return;
    out.put(m);
    out.put('\n');
  }
  void blank() {  // empty line, never two in a row or at the top
    end();
    if (out.n == 0 || (out.n >= 2 && out.p[out.n - 2] == '\n') || (out.n >= 2 && out.p[out.n - 2] == M_PAGE)) return;
    out.put('\n');
  }
};

struct Entity {
  const char* name;
  uint16_t cp;
};
const Entity kEntities[] = {
    {"amp", '&'},     {"lt", '<'},       {"gt", '>'},       {"quot", '"'},     {"apos", '\''},
    {"nbsp", 0xA0},   {"mdash", 0x2014}, {"ndash", 0x2013}, {"hellip", 0x2026}, {"ldquo", 0x201C},
    {"rdquo", 0x201D}, {"lsquo", 0x2018}, {"rsquo", 0x2019}, {"middot", 0xB7},  {"copy", 0xA9},
    {"reg", 0xAE},    {"trade", 0x2122}, {"laquo", 0xAB},   {"raquo", 0xBB},   {"bull", 0x2022},
    {"times", 0xD7},  {"deg", 0xB0},     {"shy", 0xAD},     {"emsp", 0x2003},  {"ensp", 0x2002},
    {"thinsp", 0x2009}, {"zwj", 0x200D}, {"zwnj", 0x200C},
};

// At '&': decodes an entity and advances p past it; 0 if it is not one (p unchanged).
uint32_t entity(const char*& p, const char* e) {
  const char* q = p + 1;
  const char* semi = q;
  while (semi < e && semi - q < 10 && *semi != ';' && *semi != '&' && *semi != '<' && !isspace((uint8_t)*semi)) ++semi;
  if (semi >= e || *semi != ';' || semi == q) return 0;
  uint32_t cp = 0;
  if (*q == '#') {
    cp = (q[1] == 'x' || q[1] == 'X') ? strtoul(q + 2, nullptr, 16) : strtoul(q + 1, nullptr, 10);
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000)) cp = 0xFFFD;
  } else {
    for (const auto& en : kEntities)
      if ((size_t)(semi - q) == strlen(en.name) && memcmp(q, en.name, semi - q) == 0) cp = en.cp;
  }
  if (!cp) return 0;
  p = semi + 1;
  return cp;
}

bool starts_with(const char* s, const char* e, const char* lit) {
  size_t n = strlen(lit);
  return (size_t)(e - s) >= n && memcmp(s, lit, n) == 0;
}

bool istarts_with(const char* s, const char* e, const char* lit) {
  size_t n = strlen(lit);
  if ((size_t)(e - s) < n) return false;
  for (size_t i = 0; i < n; ++i)
    if (tolower((uint8_t)s[i]) != lit[i]) return false;
  return true;
}

// Trims ASCII whitespace and U+3000 from both ends.
void trim(const char*& s, const char*& e) {
  for (;;) {
    if (s < e && (*s == ' ' || *s == '\t')) { ++s; continue; }
    if (e - s >= 3 && memcmp(s, "\xE3\x80\x80", 3) == 0) { s += 3; continue; }
    break;
  }
  for (;;) {
    if (e > s && (e[-1] == ' ' || e[-1] == '\t')) { --e; continue; }
    if (e - s >= 3 && memcmp(e - 3, "\xE3\x80\x80", 3) == 0) { e -= 3; continue; }
    break;
  }
}

// "第十二章 标题", "楔子", "Chapter 3" ...: a heading on its own short line.
bool is_chapter_line(const char* s, const char* e) {
  trim(s, e);
  if (s >= e || e - s > 72) return false;
  if (istarts_with(s, e, "chapter ") || starts_with(s, e, "CHAPTER ")) return true;
  static const char* const kWhole[] = {"序章", "楔子", "序言", "前言", "引子", "后记", "尾声", "番外", "序"};
  for (const char* w : kWhole) {
    size_t n = strlen(w);
    if ((size_t)(e - s) >= n && memcmp(s, w, n) == 0 && (e - s == (ptrdiff_t)n || s[n] == ' ' || (uint8_t)s[n] == 0xE3))
      return true;
  }
  // A sentence is not a heading ("第三章说的是……。").
  if (e - s >= 3 && (memcmp(e - 3, "\xE3\x80\x82", 3) == 0 || memcmp(e - 3, "\xEF\xBC\x8C", 3) == 0)) return false;
  const char* p = s;
  if (starts_with(p, e, "\xE6\xAD\xA3\xE6\x96\x87")) {  // "正文第一章"
    p += 6;
    while (p < e && *p == ' ') ++p;
  }
  if (p >= e || utf8_next(p, e) != 0x7B2C) return false;  // 第
  int digits = 0;
  while (p < e) {
    const char* q = p;
    uint32_t c = utf8_next(q, e);
    static const uint32_t kNum[] = {0x96F6, 0x4E00, 0x4E8C, 0x4E09, 0x56DB, 0x4E94, 0x516D, 0x4E03, 0x516B,
                                    0x4E5D, 0x5341, 0x767E, 0x5343, 0x4E07, 0x4E24, 0x3007};
    bool num = (c >= '0' && c <= '9') || (c >= 0xFF10 && c <= 0xFF19) || c == ' ';
    for (uint32_t k : kNum) num |= c == k;
    if (!num) break;
    ++digits;
    p = q;
  }
  if (!digits || digits > 10 || p >= e) return false;
  uint32_t c = utf8_next(p, e);
  static const uint32_t kUnit[] = {0x7AE0, 0x56DE, 0x8282, 0x5377, 0x96C6, 0x90E8, 0x7BC7, 0x5E55,
                                   0x8BDD, 0x6298};  // 章回节卷集部篇幕话折
  bool unit = false;
  for (uint32_t k : kUnit) unit |= c == k;
  if (!unit) return false;
  // "第三回的故事": the unit word continues a sentence (as in zsyai/m5paper-ebook's detector).
  if (p < e) {
    uint32_t n = utf8_next(p, e);
    static const uint32_t kGlue[] = {0x7684, 0x4E86, 0x7740, 0x5728, 0x662F, 0x6709, 0x548C, 0x4E0E, 0x91CC};  // 的了着在是有和与里
    for (uint32_t k : kGlue)
      if (n == k) return false;
  }
  return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// Plain text

void gbk_to_utf8(const char* s, size_t n, Buf& out) {
  out.reserve(n + n / 2);
  const uint8_t* p = (const uint8_t*)s;
  const uint8_t* e = p + n;
  char u[4];
  while (p < e) {
    uint8_t c = *p;
    if (c < 0x80) { out.put((char)c); ++p; continue; }
    if (c >= 0x81 && c <= 0xFE && p + 1 < e) {
      uint8_t t = p[1];
      if (t >= 0x30 && t <= 0x39 && p + 3 < e) {  // GB18030 four-byte sequence: not in the table
        out.put(u, utf8_put(u, 0xFFFD));
        p += 4;
        continue;
      }
      uint16_t cp = (t >= 0x40 && t <= 0xFE) ? kGbkTable[(c - 0x81) * 191 + (t - 0x40)] : 0;
      out.put(u, utf8_put(u, cp ? cp : 0xFFFD));
      p += 2;
      continue;
    }
    out.put(u, utf8_put(u, 0xFFFD));
    ++p;
  }
}

void latin1_to_utf8(const char* s, size_t n, Buf& out) {
  // Windows-1252 differs from Latin-1 in 0x80..0x9F: quotes, dashes, euro sign ...
  static const uint16_t k1252[32] = {0x20AC, 0, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
                                     0x2039, 0x0152, 0, 0x017D, 0, 0, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
                                     0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0, 0x017E, 0x0178};
  out.reserve(n + n / 4);
  char u[4];
  for (size_t i = 0; i < n; ++i) {
    uint8_t c = (uint8_t)s[i];
    uint32_t cp = c >= 0x80 && c < 0xA0 ? k1252[c - 0x80] : c;
    if (!cp) cp = 0xFFFD;
    out.put(u, utf8_put(u, cp));
  }
}

static void utf16_to_utf8(const uint8_t* p, size_t n, bool be, Buf& out) {
  out.reserve(n + n / 2);
  char u[4];
  for (size_t i = 0; i + 1 < n; i += 2) {
    uint32_t c = be ? (p[i] << 8 | p[i + 1]) : (p[i] | p[i + 1] << 8);
    if (c >= 0xD800 && c < 0xDC00 && i + 3 < n) {
      uint32_t d = be ? (p[i + 2] << 8 | p[i + 3]) : (p[i + 2] | p[i + 3] << 8);
      if (d >= 0xDC00 && d < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00); i += 2; }
    }
    out.put(u, utf8_put(u, c));
  }
}

bool txt_to_doc(const char* s, size_t n, Buf& out) {
  Buf conv;
  const uint8_t* b = (const uint8_t*)s;
  if (n >= 2 && ((b[0] == 0xFF && b[1] == 0xFE) || (b[0] == 0xFE && b[1] == 0xFF))) {
    utf16_to_utf8(b + 2, n - 2, b[0] == 0xFE, conv);
    s = conv.p; n = conv.n;
  } else if (n >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) {
    s += 3; n -= 3;
  } else if (!is_utf8(s, n)) {
    gbk_to_utf8(s, n, conv);
    s = conv.p; n = conv.n;
  }
  if (conv.overflow) return false;
  const char* e = s + n;

  // Hard-wrapped? Mostly ASCII, blank lines between paragraphs, and most lines 45..80 chars.
  size_t lines = 0, blank = 0, wrapped = 0, ascii = 0;
  for (const char* p = s; p < e;) {
    const char* nl = (const char*)memchr(p, '\n', e - p);
    if (!nl) nl = e;
    size_t len = nl - p;
    if (len && p[len - 1] == '\r') --len;
    ++lines;
    if (len == 0) ++blank;
    else if (len >= 45 && len <= 80) ++wrapped;
    p = nl + 1;
  }
  for (size_t i = 0; i < n && i < 65536; ++i) ascii += (uint8_t)s[i] < 0x80;
  size_t nonblank = lines - blank;
  bool reflow = ascii * 10 >= std::min<size_t>(n, 65536) * 9 && blank * 20 >= lines && wrapped * 2 >= nonblank;

  out.reserve(n + n / 8);
  Para w(out);
  w.join_cjk = false;
  auto emit_line = [&](const char* p, const char* q, bool heading) {
    if (heading) {
      trim(p, q);
      w.special(M_PAGE);
      w.begin(M_HEAD, '2');
    } else if (!w.open) {
      w.begin();
      // Keep the paragraph's indentation (often two U+3000 in Chinese text).
      while (p < q && (*p == ' ' || *p == '\t')) {
        w.put_cp(' ');
        if (*p == '\t') { w.put_cp(' '); w.put_cp(' '); w.put_cp(' '); }
        ++p;
      }
    } else {
      w.ws();
    }
    while (p < q) w.cp(utf8_next(p, q));
    if (heading) w.end();
  };
  for (const char* p = s; p < e;) {
    const char* nl = (const char*)memchr(p, '\n', e - p);
    if (!nl) nl = e;
    const char* q = nl;
    if (q > p && q[-1] == '\r') --q;
    const char* ts = p;
    const char* te = q;
    trim(ts, te);
    if (ts == te) {
      w.blank();
    } else if (is_chapter_line(p, q) && (!reflow || !w.open)) {
      emit_line(p, q, true);
    } else {
      emit_line(p, q, false);
      if (!reflow) w.end();
    }
    p = nl + 1;
  }
  w.end();
  return !out.overflow;
}

// ---------------------------------------------------------------------------
// Markdown

namespace {

// CJK counts as a word boundary: Chinese Markdown puts *emphasis* right next to the text.
bool is_alnum_cp(uint32_t c) { return c >= 0x80 ? !is_wide(c) : isalnum((int)c) != 0; }

bool contains(const char* p, size_t n, const char* lit) {
  size_t k = strlen(lit);
  for (size_t i = 0; i + k <= n; ++i)
    if (memcmp(p + i, lit, k) == 0) return true;
  return false;
}

const char* find(const char* p, const char* e, const char* lit) {
  size_t k = strlen(lit);
  for (; p + k <= e; ++p)
    if (memcmp(p, lit, k) == 0) return p;
  return nullptr;
}

const char* line_end(const char* p, const char* e) {
  const char* nl = (const char*)memchr(p, '\n', e - p);
  return nl ? nl : e;
}

bool blank(const char* p, const char* e) {
  for (; p < e; ++p)
    if (*p != ' ' && *p != '\t' && *p != '\r') return false;
  return true;
}

// Link reference definitions ("[label]: url"); labels compared case-insensitively.
struct MdRefs {
  std::vector<std::pair<std::string, std::string>> v;
  static std::string key(const char* p, const char* e) {
    std::string k;
    bool sp = false;
    for (; p < e; ++p) {
      if (*p == ' ' || *p == '\t' || *p == '\n') { sp = !k.empty(); continue; }
      if (sp) k += ' ';
      sp = false;
      k += (char)tolower((uint8_t)*p);
    }
    return k;
  }
  const std::string* find(const char* p, const char* e) const {
    if (v.empty()) return nullptr;
    std::string k = key(p, e);
    for (const auto& r : v)
      if (r.first == k) return &r.second;
    return nullptr;
  }
};

struct MdLinks {
  Links* links;  // web pages: a "[n]" marker after each link, which can be followed
  const MdRefs* refs;
};

// At a backtick: the end of the code span it opens (past the closing run of as many backticks).
const char* code_span_end(const char* p, const char* e) {
  const char* q = p;
  while (q < e && *q == '`') ++q;
  size_t n = q - p;
  while (q < e) {
    if (*q != '`') { ++q; continue; }
    const char* r = q;
    while (r < e && *r == '`') ++r;
    if ((size_t)(r - q) == n) return r;
    q = r;
  }
  return nullptr;
}

// At '[': the ']' that closes it (nested brackets, escapes and code spans skipped).
const char* close_bracket(const char* p, const char* e) {
  int depth = 0;
  for (const char* q = p; q < e; ++q) {
    if (*q == '\\') { ++q; continue; }
    if (*q == '`') {
      if (const char* c = code_span_end(q, e)) { q = c - 1; continue; }
    }
    if (*q == '[') ++depth;
    else if (*q == ']' && --depth == 0) return q;
  }
  return nullptr;
}

// At the '(' of "](": the destination (ds..de) and the ')' that ends the link.
bool link_dest(const char* p, const char* e, const char*& ds, const char*& de, const char*& close) {
  const char* q = p + 1;
  while (q < e && *q == ' ') ++q;
  if (q < e && *q == '<') {
    ds = q + 1;
    de = (const char*)memchr(ds, '>', e - ds);
    if (!de) return false;
    q = de + 1;
  } else {
    ds = q;
    int depth = 0;
    while (q < e && *q != ' ') {
      if (*q == '\\' && q + 1 < e) { q += 2; continue; }
      if (*q == '(') ++depth;
      else if (*q == ')' && depth-- == 0) break;
      ++q;
    }
    de = q;
  }
  while (q < e && *q != ')') {  // a title: "..." or '...'
    if (*q == '"' || *q == '\'') {
      const char* t = (const char*)memchr(q + 1, *q, e - q - 1);
      if (!t) return false;
      q = t + 1;
      continue;
    }
    ++q;
  }
  if (q >= e) return false;
  close = q;
  return true;
}

// The "[n]" marker after a link's text, as web pages have it.
void link_mark(Para& w, Links* links, uint32_t text, const char* href, size_t n) {
  if (w.out.n <= text || !n || links->size() >= 4000) return;
  static const char* const kNoGo[] = {"javascript:", "mailto:", "tel:", "data:", "#", nullptr};
  for (int i = 0; kNoGo[i]; ++i)
    if (n >= strlen(kNoGo[i]) && strncasecmp(href, kNoGo[i], strlen(kNoGo[i])) == 0) return;
  char num[16];
  snprintf(num, sizeof(num), "[%d]", links->size() + 1);
  bool space = w.space;
  w.space = false;
  w.cp('[');
  uint32_t mark = (uint32_t)w.out.n - 1;
  for (const char* q = num + 1; *q; ++q) w.cp((uint8_t)*q);
  w.space = space;
  links->add(text, mark, (uint32_t)w.out.n, href, n);
}

// Inline Markdown of one paragraph: emphasis markers, code spans, links and images, HTML tags.
void md_inline(const char* p, const char* e, Para& w, const MdLinks& L) {
  bool bold = false;
  uint32_t prev = ' ';
  while (p < e) {
    char c = *p;
    if (c == '\\' && p + 1 < e && ispunct((uint8_t)p[1])) { w.cp((uint8_t)p[1]); p += 2; prev = 'a'; continue; }
    if (c == '`') {  // code span: its text as it is
      const char* end = code_span_end(p, e);
      if (!end) {
        while (p < e && *p == '`') ++p;
        continue;
      }
      const char* a = p;
      while (*a == '`') ++a;
      const char* b = end - (a - p);
      while (a < b && *a == ' ') ++a;
      while (b > a && b[-1] == ' ') --b;
      while (a < b) w.cp(utf8_next(a, b));
      p = end;
      prev = 'a';
      continue;
    }
    if ((c == '*' || c == '_') && p + 1 < e && p[1] == c) {
      w.mark(bold ? BOLD_OFF : BOLD_ON);
      bold = !bold;
      p += 2;
      while (p < e && *p == c) ++p;
      continue;
    }
    if (c == '*' || c == '_') {
      // Emphasis only next to a word boundary: keeps snake_case and "2 * 3".
      const char* q = p + 1;
      uint32_t next = q < e ? utf8_next(q, e) : ' ';
      bool open_ = !is_alnum_cp(prev) && next != ' ';
      bool close_ = prev != ' ' && !is_alnum_cp(next);
      if (open_ || close_) { ++p; continue; }
    }
    if (c == '~' && p + 1 < e && p[1] == '~') {  // strikethrough: there is no such font
      while (p < e && *p == '~') ++p;
      continue;
    }
    if (c == '!' && p + 1 < e && p[1] == '[') {  // image: dropped (badges, screenshots)
      const char* close = close_bracket(p + 1, e);
      const char *ds, *de, *end;
      if (close && close + 1 < e && close[1] == '(' && link_dest(close + 1, e, ds, de, end)) { p = end + 1; continue; }
      if (close && close + 1 < e && close[1] == '[') {
        if (const char* r = (const char*)memchr(close + 1, ']', e - close - 1)) { p = r + 1; continue; }
      }
    }
    if (c == '[' && p + 1 < e && p[1] == '^') {  // footnote reference: "[^1]" -> "[1]"
      const char* close = (const char*)memchr(p, ']', e - p);
      if (close && close - p < 40) {
        w.cp('[');
        for (const char* r = p + 2; r < close;) w.cp(utf8_next(r, close));
        w.cp(']');
        p = close + 1;
        prev = 'a';
        continue;
      }
    }
    if (c == '[') {  // [text](url), [text][ref], [text][], [ref] -> text
      if (const char* close = close_bracket(p, e)) {
        const char *ds, *de, *end = nullptr;
        const std::string* ref = nullptr;
        std::string href;
        if (close + 1 < e && close[1] == '(' && link_dest(close + 1, e, ds, de, end)) {
          href.assign(ds, de);
        } else if (close + 1 < e && close[1] == '[') {
          if (const char* r = (const char*)memchr(close + 2, ']', e - close - 2)) {
            end = r;
            ref = L.refs->find(r == close + 2 ? p + 1 : close + 2, r == close + 2 ? close : r);
          }
        } else if ((ref = L.refs->find(p + 1, close)) != nullptr) {
          end = close;
        }
        if (ref) href = *ref;
        if (end) {
          uint32_t start = (uint32_t)w.out.n;
          md_inline(p + 1, close, w, MdLinks{nullptr, L.refs});
          if (L.links) link_mark(w, L.links, start, href.data(), href.size());
          p = end + 1;
          prev = 'a';
          continue;
        }
      }
    }
    if (c == '<') {  // inline HTML / autolinks: drop the tag
      if (starts_with(p, e, "<!--")) {
        const char* end = find(p + 4, e, "-->");
        p = end ? end + 3 : e;
        continue;
      }
      const char* gt = (const char*)memchr(p, '>', e - p);
      if (gt && gt - p < 200 && p + 1 < e && (isalpha((uint8_t)p[1]) || p[1] == '/' || p[1] == '!')) {
        if (starts_with(p, e, "<br")) w.ws();
        if (memchr(p, ':', gt - p) && !memchr(p, ' ', gt - p)) {  // <https://...>: keep the address
          uint32_t start = (uint32_t)w.out.n;
          for (const char* q = p + 1; q < gt;) w.cp(utf8_next(q, gt));
          if (L.links) link_mark(w, L.links, start, p + 1, gt - p - 1);
        }
        p = gt + 1;
        continue;
      }
    }
    if (c == '&') {
      if (uint32_t cp = entity(p, e)) { w.cp(cp == 0xA0 ? ' ' : cp); prev = cp; continue; }
    }
    uint32_t cp = utf8_next(p, e);
    w.cp(cp);
    prev = cp;
  }
  if (bold) w.mark(BOLD_OFF);
}

bool is_rule(const char* p, const char* e) {
  char k = 0;
  int n = 0;
  for (; p < e; ++p) {
    if (*p == ' ') continue;
    if (*p != '-' && *p != '*' && *p != '_') return false;
    if (k && *p != k) return false;
    k = *p;
    ++n;
  }
  return n >= 3;
}

bool all_of(const char* p, const char* e, char c) {
  if (p >= e) return false;
  for (; p < e; ++p)
    if (*p != c && *p != ' ') return false;
  return true;
}

// YAML ("---" ... "---" or "...") or TOML ("+++" ... "+++") front matter at the top of a note.
const char* skip_front_matter(const char* s, const char* e) {
  auto is = [](const char* a, const char* b, const char* lit) {
    while (b > a && (b[-1] == '\r' || b[-1] == ' ' || b[-1] == '\t')) --b;
    return (size_t)(b - a) == strlen(lit) && memcmp(a, lit, b - a) == 0;
  };
  const char* q = line_end(s, e);
  bool yaml = is(s, q, "---"), toml = is(s, q, "+++");
  if (!yaml && !toml) return s;
  bool first = true;
  for (const char* p = q + 1; p < e && p - s < 65536;) {
    q = line_end(p, e);
    if (is(p, q, yaml ? "---" : "+++") || (yaml && is(p, q, "..."))) return q < e ? q + 1 : e;
    if (first && !blank(p, q)) {  // must look like "key: value" (or "key = value"), else it is a rule
      first = false;
      const char* k = p;
      while (k < q && (isalnum((uint8_t)*k) || *k == '_' || *k == '-')) ++k;
      while (k < q && *k == ' ') ++k;
      if (k == p || k >= q || *k != (yaml ? ':' : '=')) return s;
    }
    p = q + 1;
  }
  return s;
}

void collect_refs(const char* s, const char* e, MdRefs& refs) {
  for (const char* p = s; p < e && refs.v.size() < 2000;) {
    const char* q = line_end(p, e);
    const char* ls0 = p;
    const char* ls = p;
    p = q + 1;
    while (ls < q && *ls == ' ' && ls - ls0 < 3) ++ls;
    if (ls >= q || *ls != '[' || (ls + 1 < q && ls[1] == '^')) continue;
    const char* close = (const char*)memchr(ls, ']', q - ls);
    if (!close || close + 1 >= q || close[1] != ':') continue;
    const char* u = close + 2;
    while (u < q && *u == ' ') ++u;
    const char* ue = u;
    if (u < q && *u == '<') {
      ++u;
      ue = (const char*)memchr(u, '>', q - u);
      if (!ue) continue;
    } else {
      while (ue < q && *ue != ' ' && *ue != '\r') ++ue;
    }
    if (ue > u) refs.v.push_back({MdRefs::key(ls + 1, close), std::string(u, ue)});
  }
}

// Tables -------------------------------------------------------------------

struct Cell {
  const char* p;
  const char* e;
};

// Cells of a table row: split at '|' outside code spans and escapes, without the outer pipes.
void table_cells(const char* p, const char* e, std::vector<Cell>& cells) {
  cells.clear();
  while (p < e && (*p == ' ' || *p == '\t')) ++p;
  while (e > p && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) --e;
  if (p < e && *p == '|') ++p;
  if (e > p && e[-1] == '|' && !(e - 1 > p && e[-2] == '\\')) --e;
  const char* c = p;
  for (const char* q = p; q < e; ++q) {
    if (*q == '\\' && q + 1 < e) { ++q; continue; }
    if (*q == '`') {
      if (const char* end = code_span_end(q, e)) { q = end - 1; continue; }
    }
    if (*q == '|') { cells.push_back({c, q}); c = q + 1; }
  }
  cells.push_back({c, e});
  for (auto& s : cells) {
    while (s.p < s.e && (*s.p == ' ' || *s.p == '\t')) ++s.p;
    while (s.e > s.p && (s.e[-1] == ' ' || s.e[-1] == '\t')) --s.e;
  }
}

// The delimiter row under a table's header: "|:---|--:|".
bool table_delim(const char* p, const char* e) {
  bool dash = false, pipe = false;
  for (; p < e; ++p) {
    if (*p == '-') dash = true;
    else if (*p == '|') pipe = true;
    else if (*p != ':' && *p != ' ' && *p != '\t' && *p != '\r') return false;
  }
  return dash && pipe;
}

// Columns a cell takes in the code font: CJK two, everything else one.
int text_cols(const std::string& s) {
  int n = 0;
  const char* p = s.data();
  const char* e = p + s.size();
  while (p < e) {
    if (*p == BOLD_ON || *p == BOLD_OFF) { ++p; continue; }
    uint16_t g;
    if (size_t k = emoji_at(p, e, &g)) {  // drawn one em wide, like CJK
      n += 2;
      p += k;
      continue;
    }
    uint32_t c = utf8_next(p, e);
    if (!is_zero_width(c) && !emoji_part(c)) n += is_wide(c) ? 2 : 1;
  }
  return n;
}

void put_text(Para& w, const std::string& s, bool marks) {
  const char* p = s.data();
  const char* e = p + s.size();
  while (p < e) {
    if (*p == BOLD_ON || *p == BOLD_OFF) {
      if (marks) w.mark(*p);
      ++p;
      continue;
    }
    w.cp(utf8_next(p, e));
  }
}

// A table that fits a portrait page in the code font is drawn with aligned columns under a bold
// header; a wider one becomes one paragraph per row: "• first cell — Header: cell · ...".
constexpr int kTableCols = 40;

void md_table(Para& w, const std::vector<Cell>& rows, const char* delim, const char* delim_e, const MdLinks& L) {
  std::vector<Cell> cells;
  table_cells(delim, delim_e, cells);
  std::vector<char> align;  // 'l', 'r', 'c'
  for (const Cell& c : cells) {
    bool left = c.e > c.p && *c.p == ':', right = c.e > c.p && c.e[-1] == ':';
    align.push_back(left && right ? 'c' : right ? 'r' : 'l');
  }
  std::vector<std::vector<std::string>> text;
  size_t ncols = 0;
  for (const Cell& r : rows) {
    table_cells(r.p, r.e, cells);
    text.emplace_back();
    for (size_t i = 0; i < cells.size() && i < 24; ++i) {
      Buf b;
      Para cw(b);
      cw.begin();
      md_inline(cells[i].p, cells[i].e, cw, MdLinks{nullptr, L.refs});
      cw.end();
      std::string s(b.p ? b.p : "", b.n);
      if (!s.empty() && s.back() == '\n') s.pop_back();
      text.back().push_back(s);
    }
    ncols = std::max(ncols, text.back().size());
  }
  if (!ncols) return;
  for (auto& r : text) r.resize(ncols);
  align.resize(ncols, 'l');
  std::vector<int> width(ncols, 1);
  for (const auto& r : text)
    for (size_t i = 0; i < ncols; ++i) width[i] = std::max(width[i], text_cols(r[i]));
  bool head = false;
  for (const auto& s : text[0]) head |= !s.empty();
  int total = 2 * (int)(ncols - 1);
  for (int x : width) total += x;
  auto pad = [&](int n) {
    while (n-- > 0) w.cp(' ');
  };
  if (total <= kTableCols) {
    for (size_t r = head ? 0 : 1; r < text.size(); ++r) {
      w.begin(M_TABLE);
      if (r == 0) w.mark(BOLD_ON);
      for (size_t i = 0; i < ncols; ++i) {
        const std::string& s = text[r][i];
        int room = width[i] - text_cols(s);
        int before = align[i] == 'r' ? room : align[i] == 'c' ? room / 2 : 0;
        if (i) pad(2);
        pad(before);
        put_text(w, s, r != 0);
        if (i + 1 < ncols) pad(room - before);
      }
      if (r == 0) {
        w.mark(BOLD_OFF);
        w.begin(M_TABLE);  // a rule under the header: box drawing joins up in the code font
        for (size_t i = 0; i < ncols; ++i) {
          if (i) pad(2);
          for (int k = 0; k < width[i]; ++k) w.cp(0x2500);
        }
      }
    }
    w.end();
    return;
  }
  for (size_t r = 1; r < text.size(); ++r) {
    w.begin();
    w.cp(0x2022);
    w.cp(' ');
    int last = -1;  // the cell written before
    for (size_t i = 0; i < ncols; ++i) {
      const std::string& s = text[r][i];
      if (s.empty()) continue;
      if (last >= 0) {
        w.cp(' ');
        w.cp(last == 0 ? 0x2014 : 0xB7);
        w.cp(' ');
      }
      if (i == 0) {
        w.mark(BOLD_ON);
        put_text(w, s, false);
        w.mark(BOLD_OFF);
      } else {
        if (!text[0][i].empty()) {
          put_text(w, text[0][i], false);
          w.cp(':');
          w.cp(' ');
        }
        put_text(w, s, true);
      }
      last = (int)i;
    }
    w.end();
  }
  if (text.size() == 1) {  // a header and nothing else
    w.begin();
    for (size_t i = 0; i < ncols; ++i) {
      if (i) { w.cp(' '); w.cp(0xB7); w.cp(' '); }
      put_text(w, text[0][i], true);
    }
    w.end();
  }
}

}  // namespace

bool md_to_doc(const char* s, size_t n, Buf& out, Links* links) {
  const char* e = s + n;
  if (n >= 3 && memcmp(s, "\xEF\xBB\xBF", 3) == 0) s += 3;
  s = skip_front_matter(s, e);
  MdRefs refs;
  collect_refs(s, e, refs);
  const MdLinks L{links, &refs};
  out.reserve(n + n / 8);
  Para w(out);
  // Lines of the paragraph being collected (joined with spaces before inline processing).
  Buf para;
  char para_marker = 0;
  bool fence = false;
  auto flush = [&](char marker, char level) {
    if (!para.n) return;
    w.begin(marker, level);
    md_inline(para.p, para.p + para.n, w, L);
    w.end();
    para.n = 0;
  };
  std::vector<Cell> rows;
  for (const char* p = s; p < e;) {
    const char* nl = line_end(p, e);
    const char* q = nl;
    if (q > p && q[-1] == '\r') --q;
    const char* ls = p;
    p = nl + 1;
    int indent = 0;
    while (ls < q && (*ls == ' ' || *ls == '\t')) { ++ls; ++indent; }
    if (starts_with(ls, q, "```") || starts_with(ls, q, "~~~")) {
      flush(para_marker, 0);
      fence = !fence;
      continue;
    }
    if (fence) {
      w.begin(M_PRE);
      for (const char* r = ls - indent; r < q;) w.cp(utf8_next(r, q));
      if (!w.has_text()) w.put_cp(' ');  // keep blank code lines
      w.end();
      continue;
    }
    if (ls == q) {  // blank line ends the paragraph
      flush(para_marker, 0);
      para_marker = 0;
      continue;
    }
    if (starts_with(ls, q, "<!--")) {  // HTML comment, also over several lines
      if (const char* end = find(ls, e, "-->")) {
        flush(para_marker, 0);
        const char* r = line_end(end, e);
        p = r < e ? r + 1 : e;
        continue;
      }
    }
    if (indent >= 4 && !para.n) {  // indented code block
      w.begin(M_PRE);
      for (const char* r = ls; r < q;) w.cp(utf8_next(r, q));
      w.end();
      continue;
    }
    if (*ls == '#') {
      int lvl = 0;
      while (ls + lvl < q && ls[lvl] == '#') ++lvl;
      if (lvl <= 6 && (ls + lvl == q || ls[lvl] == ' ')) {
        flush(para_marker, 0);
        const char* t = ls + lvl;
        const char* te = q;
        while (te > t && (te[-1] == '#' || te[-1] == ' ')) --te;
        para.put(t, te - t);
        flush(M_HEAD, (char)('0' + lvl));
        continue;
      }
    }
    if (para.n && all_of(ls, q, '=')) { flush(M_HEAD, '1'); continue; }  // setext headings
    if (para.n && all_of(ls, q, '-') && para_marker == 0) { flush(M_HEAD, '2'); continue; }
    if (is_rule(ls, q)) { flush(para_marker, 0); w.special(M_RULE); continue; }
    if (*ls == '[') {
      const char* close = (const char*)memchr(ls, ']', q - ls);
      if (close && close + 1 < q && close[1] == ':') {
        if (ls + 1 < close && ls[1] == '^') {  // footnote: "[^1]: text" -> "[1] text"
          flush(para_marker, 0);
          para_marker = 0;
          para.put('[');
          para.put(ls + 2, close - ls - 2);
          para.put("] ");
          const char* t = close + 2;
          while (t < q && *t == ' ') ++t;
          para.put(t, q - t);
        }
        continue;  // link reference definition (collected beforehand)
      }
    }
    if (*ls == '>') {
      if (para_marker != M_QUOTE) flush(para_marker, 0);
      para_marker = M_QUOTE;
      while (ls < q && *ls == '>') {  // nested quotes are drawn as one
        ++ls;
        while (ls < q && *ls == ' ') ++ls;
      }
      if (ls == q) { flush(M_QUOTE, 0); continue; }
      // GitHub alerts: "> [!NOTE]" -> a bold "Note" line.
      if (starts_with(ls, q, "[!") && q[-1] == ']' && q - ls < 16) {
        flush(M_QUOTE, 0);
        w.begin(M_QUOTE);
        w.mark(BOLD_ON);
        w.cp((uint8_t)ls[2]);
        for (const char* r = ls + 3; r < q - 1; ++r) w.cp((uint8_t)tolower((uint8_t)*r));
        w.mark(BOLD_OFF);
        w.end();
        continue;
      }
    }
    if (para_marker != M_QUOTE && memchr(ls, '|', q - ls) && p < e) {  // table: header + delimiter row
      const char* dq = line_end(p, e);
      if (table_delim(p, dq)) {
        flush(para_marker, 0);
        para_marker = 0;
        const char* delim = p;
        rows.clear();
        rows.push_back({ls, q});
        p = dq < e ? dq + 1 : e;
        while (p < e) {
          const char* rq = line_end(p, e);
          if (blank(p, rq) || !memchr(p, '|', rq - p)) break;
          rows.push_back({p, rq});
          p = rq < e ? rq + 1 : e;
        }
        md_table(w, rows, delim, dq, L);
        continue;
      }
    }
    if (*ls == '|') {  // a row without a header: cells separated by " | "
      flush(para_marker, 0);
      bool sep = true;
      for (const char* r = ls; r < q; ++r) sep &= (*r == '|' || *r == '-' || *r == ':' || *r == ' ');
      if (sep) continue;
      w.begin(M_PRE);
      Buf row;
      for (const char* r = ls + 1; r < q; ++r) {
        if (*r == '|') row.put(" | ");
        else row.put(*r);
      }
      while (row.n && (row.last() == ' ' || row.last() == '|')) --row.n;
      md_inline(row.p, row.p + row.n, w, MdLinks{nullptr, &refs});
      w.end();
      continue;
    }
    // List items: each starts its own paragraph.
    const char* item = nullptr;
    char num[16] = {0};
    if ((*ls == '-' || *ls == '*' || *ls == '+') && ls + 1 < q && ls[1] == ' ') {
      item = ls + 2;
    } else if (isdigit((uint8_t)*ls)) {
      const char* d = ls;
      while (d < q && isdigit((uint8_t)*d) && d - ls < 9) ++d;
      if (d + 1 < q && (*d == '.' || *d == ')') && d[1] == ' ') {
        memcpy(num, ls, d - ls + 1);
        item = d + 2;
      }
    }
    if (item) {
      flush(para_marker, 0);
      for (int i = 0; i < indent / 2 && i < 6; ++i) para.put("\xE3\x80\x80");  // nesting
      if (num[0]) { para.put(num); para.put(' '); }
      else para.put("\xE2\x80\xA2 ");  // bullet
      if (starts_with(item, q, "[ ] ")) { para.put("\xE2\x98\x90 "); item += 4; }       // task list
      else if (starts_with(item, q, "[x] ") || starts_with(item, q, "[X] ")) { para.put("\xE2\x98\x91 "); item += 4; }
      para.put(item, q - item);
      continue;
    }
    if (para.n) {
      // Hard line break ("  " at the end) keeps the line; otherwise lines join.
      bool hard = q - ls >= 2 && q[-1] == ' ' && q[-2] == ' ';
      para.put(hard ? "<br>" : " ");
    }
    para.put(ls, q - ls);
  }
  flush(para_marker, 0);
  w.end();
  return !out.overflow;
}

// ---------------------------------------------------------------------------
// HTML

namespace {

// Tag name (lowercase, without namespace prefix) at p (just after '<' or '</').
int tag_name(const char* p, const char* e, char* name, int cap) {
  int n = 0;
  const char* q = p;
  while (q < e && (isalnum((uint8_t)*q) || *q == ':' || *q == '-')) {
    if (*q == ':') n = 0;  // "epub:switch" -> "switch"
    else if (n < cap - 1) name[n++] = (char)tolower((uint8_t)*q);
    ++q;
  }
  name[n] = 0;
  return n;
}

bool name_in(const char* name, const char* const* list) {
  for (; *list; ++list)
    if (strcmp(name, *list) == 0) return true;
  return false;
}

const char* const kBlock[] = {"p", "div", "li", "dt", "dd", "tr", "section", "article", "header", "footer", "figure",
                              "figcaption", "table", "ul", "ol", "dl", "nav", "aside", "main", "body", "caption",
                              "center", "address", "details", "summary", "fieldset", "legend", nullptr};
const char* const kSkip[] = {"head", "script", "style", "svg", "math", "template", "title", nullptr};
// Web pages: navigation bars, forms and embedded things are noise on paper.
const char* const kSkipWeb[] = {"nav", "form", "noscript", "iframe", "select", "button", "object", "canvas",
                                "dialog", "audio", "video", "picture", nullptr};
// Elements that never have an end tag (skipping one would swallow the rest of the page).
const char* const kVoid[] = {"img", "input", "br", "hr", "meta", "link", "source", "area", "wbr", "col", "embed",
                             "param", "track", "base", nullptr};

// Case-insensitive search for an ASCII literal (lowercase) in [p, e).
const char* find_ci(const char* p, const char* e, const char* lit) {
  size_t k = strlen(lit);
  for (; p + k <= e; ++p) {
    size_t i = 0;
    while (i < k && tolower((uint8_t)p[i]) == lit[i]) ++i;
    if (i == k) return p;
  }
  return nullptr;
}


struct Span {
  const char* p;
  size_t n;
  Span() : p(nullptr), n(0) {}
  Span(const char* p_, size_t n_) : p(p_), n(n_) {}
  bool eq(const char* s, size_t k) const { return n == k && memcmp(p, s, k) == 0; }
  std::string str() const { return std::string(p, n); }
};

// Value of attribute `name` inside the tag [t, gt).
Span attr(const char* t, const char* gt, const char* name) {
  size_t k = strlen(name);
  for (const char* p = t; p + k + 1 < gt; ++p) {
    if (memcmp(p, name, k) == 0 && (p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\n' || p[-1] == '\r')) {
      const char* q = p + k;
      while (q < gt && *q == ' ') ++q;
      if (q >= gt || *q != '=') continue;
      ++q;
      while (q < gt && *q == ' ') ++q;
      if (q >= gt) continue;
      if (*q != '"' && *q != '\'') {  // unquoted (old pages): up to white space
        const char* end = q;
        while (end < gt && *end != ' ' && *end != '\t' && *end != '\n' && *end != '\r') ++end;
        return Span{q, (size_t)(end - q)};
      }
      char quote = *q++;
      const char* end = (const char*)memchr(q, quote, gt - q);
      if (!end) return Span();
      return Span{q, (size_t)(end - q)};
    }
  }
  return Span();
}

// An attribute value with entities decoded (hrefs carry "&amp;").
std::string attr_text(const char* tag, const char* gt, const char* name) {
  Span v = attr(tag, gt, name);
  std::string o;
  for (const char* p = v.p, *e = v.p + v.n; p && p < e;) {
    uint32_t cp;
    if (*p == '&' && (cp = entity(p, e))) {
      char u[4];
      o.append(u, utf8_put(u, cp));
    } else {
      o += *p++;
    }
  }
  size_t a = o.find_first_not_of(" \t\r\n"), b = o.find_last_not_of(" \t\r\n");
  return a == std::string::npos ? std::string() : o.substr(a, b - a + 1);
}

}  // namespace

// Menus, drop-downs, search boxes and hidden parts of web pages (role / class / aria-hidden).
bool web_chrome(const char* tag, const char* gt) {
  Span role = attr(tag, gt, "role");
  static const char* const kRoles[] = {"navigation", "search", "menu", "menubar", "banner", "contentinfo", "dialog",
                                       nullptr};
  for (int i = 0; role.n && kRoles[i]; ++i)
    if (role.eq(kRoles[i], strlen(kRoles[i]))) return true;
  Span hidden = attr(tag, gt, "aria-hidden");
  if (hidden.eq("true", 4)) return true;
  Span cls = attr(tag, gt, "class");
  return cls.n && (contains(cls.p, cls.n, "dropdown") || contains(cls.p, cls.n, "navbox") ||
                   contains(cls.p, cls.n, "sr-only") || contains(cls.p, cls.n, "visually-hidden"));
}

bool html_to_doc(const char* s, size_t n, Buf& out, const HtmlOptions* opt) {
  static const HtmlOptions kNone;
  if (!opt) opt = &kNone;
  const char* const* ids = opt->ids;
  const int nids = opt->ids ? opt->nids : 0;
  uint32_t* id_pos = opt->id_pos;
  Links* links = opt->links;
  const char* e = s + n;
  for (int i = 0; i < nids; ++i) id_pos[i] = UINT32_MAX;
  Para w(out);
  int skip = 0, quote = 0, pre = 0, head = 0, bold = 0, cells = 0;
  char skip_tag[16] = {0};
  // The link being read: where its text starts and its href.
  bool in_link = false;
  uint32_t link_text = 0;
  std::string link_href;
  auto end_link = [&]() {
    if (!in_link) return;
    in_link = false;
    if (links->size() >= 4000) return;
    char num[16];
    snprintf(num, sizeof(num), "[%d]", links->size() + 1);
    bool space = w.space;
    w.space = false;  // "text[3] more", not "text [3]more"
    w.cp('[');
    uint32_t mark = (uint32_t)out.n - 1;
    for (const char* q = num + 1; *q; ++q) w.cp((uint8_t)*q);
    w.space = space;
    links->add(link_text, mark, (uint32_t)out.n, link_href.data(), link_href.size());
  };
  auto new_para = [&]() {
    if (head) return;
    if (pre) w.begin(M_PRE);
    else if (quote) w.begin(M_QUOTE);
    else w.end();
  };
  const char* p = s;
  // Text before <body> (XML prolog, doctype) is not content, but HTML fragments have no body.
  if (const char* body = strstr(s, "<body")) p = body;
  while (p < e) {
    char c = *p;
    if (c == '<') {
      if (starts_with(p, e, "<!--")) {
        const char* end = strstr(p + 4, "-->");
        p = end ? end + 3 : e;
        continue;
      }
      if (starts_with(p, e, "<![CDATA[")) {
        p += 9;
        continue;
      }
      const char* gt = (const char*)memchr(p, '>', e - p);
      if (!gt) break;
      const char* tag = p;
      bool closing = p[1] == '/';
      bool self_closing = gt[-1] == '/';
      char name[16];
      tag_name(p + (closing ? 2 : 1), gt, name, sizeof(name));
      p = gt + 1;
      if (skip) {
        if (strcmp(name, skip_tag) == 0) skip += closing ? -1 : (self_closing ? 0 : 1);
        continue;
      }
      if (nids && !closing) {  // a TOC anchor: where its text starts
        Span id = attr(tag, gt, "id");
        if (!id.n && strcmp(name, "a") == 0) id = attr(tag, gt, "name");
        for (int i = 0; id.n && i < nids; ++i)
          if (id_pos[i] == UINT32_MAX && id.eq(ids[i], strlen(ids[i]))) id_pos[i] = (uint32_t)out.n;
      }
      if (!closing && !self_closing && (strcmp(name, "script") == 0 || strcmp(name, "style") == 0)) {
        // Raw text: jump to the end tag (script code is full of '<' and quoted tags).
        const char* end = find_ci(p, e, strcmp(name, "script") == 0 ? "</script" : "</style");
        p = end ? end : e;
        continue;
      }
      if (!closing && !self_closing && !name_in(name, kVoid) &&
          (name_in(name, kSkip) || (opt->web && (name_in(name, kSkipWeb) || web_chrome(tag, gt))))) {
        skip = 1;
        strcpy(skip_tag, name);
        continue;
      }
      if (links && strcmp(name, "a") == 0) {
        if (closing) { end_link(); continue; }
        end_link();  // an unclosed one before
        std::string href = attr_text(tag, gt, "href");
        static const char* const kNoGo[] = {"javascript:", "mailto:", "tel:", "data:", "#", nullptr};
        bool go = !href.empty();
        for (int i = 0; go && kNoGo[i]; ++i) go = strncasecmp(href.c_str(), kNoGo[i], strlen(kNoGo[i])) != 0;
        if (go && !self_closing) {
          in_link = true;
          link_text = (uint32_t)out.n;
          link_href = href;
        }
        continue;
      }
      if (opt->web && !closing && strcmp(name, "img") == 0) {
        std::string alt = attr_text(tag, gt, "alt");
        if (!alt.empty() && alt.size() < 200) {
          const char* q = "[img: ";
          while (*q) w.cp((uint8_t)*q++);
          for (const char* a = alt.data(), *ae = a + alt.size(); a < ae;) w.cp(utf8_next(a, ae));
          w.cp(']');
        }
        continue;
      }
      if (strcmp(name, "td") == 0 || strcmp(name, "th") == 0) {
        if (!closing && cells++ > 0) { w.ws(); w.cp('|'); w.ws(); }
        continue;
      }
      if (strcmp(name, "tr") == 0) cells = 0;
      if (name[0] == 'h' && name[1] >= '1' && name[1] <= '6' && !name[2]) {
        if (!closing) { w.begin(M_HEAD, name[1]); head = 1; }
        else { w.end(); head = 0; new_para(); }
      } else if (strcmp(name, "br") == 0) {
        if (head) w.ws();
        else { w.end(); new_para(); }
      } else if (strcmp(name, "hr") == 0) {
        w.special(M_RULE);
      } else if (strcmp(name, "pre") == 0) {
        pre += closing ? -1 : 1;
        if (pre < 0) pre = 0;
        new_para();
      } else if (strcmp(name, "blockquote") == 0) {
        quote += closing ? -1 : 1;
        if (quote < 0) quote = 0;
        new_para();
      } else if (strcmp(name, "b") == 0 || strcmp(name, "strong") == 0) {
        if (head) continue;
        if (!closing && bold++ == 0) w.mark(BOLD_ON);
        else if (closing && bold > 0 && --bold == 0) w.mark(BOLD_OFF);
      } else if (name_in(name, kBlock)) {
        if (bold) { w.mark(BOLD_OFF); bold = 0; }
        new_para();
        if (!closing && strcmp(name, "li") == 0) { w.begin(); w.put_cp(0x2022); w.put_cp(' '); }
      }
      continue;
    }
    if (skip) { ++p; continue; }
    if (c == '\n' || c == '\r' || c == ' ' || c == '\t') {
      if (pre && c == '\n') { w.end(); w.begin(M_PRE); }
      else if (pre && c != '\r') w.cp(c);
      else w.ws();
      ++p;
      continue;
    }
    uint32_t cp;
    if (c == '&' && (cp = entity(p, e))) {
      if (cp == 0xA0) cp = ' ';
    } else {
      cp = utf8_next(p, e);
    }
    if (cp == ' ') w.ws();
    else if (cp == 0xAD || cp == 0x200B || cp == 0xFEFF) continue;  // soft hyphen, ZWSP, BOM
    else w.cp(cp);
  }
  end_link();
  w.end();
  return !out.overflow;
}

void Links::add(uint32_t text, uint32_t mark, uint32_t end, const char* href, size_t n) {
  L l{text, mark, end, (uint32_t)hrefs_.n};
  hrefs_.put(href, n);
  hrefs_.put('\0');
  ents_.put(&l, sizeof(l));
}

int Links::find(uint32_t off) const {
  int lo = 0, hi = size() - 1, best = -1;
  while (lo <= hi) {  // markers are in document order
    int mid = (lo + hi) / 2;
    if (at(mid).mark <= off) { best = mid; lo = mid + 1; }
    else hi = mid - 1;
  }
  return best >= 0 && off < at(best).end ? best : -1;
}

// ---------------------------------------------------------------------------
// EPUB

namespace {

// Next tag named `name` (any namespace prefix) from p; returns '<' and sets gt.
const char* next_tag(const char* p, const char* e, const char* name, const char** gt) {
  size_t k = strlen(name);
  for (; p < e; ++p) {
    p = (const char*)memchr(p, '<', e - p);
    if (!p) return nullptr;
    const char* q = p + 1;
    const char* colon = q;
    while (colon < e && (isalnum((uint8_t)*colon) || *colon == '-')) ++colon;
    if (colon < e && *colon == ':') q = colon + 1;
    if ((size_t)(e - q) > k && memcmp(q, name, k) == 0 && !isalnum((uint8_t)q[k]) && q[k] != ':') {
      *gt = (const char*)memchr(q, '>', e - q);
      if (*gt) return p;
      return nullptr;
    }
  }
  return nullptr;
}

std::string url_decode(const std::string& s) {
  std::string o;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 2 < s.size() && isxdigit((uint8_t)s[i + 1]) && isxdigit((uint8_t)s[i + 2])) {
      o += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
      i += 2;
    } else {
      o += s[i];
    }
  }
  return o;
}

// base dir "OEBPS/" + "../Text/a.xhtml#x" -> "Text/a.xhtml"
std::string resolve(const std::string& dir, const std::string& href) {
  std::string h = url_decode(href);
  size_t hash = h.find('#');
  if (hash != std::string::npos) h.resize(hash);
  std::string path = h[0] == '/' ? h.substr(1) : dir + h;
  std::string out;
  size_t i = 0;
  while (i <= path.size()) {
    size_t j = path.find('/', i);
    if (j == std::string::npos) j = path.size();
    std::string seg = path.substr(i, j - i);
    if (seg == "..") {
      size_t k = out.rfind('/', out.size() >= 2 ? out.size() - 2 : 0);
      out = k == std::string::npos || out.size() < 2 ? std::string() : out.substr(0, k + 1);
    } else if (seg != "." && !seg.empty()) {
      out += seg;
      if (j < path.size()) out += '/';
    }
    i = j + 1;
  }
  return out;
}


// The fragment of an href ("a.xhtml#ch2" -> "ch2"), URL-decoded.
std::string fragment(const std::string& href) {
  size_t hash = href.find('#');
  return hash == std::string::npos ? std::string() : url_decode(href.substr(hash + 1));
}

const char* find_str(const char* p, const char* e, const char* lit) {
  size_t k = strlen(lit);
  for (; p + k <= e; ++p) {
    p = (const char*)memchr(p, lit[0], e - p);
    if (!p || p + k > e) return nullptr;
    if (memcmp(p, lit, k) == 0) return p;
  }
  return nullptr;
}

// Text of a short markup span (a TOC label): tags dropped, entities decoded, spaces collapsed.
std::string plain_text(const char* p, const char* e) {
  std::string o;
  bool space = false;
  while (p < e) {
    if (*p == '<') {
      const char* gt = (const char*)memchr(p, '>', e - p);
      p = gt ? gt + 1 : e;
      continue;
    }
    uint32_t cp;
    if (*p == '&' && (cp = entity(p, e))) {
    } else {
      cp = utf8_next(p, e);
    }
    if (cp == ' ' || cp == '\n' || cp == '\r' || cp == '\t' || cp == 0xA0) { space = !o.empty(); continue; }
    if (cp < 0x20) continue;
    if (space) { o += ' '; space = false; }
    char u[4];
    o.append(u, utf8_put(u, cp));
  }
  return o;
}

// TOC entries as read from nav / NCX, before they have document offsets. In PSRAM: a few hundred
// std::strings would eat the scarce internal RAM.
struct TocRefs {
  struct R {
    uint32_t path, frag, title;  // offsets into text
    int level;
    uint32_t pos;
  };
  Buf ents, text;
  int size() const { return (int)(ents.n / sizeof(R)); }
  R& at(int i) { return ((R*)ents.p)[i]; }
  const char* str(uint32_t off) const { return text.p + off; }
  uint32_t put(const std::string& v) {
    uint32_t o = (uint32_t)text.n;
    text.put(v.data(), v.size());
    text.put('\0');
    return o;
  }
  void add(const std::string& dir, const std::string& href, const std::string& title, int level) {
    if (title.empty() || href.empty() || size() >= 4000) return;
    R r;
    r.path = put(resolve(dir, href));
    r.frag = put(fragment(href));
    r.title = put(title);
    r.level = std::max(1, std::min(level, 9));
    r.pos = UINT32_MAX;
    ents.put(&r, sizeof(r));
  }
};

// EPUB 3 navigation document: the <nav epub:type="toc"> list, nesting from the <ol> depth.
void parse_nav(const char* s, const char* e, const std::string& dir, TocRefs& refs) {
  const char *gt = nullptr, *nav = nullptr, *first = nullptr, *t;
  for (const char* p = s; (t = next_tag(p, e, "nav", &gt)); p = gt) {
    if (!first) first = t;
    Span ty = attr(t, gt, "epub:type"), role = attr(t, gt, "role");
    if ((ty.n && contains(ty.p, ty.n, "toc")) || (role.n && contains(role.p, role.n, "doc-toc"))) { nav = t; break; }
  }
  if (!nav) nav = first;
  if (!nav) return;
  const char* end = find_str(nav, e, "</nav");
  if (!end) end = e;
  int depth = 0;
  for (const char* p = nav; p < end;) {
    p = (const char*)memchr(p, '<', end - p);
    if (!p) break;
    const char* g = (const char*)memchr(p, '>', end - p);
    if (!g) break;
    bool closing = p[1] == '/';
    char name[16];
    tag_name(p + (closing ? 2 : 1), g, name, sizeof(name));
    if (strcmp(name, "ol") == 0) {
      depth += closing ? -1 : 1;
    } else if (!closing && strcmp(name, "a") == 0) {
      Span href = attr(p, g, "href");
      const char* close = find_str(g, end, "</a");
      if (href.n && close) refs.add(dir, href.str(), plain_text(g + 1, close), depth);
    }
    p = g + 1;
  }
}

// EPUB 2 NCX: <navPoint> nesting, each with <navLabel><text>title</text> and <content src>.
void parse_ncx(const char* s, const char* e, const std::string& dir, TocRefs& refs) {
  int depth = 0;
  bool pending = false;
  std::string title;
  for (const char* p = s; p < e;) {
    p = (const char*)memchr(p, '<', e - p);
    if (!p) break;
    const char* g = (const char*)memchr(p, '>', e - p);
    if (!g) break;
    bool closing = p[1] == '/';
    char name[16];
    tag_name(p + (closing ? 2 : 1), g, name, sizeof(name));
    if (strcmp(name, "navpoint") == 0) {
      if (closing) { if (depth > 0) --depth; pending = false; }
      else { ++depth; pending = true; title.clear(); }
    } else if (!closing && pending && strcmp(name, "text") == 0 && title.empty()) {
      const char* close = find_str(g, e, "</");
      if (close) title = plain_text(g + 1, close);
    } else if (!closing && pending && strcmp(name, "content") == 0) {
      Span src = attr(p, g, "src");
      if (src.n) refs.add(dir, src.str(), title, depth);
      pending = false;
    }
    p = g + 1;
  }
}

}  // namespace

bool epub_to_doc(Zip& z, Buf& out, std::string& title, std::string& err, Toc* toc) {
  uint32_t len = 0;
  char* container = z.extract(z.find("META-INF/container.xml"), &len, 1 << 20);
  if (!container) { err = "no META-INF/container.xml"; return false; }
  const char* gt = nullptr;
  const char* t = next_tag(container, container + len, "rootfile", &gt);
  std::string opf_path = t ? attr(t, gt, "full-path").str() : std::string();
  big_free(container);
  if (opf_path.empty()) { err = "container.xml names no OPF"; return false; }
  char* opf = z.extract(z.find(opf_path.c_str()), &len, 4 << 20);
  if (!opf) { err = "missing " + opf_path; return false; }
  const char* oe = opf + len;
  std::string dir = opf_path.substr(0, opf_path.rfind('/') + 1);

  if ((t = next_tag(opf, oe, "title", &gt))) {
    const char* end = (const char*)memchr(gt, '<', oe - gt);
    if (end) {
      Buf tb;
      html_to_doc(gt + 1, end - gt - 1, tb);
      title.assign(tb.p ? tb.p : "", tb.n);
      while (!title.empty() && title.back() == '\n') title.pop_back();
    }
  }
  // Manifest id -> href (views into the OPF text, which stays allocated).
  struct Item { Span id, href, type, props; };
  std::vector<Item> items;
  for (const char* p = opf; (t = next_tag(p, oe, "item", &gt)); p = gt) {
    Item it{attr(t, gt, "id"), attr(t, gt, "href"), attr(t, gt, "media-type"), attr(t, gt, "properties")};
    if (it.id.n && it.href.n) items.push_back(it);
  }
  const char* spine = next_tag(opf, oe, "spine", &gt);
  const char* spine_gt = gt;

  // Table of contents: the EPUB 3 nav document, else the NCX the spine names.
  TocRefs refs;
  if (toc) {
    const Item* nav = nullptr;
    const Item* ncx = nullptr;
    Span ncx_id = spine ? attr(spine, spine_gt, "toc") : Span();
    for (const Item& it : items) {
      if (it.props.n && contains(it.props.p, it.props.n, "nav")) nav = &it;
      if ((ncx_id.n && it.id.eq(ncx_id.p, ncx_id.n)) || (!ncx && it.type.eq("application/x-dtbncx+xml", 24))) ncx = &it;
    }
    for (int pass = 0; pass < 2 && !refs.size(); ++pass) {
      const Item* it = pass == 0 ? nav : ncx;
      if (!it) continue;
      std::string path = resolve(dir, it->href.str());
      char* x = z.extract(z.find(path.c_str()), &len, 2 << 20);
      if (!x) continue;
      std::string tdir = path.substr(0, path.rfind('/') + 1);
      if (pass == 0) parse_nav(x, x + len, tdir, refs);
      else parse_ncx(x, x + len, tdir, refs);
      big_free(x);
    }
  }

  int chapters = 0;
  for (const char* p = spine ? spine_gt : oe; (t = next_tag(p, oe, "itemref", &gt)); p = gt) {
    Span idref = attr(t, gt, "idref");
    Span linear = attr(t, gt, "linear");
    if (linear.eq("no", 2)) continue;
    for (const Item& it : items) {
      if (!it.id.eq(idref.p, idref.n)) continue;
      if (it.type.n && !contains(it.type.p, it.type.n, "html")) break;
      std::string path = resolve(dir, it.href.str());
      char* x = z.extract(z.find(path.c_str()), &len, 8 << 20);
      if (!x) break;
      if (chapters++) {
        out.put(M_PAGE);
        out.put('\n');
      }
      size_t before = out.n;
      // TOC entries in this document: the start, or the anchors they name.
      std::vector<const char*> ids;
      std::vector<int> id_ref;
      for (int r = 0; r < refs.size(); ++r) {
        TocRefs::R& e = refs.at(r);
        if (e.pos != UINT32_MAX || strcmp(refs.str(e.path), path.c_str()) != 0) continue;
        if (!*refs.str(e.frag)) e.pos = (uint32_t)before;
        else { ids.push_back(refs.str(e.frag)); id_ref.push_back(r); }
      }
      std::vector<uint32_t> id_pos(ids.size());
      HtmlOptions ho;
      ho.ids = ids.data();
      ho.nids = (int)ids.size();
      ho.id_pos = id_pos.data();
      html_to_doc(x, len, out, &ho);
      big_free(x);
      for (size_t k = 0; k < ids.size(); ++k) {
        uint32_t pos = id_pos[k] == UINT32_MAX ? (uint32_t)before : id_pos[k];
        // An anchor at the end of the previous paragraph: the heading starts after its newline.
        while (pos < out.n && out.p[pos] == '\n') ++pos;
        refs.at(id_ref[k]).pos = pos;
      }
      if (out.n == before && chapters > 1) out.n -= 2;  // empty document (cover image page)
      break;
    }
    if (out.overflow) break;
  }
  big_free(opf);
  if (out.overflow) { err = "book too large"; return false; }
  if (!out.n) { err = "no readable text in the spine"; return false; }
  if (toc) {
    toc->clear();
    for (int r = 0; r < refs.size(); ++r) {
      const TocRefs::R& e = refs.at(r);
      if (e.pos == UINT32_MAX) continue;  // not in the spine
      const char* ti = refs.str(e.title);
      toc->add(std::min<uint32_t>(e.pos, (uint32_t)out.n - 1), e.level, ti, strlen(ti));
    }
    toc->sort();
  }
  return true;
}

// ---------------------------------------------------------------------------
// Table of contents

void Toc::add(uint32_t pos, int level, const char* s, size_t n) {
  // Collapsed whitespace, markers dropped, at most ~120 bytes (whole UTF-8 characters).
  char buf[128];
  size_t k = 0;
  bool space = false;
  const char* e = s + n;
  while (s < e && k < sizeof(buf) - 5) {
    const char* q = s;
    uint32_t cp = utf8_next(s, e);
    if (cp == ' ' || cp == '\t' || cp == 0x3000) { space = k > 0; continue; }
    if (cp < 0x20) continue;
    if (space) { buf[k++] = ' '; space = false; }
    memcpy(buf + k, q, s - q);
    k += s - q;
  }
  if (!k) return;
  E ent;
  ent.pos = pos;
  ent.title = (uint32_t)text_.n;
  ent.level = (uint8_t)std::max(1, std::min(level, 9));
  text_.put(buf, k);
  text_.put('\0');
  ents_.put(&ent, sizeof(ent));
}

void Toc::sort() {
  E* b = (E*)ents_.p;
  std::stable_sort(b, b + size(), [](const E& x, const E& y) { return x.pos < y.pos; });
}

int Toc::find(uint32_t off) const {
  int lo = 0, hi = size() - 1, best = -1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    if (at(mid).pos <= off) { best = mid; lo = mid + 1; }
    else hi = mid - 1;
  }
  return best;
}

void toc_from_headings(const char* doc, uint32_t len, Toc& toc) {
  toc.clear();
  for (uint32_t p = 0; p < len && toc.size() < 4000;) {
    const char* nl = (const char*)memchr(doc + p, '\n', len - p);
    uint32_t e = nl ? (uint32_t)(nl - doc) : len;
    if (doc[p] == M_HEAD && p + 2 <= e) {
      int lvl = doc[p + 1] - '0';
      if (lvl >= 1 && lvl <= 3) toc.add(p, lvl, doc + p + 2, e - p - 2);
    } else if ((uint8_t)doc[p] >= 0x20 && e - p <= 80 && is_chapter_line(doc + p, doc + e)) {
      toc.add(p, 2, doc + p, e - p);  // "第一回 ..." as a plain paragraph (EPUBs made from txt)
    }
    p = e + 1;
  }
}

}  // namespace rd

#endif  // PT_VIEW
