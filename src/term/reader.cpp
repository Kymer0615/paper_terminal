#include "features.h"
#if PT_VIEW

#include "reader.h"

#include <LittleFS.h>
#include <M5Unified.h>
#include <SD.h>
#include <memory>
#include <new>

#include <algorithm>
#include <time.h>

#include "picture.h"
#include "power.h"
#include "rd_doc.h"
#include "store.h"

namespace term {

static constexpr uint32_t MAX_FILE = 6u << 20;    // whole files fetched into PSRAM
static constexpr uint32_t MAX_IMAGE = 8u << 20;   // one comic / PDF page
static constexpr int FOOTER = 36;
static constexpr int HOLD_MS = 600;       // long press: bookmark
static constexpr int QUIET_MS = 150;      // taps released this soon after a redraw are dropped
static constexpr int MAX_MARKS = 200;
static constexpr int MAX_RECENT = 12;


struct FileSource : rd::ZipSource {
  File f;
  uint32_t n = 0;
  uint32_t size() const override { return n; }
  bool read(uint32_t off, void* dst, uint32_t k) override {
    if (off > n || k > n - off || !f.seek(off)) return false;
    return f.read((uint8_t*)dst, k) == k;
  }
};

// ---------------------------------------------------------------------------
// Helpers

static String lower_ext(const String& path) {
  int dot = path.lastIndexOf('.');
  int slash = path.lastIndexOf('/');
  if (dot < 0 || dot < slash) return "";
  String e = path.substring(dot + 1);
  e.toLowerCase();
  return e;
}

static String base_name(const String& path) {
  String b = path.substring(path.lastIndexOf('/') + 1);
  int dot = b.lastIndexOf('.');
  return dot > 0 ? b.substring(0, dot) : b;
}

bool viewer_supported(const String& name) {
  String e = lower_ext(name);
  return e == "txt" || e == "md" || e == "markdown" || e == "epub" || e == "cbz" || e == "pdf" || e == "htm" ||
         e == "html" || e == "xhtml" || e == "jpg" || e == "jpeg" || e == "png" || e == "webp";
}

// Single-quoted for the remote shell; a leading ~/ stays expandable.
static String shq(const String& s) {
  String body = s, pre;
  if (body.startsWith("~/")) { pre = "\"$HOME\"/"; body = body.substring(2); }
  String o = pre + "'";
  for (size_t i = 0; i < body.length(); ++i) {
    if (body[i] == '\'') o += "'\\''";
    else o += body[i];
  }
  return o + "'";
}

// "page10" after "page9": digit runs compare by value.
static bool natural_less(const char* a, const char* b) {
  while (*a && *b) {
    if (isdigit((uint8_t)*a) && isdigit((uint8_t)*b)) {
      while (*a == '0') ++a;
      while (*b == '0') ++b;
      const char *ea = a, *eb = b;
      while (isdigit((uint8_t)*ea)) ++ea;
      while (isdigit((uint8_t)*eb)) ++eb;
      if (ea - a != eb - b) return ea - a < eb - b;
      for (; a < ea; ++a, ++b)
        if (*a != *b) return *a < *b;
      continue;
    }
    int ca = tolower((uint8_t)*a), cb = tolower((uint8_t)*b);
    if (ca != cb) return ca < cb;
    ++a;
    ++b;
  }
  return *b != 0;
}

static bool is_image_name(const char* n) {
  String s(n);
  if (s.startsWith("__MACOSX/") || s.endsWith("/")) return false;
  String e = lower_ext(s);
  return e == "jpg" || e == "jpeg" || e == "png" || e == "webp";
}

static bool sink_buf(void* ctx, const char* data, size_t len) { return static_cast<rd::Buf*>(ctx)->put(data, len); }

static rd::Surface surface(View* v) { return rd::Surface{(uint8_t*)v->canvas().getBuffer(), v->width(), v->height()}; }

static void init_fonts() {
  static bool done = false;
  if (done) return;
  done = true;
  static_assert(sizeof(lgfx::GFXglyph) == sizeof(rd::GfxGlyph), "GFX glyph layout");
  auto latin = [](const lgfx::GFXfont& f) {
    rd::LatinFont l;
    l.bitmap = f.bitmap;
    l.glyphs = reinterpret_cast<const rd::GfxGlyph*>(f.glyph);
    l.first = f.first;
    l.last = f.last;
    return l;
  };
  rd::LatinFont r = latin(fonts::FreeSerif24pt7b), b = latin(fonts::FreeSerifBold24pt7b);
  rd::Layout::init_fonts(&r, &b);
}

// ---------------------------------------------------------------------------
// Listings


bool viewer_sd_resolve(String& path, bool& is_dir, String& err) {
  if (!sd_mount(err)) return false;
  // A relative name: the current directory first, then the usual book folders.
  String cands[3] = {sd_abs(path), String(), String()};
  if (!path.startsWith("/")) { cands[1] = "/books/" + path; cands[2] = "/" + path; }
  for (const String& c : cands) {
    if (!c.length() || !SD.exists(c)) continue;
    File f = SD.open(c);
    if (!f) continue;
    is_dir = f.isDirectory();
    f.close();
    path = c;
    return true;
  }
  err = "not found on the SD card: " + path;
  return false;
}

bool viewer_list_sd(String& dir, std::vector<ViewEntry>& out, String& err) {
  if (!sd_mount(err)) return false;
  if (!dir.length()) dir = g_sd_cwd != "/" ? g_sd_cwd : (SD.exists("/books") ? "/books" : "/");
  File d = SD.open(dir);
  if (!d || !d.isDirectory()) { err = "no such directory: " + dir; return false; }
  for (File f = d.openNextFile(); f; f = d.openNextFile()) {
    String n = f.name();
    n = n.substring(n.lastIndexOf('/') + 1);
    if (n.startsWith(".")) continue;
    if (f.isDirectory()) out.push_back({n + "/", 0});
    else if (viewer_supported(n)) out.push_back({n, (uint32_t)f.size()});
  }
  std::sort(out.begin(), out.end(), [](const ViewEntry& a, const ViewEntry& b) { return natural_less(a.name.c_str(), b.name.c_str()); });
  return true;
}

bool viewer_list_remote(const ViewSource& src, std::vector<ViewEntry>& out, const ViewerIo& io, String& err) {
  SshClient c;
  if (!c.connect_exec(src.target, src.has_jump ? &src.jump : nullptr, *io.ui)) { err = "ssh failed"; return false; }
  rd::Buf b;
  b.limit = 256 << 10;
  String dir = src.path.length() ? src.path : String(".");
  int st = c.exec(("ls -1p -- " + shq(dir)).c_str(), sink_buf, &b);
  c.disconnect();
  if (st != 0) { err = c.exec_stderr().length() ? c.exec_stderr() : String("ls failed"); err.trim(); return false; }
  for (size_t i = 0; i < b.n;) {
    const char* nl = (const char*)memchr(b.p + i, '\n', b.n - i);
    size_t e = nl ? nl - b.p : b.n;
    String n;
    n.concat(b.p + i, e - i);
    if (n.length() && (n.endsWith("/") || viewer_supported(n))) out.push_back({n, 0});
    i = e + 1;
  }
  return true;
}

// ---------------------------------------------------------------------------
// Loading

Viewer::~Viewer() {
  ssh_.disconnect();
  zip_.close();
  if (zsrc_file_) static_cast<FileSource*>(zsrc_)->f.close();
  delete zsrc_;
}

bool Viewer::fetch_remote(const String& cmd, rd::Buf& out, bool progress, String& err) {
  out.n = 0;
  out.overflow = false;
  if (!ssh_.exec_start(cmd.c_str())) { err = ssh_.exec_stderr(); return false; }
  uint32_t last = 0;
  for (;;) {
    int r = ssh_.exec_poll(sink_buf, &out);
    if (r < 0) { err = out.overflow ? String("file too large (max 6 MB)") : ssh_.exec_stderr(); return false; }
    if (r > 0) break;
    if (progress && millis() - last > 1000) {
      last = millis();
      char m[48];
      snprintf(m, sizeof(m), "\r%u KB ", (unsigned)(out.n >> 10));
      io_.ui->message(m);
    }
    vTaskDelay(1);
  }
  if (progress) io_.ui->message("\r\n");
  if (ssh_.exec_status() != 0) {
    err = ssh_.exec_stderr();
    err.trim();
    if (!err.length()) err = "remote command failed (status " + String(ssh_.exec_status()) + ")";
    return false;
  }
  return true;
}

bool Viewer::load(const ViewSource& src, String& err) {
  src_ = src;
  String ext = lower_ext(src.path);
  title_ = base_name(src.path);
  init_fonts();
  if (src.remote) {
    if (!ssh_.connect_exec(src.target, src.has_jump ? &src.jump : nullptr, *io_.ui)) { err = "ssh failed"; return false; }
  } else if (!sd_mount(err)) {
    return false;
  }
  bool ok;
  if (ext == "pdf") {
    if (!src.remote) { err = "PDFs are rendered on an SSH host: view <host>:<path>"; return false; }
    kind_ = K_PDF;
    ok = load_pdf(err);
  } else if (ext == "cbz") {
    kind_ = K_CBZ;
    ok = load_cbz(err);
  } else if (ext == "jpg" || ext == "jpeg" || ext == "png" || ext == "webp") {
    kind_ = K_IMG;
    ok = load_images(err);
  } else {
    kind_ = K_TEXT;
    ok = load_text(ext, err);
  }
  if (!ok) return false;
  // Everything is in memory now, unless pages are fetched one by one (PDF, CBZ via unzip).
  if (!fetches_pages()) ssh_.disconnect();
  uint32_t pos = store::book_pos(src_.id());
  load_settings();
  load_marks();
  if (kind_ == K_TEXT) {
    // Chapters: the EPUB's own table of contents, or the headings (txt chapter lines, Markdown).
    if (toc_.size() < 3) {
      rd::Toc heads;
      rd::toc_from_headings(doc_.p, (uint32_t)doc_.n, heads);
      if (heads.size() > toc_.size()) rd::toc_from_headings(doc_.p, (uint32_t)doc_.n, toc_);
    }
    layout_.set_doc(doc_.p, (uint32_t)doc_.n);
    relayout();
    cur_ = layout_.norm(std::min<uint32_t>(pos, (uint32_t)doc_.n));
    page_ = -1;
  } else if (kind_ == K_IMG) {
    page_ = img_start_;  // the picture that was opened, not a saved position
  } else {
    page_ = std::min<int>(pos, std::max(0, pages() - 1));
  }
  if (kind_ != K_IMG) remember();
  return true;
}

// The opened picture and its neighbours: page turns walk through the folder.
bool Viewer::load_images(String& err) {
  String path = src_.path;
  int slash = path.lastIndexOf('/');
  String dir = slash >= 0 ? path.substring(0, slash + 1) : String();
  String name = slash >= 0 ? path.substring(slash + 1) : path;
  std::vector<String> names;
  if (src_.remote) {
    rd::Buf b;
    b.limit = 256 << 10;
    int st = ssh_.exec(("ls -1p -- " + shq(dir.length() ? dir : String("."))).c_str(), sink_buf, &b);
    for (size_t i = 0; st == 0 && i < b.n;) {
      const char* nl = (const char*)memchr(b.p + i, '\n', b.n - i);
      size_t e = nl ? nl - b.p : b.n;
      String n;
      n.concat(b.p + i, e - i);
      if (is_image_name(n.c_str())) names.push_back(n);
      i = e + 1;
    }
  } else {
    // No trailing slash: FatFs does not open "/dir/" (then only the one picture would be listed).
    File d = SD.open(dir.length() > 1 ? dir.substring(0, dir.length() - 1) : String("/"));
    for (File f = d ? d.openNextFile() : File(); f; f = d.openNextFile()) {
      String n = f.name();
      n = n.substring(n.lastIndexOf('/') + 1);
      if (!f.isDirectory() && !n.startsWith(".") && is_image_name(n.c_str())) names.push_back(n);
    }
  }
  bool found = false;
  for (auto& n : names) found |= n == name;
  if (!found) names.push_back(name);  // listing failed or odd name: show at least this one
  std::sort(names.begin(), names.end(), [](const String& a, const String& b) { return natural_less(a.c_str(), b.c_str()); });
  ipaths_.clear();
  for (size_t i = 0; i < names.size(); ++i) {
    if (names[i] == name) img_start_ = i;
    ipaths_.push_back(dir + names[i]);
  }
  return true;
}

bool Viewer::load_text(const String& ext, String& err) {
  rd::Buf raw;
  raw.limit = MAX_FILE;
  doc_.limit = MAX_FILE;
  FileSource* file = nullptr;
  if (ext == "epub") {
    if (src_.remote) {
      io_.ui->message("fetching ...\r\n");
      if (!fetch_remote("cat -- " + shq(src_.path), raw, true, err)) return false;
      zsrc_ = new rd::MemSource(raw.p, raw.n);
    } else {
      file = new FileSource();
      zsrc_ = file;
      file->f = SD.open(src_.path);
      if (!file->f || file->f.isDirectory()) { err = "cannot open " + src_.path; return false; }
      file->n = file->f.size();
    }
    io_.ui->message("unpacking ...\r\n");
    std::string title, e;
    bool ok = zip_.open(zsrc_) && rd::epub_to_doc(zip_, doc_, title, e, &toc_);
    zip_.close();
    if (file) file->f.close();
    delete zsrc_;
    zsrc_ = nullptr;
    if (!ok) { err = e.length() ? String(e.c_str()) : String("not an EPUB (zip) file"); return false; }
    if (title.length()) title_ = title.c_str();
    return true;
  }
  if (src_.remote) {
    io_.ui->message("fetching ...\r\n");
    if (!fetch_remote("cat -- " + shq(src_.path), raw, true, err)) return false;
  } else {
    File f = SD.open(src_.path);
    if (!f || f.isDirectory()) { err = "cannot open " + src_.path; return false; }
    size_t n = f.size();
    if (n > MAX_FILE) { err = "file too large (max 6 MB)"; return false; }
    if (!raw.reserve(n)) { err = "out of memory"; return false; }
    raw.n = f.read((uint8_t*)raw.p, n);
    f.close();
  }
  bool ok;
  if (ext == "md" || ext == "markdown") ok = rd::md_to_doc(raw.p, raw.n, doc_);
  else if (ext == "html" || ext == "htm" || ext == "xhtml") {
    ok = raw.put('\0');  // the HTML scanner wants a terminated string
    raw.n -= ok ? 1 : 0;
    ok = ok && rd::html_to_doc(raw.p, raw.n, doc_);
  }
  else ok = rd::txt_to_doc(raw.p, raw.n, doc_);
  if (!ok) { err = "book too large or out of memory"; return false; }
  if (!doc_.n) { err = "empty file"; return false; }
  return true;
}

bool Viewer::load_cbz(String& err) {
  if (src_.remote) {
    // Page by page with unzip on the host: comics are often far larger than PSRAM.
    rd::Buf list;
    list.limit = 1 << 20;
    if (fetch_remote("unzip -Z1 -- " + shq(src_.path), list, false, err)) {
      for (size_t i = 0; i < list.n;) {
        const char* nl = (const char*)memchr(list.p + i, '\n', list.n - i);
        size_t e = nl ? nl - list.p : list.n;
        String n;
        n.concat(list.p + i, e - i);
        if (is_image_name(n.c_str())) rpages_.push_back(n);
        i = e + 1;
      }
      std::sort(rpages_.begin(), rpages_.end(), [](const String& a, const String& b) { return natural_less(a.c_str(), b.c_str()); });
      if (rpages_.empty()) { err = "no JPEG/PNG/WebP pages in the archive"; return false; }
      return true;
    }
    // No unzip there: the whole archive, if it fits.
    io_.ui->message("(no unzip on the host: fetching the whole file)\r\n");
    archive_.limit = MAX_FILE;
    if (!fetch_remote("cat -- " + shq(src_.path), archive_, true, err)) return false;
    zsrc_ = new rd::MemSource(archive_.p, (uint32_t)archive_.n);
  } else {
    auto* file = new FileSource();
    zsrc_ = file;
    zsrc_file_ = true;
    file->f = SD.open(src_.path);
    if (!file->f || file->f.isDirectory()) { err = "cannot open " + src_.path; return false; }
    file->n = file->f.size();
  }
  if (!zip_.open(zsrc_)) { err = "not a zip archive"; return false; }
  for (int i = 0; i < zip_.count(); ++i)
    if (is_image_name(zip_.name(zip_.entry(i)))) zpages_.push_back(i);
  std::sort(zpages_.begin(), zpages_.end(),
            [this](int a, int b) { return natural_less(zip_.name(zip_.entry(a)), zip_.name(zip_.entry(b))); });
  if (zpages_.empty()) { err = "no JPEG/PNG/WebP pages in the archive"; return false; }
  return true;
}

bool Viewer::load_pdf(String& err) {
  rd::Buf info;
  info.limit = 64 << 10;
  if (!fetch_remote("pdfinfo -- " + shq(src_.path), info, false, err)) {
    if (err.indexOf("not found") >= 0) err = "pdfinfo/pdftoppm missing on the host (install poppler-utils)";
    return false;
  }
  info.put('\0');
  const char* p = strstr(info.p, "Pages:");
  if (p) pdf_pages_ = atoi(p + 6);
  if ((p = strstr(info.p, "Page size:"))) {
    float w = 0, h = 0;
    if (sscanf(p + 10, " %f x %f", &w, &h) == 2 && w > 0 && h > 0) { pdf_w_ = (int)w; pdf_h_ = (int)h; }
  }
  if ((p = strstr(info.p, "Title:"))) {
    p += 6;
    while (*p == ' ') ++p;
    const char* e = strchr(p, '\n');
    if (e && e > p) { title_ = ""; title_.concat(p, e - p); }
  }
  if (pdf_pages_ <= 0) { err = "could not read the page count"; return false; }
  return true;
}

// ---------------------------------------------------------------------------
// Pages

int Viewer::pages() const {
  switch (kind_) {
    case K_TEXT: return layout_.pages();
    case K_CBZ: return zpages_.empty() ? (int)rpages_.size() : (int)zpages_.size();
    case K_IMG: return (int)ipaths_.size();
    default: return pdf_pages_;
  }
}

// Text settings -> layout. Only forgets the page table: the page at cur_ is drawn at once and the
// table is rebuilt in the background (idle()).
void Viewer::relayout() {
  rd::Layout::Params p;
  p.size = cfg_.size;
  p.line_pct = cfg_.line;
  p.margin = cfg_.margin;
  layout_.set_geometry(io_.view->width(), io_.view->height(), p);
  page_ = -1;
  footer_final_ = false;
}

void Viewer::load_settings() {
  int n;
  const int* sz = rd::Layout::sizes(n);
  int px = store::reader_opt("rdpx", -1);
  if (px < 0) {  // the old six sizes (20..40 by 4) were kept as an index
    static const int old_sizes[] = {20, 24, 28, 32, 36, 40};
    px = old_sizes[std::max(0, std::min(store::reader_size(1), 5))];
  }
  cfg_.size = sz[0];
  for (int i = 0; i < n; ++i)
    if (sz[i] <= px) cfg_.size = sz[i];
  cfg_.line = std::max(0, store::reader_opt("rdlh", 0));
  cfg_.margin = std::max(0, store::reader_opt("rdmg", 0));
  cfg_.clean = std::max(0, store::reader_opt("rdclean", 10));
  cfg_.tap = std::max(0, std::min(store::reader_opt("rdtap", 0), 2));
}

void Viewer::save_settings() {
  store::set_reader_opt("rdpx", cfg_.size);
  store::set_reader_opt("rdlh", cfg_.line);
  store::set_reader_opt("rdmg", cfg_.margin);
  store::set_reader_opt("rdclean", cfg_.clean);
  store::set_reader_opt("rdtap", cfg_.tap);
}

String Viewer::page_cmd(int page) const {
  if (kind_ == K_IMG) return "cat -- " + shq(ipaths_[page]);
  if (kind_ == K_PDF) {
    // Rendered to fit the screen exactly, so the device only centres it.
    const int W = io_.view->width(), H = io_.view->height();
    bool wide = (long)pdf_w_ * H > (long)pdf_h_ * W;
    String fit = wide ? "-scale-to-x " + String(W) + " -scale-to-y -1" : "-scale-to-x -1 -scale-to-y " + String(H);
    return "pdftoppm -f " + String(page + 1) + " -l " + String(page + 1) + " " + fit + " -gray -png " + shq(src_.path);
  }
  // unzip takes entry names as patterns: escape the wildcard characters.
  String n;
  for (size_t i = 0; i < rpages_[page].length(); ++i) {
    char c = rpages_[page][i];
    if (c == '[' || c == ']' || c == '*' || c == '?' || c == '\\') n += '\\';
    n += c;
  }
  return "unzip -p -- " + shq(src_.path) + " " + shq(n);
}

void Viewer::start_prefetch(int page) {
  pre_running_ = false;
  pre_ok_ = false;
  pre_page_ = -1;
  if (page < 0 || page >= pages() || !ssh_.connected()) return;
  pre_.n = 0;
  pre_.overflow = false;
  pre_.limit = MAX_IMAGE;
  if (!ssh_.exec_start(page_cmd(page).c_str())) return;
  pre_page_ = page;
  pre_running_ = true;
}

// The encoded image of a CBZ / PDF page into `out` (from the prefetch when it has it).
bool Viewer::image_for(int page, rd::Buf& out) {
  if (kind_ == K_IMG && !src_.remote) {  // a picture on the SD card
    File f = SD.open(ipaths_[page], FILE_READ);
    if (!f) { err_ = "cannot open " + ipaths_[page]; return false; }
    size_t len = f.size();
    if (len > MAX_IMAGE) { f.close(); err_ = "picture too large"; return false; }
    out.clear();
    out.limit = MAX_IMAGE;
    std::unique_ptr<char[]> tmp(new (std::nothrow) char[4096]);
    bool ok = tmp != nullptr;
    for (size_t got = 0; ok && got < len;) {
      int n = f.read((uint8_t*)tmp.get(), std::min<size_t>(4096, len - got));
      if (n <= 0 || !out.put(tmp.get(), n)) ok = false;
      got += std::max(n, 0);
    }
    f.close();
    if (!ok) err_ = "read error";
    return ok;
  }
  if (!fetches_pages()) {
    uint32_t len = 0;
    char* d = zip_.extract(zpages_[page], &len, MAX_IMAGE);
    if (!d) return false;
    out.clear();
    out.p = d;
    out.n = len;
    out.cap = len;
    return true;
  }
  if (pre_page_ == page && (pre_running_ || pre_ok_)) {
    while (pre_running_) {  // finish the prefetch
      int r = ssh_.exec_poll(sink_buf, &pre_);
      if (r != 0) { pre_running_ = false; pre_ok_ = r > 0 && ssh_.exec_status() == 0; }
      else vTaskDelay(1);
    }
    if (pre_ok_) {
      std::swap(out.p, pre_.p);
      std::swap(out.n, pre_.n);
      std::swap(out.cap, pre_.cap);
      pre_page_ = -1;
      pre_ok_ = false;
      return true;
    }
  }
  ssh_.exec_cancel();
  pre_running_ = false;
  pre_page_ = -1;
  String err;
  out.limit = MAX_IMAGE;
  if (fetch_remote(page_cmd(page), out, false, err)) return true;
  err_ = err;
  return false;
}


void Viewer::draw_image(const uint8_t* data, size_t len) {
  String err;
  if (!picture_render(io_.view, data, len, err)) notice(err.c_str(), false);
}


// ---------------------------------------------------------------------------
// Recent books and bookmarks

static String id_hash(const String& id) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < id.length(); ++i) h = (h ^ (uint8_t)id[i]) * 16777619u;
  char k[12];
  snprintf(k, sizeof(k), "%08x", (unsigned)h);
  return String(k);
}

// Cuts a string to at most `max` bytes at a UTF-8 character boundary.
static String cut_utf8(const String& s, size_t max) {
  if (s.length() <= max) return s;
  size_t n = max;
  while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80) --n;
  return s.substring(0, n);
}

std::vector<RecentBook> viewer_recent() {
  std::vector<RecentBook> out;
  String all = store::reader_recent();
  int start = 0;
  while (start < (int)all.length()) {
    int nl = all.indexOf('\n', start);
    if (nl < 0) nl = all.length();
    String line = all.substring(start, nl);
    start = nl + 1;
    int t1 = line.indexOf('\t'), t2 = t1 >= 0 ? line.indexOf('\t', t1 + 1) : -1;
    if (t2 < 0) continue;
    RecentBook b;
    b.id = line.substring(0, t1);
    b.permille = std::max(0, std::min((int)line.substring(t1 + 1, t2).toInt(), 1000));
    b.title = line.substring(t2 + 1);
    b.arg = b.id.startsWith("sd:") ? b.id.substring(3) : b.id;
    out.push_back(b);
  }
  return out;
}

static void save_recent(const std::vector<RecentBook>& list) {
  String all;
  for (size_t i = 0; i < list.size() && i < (size_t)MAX_RECENT; ++i)
    all += list[i].id + "\t" + String(list[i].permille) + "\t" + list[i].title + "\n";
  store::set_reader_recent(all);
}

void viewer_forget(const String& id) {
  std::vector<RecentBook> list = viewer_recent();
  for (size_t i = 0; i < list.size(); ++i)
    if (list[i].id == id) { list.erase(list.begin() + i); break; }
  save_recent(list);
}

void Viewer::remember() {
  std::vector<RecentBook> list = viewer_recent();
  for (size_t i = 0; i < list.size(); ++i)
    if (list[i].id == src_.id()) { list.erase(list.begin() + i); break; }
  RecentBook b;
  b.id = src_.id();
  b.permille = permille();
  b.title = title_;
  b.title.replace('\t', ' ');
  b.title.replace('\n', ' ');
  b.title = cut_utf8(b.title, 80);
  list.insert(list.begin(), b);
  save_recent(list);
}

// Bookmarks live on the internal flash (LittleFS, also used for the power-off cover): one small
// file of u32 positions per book, so they do not fill up the 20 KB NVS partition.
static bool marks_fs() {
  static int state = -1;  // tried once per boot: a failing mount (and format) is slow
  if (state < 0) state = LittleFS.begin(true) ? 1 : 0;
  return state == 1;
}
static const char* const kNoMarks = "bookmarks unavailable: internal flash storage not mounted";

static String marks_path(const String& id) { return "/rdbm/" + id_hash(id); }

void Viewer::load_marks() {
  marks_.clear();
  String path = marks_path(src_.id());
  if (!marks_fs() || !LittleFS.exists(path)) return;
  File f = LittleFS.open(path, "r");
  if (!f) return;
  uint32_t v;
  while (marks_.size() < (size_t)MAX_MARKS && f.read((uint8_t*)&v, 4) == 4) marks_.push_back(v);
  f.close();
  std::sort(marks_.begin(), marks_.end());
}

void Viewer::save_marks() {
  if (!marks_fs()) return;
  String path = marks_path(src_.id());
  if (marks_.empty()) {
    if (LittleFS.exists(path)) LittleFS.remove(path);
    return;
  }
  if (!LittleFS.exists("/rdbm")) LittleFS.mkdir("/rdbm");
  File f = LittleFS.open(path, "w");
  if (!f) return;
  f.write((const uint8_t*)marks_.data(), marks_.size() * sizeof(uint32_t));
  f.close();
}

bool Viewer::marked(int* which) const {
  for (size_t i = 0; i < marks_.size(); ++i) {
    bool on = kind_ == K_TEXT ? marks_[i] >= cur_ && marks_[i] < std::max(next_, cur_ + 1) : (int)marks_[i] == page_;
    if (on) {
      if (which) *which = (int)i;
      return true;
    }
  }
  return false;
}

void Viewer::toggle_mark() {
  if (web_) { flash("no bookmarks on web pages"); return; }
  if (!marks_fs()) { flash(kNoMarks); return; }
  if (marked()) {
    uint32_t lo = kind_ == K_TEXT ? cur_ : (uint32_t)page_;
    uint32_t hi = kind_ == K_TEXT ? std::max(next_, cur_ + 1) : (uint32_t)page_ + 1;
    marks_.erase(std::remove_if(marks_.begin(), marks_.end(), [&](uint32_t m) { return m >= lo && m < hi; }), marks_.end());
  } else {
    if (marks_.size() >= (size_t)MAX_MARKS) { flash("too many bookmarks"); return; }
    marks_.push_back(kind_ == K_TEXT ? cur_ : (uint32_t)page_);
    std::sort(marks_.begin(), marks_.end());
  }
  save_marks();
  show(false);  // the corner mark appears / goes
}

// ---------------------------------------------------------------------------
// Position and progress

int Viewer::text_page() const {
  if (page_ >= 0) return page_;
  if (layout_.pages() && cur_ < layout_.frontier()) return layout_.page_of(cur_);
  return -1;
}

int Viewer::permille() const {
  if (kind_ != K_TEXT) {
    int n = pages();
    return n > 1 ? page_ * 1000 / (n - 1) : 1000;
  }
  uint32_t len = layout_.length();
  if (!len || next_ >= len) return 1000;
  return (int)((uint64_t)cur_ * 1000 / len);
}

static String pct_text(int permille) { return String(permille / 10) + "%"; }

String Viewer::where(bool with_pages) const {
  char b[48];
  if (kind_ != K_TEXT) {
    snprintf(b, sizeof(b), "%d / %d  %d%%", page_ + 1, pages(), permille() / 10);
    return b;
  }
  int pg = text_page();
  if (pg < 0 || !with_pages) return pct_text(permille());
  if (layout_.done()) {
    snprintf(b, sizeof(b), "%d / %d  %d%%", pg + 1, layout_.pages(), permille() / 10);
  } else {  // the total is still being counted: estimate it from the share laid out so far
    uint32_t est = (uint32_t)((uint64_t)layout_.pages() * layout_.length() / std::max<uint32_t>(1, layout_.frontier()));
    snprintf(b, sizeof(b), "%d / ~%u  %d%%", pg + 1, (unsigned)est, permille() / 10);
  }
  return b;
}

String Viewer::page_label(uint32_t off) const {
  if (kind_ != K_TEXT) return "p. " + String(off + 1);
  off = layout_.norm(off);
  int pm = layout_.length() ? (int)((uint64_t)off * 1000 / layout_.length()) : 0;
  if (layout_.pages() && off < layout_.frontier()) return "p. " + String(layout_.page_of(off) + 1) + "  " + pct_text(pm);
  return pct_text(pm);
}

// The first words at a text position (for the bookmark list).
String Viewer::snippet(uint32_t off) const {
  String out;
  const char* p = doc_.p + std::min<size_t>(off, doc_.n);
  const char* e = doc_.p + doc_.n;
  bool space = false;
  for (int chars = 0; p < e && chars < 48;) {
    const char* q = p;
    uint32_t cp = rd::utf8_next(p, e);
    if (cp == (uint8_t)rd::M_HEAD && p < e) { ++p; continue; }  // marker + level digit
    if (cp < 0x20 || cp == ' ' || cp == 0x3000) { space = out.length() > 0; continue; }
    if (space) { out += ' '; space = false; }
    out.concat(q, p - q);
    ++chars;
  }
  return out;
}

// ---------------------------------------------------------------------------
// Drawing

// Fits a single line into `maxw` pixels, with an ellipsis when cut.
static String fit(const String& s, int maxw, int size, bool bold = false) {
  if (rd::Layout::text_width(s.c_str(), size, bold) <= maxw) return s;
  static const char* ell = "\xE2\x80\xA6";
  int ew = rd::Layout::text_width(ell, size, bold);
  String t = s;
  while (t.length() && rd::Layout::text_width(t.c_str(), size, bold) + ew > maxw) {
    int cut = t.length() - 1;
    while (cut > 0 && ((uint8_t)t[cut] & 0xC0) == 0x80) --cut;  // whole UTF-8 characters
    t.remove(cut);
  }
  return t + ell;
}

static void button(View* v, int x, int y, int w, int h, const char* label, int size = 22) {
  auto& c = v->canvas();
  rd::Surface s = surface(v);
  const uint32_t black = c.color888(0, 0, 0);
  c.fillRect(x, y, w, h, c.color888(255, 255, 255));
  c.drawRect(x, y, w, h, black);
  c.drawRect(x + 1, y + 1, w - 2, h - 2, black);
  String t = fit(label, w - 8, size);
  int tw = rd::Layout::text_width(t.c_str(), size);
  rd::Layout::draw_text(s, x + (w - tw) / 2, y + (h - size) / 2, t.c_str(), size);
}

// Bookmark: a folded corner at the top right.
static void dog_ear(View* v) {
  auto& c = v->canvas();
  const int W = v->width(), k = 34;
  c.fillTriangle(W - k, 0, W - 1, 0, W - 1, k, c.color888(0, 0, 0));
}

// Footer: chapter (or book title) on the left; page, percentage, clock and battery on the right.
void Viewer::draw_footer() {
  rd::Surface s = surface(io_.view);
  auto& c = io_.view->canvas();
  const int W = s.w, y = s.h - FOOTER + 8;
  c.fillRect(0, s.h - FOOTER, W, FOOTER, c.color888(255, 255, 255));
  String right = where(true);
  time_t now = time(nullptr);
  if (now > 1700000000) {  // the clock has been set (NTP / RTC)
    struct tm tm;
    localtime_r(&now, &tm);
    char hm[8];
    snprintf(hm, sizeof(hm), "  %02d:%02d", tm.tm_hour, tm.tm_min);
    right += hm;
  }
  int bat = M5.Power.getBatteryLevel();
  const int bw = bat >= 0 && bat <= 100 ? 26 : 0;  // battery icon
  int rw = rd::Layout::text_width(right.c_str(), 16);
  int rx = W - 20 - bw - (bw ? 8 : 0) - rw;
  rd::Layout::draw_text(s, rx, y, right.c_str(), 16, false, 96);
  if (bw) {
    int bx = W - 20 - bw, by = y + 3;
    const uint32_t ink = c.color888(80, 80, 80);
    c.drawRect(bx, by, bw - 3, 12, ink);
    c.fillRect(bx + bw - 3, by + 3, 3, 6, ink);
    c.fillRect(bx + 2, by + 2, (bw - 7) * bat / 100, 8, ink);
  }
  int ch = chapter_at(cur_);
  String left = ch >= 0 ? String(toc_.title(ch)) : title_;
  rd::Layout::draw_text(s, 20, y, fit(left, rx - 40, 16).c_str(), 16, false, 96);
}

// A one-line message in a box at the bottom of the screen.
// A message box at the bottom; `wide`: full width (a progress line that changes length).
static void draw_notice(View* v, const char* text, bool wide) {
  rd::Surface s = surface(v);
  String t = fit(text, s.w - 60, 24);
  int tw = rd::Layout::text_width(t.c_str(), 24);
  int bw = wide ? s.w - 20 : std::min(s.w - 20, tw + 40), bh = 48;
  int x = (s.w - bw) / 2, y = s.h - bh - 50;
  auto& c = v->canvas();
  c.fillRect(x, y, bw, bh, c.color888(255, 255, 255));
  c.drawRect(x, y, bw, bh, c.color888(0, 0, 0));
  c.drawRect(x + 1, y + 1, bw - 2, bh - 2, c.color888(0, 0, 0));
  rd::Layout::draw_text(s, x + 20, y + 12, t.c_str(), 24);
  v->mark_dirty(x, y, bw, bh, true);
}

void viewer_notice(View* view, const char* text) {
  init_fonts();
  draw_notice(view, text, true);
  view->flush();
}

void Viewer::notice(const char* text, bool flush_now) {
  draw_notice(io_.view, text, false);
  if (flush_now) {
    io_.view->flush();
    shown_ms_ = millis();
  }
}

void Viewer::flash(const char* text) {
  notice(text);
  if (kind_ != K_TEXT) return;  // pictures stay as they are (redrawing one is slow)
  delay(1200);
  show(false);
}

void Viewer::render_text() {
  View* v = io_.view;
  auto& c = v->canvas();
  c.fillScreen(c.color888(255, 255, 255));
  rd::Surface s = surface(v);
  next_ = layout_.render_at(cur_, &s);
  footer_final_ = layout_.done();
  draw_footer();
  if (marked()) dog_ear(v);
}

void Viewer::show(bool clean) {
  View* v = io_.view;
  const int W = v->width(), H = v->height();
  if (kind_ == K_TEXT) {
    render_text();
    if (clean || (cfg_.clean > 0 && ++since_clean_ >= cfg_.clean)) {
      since_clean_ = 0;
      v->clean_refresh();
    } else {
      // 1-bit at once, then View's idle pass redraws the anti-aliased text in 16 grays.
      v->mark_dirty(0, 0, W, H);
      v->flush();
    }
    shown_ms_ = millis();
    return;
  }
  if (kind_ == K_IMG) title_ = base_name(ipaths_[page_]);
  if (img_page_ != page_) {
    notice(("page " + String(page_ + 1) + " ...").c_str());
    if (!image_for(page_, img_)) {
      auto& c = v->canvas();
      c.fillScreen(c.color888(255, 255, 255));
      notice(("page " + String(page_ + 1) + ": " + (err_.length() ? err_ : String("cannot read"))).c_str(), false);
      v->clean_refresh();
      img_page_ = -1;
      shown_ms_ = millis();
      return;
    }
    img_page_ = page_;
  }
  draw_image((const uint8_t*)img_.p, img_.n);
  if (marked()) dog_ear(v);
  v->clean_refresh();  // images want the 16-gray quality waveform
  shown_ms_ = millis();
  if (fetches_pages() && pre_page_ != page_ + 1) start_prefetch(page_ + 1);
}

// ---------------------------------------------------------------------------
// Moving around

void Viewer::go(int page) {
  int n = pages();
  page = std::max(0, std::min(page, n - 1));
  if (page == page_) return;
  page_ = page;
  show(false);
  if (++turns_ - saved_turns_ >= 10) save_pos();
}

void Viewer::go_text(uint32_t off, bool clean) {
  off = layout_.norm(off);
  if (off >= layout_.length()) return;
  cur_ = off;
  page_ = layout_.exact(cur_);
  show(clean);
  if (++turns_ - saved_turns_ >= 10) save_pos();
}

void Viewer::turn(int dir) {
  if (kind_ != K_TEXT) {
    go(page_ + dir);
    return;
  }
  if (dir > 0) {
    if (next_ >= layout_.length()) return;  // last page
    go_text(next_);
  } else if (cur_ > 0) {
    go_text(layout_.prev_start(cur_));
  }
}

// To the next chapter, or back to the start of this one (then the one before). Comics and PDFs
// move ten pages.
void Viewer::chapter(int dir) {
  if (kind_ != K_TEXT) {
    go(page_ + 10 * dir);
    return;
  }
  if (!toc_.size()) { flash("no chapters found"); return; }
  int i = toc_.find(cur_);
  uint32_t target = 0;
  if (dir > 0) {
    int j = i + 1;
    while (j < toc_.size() && layout_.norm(toc_.pos(j)) <= cur_) ++j;
    if (j >= toc_.size()) return;
    target = toc_.pos(j);
  } else if (i >= 0 && layout_.norm(toc_.pos(i)) < cur_) {
    target = toc_.pos(i);
  } else {
    target = i > 0 ? toc_.pos(i - 1) : 0;
  }
  go_text(target);
}

// The paragraph start at or before an offset (jumps to a percentage land on whole paragraphs).
static uint32_t para_start(const rd::Buf& doc, uint32_t off) {
  off = std::min<uint32_t>(off, doc.n ? (uint32_t)doc.n - 1 : 0);
  uint32_t lim = off > 16384 ? off - 16384 : 0;
  while (off > lim && doc.p[off - 1] != '\n') --off;
  return off;
}

void Viewer::change_size(int dir) {
  if (kind_ != K_TEXT) return;
  int n;
  const int* sz = rd::Layout::sizes(n);
  int i = 0;
  while (i + 1 < n && sz[i] < cfg_.size) ++i;
  i = std::max(0, std::min(i + dir, n - 1));
  if (sz[i] == cfg_.size) return;
  cfg_.size = sz[i];
  save_settings();
  relayout();
  show(false);
}

void Viewer::save_pos() {
  saved_turns_ = turns_;
  if (web_) return;  // web pages: the session keeps the position
  uint32_t pos = kind_ == K_TEXT ? cur_ : (uint32_t)page_;
  store::set_book_pos(src_.id(), pos);
  if (kind_ != K_IMG) remember();
}

// Background work while waiting for input: the page table, the next comic / PDF page, and the
// 16-gray redraw. `reading`: the page is on screen (no menu over the footer).
void Viewer::idle(bool reading) {
  if (kind_ == K_TEXT && !shelf_ && !layout_.done()) {
    uint32_t t0 = millis();
    while (millis() - t0 < 20 && !layout_.extend(2)) {
    }
    if (page_ < 0 && cur_ < layout_.frontier()) page_ = layout_.exact(cur_);
  }
  if (reading && kind_ == K_TEXT && layout_.done() && !footer_final_) {
    // The page count is final now: redraw the footer only.
    footer_final_ = true;
    draw_footer();
    io_.view->mark_dirty(0, io_.view->height() - FOOTER, io_.view->width(), FOOTER);
  }
  if (pre_running_) {  // keep the next page coming while the reader reads
    int r = ssh_.exec_poll(sink_buf, &pre_);
    if (r != 0) { pre_running_ = false; pre_ok_ = r > 0 && ssh_.exec_status() == 0; }
  }
  io_.view->tick();
  // Power saving as in the console: slower turns at 80 MHz while nothing happens; standby after
  // the idle time on a local book or the books screen (a book on a host would lose its SSH
  // connection, a web page its network).
  const bool input = input_seen_ || M5.Touch.getCount() > 0;
  input_seen_ = false;
  const bool busy = pre_running_ || (kind_ == K_TEXT && !shelf_ && !layout_.done());
  TickType_t extra = power_poll(input, busy, !web_ && !src_.remote);
  if (extra > 1) vTaskDelay(extra);
}

// ---------------------------------------------------------------------------
// Input

int Viewer::read_key() {
  // Bytes left over from the last read come first (a key repeat delivers several at once).
  if (in_pos_ >= in_n_) {
    in_pos_ = 0;
    in_n_ = io_.read(in_, sizeof(in_));
    if (in_n_ < 0) in_n_ = 0;
    if (in_n_ > 0) {  // full speed before the key turns a page
      input_seen_ = true;
      power_poll(true, true, false);
    }
  }
  while (in_pos_ < in_n_) {
    char c = in_[in_pos_++];
    if (esc_ == 1) {
      if (c == '[' || c == 'O') { esc_ = 2; esc_param_ = 0; continue; }
      esc_ = 0;  // ESC + key: treat as the key
    } else if (esc_ == 2) {
      if (c >= '0' && c <= '9') { esc_param_ = esc_param_ * 10 + (c - '0'); continue; }
      if (c == ';') continue;
      esc_ = 0;
      switch (c) {
        case 'A': return K_UP;
        case 'B': return K_DOWN;
        case 'C': return K_RIGHT;
        case 'D': return K_LEFT;
        case 'H': return K_HOME;
        case 'F': return K_END;
        case '~':
          if (esc_param_ == 5) return K_PGUP;
          if (esc_param_ == 6) return K_PGDN;
          if (esc_param_ == 1 || esc_param_ == 7) return K_HOME;
          if (esc_param_ == 4 || esc_param_ == 8) return K_END;
          break;
      }
      continue;
    }
    if (c == 0x1B) { esc_ = 1; esc_ms_ = millis(); continue; }
    return (uint8_t)c;
  }
  if (esc_ == 1 && millis() - esc_ms_ > 80) {  // a lone Esc
    esc_ = 0;
    return K_ESC;
  }
  return 0;
}

// Reading screen keys. Digits start "go to": a page number and Enter, or a percentage and '%'.
Viewer::Act Viewer::key_act(int k) {
  if (goto_.length() || (k >= '0' && k <= '9')) {
    const char* hint = web_ ? "_   (Enter: follow link, %: percent)" : "_   (Enter: page, %: percent)";
    const char* what = web_ ? "link " : "go to ";
    if (k >= '0' && k <= '9') {
      if (goto_.length() < 6) goto_ += (char)k;
      notice((what + goto_ + hint).c_str());
      return NONE;
    }
    if (k == '\r' || k == '\n') return GOTO;
    if (k == '%') { goto_ += '%'; return GOTO; }
    if (k == 0x7F || k == 0x08) {
      goto_.remove(goto_.length() - 1);
      if (goto_.length()) notice((what + goto_ + hint).c_str());
      else show(false);
      return NONE;
    }
    goto_ = "";  // anything else cancels
    show(false);
    if (k == K_ESC) return NONE;
  }
  if (web_) {
    switch (k) {
      case 0x7F: case 0x08: case 'h': return BACK;
      case 'l': return FORWARD;
      case 'u': return URL;
      case '/': return SEARCH;
      case 'r': return RELOAD;
      case 'R': return REFRESH;
      case 'L': case 'o': return LINKS;
      case 'f':
        if (kind_ == K_TEXT && web_->links.size()) notice("link _   (type its number, then Enter)");
        return NONE;
    }
  }
  switch (k) {
    case K_RIGHT: case K_DOWN: case K_PGDN: case ' ': case 'n': case 'j': case 'l': case '\r': case '\n': return NEXT;
    case K_LEFT: case K_UP: case K_PGUP: case 'p': case 'k': case 'h': case 0x7F: case 0x08: return PREV;
    case 'q': case 'Q': case 0x03: case K_ESC: return QUIT;
    case 'm': case '\t': return MENU;
    case '+': case '=': return BIGGER;
    case '-': case '_': return SMALLER;
    case 'g': case K_HOME: return FIRST;
    case 'G': case K_END: return LAST;
    case 'r': return REFRESH;
    case 't': case 'c': return TOC;
    case 'b': return MARK;
    case 'B': return MARKS;
    case ']': case '.': case '>': return NEXT_CH;
    case '[': case ',': case '<': return PREV_CH;
    case 's': return SETTINGS;
    case 'o': return BOOKS;
  }
  return NONE;
}

// One gesture from the touch panel (canvas coordinates of where the finger went down). The zone
// is decided by the touch-down point, so a finger that drifts does not change its meaning.
Viewer::Touch Viewer::poll_touch() {
  Touch t;
  int n = M5.Touch.getCount();
  if (!touch_armed_) {  // a finger left on the screen from before (or a long press) must lift first
    if (n == 0) touch_armed_ = true;
    return t;
  }
  for (int i = 0; i < n; ++i) {
    const auto& d = M5.Touch.getDetail(i);
    int x0, y0, x1, y1;
    io_.view->panel_to_canvas(d.base_x, d.base_y, x0, y0);
    io_.view->panel_to_canvas(d.x, d.y, x1, y1);
    t.x = x0;
    t.y = y0;
    t.dx = x1 - x0;
    t.dy = y1 - y0;
    int ax = abs(t.dx), ay = abs(t.dy);
    if (d.isPressed()) {
      if (ax < 30 && ay < 30 && millis() - d.base_msec >= (uint32_t)HOLD_MS) {
        touch_armed_ = false;  // the release that follows is not a tap
        t.type = Touch::HOLD;
        return t;
      }
      continue;
    }
    if (!d.wasReleased()) continue;
    // Released right after a redraw: it landed while the panel was busy (a double tap would
    // otherwise turn two pages).
    if (millis() - shown_ms_ < (uint32_t)QUIET_MS) return Touch();
    if ((ax >= 60 && ax * 2 >= ay * 3) || (ay >= 60 && ay * 2 >= ax * 3)) t.type = Touch::SWIPE;
    else if (ax <= 40 && ay <= 40) t.type = Touch::TAP;
    else return Touch();  // some other drag
    return t;
  }
  return Touch();
}

// Reading screen touches: the middle box or the top edge opens the menu; the left third goes back
// and everything else forward (or every tap forward / the right third back, see Settings). Swipe
// left or up = forward, right or down = back, down from the top edge = menu; hold = bookmark.
Viewer::Act Viewer::touch_act(const Touch& t) {
  const int W = io_.view->width(), H = io_.view->height();
  switch (t.type) {
    case Touch::HOLD: return MARK;
    case Touch::SWIPE:
      if (abs(t.dx) >= abs(t.dy)) return t.dx < 0 ? NEXT : PREV;
      if (t.dy > 0 && t.y < H * 15 / 100) return MENU;
      return t.dy < 0 ? NEXT : PREV;
    case Touch::TAP: {
      if (web_ && kind_ == K_TEXT) {
        int li = link_at(t.x, t.y);
        if (li >= 0) { web_link_ = li; return FOLLOW; }
      }
      bool middle = t.x > W / 3 && t.x < W * 2 / 3 && t.y > H / 3 && t.y < H * 2 / 3;
      if (middle || t.y < H / 12) return MENU;
      if (cfg_.tap == 1) return NEXT;
      if (cfg_.tap == 2) return t.x > W * 2 / 3 ? PREV : NEXT;
      return t.x < W / 3 ? PREV : NEXT;
    }
    default: return NONE;
  }
}

// ---------------------------------------------------------------------------
// Menu: a panel at the bottom with the position, a progress bar to tap (with chapter ticks) and
// buttons. Text pages are previewed live above it when the position or text size changes.

Viewer::Act Viewer::menu() {
  View* v = io_.view;
  auto& c = v->canvas();
  rd::Surface s = surface(v);
  const int W = v->width(), H = v->height();
  const bool text = kind_ == K_TEXT;
  const int ph = 300, py = H - ph;
  const uint32_t white = c.color888(255, 255, 255), black = c.color888(0, 0, 0);
  struct Btn { const char* label; Act act; int x, y, w, h; };
  static constexpr int MAX_BTNS = 12;
  Btn btns[MAX_BTNS];
  int nb = 0;
  const int bar_y = py + 104, bar_h = 40, r1 = py + 166, r2 = py + 232, bh = 56;
  auto add_row = [&](const char* const* labels, const Act* acts, int n, int y) {
    int bw = (W - 20) / n;
    for (int i = 0; i < n && nb < MAX_BTNS; ++i) btns[nb++] = {labels[i], acts[i], 10 + i * bw + 4, y, bw - 8, bh};
  };
  auto layout_buttons = [&]() {
    nb = 0;
    const char* mark = marked() ? "Unmark" : "Mark";
    if (web_) {
      if (text) {
        const char* l1[] = {"Contents", "Links", "URL", "Search", "Reload"};
        const Act a1[] = {TOC, LINKS, URL, SEARCH, RELOAD};
        add_row(l1, a1, 5, r1);
        const char* l2[] = {"Quit", "Back", "Fwd", "A-", "A+", "Aa"};
        const Act a2[] = {QUIT, BACK, FORWARD, SMALLER, BIGGER, SETTINGS};
        add_row(l2, a2, 6, r2);
      } else {
        const char* l1[] = {"URL", "Search", "Reload"};
        const Act a1[] = {URL, SEARCH, RELOAD};
        add_row(l1, a1, 3, r1);
        const char* l2[] = {"Quit", "Back", "Fwd", "Rotate", "Close"};
        const Act a2[] = {QUIT, BACK, FORWARD, ROTATE, NONE};
        add_row(l2, a2, 5, r2);
      }
    } else if (text) {
      const char* l1[] = {"|<", "Contents", mark, "Marks", ">|"};
      const Act a1[] = {PREV_CH, TOC, MARK, MARKS, NEXT_CH};
      add_row(l1, a1, 5, r1);
      const char* l2[] = {"Quit", "Books", "A-", "A+", "Aa", "Close"};
      const Act a2[] = {QUIT, BOOKS, SMALLER, BIGGER, SETTINGS, NONE};
      add_row(l2, a2, 6, r2);
    } else {
      const char* l1[] = {"-10", mark, "Marks", "+10"};
      const Act a1[] = {PREV_CH, MARK, MARKS, NEXT_CH};
      add_row(l1, a1, 4, r1);
      const char* l2[] = {"Quit", "Books", "Rotate", "Refresh", "Close"};
      const Act a2[] = {QUIT, BOOKS, ROTATE, REFRESH, NONE};
      add_row(l2, a2, 5, r2);
    }
  };
  auto draw = [&](bool page) {
    if (page && text) render_text();
    layout_buttons();
    c.fillRect(0, py, W, ph, white);
    c.fillRect(0, py, W, 3, black);
    rd::Layout::draw_text(s, 20, py + 14, fit(title_, W - 40, 24, true).c_str(), 24, true);
    int ch = chapter_at(cur_);
    if (ch >= 0) rd::Layout::draw_text(s, 20, py + 46, fit(toc_.title(ch), W - 40, 20).c_str(), 20, false, 64);
    rd::Layout::draw_text(s, 20, py + 72, where(true).c_str(), 20, false, 64);
    // Progress bar: tap to jump. Chapter starts are ticks under it.
    const int bw = W - 44;
    c.drawRect(20, bar_y, W - 40, bar_h, black);
    int fill = bw * permille() / 1000;
    c.fillRect(22, bar_y + 2, fill, bar_h - 4, c.color888(96, 96, 96));  // dark enough for the 1-bit pass
    if (text && toc_.size() && toc_.size() <= 300 && layout_.length())
      for (int i = 0; i < toc_.size(); ++i)
        c.fillRect(22 + (int)((uint64_t)bw * toc_.pos(i) / layout_.length()), bar_y + bar_h + 2, 2, 8, black);
    c.fillRect(22 + fill - 2, bar_y - 4, 4, bar_h + 8, black);
    for (int i = 0; i < nb; ++i) button(v, btns[i].x, btns[i].y, btns[i].w, btns[i].h, btns[i].label);
    if (page && text) v->mark_dirty(0, 0, W, H);
    else v->mark_dirty(0, py, W, ph);
    v->flush();
    shown_ms_ = millis();
  };
  auto close = [&]() {
    show(false);
    return NONE;
  };
  draw(false);
  for (;;) {
    int k = read_key();
    if (k == K_ESC || k == 'm' || k == '\t') return close();
    Act a = k ? key_act(k) : NONE;
    if (!k) {
      Touch t = poll_touch();
      if (t.type == Touch::TAP) {
        if (t.y < py) return close();
        if (t.y >= bar_y - 12 && t.y < bar_y + bar_h + 14) {
          int pm = std::max(0, std::min(1000, (t.x - 22) * 1000 / std::max(1, W - 44)));
          if (text) {
            cur_ = layout_.norm(para_start(doc_, (uint32_t)((uint64_t)layout_.length() * pm / 1000)));
            if (cur_ >= layout_.length()) cur_ = layout_.prev_start(layout_.length());
            page_ = layout_.exact(cur_);
          } else {
            page_ = pm * std::max(0, pages() - 1) / 1000;
          }
          draw(true);
          continue;
        }
        for (int b = 0; b < nb; ++b)
          if (t.x >= btns[b].x && t.x < btns[b].x + btns[b].w && t.y >= btns[b].y && t.y < btns[b].y + btns[b].h) {
            if (btns[b].act == NONE) return close();
            a = btns[b].act;  // text size: stays in the menu, with the page previewed above
            if (a != BIGGER && a != SMALLER) return a;
          }
      } else if (t.type == Touch::SWIPE && t.dy > 0 && abs(t.dy) > abs(t.dx)) {
        return close();
      }
    }
    switch (a) {
      case NONE: case MENU: break;
      case NEXT: case PREV: case FIRST: case LAST:
        if (text) {
          if (a == NEXT && next_ < layout_.length()) cur_ = next_;
          else if (a == PREV) cur_ = layout_.prev_start(cur_);
          else if (a == FIRST) cur_ = layout_.norm(0);
          else if (a == LAST) cur_ = layout_.prev_start(layout_.length());
          page_ = layout_.exact(cur_);
        } else {
          int target = a == NEXT ? page_ + 1 : a == PREV ? page_ - 1 : a == FIRST ? 0 : pages() - 1;
          page_ = std::max(0, std::min(target, pages() - 1));
        }
        draw(true);
        break;
      case BIGGER: case SMALLER: {
        int before = cfg_.size;
        if (!text) break;
        int n;
        const int* sz = rd::Layout::sizes(n);
        int i = 0;
        while (i + 1 < n && sz[i] < cfg_.size) ++i;
        cfg_.size = sz[std::max(0, std::min(i + (a == BIGGER ? 1 : -1), n - 1))];
        if (cfg_.size == before) break;
        save_settings();
        relayout();
        draw(true);
        break;
      }
      default:
        return a;
    }
    idle(false);
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

// Text settings in a panel at the bottom; every change re-lays out and redraws the page above it
// at once (the reading position is a byte offset, so it stays put).
bool Viewer::rotate(int dir) {
  View* v = io_.view;
  const int before = v->orientation();
  if (io_.set_rotation) io_.set_rotation((before + dir + 4) % 4);
  if (v->orientation() == before) return false;  // the BBQ20KBD keeps it in landscape
  if (shelf_) return true;
  if (kind_ == K_TEXT) {
    relayout();
  } else if (kind_ == K_PDF) {  // its pages are rendered to fit the screen: again
    ssh_.exec_cancel();
    pre_running_ = pre_ok_ = false;
    pre_page_ = -1;
    img_page_ = -1;
  }
  return true;
}

// The text settings panel (also on the books screen, without a page to preview). Rotation turns
// the screen by 90 degrees and keeps it there (as the keyboard's rotation lock does).
void Viewer::settings() {
  const bool text = kind_ == K_TEXT && !shelf_;
  if (!text && !shelf_) return;
  View* v = io_.view;
  auto& c = v->canvas();
  rd::Surface s = surface(v);
  const int NR = 6, top = 16, done_h = 56, bw = 64, done_w = 200;
  int W, H, rh, ph, py, bhh, vw, x_minus, x_plus, done_y, done_x;
  auto geom = [&]() {  // again after a rotation
    s = surface(v);
    W = v->width();
    H = v->height();
    rh = H > W ? 64 : 56;
    ph = top + NR * rh + done_h + 24;
    py = H - ph;
    bhh = rh - 12;
    vw = std::min(200, W / 3);
    x_minus = W - 16 - bw - vw - bw;
    x_plus = W - 16 - bw;
    done_y = py + top + NR * rh + 12;
    done_x = (W - done_w) / 2;
  };
  geom();
  static const char* const labels[NR] = {"Text size", "Line spacing", "Margins", "Full refresh", "Tap zones", "Rotation"};
  static const int cleans[] = {0, 1, 3, 5, 10, 15, 20, 30};
  const int ncleans = sizeof(cleans) / sizeof(cleans[0]);
  const uint32_t white = c.color888(255, 255, 255), black = c.color888(0, 0, 0);
  int sel = 0;
  auto value = [&](int r) -> String {
    switch (r) {
      case 0: return String(cfg_.size) + " px";
      case 1: { int l = layout_.line_pct(); return String(l / 100) + "." + String(l % 100 / 10) + (l % 10 ? String(l % 10) : String()) + " x"; }
      case 2: return String(layout_.margin()) + " px";
      case 3: return cfg_.clean ? "every " + String(cfg_.clean) : String("never");
      case 4: {
        static const char* const taps[] = {"left = back", "all forward", "right = back"};
        return taps[cfg_.tap];
      }
      default: {
        static const char* const deg[] = {"0\u00b0", "90\u00b0", "180\u00b0", "270\u00b0"};
        return deg[v->orientation() & 3];
      }
    }
  };
  // The next offered value beyond `cur` in direction `dir` (current values need not be steps).
  auto beyond = [](const int* st, int n, int cur, int dir) {
    if (dir > 0) {
      for (int i = 0; i < n; ++i)
        if (st[i] > cur) return st[i];
      return st[n - 1];
    }
    for (int i = n - 1; i >= 0; --i)
      if (st[i] < cur) return st[i];
    return st[0];
  };
  auto step = [&](int r, int dir) {
    int n;
    const int* st;
    switch (r) {
      case 0: st = rd::Layout::sizes(n); cfg_.size = beyond(st, n, cfg_.size, dir); break;
      case 1: st = rd::Layout::line_steps(n); cfg_.line = beyond(st, n, layout_.line_pct(), dir); break;
      case 2: st = rd::Layout::margin_steps(n); cfg_.margin = beyond(st, n, layout_.margin(), dir); break;
      case 3: {
        int i = 0;
        while (i + 1 < ncleans && cleans[i] < cfg_.clean) ++i;
        cfg_.clean = cleans[std::max(0, std::min(i + dir, ncleans - 1))];
        break;
      }
      default: cfg_.tap = (cfg_.tap + 3 + dir) % 3; break;
    }
    if (r <= 2) relayout();
    save_settings();
  };
  auto draw = [&](bool page, bool clean = false) {
    if (page && text) render_text();
    else if (page) c.fillScreen(white);  // the books screen: drawn again when the panel closes
    c.fillRect(0, py, W, ph, white);
    c.fillRect(0, py, W, 3, black);
    for (int r = 0; r < NR; ++r) {
      int y = py + top + r * rh;
      if (r == sel) c.fillRect(6, y + rh / 2 - 8, 6, 16, black);
      rd::Layout::draw_text(s, 20, y + (rh - 24) / 2, fit(labels[r], x_minus - 30, 24).c_str(), 24, r == sel);
      button(v, x_minus, y + 6, bw, bhh, "-", 28);
      button(v, x_plus, y + 6, bw, bhh, "+", 28);
      String val = value(r);
      int tw = rd::Layout::text_width(val.c_str(), 22);
      rd::Layout::draw_text(s, x_minus + bw + (vw - tw) / 2, y + (rh - 22) / 2, val.c_str(), 22);
    }
    button(v, done_x, done_y, done_w, done_h, "Done", 24);
    if (clean) {
      v->clean_refresh();
    } else {
      if (page) v->mark_dirty(0, 0, W, H);
      else v->mark_dirty(0, py, W, ph);
      v->flush();
    }
    shown_ms_ = millis();
  };
  draw(false);
  for (;;) {
    int k = read_key();
    int r = -1, dir = 0;
    bool done = false;
    switch (k) {
      case 0: break;
      case K_UP: case 'k': sel = (sel + NR - 1) % NR; draw(false); break;
      case K_DOWN: case 'j': sel = (sel + 1) % NR; draw(false); break;
      case K_LEFT: case '-': case 'h': r = sel; dir = -1; break;
      case K_RIGHT: case '+': case '=': case 'l': r = sel; dir = 1; break;
      case '\r': case '\n': case K_ESC: case 'q': case 's': case 'm': done = true; break;
    }
    if (!k) {
      Touch t = poll_touch();
      if (t.type == Touch::TAP) {
        if (t.y < py || (t.y >= done_y && t.x >= done_x && t.x < done_x + done_w)) {
          done = true;
        } else if (t.y >= py + top && t.y < py + top + NR * rh) {
          r = (t.y - py - top) / rh;
          if (t.x >= x_minus - 10 && t.x < x_minus + bw + 10) dir = -1;
          else if (t.x >= x_plus - 10) dir = 1;
          else { sel = r; r = -1; draw(false); }
        }
      } else if (t.type == Touch::SWIPE && t.dy > 0 && abs(t.dy) > abs(t.dx)) {
        done = true;
      }
    }
    if (done) break;
    if (r >= 0 && dir) {
      sel = r;
      if (r == NR - 1) {
        if (rotate(dir)) {
          geom();
          draw(true, true);
        }
      } else {
        step(r, dir);
        draw(r <= 2);  // text settings: preview the page
      }
    }
    idle(false);
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  if (text) show(true);
}

// A full-screen list (contents, bookmarks, recent books): tap an entry, swipe or use the buttons
// to page, arrows + Enter on a keyboard. Returns the index, -1 when closed, or -2 - index when an
// entry was held down (delete, if `deletable`). The books screen also has Aa: text settings and
// rotation.
int Viewer::pick(const char* title, int n, int sel, const std::function<void(int, Row&)>& row, bool deletable) {
  if (n <= 0) return -1;
  View* v = io_.view;
  auto& c = v->canvas();
  rd::Surface s = surface(v);
  Row r0;
  row(0, r0);
  const int head = 64, foot = 80, rh = r0.top.length() ? 78 : 60;
  const int nbtn = shelf_ ? 4 : 3;  // < (Aa) Close >
  int W, H, per, npages, bw, by;
  sel = std::max(0, std::min(sel, n - 1));
  int page = 0;
  auto geom = [&]() {  // again after a rotation
    s = surface(v);
    W = v->width();
    H = v->height();
    per = std::max(1, (H - head - foot) / rh);
    npages = (n + per - 1) / per;
    bw = (W - 20) / nbtn;
    by = H - foot + 12;
    page = sel / per;
  };
  geom();
  const uint32_t black = c.color888(0, 0, 0);
  auto draw = [&](bool clean = false) {
    c.fillScreen(c.color888(255, 255, 255));
    char pg[24];
    snprintf(pg, sizeof(pg), "%d / %d", page + 1, npages);
    int pw = rd::Layout::text_width(pg, 20);
    rd::Layout::draw_text(s, 20, 18, fit(title, W - 60 - pw, 24, true).c_str(), 24, true);
    rd::Layout::draw_text(s, W - 20 - pw, 22, pg, 20, false, 96);
    c.fillRect(0, head - 4, W, 2, black);
    for (int i = page * per; i < std::min(n, page * per + per); ++i) {
      int y = head + (i - page * per) * rh;
      Row r;
      row(i, r);
      int rw = r.right.length() ? rd::Layout::text_width(r.right.c_str(), 18) : 0;
      int x = 24 + r.indent;
      if (r.current) c.fillRect(6, y + rh / 2 - 7, 8, 14, black);
      if (i == sel) {
        c.drawRect(2, y + 2, W - 4, rh - 4, black);
        c.drawRect(3, y + 3, W - 6, rh - 6, black);
      }
      if (r.top.length()) {
        rd::Layout::draw_text(s, x, y + 8, fit(r.top, W - x - 40 - rw, 16).c_str(), 16, false, 96);
        rd::Layout::draw_text(s, x, y + 34, fit(r.main, W - x - 24, 22).c_str(), 22, r.current);
        if (rw) rd::Layout::draw_text(s, W - 24 - rw, y + 8, r.right.c_str(), 18, false, 96);
      } else {
        rd::Layout::draw_text(s, x, y + (rh - 22) / 2, fit(r.main, W - x - 40 - rw, 22).c_str(), 22, r.current);
        if (rw) rd::Layout::draw_text(s, W - 24 - rw, y + (rh - 18) / 2, r.right.c_str(), 18, false, 96);
      }
      c.fillRect(16, y + rh - 1, W - 32, 1, c.color888(160, 160, 160));
    }
    button(v, 14, by, bw - 8, 56, "<", 26);
    if (shelf_) button(v, 14 + bw, by, bw - 8, 56, "Aa", 22);
    button(v, 14 + (nbtn - 2) * bw, by, bw - 8, 56, "Close", 22);
    button(v, 14 + (nbtn - 1) * bw, by, bw - 8, 56, ">", 26);
    if (clean) {
      v->clean_refresh();
    } else {
      v->mark_dirty(0, 0, W, H);
      v->flush();
    }
    shown_ms_ = millis();
  };
  auto tools = [&]() {  // Aa on the books screen
    const int o = v->orientation();
    settings();
    geom();
    draw(v->orientation() != o);
  };
  draw();
  for (;;) {
    int k = read_key();
    int nsel = sel, npage = page;
    switch (k) {
      case 0: break;
      case K_UP: case 'k': nsel = sel - 1; break;
      case K_DOWN: case 'j': nsel = sel + 1; break;
      case K_LEFT: case K_PGUP: case 'p': case 'h': npage = page - 1; break;
      case K_RIGHT: case K_PGDN: case ' ': case 'n': case 'l': npage = page + 1; break;
      case K_HOME: case 'g': nsel = 0; break;
      case K_END: case 'G': nsel = n - 1; break;
      case '\r': case '\n': return sel;
      case 'd': case 'x': if (deletable) return -2 - sel; break;
      case 's': if (shelf_) tools(); break;
      case K_ESC: case 'q': case 0x03: case 0x08: case 0x7F: return -1;
    }
    if (!k) {
      Touch t = poll_touch();
      int idx = t.y >= head && t.y < head + per * rh ? page * per + (t.y - head) / rh : -1;
      if (idx >= n) idx = -1;
      if (t.type == Touch::TAP) {
        if (t.y >= by - 6) {
          int b = std::min(nbtn - 1, std::max(0, (t.x - 10) / bw));
          if (b == 0) npage = page - 1;
          else if (b == nbtn - 1) npage = page + 1;
          else if (b == nbtn - 2) return -1;
          else tools();
        } else if (idx >= 0) {
          return idx;
        }
      } else if (t.type == Touch::SWIPE) {
        if (abs(t.dx) >= abs(t.dy)) npage = page + (t.dx < 0 ? 1 : -1);
        else npage = page + (t.dy < 0 ? 1 : -1);
      } else if (t.type == Touch::HOLD && deletable && idx >= 0) {
        return -2 - idx;
      }
    }
    npage = std::max(0, std::min(npage, npages - 1));
    nsel = std::max(0, std::min(nsel, n - 1));
    if (npage != page) {
      page = npage;
      sel = page * per;
      draw();
    } else if (nsel != sel) {
      sel = nsel;
      page = sel / per;
      draw();
    }
    idle(false);
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

void Viewer::toc_menu() {
  if (kind_ != K_TEXT || !toc_.size()) { flash("no chapters found"); return; }
  int cur = toc_.find(cur_);
  int top = 9;
  for (int i = 0; i < toc_.size(); ++i) top = std::min(top, toc_.level(i));
  int r = pick("Contents", toc_.size(), std::max(0, cur), [&](int i, Row& row) {
    row.main = toc_.title(i);
    row.indent = std::min(4, toc_.level(i) - top) * 24;
    row.right = page_label(toc_.pos(i));
    row.current = i == cur;
  }, false);
  if (r >= 0) go_text(toc_.pos(r), true);
  else show(true);
}

void Viewer::marks_menu() {
  if (web_) { flash("no bookmarks on web pages"); return; }
  if (marks_.empty()) { flash(marks_fs() ? "no bookmarks yet: hold a page or press b" : kNoMarks); return; }
  int sel = 0;
  for (size_t i = 0; i < marks_.size(); ++i)
    if (kind_ == K_TEXT ? marks_[i] <= cur_ : (int)marks_[i] <= page_) sel = (int)i;
  for (;;) {
    int r = pick("Bookmarks (hold one to delete)", (int)marks_.size(), sel, [&](int i, Row& row) {
      uint32_t m = marks_[i];
      if (kind_ == K_TEXT) {
        int ch = chapter_at(m);
        row.top = ch >= 0 ? String(toc_.title(ch)) : title_;
        row.main = snippet(m);
        row.current = m >= cur_ && m < std::max(next_, cur_ + 1);
      } else {
        row.main = title_;
        row.current = (int)m == page_;
      }
      row.right = page_label(m);
    }, true);
    if (r <= -2) {
      marks_.erase(marks_.begin() + (-2 - r));
      save_marks();
      if (marks_.empty()) break;
      sel = std::min(-2 - r, (int)marks_.size() - 1);
      continue;
    }
    if (r >= 0) {
      if (kind_ == K_TEXT) go_text(marks_[r], true);
      else if ((int)marks_[r] != page_) go(marks_[r]);
      else show(false);
      return;
    }
    break;
  }
  if (kind_ == K_TEXT || img_page_ == page_) show(true);
  else show(false);
}

bool Viewer::books_menu() {
  std::vector<RecentBook> list = viewer_recent();
  for (size_t i = 0; i < list.size(); ++i)
    if (list[i].id == src_.id()) { list.erase(list.begin() + i); break; }
  if (list.empty()) { flash("no other books read yet"); return false; }
  int r = pick("Recent books", (int)list.size(), 0, [&](int i, Row& row) {
    row.top = list[i].arg;
    row.main = list[i].title.length() ? list[i].title : list[i].arg;
    row.right = pct_text(list[i].permille);
  }, false);
  if (r < 0) { show(true); return false; }
  next_book_ = list[r].arg;
  return true;
}

String Viewer::library(String dir, String& err) {
  shelf_ = true;
  init_fonts();  // normally done by load(); the list is drawn with the reader's fonts
  load_settings();  // for Aa
  relayout();
  err = "";
  std::vector<RecentBook> recent = viewer_recent();
  const String dir0 = dir;
  int sel = 0;
  for (bool top = true, again = false;; top = again, again = false) {
    std::vector<ViewEntry> files;
    bool listed = viewer_list_sd(dir, files, err);
    if (!listed) {
      files.clear();
      if (recent.empty() || !top) return "";
      err = "";  // the card is missing: the recent books may be on a host
    }
    if (dir.length() > 1 && dir.endsWith("/")) dir.remove(dir.length() - 1);
    const String prefix = dir == "/" ? String("/") : dir + "/";
    if (dir.length() > 1 && listed) files.insert(files.begin(), ViewEntry{"../", 0});
    const size_t nr = top ? recent.size() : 0;
    const int n = (int)(nr + files.size());
    if (!n) {
      err = "no books yet: put txt / md / epub / cbz / pdf files in /books on the SD card";
      return "";
    }
    String title = !top ? "Books  " + prefix : nr ? String("Books (hold a recent one to remove it)") : String("Books");
    int r = pick(title.c_str(), n, sel, [&](int i, Row& row) {
      if (i < (int)nr) {
        row.top = "Recently read";
        row.main = recent[i].title.length() ? recent[i].title : recent[i].arg;
        row.right = pct_text(recent[i].permille);
        return;
      }
      const ViewEntry& e = files[i - nr];
      row.top = i == (int)nr ? prefix : String();
      row.main = e.name;
      if (e.size >= (1u << 20)) row.right = String(e.size / 1048576.0, 1) + " MB";
      else if (e.size) row.right = String((unsigned)((e.size + 1023) >> 10)) + " KB";
    }, top && nr);
    sel = 0;
    if (r <= -2) {  // held: a recent book leaves the list (its reading position stays); files stay
      int i = -2 - r;
      if (i < (int)nr) {
        viewer_forget(recent[i].id);
        recent.erase(recent.begin() + i);
      }
      sel = std::min(i, n - 2);
      again = true;  // the same (top) list again
      dir = dir0;
      continue;
    }
    if (r < 0) return "";
    if (r < (int)nr) return recent[r].arg;
    const String& name = files[r - nr].name;
    if (!name.endsWith("/")) return prefix + name;
    if (name == "../") {
      int slash = dir.lastIndexOf('/');
      dir = slash > 0 ? dir.substring(0, slash) : String("/");
    } else {
      dir = prefix + name;
    }
  }
}

// ---------------------------------------------------------------------------
// Web pages

bool Viewer::load_web(rd::WebPage* page, uint32_t pos, bool can_back, bool can_forward) {
  web_ = page;
  can_back_ = can_back;
  can_forward_ = can_forward;
  web_act_ = WebAct::NONE;
  web_link_ = -1;
  src_ = ViewSource();
  src_.path = page->url.c_str();
  title_ = page->title.length() ? page->title.c_str() : page->url.c_str();
  init_fonts();
  load_settings();
  if (page->picture.n) {
    kind_ = K_IMG;
    ipaths_.clear();
    ipaths_.push_back(page->url.c_str());
    img_.swap(page->picture);
    img_page_ = page_ = 0;
    return true;
  }
  kind_ = K_TEXT;
  doc_.swap(page->doc);
  toc_.swap(page->toc);
  layout_.set_doc(doc_.p, (uint32_t)doc_.n);
  relayout();
  cur_ = layout_.norm(std::min<uint32_t>(pos, (uint32_t)doc_.n));
  if (cur_ >= layout_.length()) cur_ = 0;
  page_ = -1;
  return true;
}

void Viewer::unload_web() {
  if (!web_) return;
  if (kind_ == K_IMG) {
    web_->picture.swap(img_);
    img_page_ = -1;
  } else {
    web_->doc.swap(doc_);
    web_->toc.swap(toc_);
    layout_.set_doc(nullptr, 0);
  }
  web_ = nullptr;
}

bool Viewer::web_exit(WebAct a) {
  if (!web_) return true;
  if (a == WebAct::BACK && !can_back_) { flash("no earlier page"); return true; }
  if (a == WebAct::FORWARD && !can_forward_) { flash("no later page"); return true; }
  if (a == WebAct::OPEN && (web_link_ < 0 || web_link_ >= web_->links.size())) { flash("no such link"); return true; }
  web_act_ = a;
  return false;
}

// Taps near a "[n]" marker follow it (probes around the finger: the markers are small).
int Viewer::link_at(int x, int y) {
  if (!web_ || kind_ != K_TEXT || !web_->links.size()) return -1;
  // Small on purpose: link-dense pages (Wikipedia) would otherwise turn every tap into a link.
  static const int dxs[] = {0, -10, 10};
  static const int dys[] = {0, -6, 6};
  for (int dy : dys)
    for (int dx : dxs) {
      uint32_t off = layout_.hit(cur_, x + dx, y + dy);
      int li = off == UINT32_MAX ? -1 : web_->links.find(off);
      if (li >= 0) return li;
    }
  return -1;
}

// Plain text of a document range (a link label), at most `max` characters.
static String doc_text(const rd::Buf& doc, uint32_t a, uint32_t b, int max) {
  String out;
  const char* p = doc.p + std::min<size_t>(a, doc.n);
  const char* e = doc.p + std::min<size_t>(b, doc.n);
  bool space = false;
  for (int chars = 0; p < e && chars < max;) {
    const char* q = p;
    uint32_t cp = rd::utf8_next(p, e);
    if (cp == (uint8_t)rd::M_HEAD && p < e) { ++p; continue; }
    if (cp < 0x20 || cp == ' ' || cp == 0x3000) { space = out.length() > 0; continue; }
    if (space) { out += ' '; space = false; }
    out.concat(q, p - q);
    ++chars;
  }
  return out;
}

bool Viewer::links_menu() {
  if (!web_ || !web_->links.size()) { flash("no links on this page"); return false; }
  const rd::Links& links = web_->links;
  const int n = links.size();
  int sel = 0;  // the first link on this page
  while (sel + 1 < n && links.at(sel).mark < cur_) ++sel;
  int r = pick("Links", n, sel, [&](int i, Row& row) {
    const rd::Links::L& l = links.at(i);
    String url = links.href(i);
    int s = url.indexOf("://");
    row.top = s >= 0 ? url.substring(s + 3) : url;
    row.main = doc_text(doc_, l.text, l.mark, 80);
    if (!row.main.length()) row.main = row.top;
    row.right = "[" + String(i + 1) + "]";
    row.current = l.mark >= cur_ && l.mark < next_;
  }, false);
  if (r < 0) { show(true); return false; }
  web_link_ = r;
  return true;
}

// ---------------------------------------------------------------------------
// Main loop

bool Viewer::act(Act a, bool from_key) {
  switch (a) {
    case NEXT: case PREV:
      turn(a == NEXT ? 1 : -1);
      if (from_key) in_pos_ = in_n_;  // a held key's backlog would turn several pages
      break;
    case FIRST:
      if (kind_ == K_TEXT) go_text(0);
      else go(0);
      break;
    case LAST:
      if (kind_ == K_TEXT) go_text(layout_.prev_start(layout_.length()));
      else go(pages() - 1);
      break;
    case REFRESH: show(true); break;
    case QUIT:
      web_act_ = WebAct::QUIT;
      return false;
    case MENU: {
      Act b = menu();
      if (b == QUIT) {
        web_act_ = WebAct::QUIT;
        return false;
      }
      if (b != NONE) return act(b, false);
      break;
    }
    case BIGGER: case SMALLER: change_size(a == BIGGER ? 1 : -1); break;
    case TOC: toc_menu(); break;
    case MARK: toggle_mark(); break;
    case MARKS: marks_menu(); break;
    case NEXT_CH: case PREV_CH: chapter(a == NEXT_CH ? 1 : -1); break;
    case SETTINGS: settings(); break;
    case ROTATE:
      if (rotate(1)) show(true);
      else flash("the screen cannot turn now (keyboard attached?)");
      break;
    case BOOKS:
      if (books_menu()) return false;
      break;
    case LINKS:
      if (links_menu()) return web_exit(WebAct::OPEN);
      break;
    case FOLLOW: return web_exit(WebAct::OPEN);
    case BACK: return web_exit(WebAct::BACK);
    case FORWARD: return web_exit(WebAct::FORWARD);
    case RELOAD: return web_exit(WebAct::RELOAD);
    case URL: return web_exit(WebAct::URL);
    case SEARCH: return web_exit(WebAct::SEARCH);
    case GOTO: {
      bool pct = goto_.endsWith("%");
      int n = goto_.toInt();
      goto_ = "";
      if (web_ && !pct) {
        web_link_ = n - 1;
        return web_exit(WebAct::OPEN);
      }
      if (pct) {
        n = std::max(0, std::min(n, 100));
        if (kind_ != K_TEXT) { go(n * std::max(0, pages() - 1) / 100); break; }
        uint32_t off = layout_.norm(para_start(doc_, (uint32_t)((uint64_t)layout_.length() * n / 100)));
        go_text(off < layout_.length() ? off : layout_.prev_start(layout_.length()));
      } else if (kind_ != K_TEXT) {
        go(n - 1);
      } else if (n >= 1 && n <= layout_.pages()) {
        go_text(layout_.page_start(n - 1));
      } else if (!layout_.done()) {
        flash(("still counting pages (" + String(layout_.pages()) + " so far)").c_str());
      } else {
        go_text(layout_.page_start(std::max(0, layout_.pages() - 1)));
      }
      break;
    }
    case NONE: break;
  }
  return true;
}

void Viewer::run() {
  touch_armed_ = M5.Touch.getCount() == 0;
  show(true);
  for (;;) {
    int k = read_key();
    Act a = k ? key_act(k) : touch_act(poll_touch());
    if (a != NONE && !act(a, k != 0)) {
      save_pos();
      return;
    }
    idle(true);
    vTaskDelay(pdMS_TO_TICKS(pre_running_ || (kind_ == K_TEXT && !layout_.done()) ? 1 : 10));
  }
}

}  // namespace term

#endif  // PT_VIEW
