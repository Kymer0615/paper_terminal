// E-book / document viewer (console command "view"): .txt, .md, .epub, .cbz from the microSD card
// or a saved SSH host, and .pdf rendered page by page on the SSH host (pdftoppm).
//
// It takes over the whole screen in the current orientation; the console hides the touch
// keyboard first and repaints the terminal afterwards. Tap the left third of the screen to go
// back and the rest to go forward (or swipe, or use the arrow / space / PgUp / PgDn keys); tap the
// middle or the top edge for the menu (progress, contents, bookmarks, text settings); hold a
// finger down (or press b) to bookmark the page; q or Esc quits. Reading positions, bookmarks and
// the list of recent books are kept per book.
//
// Text is laid out lazily: the page at the reading position is drawn at once from its byte
// offset, and the page table (page numbers) is built in the background, so opening a big book or
// changing the text size never waits for the whole book.
#pragma once

#include <Arduino.h>

#include <functional>
#include <vector>

#include "rd_doc.h"
#include "rd_layout.h"
#include "rd_web.h"
#include "rd_zip.h"
#include "sdcard.h"
#include "ssh.h"
#include "view.h"

namespace term {

struct ViewSource {
  bool remote = false;
  String host;           // saved host name (remote)
  SshTarget target, jump;
  bool has_jump = false;
  String path;           // SD path, or path on the host
  String id() const { return remote ? host + ":" + path : "sd:" + path; }
};

struct ViewerIo {
  View* view;
  int (*read)(char* buf, size_t len);  // console input: keys as terminal bytes (also polls touch)
  SshUi* ui;                           // progress and host-key questions, on the terminal
  void (*set_rotation)(int r);  // 0..3 fixed (DisplayHooks::set_rotation); null: cannot turn
};

// File listings for "view" without a book: name + size (directories end in '/').
struct ViewEntry {
  String name;
  uint32_t size;
};
bool viewer_list_sd(String& dir, std::vector<ViewEntry>& out, String& err);  // "" = /books or /
bool viewer_list_remote(const ViewSource& src, std::vector<ViewEntry>& out, const ViewerIo& io, String& err);
bool viewer_supported(const String& name);
// A path typed by the user -> an existing SD path ("x.txt" is looked for in /books, then /).
bool viewer_sd_resolve(String& path, bool& is_dir, String& err);

// Recently read books, most recent first (at most 12): what to pass to "view" to open one again
// ("/books/a.txt", "myserver:~/b.epub"), its title and how far it has been read (0..1000).
struct RecentBook {
  String id, arg, title;
  int permille;
};
std::vector<RecentBook> viewer_recent();
void viewer_forget(const String& id);  // off the list (the reading position is kept)

// A one-line message box at the bottom of the screen, pushed at once (web: "loading ...").
void viewer_notice(View* view, const char* text);

// What the reader asked for on a web page (web.cpp acts on it after run() returns).
enum class WebAct : uint8_t { NONE, QUIT, OPEN, BACK, FORWARD, RELOAD, URL, SEARCH };

class Viewer {
 public:
  explicit Viewer(const ViewerIo& io) : io_(io) {}
  ~Viewer();
  // Loads the book (messages on the terminal). False with `err` if it cannot be shown.
  bool load(const ViewSource& src, String& err);
  // Shows it until the user quits (the screen must be the viewer's: touch keyboard hidden).
  void run();
  // After run(): a book picked from the viewer's list of recent books (a "view" argument), or "".
  const String& next_book() const { return next_book_; }
  // Plain "view": a full-screen list of the recently read books, then the books on the SD card
  // (`dir`, "" = /books or /; folders open in place). Returns the "view" argument of the one
  // picked, "" when closed or with `err` (no card, no books). Needs no load() first.
  String library(String dir, String& err);

  // Web browser: shows a converted page (text or picture). The page's text is lent to the viewer
  // until unload_web() gives it back; links are followed by number, by tapping their "[n]"
  // marker or from the link list. run() returns with web_act() set.
  bool load_web(rd::WebPage* page, uint32_t pos, bool can_back, bool can_forward);
  void unload_web();
  WebAct web_act() const { return web_act_; }
  int web_link() const { return web_link_; }  // for OPEN
  uint32_t position() const { return kind_ == K_TEXT ? cur_ : (uint32_t)page_; }

 private:
  enum Kind : uint8_t { K_TEXT, K_CBZ, K_PDF, K_IMG };
  // Actions of the reading screen (keys and touches are mapped to these).
  enum Act : uint8_t {
    NONE, NEXT, PREV, QUIT, MENU, BIGGER, SMALLER, FIRST, LAST, REFRESH, TOC, MARK, MARKS,
    NEXT_CH, PREV_CH, SETTINGS, BOOKS, GOTO, ROTATE,
    // web pages
    LINKS, FOLLOW, BACK, FORWARD, RELOAD, URL, SEARCH
  };
  // Keys as read: printable characters as themselves, the rest below.
  enum : int { K_UP = 0x100, K_DOWN, K_LEFT, K_RIGHT, K_PGUP, K_PGDN, K_HOME, K_END, K_ESC };
  struct Touch {
    enum Type : uint8_t { NONE, TAP, SWIPE, HOLD } type = NONE;
    int x = 0, y = 0, dx = 0, dy = 0;  // touch-down point (canvas), movement
  };
  struct Row {  // one line of a list screen
    String top, main, right;  // small line above (optional), the entry, right-aligned note
    int indent = 0;
    bool current = false;     // marked (the chapter being read)
  };
  struct Settings {
    int size = 24, line = 0, margin = 0;  // text (0 = the layout's default)
    int clean = 10;  // flashing full refresh every N page turns (0 = never)
    int tap = 0;     // 0: left third back, 1: every tap forward, 2: right third back
  };

  bool fetch_remote(const String& cmd, rd::Buf& out, bool progress, String& err);
  bool load_text(const String& ext, String& err);
  bool load_cbz(String& err);
  bool load_pdf(String& err);
  bool load_images(String& err);
  int pages() const;
  bool fetches_pages() const {
    return kind_ == K_PDF || (kind_ == K_CBZ && zpages_.empty()) || (kind_ == K_IMG && src_.remote);
  }
  void load_settings();
  void save_settings();
  void relayout();
  void show(bool clean);
  void render_text();  // the page at cur_ into the canvas, with footer and bookmark mark
  bool image_for(int page, rd::Buf& out);
  String page_cmd(int page) const;
  void start_prefetch(int page);
  void draw_image(const uint8_t* data, size_t len);
  void draw_footer();
  void notice(const char* text, bool flush_now = true);
  void flash(const char* text);  // a notice for a moment, then the page again
  void idle(bool reading);       // background work between inputs: layout, prefetch, refresh
  bool act(Act a, bool from_key);  // false = quit
  Act menu();                      // NONE when closed, else an action to perform (QUIT, TOC, ...)
  void settings();
  bool rotate(int dir);  // the screen by 90 degrees (dir +1 / -1); false if it did not turn
  int pick(const char* title, int n, int sel, const std::function<void(int, Row&)>& row, bool deletable);
  void toc_menu();
  void marks_menu();
  bool books_menu();  // true = a book was picked (next_book_)
  bool links_menu();  // true = a link was picked (web_link_)
  int link_at(int x, int y);  // the link whose "[n]" marker is drawn there, -1 if none
  bool web_exit(WebAct a);    // ends run() with that request (false), or says why not
  void go(int page);  // CBZ / PDF / pictures
  void go_text(uint32_t off, bool clean = false);
  void turn(int dir);
  void chapter(int dir);
  void change_size(int dir);
  void save_pos();
  // Position and progress
  int text_page() const;  // page index of cur_ if known, else -1
  int permille() const;
  String where(bool with_pages) const;  // "12 / 345  4%"
  String page_label(uint32_t off) const;  // page number of an offset, or its percentage
  String snippet(uint32_t off) const;
  int chapter_at(uint32_t off) const { return kind_ == K_TEXT ? toc_.find(off) : -1; }
  // Bookmarks: text offsets, or page indexes; kept in a small file on the internal flash.
  bool marked(int* which = nullptr) const;
  void toggle_mark();
  void load_marks();
  void save_marks();
  void remember();  // the recent-books list, with this book first
  // Input
  int read_key();
  Act key_act(int k);
  Touch poll_touch();
  Act touch_act(const Touch& t);

  ViewerIo io_;
  bool shelf_ = false;  // library(): no book loaded
  ViewSource src_;
  Kind kind_ = K_TEXT;
  String title_, err_, next_book_;
  SshClient ssh_;
  Settings cfg_;
  // Text: the page shown starts at cur_ (a byte offset into doc_), the next one at next_; page_
  // is its index in the page table once that is known (-1 before).
  rd::Buf doc_;
  rd::Layout layout_;
  rd::Toc toc_;
  uint32_t cur_ = 0, next_ = 0;
  bool footer_final_ = false;  // footer drawn with the final page count
  std::vector<uint32_t> marks_;
  // CBZ: archive on the SD card (random access) or pages fetched with unzip -p on the host
  rd::ZipSource* zsrc_ = nullptr;
  bool zsrc_file_ = false;        // zsrc_ is a FileSource (else memory: archive_)
  rd::Buf archive_;               // remote CBZ fetched whole (no unzip on the host)
  rd::Zip zip_;
  std::vector<int> zpages_;       // local: entry indices in reading order
  std::vector<String> rpages_;    // remote: entry names in reading order
  // Pictures: every JPEG/PNG in the opened picture's folder (full paths), page = picture
  std::vector<String> ipaths_;
  int img_start_ = 0;
  // PDF: page count and the first page's shape (points)
  int pdf_pages_ = 0, pdf_w_ = 612, pdf_h_ = 792;
  // Images: the page shown and the next one (prefetched over SSH while reading)
  rd::Buf img_, pre_;
  int img_page_ = -1, pre_page_ = -1;
  bool pre_running_ = false, pre_ok_ = false;

  int page_ = 0, turns_ = 0, saved_turns_ = 0, since_clean_ = 0;
  String goto_;  // digits typed for "go to page / percent" (web pages: link number)
  // Web page shown (web.cpp owns it), and the request run() ends with
  rd::WebPage* web_ = nullptr;
  bool can_back_ = false, can_forward_ = false;
  WebAct web_act_ = WebAct::NONE;
  int web_link_ = -1;
  // Key decoder
  char in_[32];
  int in_n_ = 0, in_pos_ = 0;
  int esc_ = 0, esc_param_ = 0;
  uint32_t esc_ms_ = 0;
  // Touch: a finger that was down before must lift first; long presses fire once; taps that land
  // while a page is being drawn are dropped (no double turns).
  bool touch_armed_ = true;
  uint32_t shown_ms_ = 0;
  bool input_seen_ = false;  // keys read since the last idle() (power saving)
};

}  // namespace term
