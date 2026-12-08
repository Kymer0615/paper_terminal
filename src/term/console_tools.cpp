// Shared helpers of the console tools (Ctrl-C checks, exec channels, fetching a file from the
// microSD card or a host), power off and the cover picture.
//
// Paths without "host:" are on the microSD card (relative ones from the current directory). Long
// operations stop on Ctrl-C (or q).
#include <LittleFS.h>
#include <M5Unified.h>
#include <SD.h>
#include <WiFi.h>
#include <esp_heap_caps.h>

#include "console.h"
#include "console_tools.h"
#if PT_LOCK
#include "lock.h"
#endif
#include "picture.h"
#include "sdcard.h"
#include "store.h"
#include "wifi_join.h"

namespace term {

// ---------------------------------------------------------------------------
// helpers

String shq(const String& s) {  // single-quoted for any POSIX or csh shell; ~/ still expands
  String body = s, pre;
  if (body == "~") return "\"$HOME\"";
  if (body.startsWith("~/")) { pre = "\"$HOME\"/"; body = body.substring(2); }
  String o = pre + "'";
  for (size_t i = 0; i < body.length(); ++i) {
    if (body[i] == '\'') o += "'\\''";
    else o += body[i];
  }
  return o + "'";
}

String basename_of(const String& p) {
  String s = p;
  while (s.endsWith("/")) s.remove(s.length() - 1);
  int k = s.lastIndexOf('/');
  return k >= 0 ? s.substring(k + 1) : s;
}

String sd_path(const String& p) {  // user path -> absolute path on the card (from the cwd)
  return p.length() ? sd_abs(p) : g_sd_cwd;
}

String human(uint64_t n) {
  char b[24];
  if (n < 10 * 1024) snprintf(b, sizeof(b), "%u B", (unsigned)n);
  else if (n < 10ull * 1024 * 1024) snprintf(b, sizeof(b), "%.1f KB", n / 1024.0);
  else snprintf(b, sizeof(b), "%.1f MB", n / 1048576.0);
  return b;
}

// Ctrl-C / q / Esc pressed? (consumes pending input)
bool Console::interrupted() {
  char buf[32];
  int n = read_(buf, sizeof(buf));
  for (int i = 0; i < n; ++i)
    if (buf[i] == 0x03 || buf[i] == 'q' || buf[i] == 0x1b) return true;
  return false;
}

bool Console::sd_ready() {
  String err;
  if (sd_mount(err)) return true;
  vt_->printf("%s\r\n", err.c_str());
  return false;
}

SshTarget target_of(const store::Host& h) {
  SshTarget t;
  t.user = h.user;
  t.host = h.host;
  t.port = h.port;
  t.cf = h.cf;
  if (h.cf) store::cf_token(h.name, t.cf_id, t.cf_secret);
  return t;
}

// "name:path" with a saved host name -> target (+ jump host). False if `spec` is not remote.
bool remote_of(const String& spec, SshTarget& t, SshTarget& j, bool& has_jump, String& path, String& err) {
  int colon = spec.indexOf(':');
  if (colon <= 0) return false;
  store::Host h;
  if (!store::find_host(spec.substring(0, colon), h)) return false;
  t = target_of(h);
  has_jump = false;
  if (h.jump.length()) {
    store::Host jh;
    if (!store::find_host(h.jump, jh)) { err = "jump host " + h.jump + " is not saved"; return true; }
    j = target_of(jh);
    has_jump = true;
  }
  path = spec.substring(colon + 1);
  return true;
}

// Runs the exec channel until done, polling for Ctrl-C. Returns the exit status or -1.
int Console::run_exec(SshClient& c, SshClient::ExecSink sink, void* ctx, uint32_t deadline) {
  for (;;) {
    int r = c.exec_poll(sink, ctx);
    if (r > 0) return c.exec_status();
    if (r < 0) return -1;
    if (deadline && (int32_t)(millis() - deadline) > 0) { c.exec_cancel(); return -3; }
    if (interrupted()) { c.exec_cancel(); vt_->print("\r\ninterrupted\r\n"); return -2; }
    pump();
  }
}

// ---------------------------------------------------------------------------
// power off + cover picture

#if PT_COVER
// Cover file on the internal flash (LittleFS on the "spiffs" partition): "PTCV", u16 w, u16 h,
// u8 orientation, 7 reserved bytes, then w*h 4-bit gray levels (high nibble first).
static constexpr const char* COVER_FILE = "/cover.bin";
#if PT_LOCK
static constexpr const char* LOCK_COVER_FILE = "/cover_lock.bin";  // same format, shown while locked
#endif

static const char* cover_file(bool lock_cover) {
#if PT_LOCK
  if (lock_cover) return LOCK_COVER_FILE;
#endif
  (void)lock_cover;
  return COVER_FILE;
}

static bool flash_fs() {
  static bool mounted = false;
  if (!mounted) mounted = LittleFS.begin(true);  // formats the partition the first time
  return mounted;
}

// Whole file (SD path or saved-host:path) into a PSRAM buffer; caller frees with heap_caps_free.
uint8_t* Console::fetch_file(const String& spec, size_t& len, String& err, uint32_t timeout_ms) {
  const uint32_t deadline = timeout_ms ? millis() + timeout_ms : 0;
  SshTarget t, j;
  bool has_jump = false;
  String path;
  len = 0;
  if (remote_of(spec, t, j, has_jump, path, err)) {
    if (err.length()) return nullptr;
    size_t cap = std::min<size_t>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 2, 8u << 20);
    auto* buf = (uint8_t*)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!buf) { err = "out of memory"; return nullptr; }
    Progress p(vt_);
    MemSink ms(buf, cap, &p);
    SshClient c;
    if (!c.connect_exec(t, has_jump ? &j : nullptr, *this)) { heap_caps_free(buf); err = "ssh failed"; return nullptr; }
    c.exec_start(("cat -- " + shq(path)).c_str());
    int rc = run_exec(c, to_mem, &ms, deadline);
    c.disconnect();
    vt_->print("\r\n");
    if (rc != 0) {
      heap_caps_free(buf);
      err = rc == -2 ? "interrupted" : rc == -3 ? "timed out" : c.exec_stderr();
      return nullptr;
    }
    len = ms.len;
    return buf;
  }
  if (!sd_ready()) { err = "no card"; return nullptr; }
  File f = SD.open(sd_path(spec), FILE_READ);
  if (!f || f.isDirectory()) { err = "no such file " + sd_path(spec); return nullptr; }
  len = f.size();
  auto* buf = (uint8_t*)heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM);
  if (!buf) { err = "out of memory"; return nullptr; }
  size_t got = 0;
  for (int n; got < len && (n = f.read(buf + got, len - got)) > 0;) got += n;
  f.close();
  if (got != len) { heap_caps_free(buf); err = "read error"; return nullptr; }
  return buf;
}
#endif  // PT_COVER

// Draws the stored cover (in its own orientation) or the default card. False if neither works.
// lock_cover: the lock cover (or the default card), for a device whose lock is on.
bool Console::draw_cover(bool lock_cover) {
  auto& c = view_->canvas();
#if PT_COVER
  const char* file = cover_file(lock_cover);
  if (flash_fs() && LittleFS.exists(file)) {
    File f = LittleFS.open(file, "r");
    uint8_t h[16];
    if (f && f.read(h, 16) == 16 && memcmp(h, "PTCV", 4) == 0) {
      int w = h[4] | h[5] << 8, ht = h[6] | h[7] << 8;
      view_->set_orientation((Orient)(h[8] & 3));
      if (w == view_->width() && ht == view_->height()) {
        auto* px = (uint8_t*)c.getBuffer();
        static uint8_t row[PANEL_W / 2];
        for (int y = 0; y < ht; ++y) {
          if (f.read(row, w / 2) != (size_t)(w / 2)) break;
          uint8_t* d = px + y * w;
          for (int x = 0; x < w; x += 2) { d[x] = (row[x / 2] >> 4) * 17; d[x + 1] = (row[x / 2] & 15) * 17; }
        }
        f.close();
        return true;
      }
    }
    if (f) f.close();
  }
#endif
  // Default card: the name, and that the device is off.
  const int W = view_->width(), H = view_->height();
  c.fillScreen(c.color888(255, 255, 255));
  c.setTextColor(c.color888(0, 0, 0));
  c.setTextDatum(textdatum_t::middle_center);
  c.setFont(&fonts::FreeSansBold24pt7b);
  c.drawString("PaperTerminal", W / 2, H / 2 - 30);
  c.setFont(&fonts::FreeSans12pt7b);
  c.drawString(lock_cover ? "locked - press the power button to start" : "powered off - press the power button to start",
               W / 2, H / 2 + 30);
  c.setTextDatum(textdatum_t::top_left);
  return true;
}

#if PT_COVER
// Renders a JPEG/PNG/WebP the way the panel will show it and stores it as the cover. Leaves the
// rendered picture on the canvas (in the cover's orientation).
bool Console::save_cover(const uint8_t* data, size_t len, String& err, bool lock_cover) {
  int iw = 0, ih = 0;
  if (!picture_size(data, len, iw, ih)) { err = "not a JPEG/PNG/WebP picture"; return false; }
  if (!flash_fs()) { err = "internal flash storage not available"; return false; }
  Orient o = ih > iw ? O_PORT : O_LAND;  // the picture's own shape decides
  view_->set_orientation(o);
  if (!picture_render(view_, data, len, err)) return false;
  File f = LittleFS.open(cover_file(lock_cover), "w");
  const int W = view_->width(), H = view_->height();
  uint8_t h[16] = {'P', 'T', 'C', 'V', (uint8_t)W, (uint8_t)(W >> 8), (uint8_t)H, (uint8_t)(H >> 8), (uint8_t)o};
  bool ok = f && f.write(h, 16) == 16;
  const uint8_t* px = (const uint8_t*)view_->canvas().getBuffer();
  static uint8_t row[PANEL_W / 2];
  for (int y = 0; ok && y < H; ++y) {
    const uint8_t* s = px + y * W;
    for (int x = 0; x < W; x += 2)
      row[x / 2] = (uint8_t)(((s[x] * 15 + 127) / 255) << 4 | ((s[x + 1] * 15 + 127) / 255));
    ok = f.write(row, W / 2) == (size_t)(W / 2);
  }
  if (f) f.close();
  if (!ok) err = "could not save it to the internal flash";
  return ok;
}

// "cover auto host:path": the picture at that path on a saved host is fetched over SSH at
// power-off and becomes the cover. Any failure (no WiFi, host down, timeout) keeps the previous one.
void Console::update_cover_auto() {
  String src = store::cover_auto();
  if (!src.length()) return;
  vt_->printf("\r\nupdating the cover from %s ...\r\n", src.c_str());
  pump();
  view_->flush();
  if (WiFi.status() != WL_CONNECTED) {
    if (!store::wifi_nets().empty()) {
      wifi_join();
      // 15 s: time for one fallback to another saved network when the last one is not around.
      for (uint32_t t0 = millis(); WiFi.status() != WL_CONNECTED && millis() - t0 < 15000;) {
        wifi_poll();
        delay(100);
      }
    }
    if (WiFi.status() != WL_CONNECTED) { vt_->print("no WiFi: keeping the last cover\r\n"); pump(); return; }
  }
  size_t len;
  String err;
  uint8_t* data = fetch_file(src, len, err, 15000);
  if (!data) { vt_->printf("%s: keeping the last cover\r\n", err.c_str()); pump(); return; }
  if (!save_cover(data, len, err)) vt_->printf("%s: keeping the last cover\r\n", err.c_str());
  heap_caps_free(data);
}

// Shows the stored cover until a key, then the terminal again.
void Console::cover_preview(bool lock_cover, const char* done) {
  draw_cover(lock_cover);
  view_->clean_refresh();
  for (;;) {  // preview until a key
    char buf[16];
    if (read_(buf, sizeof(buf)) > 0) break;
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  disp_->redraw();
  view_->clean_refresh();
  vt_->print(done);
}

void Console::cmd_cover(const std::vector<String>& a) {
  if (!disp_) return;
  if (a.size() < 2) {
    // What poweroff would show (with the lock on: the lock cover), then where it comes from.
#if PT_LOCK
    cover_preview(lock::enabled(), "");
#else
    cover_preview(false, "");
#endif
    bool has = flash_fs() && LittleFS.exists(COVER_FILE);
    String src = store::cover_auto();
    vt_->printf("power-off cover: %s\r\n", has ? "custom picture" : "default card");
    if (src.length()) vt_->printf("updated at power-off from %s\r\n", src.c_str());
#if PT_LOCK
    bool has_lock = flash_fs() && LittleFS.exists(LOCK_COVER_FILE);
    vt_->printf("lock cover: %s%s\r\n", has_lock ? "custom picture" : "default card",
                lock::enabled() ? " (the lock is on: shown instead, without cover auto)" : " (shown while the lock is on)");
#endif
    vt_->print("cover <picture | host:picture>   set it (JPEG/PNG/WebP)\r\n"
               "cover auto <host:picture> | off  fetch it again at every poweroff\r\n"
               "cover off                        back to the default card\r\n");
#if PT_LOCK
    vt_->print("cover lock [<picture | host:picture> | off]   the cover while the lock is on\r\n");
#endif
    return;
  }
#if PT_LOCK
  if (a[1] == "lock") {
    if (a.size() < 3) {
      cover_preview(true, "");
      bool has_lock = flash_fs() && LittleFS.exists(LOCK_COVER_FILE);
      vt_->printf("lock cover: %s\r\n", has_lock ? "custom picture" : "default card");
      vt_->print("cover lock <picture | host:picture> | off\r\n");
      return;
    }
    if (a[2] == "off") {
      if (flash_fs()) LittleFS.remove(LOCK_COVER_FILE);
      vt_->print("lock cover: default card\r\n");
      return;
    }
    if (a[2] != "show") {
      size_t len;
      String err;
      uint8_t* data = fetch_file(a[2], len, err);
      if (!data) { vt_->printf("cover lock: %s\r\n", err.c_str()); return; }
      bool ok = save_cover(data, len, err, true);
      heap_caps_free(data);
      if (!ok) {
        disp_->redraw();
        vt_->printf("cover lock: %s\r\n", err.c_str());
        return;
      }
    }
    cover_preview(true, a[2] == "show" ? "\r\n" : "lock cover saved: shown at power-off while the lock is on\r\n");
    return;
  }
#endif
  if (a[1] == "auto") {
    if (a.size() < 3) {
      String src = store::cover_auto();
      vt_->printf("cover auto: %s\r\n", src.length() ? src.c_str() : "off");
      return;
    }
    if (a[2] == "off") {
      store::set_cover_auto("");
      vt_->print("cover auto: off\r\n");
      return;
    }
    if (a[2].indexOf(':') <= 0) { vt_->print("cover auto <saved host>:<path>, e.g. cover auto myserver:~/cover.png\r\n"); return; }
    store::set_cover_auto(a[2]);
    vt_->printf("cover auto: %s (fetched at every poweroff)\r\n", a[2].c_str());
    return;
  }
  if (a[1] == "off") {
    if (flash_fs()) LittleFS.remove(COVER_FILE);
    vt_->print("cover: default card\r\n");
    return;
  }
  if (a[1] != "show") {
    size_t len;
    String err;
    uint8_t* data = fetch_file(a[1], len, err);
    if (!data) { vt_->printf("cover: %s\r\n", err.c_str()); return; }
    bool ok = save_cover(data, len, err);
    heap_caps_free(data);
    if (!ok) {
      disp_->redraw();
      vt_->printf("cover: %s\r\n", err.c_str());
      return;
    }
  }
  cover_preview(false, a[1] == "show" ? "\r\n" : "cover saved: shown when you run poweroff\r\n");
}
#endif  // PT_COVER

void Console::cmd_poweroff(const std::vector<String>&) { power_off(); }

// Cover on the glass, then power off. On USB power the board cannot switch itself off, so it goes
// into deep sleep instead (standby: the cover stays, the power button starts it again).
void Console::power_off(bool refresh_cover) {
  if (ssh_->is_open()) ssh_->close();
#if PT_LOCK
  // Locked: the lock cover, never the "cover auto" picture (it may show private things).
  const bool locked = lock::enabled();
  lock::save();  // the lockout seconds left
#else
  const bool locked = false;
#endif
#if PT_COVER
  if (refresh_cover && !locked) update_cover_auto();
#endif
  WiFi.disconnect(true);
  draw_cover(locked);
  view_->clean_refresh();
  view_->wait();  // the picture must be on the glass before the power goes
  store::set_alive(false);  // the next start is a real one (see main.cpp)
  delay(200);
  M5.Power.powerOff();  // cuts the battery (GPIO44 pulses); returns only on USB power
  delay(300);
  esp_deep_sleep_start();  // no wake source: only the power button (a chip reset) wakes it
}

}  // namespace term
