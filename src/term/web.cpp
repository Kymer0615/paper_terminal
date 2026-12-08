// "web": a small text-mode browser on top of the e-book viewer.
//
// Pages are fetched with HTTPClient (TLS without certificate checks: there is no CA bundle on the
// device), converted to the viewer's flat text by rd_web (links become "text[n]") and shown in the
// viewer, which ends with a request (follow link n, back, forward, reload, new address, search,
// quit) that the loop below carries out. Back/forward history lives in RAM (the last three pages
// stay converted in PSRAM); the last address is kept in NVS for a plain "web".
#include "features.h"
#if PT_WEB

#include <HTTPClient.h>
#include <M5Unified.h>
#include <SD.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include <algorithm>
#include <functional>
#include <memory>
#include <new>

#include "console.h"
#include "rd_web.h"
#include "reader.h"
#include "store.h"

namespace term {

namespace {

constexpr size_t MAX_PAGE = 2u << 20;  // bytes fetched into PSRAM per page
constexpr int MAX_HISTORY = 40;
// No personal data: a generic name that sites treat as a simple browser.
const char* const kUserAgent = "Mozilla/5.0 (compatible; PaperTerminal/1.0; e-ink)";

struct HistEntry {
  String url;
  uint32_t pos = 0;
  rd::WebPage* page = nullptr;  // converted page, kept for the current entry and its neighbours
};
std::vector<HistEntry> g_hist;
int g_at = -1;

struct FetchUi {
  std::function<void(const String&)> progress;  // a status line
  std::function<bool()> aborted;                // Ctrl-C / q / Esc / a tap
};

struct Fetched {
  int code = 0;
  String url, type, disposition, err;
  int total = -1;
  bool download = false;  // not a page: the body was not read
  bool aborted = false, truncated = false;
  rd::Buf body;
};

String lower(String s) {
  s.toLowerCase();
  return s;
}

String human(uint32_t n) {
  if (n >= (1u << 20)) return String(n / 1048576.0, 1) + " MB";
  return String((n + 1023) >> 10) + " KB";
}

bool displayable(const String& type) {
  String t = lower(type);
  return !t.length() || t.startsWith("text/") || t.indexOf("html") >= 0 || t.indexOf("xml") >= 0 ||
         t.indexOf("json") >= 0 || t.startsWith("image/jpeg") || t.startsWith("image/jpg") || t.startsWith("image/png") ||
         t.startsWith("image/webp");
}

// GET with redirects followed by hand (the final URL is the base for relative links). The body
// goes to `file` when given, else into f.body (at most MAX_PAGE bytes, NUL-terminated).
bool http_get(const String& url0, Fetched& f, const FetchUi& ui, fs::File* file) {
  String url = url0;
  for (int hop = 0; hop < 8; ++hop) {
    if (!url.startsWith("http://") && !url.startsWith("https://")) {
      f.err = "only http:// and https:// addresses can be opened";
      return false;
    }
    String host = rd::url_host(url.c_str()).c_str();
    ui.progress("connecting to " + host + " ...");
    // On the heap: the TLS client and HTTPClient are large for the UI task's stack.
    std::unique_ptr<WiFiClientSecure> tls(new (std::nothrow) WiFiClientSecure);
    std::unique_ptr<WiFiClient> plain(new (std::nothrow) WiFiClient);
    std::unique_ptr<HTTPClient> http(new (std::nothrow) HTTPClient);
    if (!tls || !plain || !http) { f.err = "out of memory"; return false; }
    tls->setInsecure();
    http->setReuse(false);
    http->useHTTP10(true);  // no chunked transfer encoding to undo
    http->setTimeout(15000);
    http->setConnectTimeout(10000);
    http->setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
    http->setUserAgent(kUserAgent);
    const char* keys[] = {"Location", "Content-Type", "Content-Disposition"};
    http->collectHeaders(keys, 3);
    String req = rd::url_for_request(url.c_str()).c_str();
    bool https = url.startsWith("https://");
    if (!(https ? http->begin(*tls, req) : http->begin(*plain, req))) { f.err = "bad address: " + url; return false; }
    http->addHeader("Accept-Encoding", "identity");
    http->addHeader("Accept", "text/html,application/xhtml+xml,text/plain;q=0.9,image/jpeg,image/png,image/webp,*/*;q=0.5");
    int code = http->GET();
    if (code < 0) {
      f.err = code == HTTPC_ERROR_CONNECTION_REFUSED
                  ? "cannot connect to " + host + " (unknown host, no route, or refused)"
                  : String(HTTPClient::errorToString(code)) + " (" + host + ")";
      return false;
    }
    if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
      String loc = http->header("Location");
      http->end();
      if (!loc.length()) { f.err = "redirect without a target"; return false; }
      url = rd::url_resolve(url.c_str(), loc.c_str()).c_str();
      continue;
    }
    f.code = code;
    f.url = url;
    f.type = http->header("Content-Type");
    f.disposition = http->header("Content-Disposition");
    f.total = http->getSize();
    if (!file && !displayable(f.type)) {
      f.download = true;
      http->end();
      return true;
    }
    WiFiClient* s = http->getStreamPtr();
    uint8_t* chunk = file ? (uint8_t*)rd::big_alloc(4096) : nullptr;
    if (file && !chunk) { f.err = "out of memory"; http->end(); return false; }
    f.body.clear();
    f.body.limit = MAX_PAGE + 1;
    size_t got = 0;
    uint32_t idle = millis(), shown = millis();
    bool ok = true;
    for (;;) {
      if (f.total >= 0 && got >= (size_t)f.total) break;
      size_t avail = s->available();
      if (!avail) {
        if (!s->connected()) break;
        if (millis() - idle > 20000) { f.err = "the server stopped sending"; break; }
        if (ui.aborted()) { f.aborted = true; ok = false; break; }
        vTaskDelay(pdMS_TO_TICKS(5));
        continue;
      }
      idle = millis();
      size_t want = std::min<size_t>(avail, 4096);
      int n;
      if (file) {
        n = s->readBytes(chunk, want);
        if (n > 0 && file->write(chunk, n) != (size_t)n) { f.err = "write error on the card (full?)"; ok = false; break; }
      } else {
        if (got + want > MAX_PAGE) want = MAX_PAGE - got;
        if (!want || !f.body.reserve(f.body.n + want + 1)) { f.truncated = true; break; }
        n = s->readBytes(f.body.p + f.body.n, want);
        if (n > 0) f.body.n += n;
      }
      if (n <= 0) break;
      got += n;
      if (millis() - shown > 600) {
        shown = millis();
        String msg = host + "  " + human(got);
        if (f.total > 0) msg += " / " + human(f.total);
        ui.progress(msg + "   (q: stop)");
        if (ui.aborted()) { f.aborted = true; ok = false; break; }
      }
    }
    http->end();
    rd::big_free(chunk);
    if (!file && f.body.put('\0')) --f.body.n;
    return ok;
  }
  f.err = "too many redirects";
  return false;
}

// A file name for a download: Content-Disposition, else the last path segment.
String download_name(const Fetched& f) {
  String name;
  int k = f.disposition.indexOf("filename=");
  if (k >= 0) {
    name = f.disposition.substring(k + 9);
    int semi = name.indexOf(';');
    if (semi >= 0) name = name.substring(0, semi);
    name.replace("\"", "");
    name.trim();
  }
  if (!name.length()) {
    String path = f.url;
    int q = path.indexOf('?');
    if (q >= 0) path = path.substring(0, q);
    name = path.substring(path.lastIndexOf('/') + 1);
  }
  String clean;
  for (size_t i = 0; i < name.length(); ++i) {
    char c = name[i];
    clean += (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|' || (uint8_t)c < 0x20) ? '_' : c;
  }
  return clean.length() ? clean : String("download");
}

bool savable(const Fetched& f) {
  String t = lower(f.type), u = lower(f.url);
  int q = u.indexOf('?');
  if (q >= 0) u = u.substring(0, q);
  return t.indexOf("epub") >= 0 || t.indexOf("pdf") >= 0 || t.indexOf("zip") >= 0 || t.indexOf("comicbook") >= 0 ||
         u.endsWith(".epub") || u.endsWith(".pdf") || u.endsWith(".cbz") || u.endsWith(".txt") || u.endsWith(".zip");
}

void drop_page(HistEntry& h) {
  delete h.page;
  h.page = nullptr;
}

}  // namespace

void Console::cmd_web(const std::vector<String>& a) {
  String typed;
  for (size_t i = 1; i < a.size(); ++i) typed += (i > 1 ? " " : "") + a[i];
  bool full = false;  // the screen shows the viewer (else the terminal)
  auto enter_full = [&]() {
    if (full) return;
    full = true;
    if (disp_ && disp_->fullscreen) disp_->fullscreen(true);
  };
  auto leave_full = [&]() {
    if (!full) return;
    full = false;
    if (disp_ && disp_->fullscreen) disp_->fullscreen(false);
    if (disp_ && disp_->redraw) disp_->redraw();
    else { view_->fill(255); vt_->redraw_all(); vt_->render(); }
    view_->clean_refresh();
  };
  auto say = [&](const String& msg) {  // a message that the next redraw would wipe at once
    if (full) { viewer_notice(view_, msg.c_str()); delay(1500); }
    else { vt_->printf("%s\r\n", msg.c_str()); pump(); }
  };
  FetchUi ui;
  ui.progress = [&](const String& msg) {
    if (full) viewer_notice(view_, msg.c_str());
    else { vt_->printf("\r%s\x1b[K", msg.c_str()); pump(); }
  };
  ui.aborted = [&]() {
    if (interrupted()) return true;  // Ctrl-C, q, Esc (reads the input, which also polls touch)
    if (!full) return false;
    for (int i = 0; i < M5.Touch.getCount(); ++i)
      if (M5.Touch.getDetail(i).wasPressed()) return true;
    return false;
  };

  // Fetches and converts a page. nullptr: nothing to show (stopped, or a file was saved).
  auto fetch_page = [&](const String& url0) -> rd::WebPage* {
    std::unique_ptr<rd::WebPage> page(new (std::nothrow) rd::WebPage);
    if (!page) { say("out of memory"); return nullptr; }
    page->url = url0.c_str();
    if (WiFi.status() != WL_CONNECTED) {
      rd::web_message(*page, "No network", "wifi not connected (wifi <name> <password> on the console)");
      return page.release();
    }
    String url = rd::github_raw(url0.c_str()).c_str();
    for (int hop = 0; hop < 4; ++hop) {
      std::unique_ptr<Fetched> f(new (std::nothrow) Fetched);
      if (!f) { say("out of memory"); return nullptr; }
      bool ok = http_get(url, *f, ui, nullptr);
      if (!full) vt_->print("\r\x1b[K");
      if (f->aborted) { say("stopped"); return nullptr; }
      if (!ok) {
        rd::web_message(*page, "Cannot load the page", std::string(url.c_str()) + "\n" + f->err.c_str());
        return page.release();
      }
      page->url = f->url.c_str();
      String type = lower(f->type);
      if (f->download) {
        if (!savable(*f)) {
          rd::web_message(*page, "Not shown here",
                          std::string(f->url.c_str()) + "\nType: " + f->type.c_str() +
                              "\nThe browser shows web pages, plain text and JPEG/PNG/WebP pictures. wget <url> saves anything to the card.");
          return page.release();
        }
        String err;
        if (!sd_mount(err)) {
          rd::web_message(*page, "Cannot save", std::string(f->url.c_str()) + "\n" + err.c_str());
          return page.release();
        }
        String name = download_name(*f);
        String dir = g_sd_cwd.endsWith("/") ? g_sd_cwd : g_sd_cwd + "/";
        leave_full();
        String q = "web: save " + name + (f->total > 0 ? " (" + human(f->total) + ")" : String()) + " to " + dir +
                   "? (yes/no) ";
        if (!confirm(q.c_str())) return nullptr;
        File out = SD.open(dir + name, FILE_WRITE);
        if (!out) { vt_->printf("web: cannot create %s%s\r\n", dir.c_str(), name.c_str()); return nullptr; }
        std::unique_ptr<Fetched> g(new (std::nothrow) Fetched);
        bool saved = g && http_get(f->url, *g, ui, &out);
        out.close();
        vt_->print("\r\x1b[K");
        if (!saved) {
          SD.remove(dir + name);
          vt_->printf("web: download failed%s%s\r\n", g && g->err.length() ? ": " : "", g ? g->err.c_str() : "");
        } else {
          vt_->printf("web: saved %s%s   (view %s opens it)\r\n", dir.c_str(), name.c_str(), name.c_str());
        }
        pump();
        return nullptr;
      }
      if (type.startsWith("image/")) {
        if (f->truncated || !f->body.n) {
          rd::web_message(*page, f->body.n ? "Picture too large" : "Empty picture",
                          std::string(f->url.c_str()) + (f->body.n ? "\nThe limit is 2 MB." : ""));
        } else {
          page->picture.swap(f->body);
          String n = f->url.substring(f->url.lastIndexOf('/') + 1);
          page->title = n.c_str();
        }
        return page.release();
      }
      bool html = type.indexOf("html") >= 0 || (!type.length() && f->body.n && f->body.p[0] == '<') ||
                  (type.indexOf("xml") >= 0 && f->body.n && strstr(f->body.p, "<html"));
      if (html) rd::web_html(f->body, f->type.c_str(), *page);
      else if (rd::is_markdown(f->url.c_str(), f->type.c_str())) rd::web_markdown(f->body, f->type.c_str(), *page);
      else rd::web_text(f->body, *page);
      if (f->code >= 400) page->title = ("HTTP " + String(f->code) + " - ").c_str() + page->title;
      if (f->truncated) {
        page->doc.put("\n[page cut at 2 MB]\n");
      }
      // <meta http-equiv="refresh" content="0; url=..."> on an almost empty page: go there.
      if (page->refresh.size() && page->doc.n < 2048 && page->refresh != page->url) {
        url = page->refresh.c_str();
        page.reset(new (std::nothrow) rd::WebPage);
        if (!page) return nullptr;
        page->url = url.c_str();
        continue;
      }
      return page.release();
    }
    return page.release();
  };

  // Where to start: an address or a search, else the page left last time.
  String go;
  if (typed.length()) {
    go = rd::web_target(typed.c_str()).c_str();
  } else if (g_at < 0) {
    go = store::web_last();
    if (!go.length()) {
      vt_->print("web <address> | web <search words>   (plain \"web\" reopens the last page)\r\n");
      return;
    }
  }
  if (go.length() && WiFi.status() != WL_CONNECTED && g_at < 0) {
    vt_->print("wifi not connected\r\n");
    return;
  }
  ViewerIo io{view_, read_, this, disp_ ? disp_->set_rotation : nullptr};
  for (;;) {
    if (go.length()) {
      if (!full) { vt_->printf("web: %s\r\n", go.c_str()); pump(); }
      rd::WebPage* page = fetch_page(go);
      go = "";
      if (page) {
        // A new page: the pages after the current one are forgotten.
        while ((int)g_hist.size() > g_at + 1) { drop_page(g_hist.back()); g_hist.pop_back(); }
        HistEntry h;
        h.url = page->url.c_str();
        h.page = page;
        g_hist.push_back(h);
        while ((int)g_hist.size() > MAX_HISTORY) { drop_page(g_hist.front()); g_hist.erase(g_hist.begin()); }
        g_at = (int)g_hist.size() - 1;
        store::set_web_last(h.url);
      } else if (g_at < 0) {
        break;  // nothing to show
      }
    }
    if (g_at < 0 || g_at >= (int)g_hist.size()) break;
    // Keep the converted pages next to the current one; the rest are fetched again when visited.
    for (int i = 0; i < (int)g_hist.size(); ++i)
      if (abs(i - g_at) > 1) drop_page(g_hist[i]);
    HistEntry& h = g_hist[g_at];
    if (!h.page) {
      h.page = fetch_page(h.url);
      if (!h.page) {  // stopped
        h.page = new (std::nothrow) rd::WebPage;
        if (!h.page) break;
        h.page->url = h.url.c_str();
        rd::web_message(*h.page, "Not loaded", std::string(h.url.c_str()) + "\nr: load it again");
      }
    }
    enter_full();
    std::unique_ptr<Viewer> v(new (std::nothrow) Viewer(io));
    if (!v) break;
    v->load_web(h.page, h.pos, g_at > 0, g_at + 1 < (int)g_hist.size());
    v->run();
    WebAct act = v->web_act();
    int link = v->web_link();
    h.pos = v->position();
    v->unload_web();
    v.reset();
    bool done = false;
    switch (act) {
      case WebAct::OPEN:
        if (h.page && link >= 0 && link < h.page->links.size()) {
          String target = h.page->links.href(link);
          if (target.startsWith("http://") || target.startsWith("https://")) go = target;
          else say("cannot open " + target);
        }
        break;
      case WebAct::BACK:
        if (g_at > 0) --g_at;
        break;
      case WebAct::FORWARD:
        if (g_at + 1 < (int)g_hist.size()) ++g_at;
        break;
      case WebAct::RELOAD:
        drop_page(h);  // fetched again above, at the same position
        break;
      case WebAct::URL:
      case WebAct::SEARCH: {
        leave_full();
        vt_->print(act == WebAct::URL ? "address (or search words): " : "search: ");
        pump();
        String in = read_line_blocking(true);
        in.trim();
        if (in.length()) go = (act == WebAct::URL ? rd::web_target(in.c_str()) : rd::search_url(in.c_str())).c_str();
        break;
      }
      default:
        done = true;
        break;
    }
    if (done) break;
  }
  // Only the current page stays converted in memory (plain "web" shows it again).
  for (int i = 0; i < (int)g_hist.size(); ++i)
    if (i != g_at) drop_page(g_hist[i]);
  leave_full();
}

}  // namespace term

#endif  // PT_WEB
