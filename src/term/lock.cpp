// Screen lock: passcode storage and attempt limits, the lock screen, and the "lock" command.
// See lock.h.
#include "lock.h"

#if PT_LOCK
#include <M5Unified.h>
#include <esp_system.h>
#include <mbedtls/sha256.h>

#include "console.h"
#include "store.h"
#include "usblog.h"

namespace term {
namespace lock {

// 10000 rounds of SHA-256 over one 64-byte block each (hardware SHA): a few hundred ms per check.
static constexpr uint32_t ROUNDS = 10000;
static constexpr uint32_t SAVE_EVERY_MS = 10000;

static bool s_loaded = false;
static int s_fails = 0;
static uint32_t s_wait = 0;       // lockout seconds left
static uint32_t s_saved = 0;      // ... as last written to NVS
static uint32_t s_tick_ms = 0;    // millis() the countdown last advanced from
static uint32_t s_save_ms = 0;
static uint32_t s_check_ms = 0;

static void load() {
  if (s_loaded) return;
  s_loaded = true;
  s_fails = store::lock_fails();
  s_wait = s_saved = store::lock_wait();
  s_tick_ms = s_save_ms = millis();
}

// 0 for the free ones, then 1, 5, 15, 60, 60, ... minutes.
static uint32_t lockout_for(int fails) {
  if (fails <= FREE_FAILS) return 0;
  switch (fails - FREE_FAILS) {
    case 1: return 60;
    case 2: return 5 * 60;
    case 3: return 15 * 60;
    default: return 60 * 60;
  }
}

static void start_wait(uint32_t s) {
  s_wait = s;
  s_tick_ms = millis();
  save();
}

static void zero(void* p, size_t n) {  // not optimised away like a memset before going out of scope
  volatile uint8_t* v = static_cast<volatile uint8_t*>(p);
  while (n--) *v++ = 0;
}

// salt + passcode -> 32 bytes: SHA-256("PTLOCK1" | type | salt | code), then `rounds` times
// SHA-256(previous | salt).
static void derive(uint8_t type, const uint8_t* salt, uint32_t rounds, const String& code, uint8_t out[32]) {
  mbedtls_sha256_context c;
  mbedtls_sha256_init(&c);
  mbedtls_sha256_starts_ret(&c, 0);
  mbedtls_sha256_update_ret(&c, (const uint8_t*)"PTLOCK1", 7);
  mbedtls_sha256_update_ret(&c, &type, 1);
  mbedtls_sha256_update_ret(&c, salt, 16);
  mbedtls_sha256_update_ret(&c, (const uint8_t*)code.c_str(), code.length());
  mbedtls_sha256_finish_ret(&c, out);
  uint8_t blk[48];
  memcpy(blk + 32, salt, 16);
  for (uint32_t i = 0; i < rounds; ++i) {
    memcpy(blk, out, 32);
    mbedtls_sha256_starts_ret(&c, 0);
    mbedtls_sha256_update_ret(&c, blk, sizeof(blk));
    mbedtls_sha256_finish_ret(&c, out);
  }
  mbedtls_sha256_free(&c);
  zero(blk, sizeof(blk));
}

static bool same(const uint8_t* a, const uint8_t* b, size_t n) {  // constant time
  uint8_t d = 0;
  for (size_t i = 0; i < n; ++i) d |= a[i] ^ b[i];
  return d == 0;
}

Type type() {
  store::LockData d;
  return store::lock_data(d) && (d.type == PIN || d.type == PASSWORD) ? (Type)d.type : NONE;
}

bool enabled() { return store::lock_on() && type() != NONE; }
void set_enabled(bool on) { store::set_lock_on(on); }
const char* type_name(Type t) { return t == PIN ? "PIN" : t == PASSWORD ? "password" : "none"; }
int min_len(Type t) { return t == PIN ? 4 : 6; }
int max_len(Type t) { return t == PIN ? 16 : 32; }

bool valid(Type t, const String& code, String& err) {
  const int n = code.length();
  if (t == PIN) {
    for (int i = 0; i < n; ++i)
      if (!isdigit((uint8_t)code[i])) { err = "a PIN has digits only"; return false; }
    if (n < 4 || n > 16) { err = "a PIN has 4 to 16 digits"; return false; }
    return true;
  }
  bool letter = false;
  for (int i = 0; i < n; ++i) {
    uint8_t c = code[i];
    if (!isalnum(c)) { err = "a password has letters and digits only"; return false; }
    letter |= isalpha(c) != 0;
  }
  if (n < 6 || n > 32) { err = "a password has 6 to 32 characters"; return false; }
  if (!letter) { err = "a password needs at least one letter (or use a PIN)"; return false; }
  return true;
}

bool set_passcode(Type t, const String& code) {
  load();
  store::LockData d;
  d.type = t;
  for (int i = 0; i < 16; i += 4) {
    uint32_t r = esp_random();
    memcpy(d.salt + i, &r, 4);
  }
  d.rounds = ROUNDS;
  uint32_t t0 = millis();
  derive(d.type, d.salt, d.rounds, code, d.hash);
  s_check_ms = millis() - t0;
  usb_printf("[lock] %u SHA-256 rounds: %u ms\r\n", (unsigned)d.rounds, (unsigned)s_check_ms);
  store::set_lock_data(d);
  store::LockData back;
  bool ok = store::lock_data(back) && back.type == d.type && same(back.hash, d.hash, sizeof(d.hash));
  zero(&d, sizeof(d));
  zero(&back, sizeof(back));
  s_fails = 0;
  store::set_lock_fails(0);
  s_wait = 0;
  save();
  return ok;
}

Result attempt(const String& code) {
  load();
  tick();
  if (s_wait) return LOCKED_OUT;
  store::LockData d;
  if (!store::lock_data(d)) return OK;  // no passcode: nothing to check against
  // Counted (and the lockout it would start saved) before the check: cutting the power while it
  // runs must not give a free try.
  const int fails = s_fails + 1;
  const uint32_t lockout = lockout_for(fails);
  store::set_lock_fails(fails);
  if (lockout) start_wait(lockout);
  uint8_t h[32];
  uint32_t t0 = millis();
  derive(d.type, d.salt, d.rounds, code, h);
  s_check_ms = millis() - t0;
  bool ok = same(h, d.hash, sizeof(h));
  zero(h, sizeof(h));
  zero(&d, sizeof(d));
  if (ok) {
    s_fails = 0;
    store::set_lock_fails(0);
    if (lockout) start_wait(0);
    usb_printf("[lock] passcode ok (%u ms)\r\n", (unsigned)s_check_ms);
    return OK;
  }
  s_fails = fails;
  usb_printf("[lock] wrong passcode: %d in a row, lockout %u s (%u ms)\r\n", fails, (unsigned)lockout,
             (unsigned)s_check_ms);
  return WRONG;
}

int failures() { load(); return s_fails; }
int attempts_left() { load(); return s_fails <= FREE_FAILS ? FREE_FAILS + 1 - s_fails : 0; }
uint32_t next_lockout() { load(); return lockout_for(s_fails + 1); }
uint32_t wait_left() { tick(); return s_wait; }
uint32_t last_check_ms() { return s_check_ms; }

void tick() {
  load();
  if (!s_wait) return;
  const uint32_t now = millis(), elapsed = (now - s_tick_ms) / 1000;
  if (elapsed) {
    s_tick_ms += elapsed * 1000;
    s_wait = elapsed >= s_wait ? 0 : s_wait - elapsed;
  }
  if (s_wait != s_saved && (!s_wait || now - s_save_ms >= SAVE_EVERY_MS)) save();
}

void save() {
  load();
  if (s_wait != s_saved) {
    store::set_lock_wait(s_wait);
    s_saved = s_wait;
  }
  s_save_ms = millis();
}

String mmss(uint32_t s) {
  char b[16];
  if (s >= 3600) snprintf(b, sizeof(b), "%u:%02u:%02u", (unsigned)(s / 3600), (unsigned)(s / 60 % 60), (unsigned)(s % 60));
  else snprintf(b, sizeof(b), "%u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
  return b;
}

void clear() {
  store::clear_lock_data();
  s_loaded = true;
  s_fails = 0;
  s_wait = s_saved = 0;
  s_tick_ms = s_save_ms = millis();
}

void wipe(String& s) {
  for (size_t i = 0; i < s.length(); ++i) s.setCharAt(i, ' ');
  s = "";
}

}  // namespace lock

// ---------------------------------------------------------------------------
// Lock screen

static uint32_t black_of(M5Canvas& c) { return c.color888(0, 0, 0); }
static uint32_t white_of(M5Canvas& c) { return c.color888(255, 255, 255); }

// Closed padlock, `s` pixels wide, centred on (cx, cy).
static void padlock(M5Canvas& c, int cx, int cy, int s, uint32_t fg, uint32_t bg) {
  const int bh = s * 3 / 4, by = cy - bh / 2 + s / 5, t = std::max(3, s / 8);
  const int r = s * 3 / 10;
  c.fillArc(cx, by, r, r - t, 180, 360, fg);
  c.fillRect(cx - r, by, t + 1, 2, fg);
  c.fillRect(cx + r - t, by, t + 1, 2, fg);
  c.fillRoundRect(cx - s / 2, by, s, bh, std::max(2, s / 10), fg);
  c.fillCircle(cx, by + bh * 2 / 5, std::max(2, s / 10), bg);
  c.fillRect(cx - std::max(1, s / 24), by + bh * 2 / 5, std::max(2, s / 12), bh / 3, bg);
}

// Backspace: a pentagon pointing left with an x in it.
static void backspace_icon(M5Canvas& c, int cx, int cy, int s, uint32_t fg) {
  const int hw = s / 2, hh = s / 3, l = cx - hw, r = cx + hw;
  for (int t = 0; t < 3; ++t) {
    c.drawLine(l + t, cy, l + hh + t, cy - hh, fg);
    c.drawLine(l + t, cy, l + hh + t, cy + hh, fg);
    c.drawFastHLine(l + hh, cy - hh + t, r - l - hh, fg);
    c.drawFastHLine(l + hh, cy + hh - t, r - l - hh, fg);
    c.drawFastVLine(r - t, cy - hh, 2 * hh + 1, fg);
  }
  const int xc = (l + hh + r) / 2, e = hh / 2;
  c.drawWideLine(xc - e, cy - e, xc + e, cy + e, 1.5f, fg);
  c.drawWideLine(xc - e, cy + e, xc + e, cy - e, 1.5f, fg);
}

static String minutes(uint32_t s) { return String(s / 60) + " min"; }

void LockScreen::start(bool pad) {
  pad_ = pad;
  lock::wipe(entry_);
  wrong_ = short_ = checking_ = false;
  waiting_ = lock::wait_left() > 0;
  esc_ = 0;
  pressed_ = -1;
  inj_head_ = inj_tail_ = 0;
  shown_msg_ = "";
}

String LockScreen::message() const {
  if (checking_) return "checking ...";
  if (uint32_t w = lock::wait_left())
    return String(wrong_ ? "wrong passcode\n" : "too many wrong attempts\n") + "try again in " + lock::mmss(w);
  if (wrong_) {
    int n = lock::attempts_left();
    if (n > 0) return "wrong passcode\n" + String(n) + (n == 1 ? " attempt" : " attempts") + " left before a lockout";
    return "wrong passcode";
  }
  if (short_) return pad_ ? "a PIN has at least 4 digits" : "a password has at least 6 characters";
  if (lock::failures() > lock::FREE_FAILS) return "a wrong passcode now locks\nthe screen for " + minutes(lock::next_lockout());
  return "";
}

void LockScreen::draw(int top, int bottom) {
  auto& c = view_->canvas();
  const int W = view_->width(), H = view_->height(), ah = std::max(0, bottom - top);
  if (pad_ && W > H) {  // landscape: text on the left, keypad on the right
    int iw = W * 45 / 100;
    info_ = Box(0, top, iw, ah);
    pad_box_ = Box(iw, top, W - iw, ah);
  } else if (pad_) {    // portrait: text above the keypad
    int ih = ah * 32 / 100;
    info_ = Box(0, top, W, ih);
    pad_box_ = Box(0, top + ih, W, ah - ih);
  } else {
    info_ = Box(0, top, W, ah);
    pad_box_ = Box();
  }
  c.fillRect(0, top, W, ah, white_of(c));
  view_->mark_dirty(0, top, W, ah, true);
  draw_info();
  if (pad_)
    for (int b = 0; b < 12; ++b) draw_button(b, b == pressed_);
}

void LockScreen::draw_info() {
  auto& c = view_->canvas();
  const int cx = info_.x + info_.w / 2;
  c.fillRect(info_.x, info_.y, info_.w, info_.h, white_of(c));
  const int s = std::max(24, std::min(56, info_.h / 7));
  padlock(c, cx, info_.y + info_.h * 20 / 100, s, black_of(c), white_of(c));
  c.setTextColor(black_of(c));
  c.setTextDatum(textdatum_t::middle_center);
  c.setFont(&fonts::FreeSansBold18pt7b);
  c.drawString(pad_ ? "Enter PIN" : "Enter password", cx, info_.y + info_.h * 40 / 100);
  c.setTextDatum(textdatum_t::top_left);
  view_->mark_dirty(info_.x, info_.y, info_.w, info_.h, true);
  draw_entry();
  draw_message();
}

// The typed length as dots (PIN), or a masked field with a cursor (password).
void LockScreen::draw_entry() {
  auto& c = view_->canvas();
  const uint32_t black = black_of(c), white = white_of(c);
  const int y = entry_y(), cx = info_.x + info_.w / 2, n = entry_.length();
  Box r(info_.x + 8, y - 30, info_.w - 16, 60);
  c.fillRect(r.x, r.y, r.w, r.h, white);
  if (pad_) {
    const int rad = 10, sp = std::max(2 * rad + 2, std::min(36, (r.w - 24) / std::max(1, n)));
    const int x0 = cx - (n - 1) * sp / 2;
    for (int i = 0; i < n; ++i) c.fillCircle(x0 + i * sp, y, rad, black);
    if (!n) c.fillRect(cx - 50, y + rad, 100, 3, black);
  } else {
    const int bw = std::min(r.w, 600), bh = 52, bx = cx - bw / 2, by = y - bh / 2;
    c.drawRoundRect(bx, by, bw, bh, 8, black);
    c.drawRoundRect(bx + 1, by + 1, bw - 2, bh - 2, 7, black);
    const int rad = 7, sp = std::max(2 * rad + 1, std::min(24, (bw - 40) / std::max(1, n)));
    int x = bx + 18 + rad;
    for (int i = 0; i < n; ++i, x += sp) c.fillCircle(x, y, rad, black);
    c.fillRect(n ? x - rad + 2 : bx + 16, y - 16, 3, 32, black);  // cursor
  }
  view_->mark_dirty(r.x, r.y, r.w, r.h, true);
}

void LockScreen::draw_message() {
  auto& c = view_->canvas();
  String m = message();
  shown_msg_ = m;
  const int y = message_y();
  Box r(info_.x + 4, y - 30, info_.w - 8, 60);
  c.fillRect(r.x, r.y, r.w, r.h, white_of(c));
  int nl = m.indexOf('\n');
  String l1 = nl >= 0 ? m.substring(0, nl) : m, l2 = nl >= 0 ? m.substring(nl + 1) : String();
  c.setTextColor(black_of(c));
  c.setTextDatum(textdatum_t::middle_center);
  c.setFont(&fonts::FreeSans12pt7b);
  if (c.textWidth(l1.c_str()) > r.w - 8 || c.textWidth(l2.c_str()) > r.w - 8) c.setFont(&fonts::FreeSans9pt7b);
  const int cx = info_.x + info_.w / 2;
  if (l2.length()) {
    c.drawString(l1.c_str(), cx, y - 13);
    c.drawString(l2.c_str(), cx, y + 13);
  } else if (l1.length()) {
    c.drawString(l1.c_str(), cx, y);
  }
  c.setTextDatum(textdatum_t::top_left);
  view_->mark_dirty(r.x, r.y, r.w, r.h, true);
}

// Keypad: 1-9, then backspace, 0, OK (buttons 0..11, row by row).
LockScreen::Box LockScreen::button_box(int b) const {
  const int mx = 16, my = 16, g = 14;
  const int bw = (pad_box_.w - 2 * mx - 2 * g) / 3, bh = (pad_box_.h - 2 * my - 3 * g) / 4;
  return Box(pad_box_.x + mx + (b % 3) * (bw + g), pad_box_.y + my + (b / 3) * (bh + g), bw, bh);
}

int LockScreen::button_at(int x, int y) const {
  for (int b = 0; b < 12; ++b) {
    Box r = button_box(b);
    if (x >= r.x - 7 && x < r.x + r.w + 7 && y >= r.y - 7 && y < r.y + r.h + 7) return b;
  }
  return -1;
}

void LockScreen::draw_button(int b, bool pressed) {
  auto& c = view_->canvas();
  const uint32_t black = black_of(c), white = white_of(c);
  Box r = button_box(b);
  if (r.w <= 8 || r.h <= 8) return;
  c.fillRect(r.x, r.y, r.w, r.h, white);
  if (pressed) {
    c.fillRoundRect(r.x, r.y, r.w, r.h, 12, black);
  } else {
    for (int t = 0; t < 3; ++t) c.drawRoundRect(r.x + t, r.y + t, r.w - 2 * t, r.h - 2 * t, 12 - t, black);
  }
  const uint32_t fg = pressed ? white : black;
  const int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
  if (b == 9) {
    backspace_icon(c, cx, cy, std::min(r.w, r.h) / 2, fg);
  } else {
    char label[3] = {(char)(b == 10 ? '0' : '1' + b), 0, 0};
    c.setTextColor(fg);
    c.setTextDatum(textdatum_t::middle_center);
    c.setFont(b == 11 ? &fonts::FreeSansBold18pt7b : &fonts::FreeSansBold24pt7b);
    c.drawString(b == 11 ? "OK" : label, cx, cy + 2);
    c.setTextDatum(textdatum_t::top_left);
  }
  view_->mark_dirty(r.x, r.y, r.w, r.h, true);
}

void LockScreen::type_char(char c) {
  if (lock::wait_left() || checking_) return;
  if (pad_ && !isdigit((uint8_t)c)) return;
  if ((int)entry_.length() >= lock::max_len(pad_ ? lock::PIN : lock::PASSWORD)) return;
  entry_ += c;
  short_ = false;
  draw_entry();
  if (message() != shown_msg_) draw_message();
}

void LockScreen::erase() {
  if (!entry_.length()) return;
  entry_.setCharAt(entry_.length() - 1, ' ');
  entry_.remove(entry_.length() - 1);
  draw_entry();
}

bool LockScreen::submit() {
  if (lock::wait_left() || !entry_.length()) return false;
  if ((int)entry_.length() < lock::min_len(pad_ ? lock::PIN : lock::PASSWORD)) {
    short_ = true;  // cannot be it: not counted as an attempt
    draw_message();
    return false;
  }
  checking_ = true;
  draw_message();
  view_->flush();
  lock::Result r = lock::attempt(entry_);
  lock::wipe(entry_);
  checking_ = false;
  short_ = false;
  if (r == lock::OK) {
    wrong_ = false;
    return true;
  }
  wrong_ = true;
  waiting_ = lock::wait_left() > 0;
  M5.Speaker.tone(500, 150);
  draw_entry();
  draw_message();
  return false;
}

bool LockScreen::keys(const char* buf, int n) {
  for (int i = 0; i < n; ++i) {
    const char c = buf[i];
    if (esc_ == 1) {  // arrows, F-keys: ignored
      esc_ = 0;
      if (c == '[' || c == 'O') { esc_ = 2; continue; }
    }
    if (esc_ == 2) { if (c >= 0x40 && c <= 0x7E) esc_ = 0; continue; }
    if (c == 0x1B) { esc_ = 1; continue; }
    if (c == '\r' || c == '\n') {
      if (submit()) return true;
    } else if (c == 0x7F || c == 0x08) {
      erase();
    } else if (c == 0x03 || c == 0x15) {  // Ctrl-C / Ctrl-U: clear
      lock::wipe(entry_);
      draw_entry();
    } else if ((uint8_t)c >= 0x20 && (uint8_t)c < 0x7F) {
      type_char(c);
    }
  }
  return false;
}

bool LockScreen::button(int b) {
  if (lock::wait_left()) return false;  // locked out: the keys do nothing
  if (b == 9) { erase(); return false; }
  if (b == 11) return submit();
  type_char(b == 10 ? '0' : (char)('1' + b));
  return false;
}

bool LockScreen::touch(int px, int py, int state) {
  int x, y;
  view_->panel_to_canvas(px, py, x, y);
  if (state == 1) {
    if (pressed_ >= 0) draw_button(pressed_, false);
    pressed_ = button_at(x, y);
    if (pressed_ >= 0) draw_button(pressed_, true);
    return false;
  }
  if (state != 0) return false;
  int b = pressed_;
  pressed_ = -1;
  if (b < 0) return false;
  draw_button(b, false);
  if (button_at(x, y) != b) return false;  // slid off the button: cancelled
  return button(b);
}

void LockScreen::inject(int px, int py, int state) {
  uint8_t next = (inj_head_ + 1) % 8;
  if (next == inj_tail_) return;
  inj_[inj_head_].x = (int16_t)px;
  inj_[inj_head_].y = (int16_t)py;
  inj_[inj_head_].state = (uint8_t)state;
  inj_head_ = next;
}

bool LockScreen::poll_touch() {
  if (!pad_) return false;
  while (inj_tail_ != inj_head_) {
    Ev e = inj_[inj_tail_];
    inj_tail_ = (inj_tail_ + 1) % 8;
    if (e.state == 1) pressed_real_ = false;
    if (touch(e.x, e.y, e.state)) return true;
  }
  const int n = M5.Touch.getCount();
  if (n > 0) {  // one finger is enough for a keypad
    const auto& d = M5.Touch.getDetail(0);
    if (d.wasPressed()) {
      pressed_real_ = true;
      touch(d.x, d.y, 1);
    } else if (d.wasReleased() && pressed_real_) {
      return touch(d.x, d.y, 0);
    }
  } else if (pressed_ >= 0 && pressed_real_) {  // the finger vanished without a release
    draw_button(pressed_, false);
    pressed_ = -1;
  }
  return false;
}

void LockScreen::tick() {
  lock::tick();
  const bool w = lock::wait_left() > 0;
  if (waiting_ && !w) wrong_ = false;  // the lockout is over: a fresh start
  waiting_ = w;
  if (!checking_ && message() != shown_msg_) draw_message();
}

// ---------------------------------------------------------------------------
// "lock" command

String Console::read_secret(const char* prompt) {
  vt_->print(prompt);
  pump();
  return read_line_blocking(false, true);
}

// Asks for the current passcode (counted like on the lock screen). True if it was right.
bool Console::lock_verify() {
  if (uint32_t w = lock::wait_left()) {
    vt_->printf("too many wrong attempts: try again in %s\r\n", lock::mmss(w).c_str());
    return false;
  }
  lock::Type t = lock::type();
  String code = read_secret(t == lock::PIN ? "current PIN: " : "current password: ");
  if (!code.length()) {
    vt_->print("cancelled\r\n");
    return false;
  }
  lock::Result r = lock::attempt(code);
  lock::wipe(code);
  if (r == lock::OK) return true;
  if (uint32_t w = lock::wait_left()) {
    vt_->printf("wrong passcode: try again in %s\r\n", lock::mmss(w).c_str());
  } else {
    int n = lock::attempts_left();
    vt_->printf("wrong passcode (%d %s left before a lockout)\r\n", n, n == 1 ? "attempt" : "attempts");
  }
  return false;
}

// Type, then the new passcode twice (not shown). True once it is stored.
bool Console::lock_new_passcode() {
  vt_->print("passcode type: pin (4-16 digits) or password (6-32 letters and digits): ");
  pump();
  String a = read_line_blocking(true);
  a.trim();
  a.toLowerCase();
  lock::Type t;
  if (a == "pin") t = lock::PIN;
  else if (a == "password" || a == "pass" || a == "pw") t = lock::PASSWORD;
  else {
    vt_->print(a.length() ? "type pin or password\r\n" : "cancelled\r\n");
    return false;
  }
  // Asked twice; a mismatch starts the pair again (3 tries).
  String code;
  for (int tries = 0;; ++tries) {
    code = read_secret(t == lock::PIN ? "new PIN: " : "new password: ");
    String err;
    if (!code.length()) {
      vt_->print("cancelled\r\n");
      return false;
    }
    if (!lock::valid(t, code, err)) {
      lock::wipe(code);
      vt_->printf("%s\r\n", err.c_str());
      return false;
    }
    String again = read_secret(t == lock::PIN ? "confirm new PIN: " : "confirm new password: ");
    bool match = again == code;
    lock::wipe(again);
    if (match) break;
    lock::wipe(code);
    if (tries >= 2) {
      vt_->print("they do not match: nothing changed\r\n");
      return false;
    }
    vt_->print("they do not match, try again\r\n");
  }
  vt_->print("saving ...\r\n");
  pump();
  view_->flush();
  bool ok = lock::set_passcode(t, code);
  lock::wipe(code);
  if (!ok) {
    vt_->print("could not save it\r\n");
    return false;
  }
  vt_->printf("%s set\r\n", lock::type_name(t));
  return true;
}

bool Console::lock_turn_on() {
  if (lock::type() == lock::NONE && !lock_new_passcode()) return false;
  lock::set_enabled(true);
  vt_->printf("lock on (%s): asked for at every start; lock now or Lock on the Fn page locks the screen\r\n",
              lock::type_name(lock::type()));
  return true;
}

void Console::cmd_lock(const std::vector<String>& a) {
  const String sub = a.size() > 1 ? a[1] : String();
  if (a.size() > 2) {
    vt_->print("the passcode is asked for (not shown), never typed on the command line\r\n");
    return;
  }
  if (sub == "on") {
    if (lock::enabled()) vt_->print("lock is already on\r\n");
    else lock_turn_on();
  } else if (sub == "off") {
    if (!lock::enabled()) {
      vt_->print("lock is already off\r\n");
    } else if (lock_verify()) {
      lock::set_enabled(false);
      vt_->print("lock off\r\n");
    }
  } else if (sub == "passcode") {
    if (lock::type() != lock::NONE && !lock_verify()) return;
    if (lock_new_passcode() && !lock::enabled()) vt_->print("the lock is off: lock on turns it on\r\n");
  } else if (sub == "clear") {
    // Forget the passcode and the attempt counters (the lock has to be off first).
    if (lock::enabled()) {
      vt_->print("lock off first\r\n");
    } else if (lock::type() == lock::NONE) {
      vt_->print("no passcode set\r\n");
    } else if (lock_verify()) {
      lock::clear();
      vt_->print("passcode removed\r\n");
    }
  } else if (sub == "now") {
    if (!lock::enabled()) {
      vt_->print("lock is off - turn it on now? (yes/no) ");
      pump();
      String r = read_line_blocking(true);
      r.trim();
      if ((r != "yes" && r != "y") || !lock_turn_on()) return;
    }
    if (disp_ && disp_->lock_now) disp_->lock_now();
  } else if (!sub.length()) {
    lock::Type t = lock::type();
    if (lock::enabled()) vt_->printf("lock on (%s)\r\n", lock::type_name(t));
    else if (t != lock::NONE) vt_->printf("lock off (a %s is set)\r\n", lock::type_name(t));
    else vt_->print("lock off (no passcode set)\r\n");
    if (int f = lock::failures()) {
      int n = lock::attempts_left();
      vt_->printf("wrong attempts in a row: %d", f);
      if (n > 0) vt_->printf(" (%d more before a lockout)", n);
      vt_->print("\r\n");
    }
    if (uint32_t w = lock::wait_left()) vt_->printf("locked out: %s left\r\n", lock::mmss(w).c_str());
    if (uint32_t ms = lock::last_check_ms()) vt_->printf("a passcode check takes %u ms\r\n", (unsigned)ms);
    vt_->print("lock on | off | now | passcode | clear   (5 wrong attempts are free, then lockouts of 1, 5, 15, 60 min)\r\n");
  } else {
    vt_->print("usage: lock [on | off | now | passcode | clear]\r\n");
  }
}

}  // namespace term
#endif  // PT_LOCK
