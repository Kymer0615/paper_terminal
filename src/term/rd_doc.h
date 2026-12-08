// E-book text formats -> one flat "document" string that the layout engine pages through.
//
// Document format: UTF-8, one paragraph per '\n'-terminated line. A paragraph may start with one
// marker byte (below); bold spans are bracketed by BOLD_ON / BOLD_OFF. An empty line is a blank
// line (vertical gap). Reading positions are byte offsets into this string, so they survive font
// size and orientation changes.
#pragma once

#include <stddef.h>

#include <string>

#include "rd_mem.h"
#include "rd_zip.h"

namespace rd {

constexpr char M_HEAD = '\x01';   // followed by '1'..'6'
constexpr char M_PRE = '\x02';    // preformatted line: no justification
constexpr char M_QUOTE = '\x03';  // indented
constexpr char M_RULE = '\x04';   // horizontal rule (the paragraph has no text)
constexpr char M_TABLE = '\x05';  // a table row: laid out like M_PRE, but not shaded as code
constexpr char M_PAGE = '\x0C';   // starts a new page (the paragraph has no text)
constexpr char BOLD_ON = '\x0E', BOLD_OFF = '\x0F';

// Plain text: UTF-8 (BOM optional), UTF-16 with BOM, or GBK/GB18030 (anything that is not valid
// UTF-8). Hard-wrapped English text (Project Gutenberg style) is re-flowed; chapter lines
// ("第一章 ...", "Chapter 1") become headings on a new page.
bool txt_to_doc(const char* s, size_t n, Buf& out);
class Links;
// Markdown: headings, emphasis (bold only), lists, quotes, code blocks, tables, rules, footnotes;
// front matter, images and comments are dropped. Links become their text, followed by a "[n]"
// marker when `links` is given (web pages).
bool md_to_doc(const char* s, size_t n, Buf& out, Links* links = nullptr);
// Links of a web page: each is "label[n]" in the document (n = index + 1) and an href as written
// in the page (the browser resolves them against the page URL).
class Links {
 public:
  struct L {
    uint32_t text, mark, end;  // document offsets: label start, "[n]" marker start, marker end
    uint32_t href;             // offset into the href text
  };
  int size() const { return (int)(ents_.n / sizeof(L)); }
  const L& at(int i) const { return ((const L*)ents_.p)[i]; }
  const char* href(int i) const { return hrefs_.p + at(i).href; }
  void add(uint32_t text, uint32_t mark, uint32_t end, const char* href, size_t n);
  int find(uint32_t off) const;  // the link whose marker contains `off`, -1 if none
  void clear() { ents_.clear(); hrefs_.clear(); }
  void swap(Links& o) { ents_.swap(o.ents_); hrefs_.swap(o.hrefs_); }

 private:
  Buf ents_, hrefs_;
};

struct HtmlOptions {
  const char* const* ids = nullptr;  // element ids (TOC anchors) whose document offsets go to
  int nids = 0;                      // id_pos (UINT32_MAX if absent)
  uint32_t* id_pos = nullptr;
  Links* links = nullptr;  // web pages: a "[n]" marker after each link and the link table
  bool web = false;        // also drop navigation, forms, iframes ...; images as "[img: alt]"
};

// HTML/XHTML body text with paragraphs, headings, lists, quotes and preformatted text; table
// cells are separated by " | "; scripts and styles are dropped, and images unless `web`. The
// input must be NUL-terminated (Buf keeps room for that).
bool html_to_doc(const char* s, size_t n, Buf& out, const HtmlOptions* opt = nullptr);

// Table of contents: entries in document order (byte offset, nesting level from 1, title). Kept in
// PSRAM: a long book has hundreds of chapters.
class Toc {
 public:
  int size() const { return (int)(ents_.n / sizeof(E)); }
  uint32_t pos(int i) const { return at(i).pos; }
  int level(int i) const { return at(i).level; }
  const char* title(int i) const { return text_.p + at(i).title; }
  int find(uint32_t off) const;  // the last entry at or before `off`, -1 if none
  // Whitespace is collapsed and long titles cut; empty titles are dropped.
  void add(uint32_t pos, int level, const char* s, size_t n);
  void sort();  // by position, stable
  void clear() { ents_.clear(); text_.clear(); }
  void swap(Toc& o) { ents_.swap(o.ents_); text_.swap(o.text_); }

 private:
  struct E {
    uint32_t pos, title;
    uint8_t level;
  };
  const E& at(int i) const { return ((const E*)ents_.p)[i]; }
  Buf ents_, text_;
};
// Headings of a document (levels 1..3) and paragraphs that look like chapter lines ("第一回 ..."):
// the TOC for txt/md, and for EPUBs whose own TOC is missing or nearly empty.
void toc_from_headings(const char* doc, uint32_t len, Toc& toc);

// EPUB: META-INF/container.xml -> OPF -> spine order, each spine document via html_to_doc and
// starting on a new page. The TOC (EPUB 3 nav, else the NCX) goes to `toc` when given.
bool epub_to_doc(Zip& z, Buf& out, std::string& title, std::string& err, Toc* toc = nullptr);

bool is_utf8(const char* s, size_t n);
// GBK / GB18030 (two-byte part) and ISO-8859-1 / Windows-1252 -> UTF-8.
void gbk_to_utf8(const char* s, size_t n, Buf& out);
void latin1_to_utf8(const char* s, size_t n, Buf& out);
// Code point is East Asian wide (drawn with the CJK font, one em wide).
bool is_wide(uint32_t cp);
// Invisible characters: zero-width ones (ZWSP, joiners, BOM, soft hyphen, variation selectors,
// bidi marks ...) are dropped; the Unicode spaces (NBSP, en/em/thin spaces ...) count as a
// space. Neither may ever be drawn as a glyph (a missing one shows as a hollow box).
bool is_zero_width(uint32_t cp);
bool is_space(uint32_t cp);  // not U+3000, which Chinese text uses for indentation

}  // namespace rd
