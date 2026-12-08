#include "touchkbd.h"

#include <M5Unified.h>

#include "features.h"
#include <ctype.h>
#include <string.h>

namespace term {

static constexpr uint32_t LONG_PRESS_MS = 500;  // modifier held this long without use = lock
static constexpr uint32_t DOUBLE_TAP_MS = 400;
static constexpr uint32_t REPEAT_DELAY_MS = 450, REPEAT_MS = 70;
static constexpr uint32_t SELECT_HOLD_MS = 500;   // long press on the terminal: text selection
static constexpr uint32_t DOUBLE_TAP_SHOW_MS = 400;  // with a BBQ20KBD: a double tap shows the keyboard

// Layout: 4 rows of 26 half units. Actions: one character, a key token (as in the key map), "^X"
// for a control character, or "@..." for the keyboard's own functions.
using KeyDef = TouchKeyboard::Key;
#define END_ROW {nullptr, nullptr, 0}

// "@NAME" is one of the keyboard's own functions; "@" alone is the @ character.
static bool is_func(const char* a) { return a[0] == '@' && a[1]; }

static const KeyDef ABC1[] = {{"Esc", "ESC", 2}, {"q", "q", 2}, {"w", "w", 2}, {"e", "e", 2}, {"r", "r", 2},
                              {"t", "t", 2}, {"y", "y", 2}, {"u", "u", 2}, {"i", "i", 2}, {"o", "o", 2},
                              {"p", "p", 2}, {"", "BS", 4}, END_ROW};
static const KeyDef ABC2[] = {{"Tab", "TAB", 3}, {"a", "a", 2}, {"s", "s", 2}, {"d", "d", 2}, {"f", "f", 2},
                              {"g", "g", 2}, {"h", "h", 2}, {"j", "j", 2}, {"k", "k", 2}, {"l", "l", 2},
                              {"", "ENTER", 5}, END_ROW};
static const KeyDef ABC3[] = {{"", "@SHIFT", 3}, {"z", "z", 2}, {"x", "x", 2}, {"c", "c", 2}, {"v", "v", 2},
                              {"b", "b", 2}, {"n", "n", 2}, {"m", "m", 2}, {",", ",", 2}, {".", ".", 2},
                              {"/", "/", 2}, {"", "@SHIFT", 3}, END_ROW};
static const KeyDef ABC4[] = {{"Ctrl", "@CTRL", 2}, {"Alt", "@ALT", 2}, {"123", "@SYM", 2}, {"Fn", "@FN", 2},
                              {"", " ", 8}, {"", "LEFT", 2}, {"", "DOWN", 2}, {"", "UP", 2}, {"", "RIGHT", 2},
                              {"", "@HIDE", 2}, END_ROW};

static const KeyDef SYM1[] = {{"~", "~", 2}, {"1", "1", 2}, {"2", "2", 2}, {"3", "3", 2}, {"4", "4", 2},
                              {"5", "5", 2}, {"6", "6", 2}, {"7", "7", 2}, {"8", "8", 2}, {"9", "9", 2},
                              {"0", "0", 2}, {"`", "`", 2}, {"", "BS", 2}, END_ROW};
static const KeyDef SYM2[] = {{"Tab", "TAB", 2}, {"!", "!", 2}, {"@", "@", 2}, {"#", "#", 2}, {"$", "$", 2},
                              {"%", "%", 2}, {"^", "^", 2}, {"&", "&", 2}, {"*", "*", 2}, {"(", "(", 2},
                              {")", ")", 2}, {"\"", "\"", 2}, {"", "ENTER", 2}, END_ROW};
static const KeyDef SYM3[] = {{"-", "-", 2}, {"_", "_", 2}, {"=", "=", 2}, {"+", "+", 2}, {"[", "[", 2},
                              {"]", "]", 2}, {"{", "{", 2}, {"}", "}", 2}, {"\\", "\\", 2}, {"|", "|", 2},
                              {";", ";", 2}, {":", ":", 2}, {"'", "'", 2}, END_ROW};
static const KeyDef SYM4[] = {{"Ctrl", "@CTRL", 2}, {"Alt", "@ALT", 2}, {"abc", "@ABC", 2}, {"Fn", "@FN", 2},
                              {"", " ", 8}, {"", "LEFT", 2}, {"", "DOWN", 2}, {"", "UP", 2}, {"", "RIGHT", 2},
                              {"", "@HIDE", 2}, END_ROW};

static const KeyDef FN1[] = {{"Esc", "ESC", 2}, {"F1", "F1", 2}, {"F2", "F2", 2}, {"F3", "F3", 2},
                             {"F4", "F4", 2}, {"F5", "F5", 2}, {"F6", "F6", 2}, {"F7", "F7", 2},
                             {"F8", "F8", 2}, {"F9", "F9", 2}, {"F10", "F10", 2}, {"F11", "F11", 2},
                             {"F12", "F12", 2}, END_ROW};
static const KeyDef FN2[] = {{"Tab", "TAB", 2}, {"Ins", "INS", 2}, {"Del", "DEL", 2}, {"Home", "HOME", 2},
                             {"End", "END", 2}, {"PgUp", "PGUP", 2}, {"PgDn", "PGDN", 2}, {"<", "<", 2},
                             {">", ">", 2}, {"?", "?", 2}, {"", "BS", 2}, {"", "ENTER", 4}, END_ROW};
#if PT_LOCK && PT_CLIPBOARD  // every key 2 half units: Shift and Paste gave one each to Lock
static const KeyDef FN3[] = {{"", "@SHIFT", 2}, {",", ",", 2}, {".", ".", 2}, {"/", "/", 2},
                             {"^C", "^C", 2}, {"^D", "^D", 2}, {"^Z", "^Z", 2}, {"Lock", "@LOCK", 2},
                             {"A-", "@FONT-", 2}, {"A+", "@FONT+", 2}, {"Rot", "@ROT", 2},
                             {"Rfsh", "@REFRESH", 2}, {"Paste", "@PASTE", 2}, END_ROW};
#elif PT_LOCK
static const KeyDef FN3[] = {{"", "@SHIFT", 2}, {",", ",", 2}, {".", ".", 2}, {"/", "/", 2},
                             {"^C", "^C", 2}, {"^D", "^D", 2}, {"^Z", "^Z", 2}, {"Lock", "@LOCK", 2},
                             {"A-", "@FONT-", 2}, {"A+", "@FONT+", 2}, {"Rot", "@ROT", 2},
                             {"Rfsh", "@REFRESH", 4}, END_ROW};
#elif PT_CLIPBOARD
static const KeyDef FN3[] = {{"", "@SHIFT", 3}, {",", ",", 2}, {".", ".", 2}, {"/", "/", 2},
                             {"^C", "^C", 2}, {"^D", "^D", 2}, {"^Z", "^Z", 2}, {"A-", "@FONT-", 2},
                             {"A+", "@FONT+", 2}, {"Rot", "@ROT", 2}, {"Rfsh", "@REFRESH", 2},
                             {"Paste", "@PASTE", 3}, END_ROW};
#else
static const KeyDef FN3[] = {{"", "@SHIFT", 3}, {",", ",", 2}, {".", ".", 2}, {"/", "/", 2},
                             {"^C", "^C", 2}, {"^D", "^D", 2}, {"^Z", "^Z", 2}, {"A-", "@FONT-", 2},
                             {"A+", "@FONT+", 2}, {"Rot", "@ROT", 2}, {"Rfsh", "@REFRESH", 5}, END_ROW};
#endif
static const KeyDef FN4[] = {{"Ctrl", "@CTRL", 2}, {"Alt", "@ALT", 2}, {"123", "@SYM", 2}, {"abc", "@ABC", 2},
                             {"", " ", 8}, {"", "LEFT", 2}, {"", "DOWN", 2}, {"", "UP", 2}, {"", "RIGHT", 2},
                             {"", "@HIDE", 2}, END_ROW};

static const KeyDef* const PAGES[3][4] = {{ABC1, ABC2, ABC3, ABC4}, {SYM1, SYM2, SYM3, SYM4}, {FN1, FN2, FN3, FN4}};

void TouchKeyboard::begin(View* view, VTerm* vt, LayoutFn on_layout, CommandFn on_command, LockedFn rotation_locked) {
  view_ = view;
  vt_ = vt;
  on_layout_ = on_layout;
  on_command_ = on_command;
  rotation_locked_ = rotation_locked;
}

int TouchKeyboard::height() const {
  bool portrait = view_->height() > view_->width();
  return portrait ? 4 * 66 : 4 * 55;
}

void TouchKeyboard::show() {
  if (visible_) return;
  visible_ = true;
  for (auto& t : touches_) t = Touch();
  if (on_layout_) on_layout_();
}

void TouchKeyboard::home() {
  page_ = P_ABC;
  for (auto& t : touches_) t = Touch();
  for (auto& m : mods_) m = ModState();
}

void TouchKeyboard::hide() {
  if (!visible_) return;
  visible_ = false;
  for (auto& t : touches_) t = Touch();
  for (auto& m : mods_) m = ModState();
  if (on_layout_) on_layout_();
}

bool TouchKeyboard::key_rect(const Key* key, int& x, int& y, int& w, int& h) const {
  const int W = view_->width(), kb_h = height(), top = view_->height() - kb_h + 2, rh = (kb_h - 2) / 4;
  for (int r = 0; r < 4; ++r) {
    int u = 0;
    for (const KeyDef* k = PAGES[page_][r]; k->action; ++k) {
      if (k == key) {
        x = u * W / 26;
        w = (u + k->w) * W / 26 - x;
        y = top + r * rh;
        h = rh;
        return true;
      }
      u += k->w;
    }
  }
  return false;
}

const TouchKeyboard::Key* TouchKeyboard::key_at(int x, int y, int* row_out) const {
  const int W = view_->width(), kb_h = height(), top = view_->height() - kb_h + 2, rh = (kb_h - 2) / 4;
  if (y < top - 2) return nullptr;
  int r = std::min(3, std::max(0, (y - top) / rh));
  if (row_out) *row_out = r;
  int u = 0;
  for (const KeyDef* k = PAGES[page_][r]; k->action; ++k) {
    int x1 = (u + k->w) * W / 26;
    if (x < x1) return k;
    u += k->w;
  }
  return nullptr;
}

int TouchKeyboard::mod_of(const char* a) const {
  if (!strcmp(a, "@SHIFT")) return M_SHIFT;
  if (!strcmp(a, "@CTRL")) return M_CTRL;
  if (!strcmp(a, "@ALT")) return M_ALT;
  return -1;
}

uint32_t TouchKeyboard::mod_signature() const {
  uint32_t s = page_;
  for (int i = 0; i < M_COUNT; ++i) s = s << 2 | (mods_[i].active() ? 1 : 0) | (mods_[i].locked ? 2 : 0);
  s = s << 1 | (rotation_locked_ && rotation_locked_() ? 1 : 0);
  return s;
}

void TouchKeyboard::draw() {
  if (!visible_) return;
  auto& c = view_->canvas();
  const int W = view_->width(), kb_h = height(), top = view_->height() - kb_h;
  c.fillRect(0, top, W, kb_h, c.color888(255, 255, 255));
  c.fillRect(0, top, W, 2, c.color888(0, 0, 0));
  view_->mark_dirty(0, top, W, kb_h, true);
  for (int r = 0; r < 4; ++r)
    for (const KeyDef* k = PAGES[page_][r]; k->action; ++k) draw_key(k, false);
  drawn_sig_ = mod_signature();
}

void TouchKeyboard::draw_key(const Key* key, bool pressed) {
  const KeyDef* k = key;
  int x, y, w, h;
  if (!key_rect(key, x, y, w, h)) return;
  auto& c = view_->canvas();
  const uint32_t black = c.color888(0, 0, 0), white = c.color888(255, 255, 255);
  int m = mod_of(k->action);
  bool locked = (m >= 0 && mods_[m].locked) || (!strcmp(k->action, "@ROT") && rotation_locked_ && rotation_locked_());
  bool inv = pressed || locked || (m >= 0 && mods_[m].active());
  c.fillRect(x, y, w, h, white);
  int bx = x + 3, by = y + 3, bw = w - 6, bh = h - 6;
  if (inv) {
    c.fillRoundRect(bx, by, bw, bh, 6, black);
  } else {
    c.drawRoundRect(bx, by, bw, bh, 6, black);
    c.drawRoundRect(bx + 1, by + 1, bw - 2, bh - 2, 5, black);
  }
  uint32_t fg = inv ? white : black;
  if (locked) c.fillRect(bx + bw / 4, by + bh - 6, bw / 2, 3, white);  // "locked" bar
  draw_label(key, bx, by, bw, bh, fg);
  view_->mark_dirty(x, y, w, h, true);
}

void TouchKeyboard::draw_label(const Key* key, int x, int y, int w, int h, uint32_t fg) {
  const KeyDef* k = key;
  auto& c = view_->canvas();
  const char* a = k->action;
  int cx = x + w / 2, cy = y + h / 2;
  int s = std::min(w, h) / 2;  // icon scale
  if (!strcmp(a, "LEFT") || !strcmp(a, "RIGHT") || !strcmp(a, "UP") || !strcmp(a, "DOWN")) {
    int d = s * 2 / 5;
    if (a[0] == 'L') c.fillTriangle(cx - d, cy, cx + d, cy - d, cx + d, cy + d, fg);
    else if (a[0] == 'R') c.fillTriangle(cx + d, cy, cx - d, cy - d, cx - d, cy + d, fg);
    else if (a[0] == 'U') c.fillTriangle(cx, cy - d, cx - d, cy + d, cx + d, cy + d, fg);
    else c.fillTriangle(cx, cy + d, cx - d, cy - d, cx + d, cy - d, fg);
    return;
  }
  if (!strcmp(a, "BS")) {  // pentagon pointing left with an x
    int hw = s * 3 / 5, hh = s * 2 / 5;
    int l = cx - hw, r = cx + hw;
    for (int t = 0; t < 2; ++t) {
      c.drawLine(l + t, cy, l + hh + t, cy - hh, fg);
      c.drawLine(l + t, cy, l + hh + t, cy + hh, fg);
    }
    c.drawFastHLine(l + hh, cy - hh, r - l - hh, fg);
    c.drawFastHLine(l + hh, cy - hh + 1, r - l - hh, fg);
    c.drawFastHLine(l + hh, cy + hh, r - l - hh, fg);
    c.drawFastHLine(l + hh, cy + hh - 1, r - l - hh, fg);
    c.drawFastVLine(r, cy - hh, 2 * hh + 1, fg);
    c.drawFastVLine(r - 1, cy - hh, 2 * hh + 1, fg);
    int xc = (l + hh + r) / 2, e = hh / 2;
    c.drawWideLine(xc - e, cy - e, xc + e, cy + e, 1.0f, fg);
    c.drawWideLine(xc - e, cy + e, xc + e, cy - e, 1.0f, fg);
    return;
  }
  if (!strcmp(a, "ENTER")) {  // return arrow
    int hw = s * 3 / 5, hh = s * 2 / 5;
    c.drawWideLine(cx + hw, cy - hh, cx + hw, cy + hh / 2, 1.2f, fg);
    c.drawWideLine(cx + hw, cy + hh / 2, cx - hw + 4, cy + hh / 2, 1.2f, fg);
    c.fillTriangle(cx - hw, cy + hh / 2, cx - hw + hh / 1 + 2, cy + hh / 2 - hh * 2 / 3, cx - hw + hh + 2,
                   cy + hh / 2 + hh * 2 / 3, fg);
    return;
  }
  if (!strcmp(a, "@SHIFT")) {  // outlined up arrow
    int d = s * 2 / 5;
    for (int t = 0; t < 2; ++t) {
      c.drawTriangle(cx, cy - d - t, cx - d - t, cy + t, cx + d + t, cy + t, fg);
      c.drawRect(cx - d / 2 - t, cy, d + 2 * t, d + t, fg);
    }
    c.fillRect(cx - d / 2 + 2, cy - 1, d - 4, 3, mods_[M_SHIFT].active() ? c.color888(0, 0, 0) : c.color888(255, 255, 255));
    return;
  }
  if (!strcmp(a, "@HIDE")) {  // chevron down under a bar
    int d = s * 2 / 5;
    c.drawWideLine(cx - d, cy - d / 3, cx, cy + d * 2 / 3, 1.3f, fg);
    c.drawWideLine(cx, cy + d * 2 / 3, cx + d, cy - d / 3, 1.3f, fg);
    c.fillRect(cx - d, cy - d, 2 * d + 1, 2, fg);
    return;
  }
  if (!strcmp(a, " ")) {  // space bar: a small bracket
    int d = std::min(w / 4, s);
    c.drawFastHLine(cx - d, cy + s / 4, 2 * d, fg);
    c.drawFastHLine(cx - d, cy + s / 4 - 1, 2 * d, fg);
    c.drawFastVLine(cx - d, cy + s / 4 - 6, 6, fg);
    c.drawFastVLine(cx + d - 1, cy + s / 4 - 6, 6, fg);
    return;
  }
  char buf[8];
  const char* label = k->label;
  if (page_ == P_ABC && mods_[M_SHIFT].active() && label[0] && !label[1] && islower((unsigned char)label[0])) {
    buf[0] = (char)toupper((unsigned char)label[0]);
    buf[1] = 0;
    label = buf;
  }
  bool single = label[0] && !label[1];
  c.setTextDatum(textdatum_t::middle_center);
  c.setTextColor(fg);
  c.setFont(single ? &fonts::FreeSansBold12pt7b : &fonts::FreeSans9pt7b);
  if (!single && c.textWidth(label) > w - 4) c.setFont(&fonts::Font2);
  c.drawString(label, cx, cy + 1);
  c.setTextDatum(textdatum_t::top_left);
}

// A finger went down at panel coordinates (px, py).
void TouchKeyboard::touch_down(int id, int px, int py) {
  for (auto& t : touches_) if (t.id == id) return;
  Touch* tt = nullptr;
  for (auto& t : touches_) if (t.id < 0 && !tt) tt = &t;
  if (!tt) return;
  int x, y;
  view_->panel_to_canvas(px, py, x, y);
  const uint32_t now = millis();
  *tt = Touch();
  tt->id = id;
  tt->down_ms = now;
  tt->next_repeat = now + REPEAT_DELAY_MS;
  if (visible_ && y >= view_->height() - height()) {
    tt->key = key_at(x, y);
    if (tt->key) press(tt->key);
  } else {  // the terminal: a drag scrolls, a long press selects, a tap may bring the keyboard up
    tt->term = true;
    tt->x0 = tt->cx = x;
    tt->y0 = tt->last_y = tt->cy = y;
  }
}

void TouchKeyboard::touch_move(int id, int px, int py) {
  for (auto& t : touches_) {
    if (t.id != id || !t.term) continue;
    int x, y;
    view_->panel_to_canvas(px, py, x, y);
    t.cx = x;
    t.cy = y;
    if (t.selecting) {
      if (on_select_) on_select_(1, x, y);
      return;
    }
    if (abs(y - t.y0) > 16 || abs(x - t.x0) > 16) t.moved = true;
    const int step = std::max(24, view_->font()->h);  // one line per cell height of travel
    while (y - t.last_y >= step) { t.last_y += step; if (on_scroll_) on_scroll_(1); }
    while (t.last_y - y >= step) { t.last_y -= step; if (on_scroll_) on_scroll_(-1); }
    return;
  }
}

void TouchKeyboard::touch_up(int id, bool hw_keyboard) {
  for (auto& t : touches_) {
    if (t.id != id) continue;
    Touch tt = t;
    t = Touch();
    uint32_t held = millis() - tt.down_ms;
    if (tt.key) release(tt.key, held);
    if (tt.selecting) {
      if (on_select_) on_select_(2, tt.cx, tt.cy);
      return;
    }
    // A tap on the terminal shows the keyboard; with a BBQ20KBD plugged in it takes a double tap
    // (a stray touch on the slider must not shrink the terminal).
    if (tt.term && !tt.moved && !visible_) {
      uint32_t now = millis();
      if (!hw_keyboard || now - last_tap_ms_ < DOUBLE_TAP_SHOW_MS) show();
      last_tap_ms_ = now;
    }
    return;
  }
}

void TouchKeyboard::inject(int px, int py, int state) {
  constexpr int ID = 100;  // not a real touch id: exempt from the "vanished" check
  if (state == 1) {
    touch_up(ID, false);  // a lost "up" must not leave the slot stuck
    touch_down(ID, px, py);
  } else if (state == 2) {
    touch_move(ID, px, py);
  } else {
    touch_up(ID, false);
  }
  if (visible_ && mod_signature() != drawn_sig_) draw();
}

void TouchKeyboard::poll(bool hw_keyboard) {
  const uint32_t now = millis();
  int n = M5.Touch.getCount();
  bool present[5] = {false, false, false, false, false};
  for (int i = 0; i < n; ++i) {
    const auto& t = M5.Touch.getDetail(i);
    if (t.wasPressed()) touch_down(t.id, t.x, t.y);
    else if (t.wasReleased()) touch_up(t.id, hw_keyboard);
    else if (t.isPressed()) touch_move(t.id, t.x, t.y);
    if (t.isPressed())
      for (int s = 0; s < 5; ++s) if (touches_[s].id == t.id) present[s] = true;
  }
  // A finger resting on the terminal without moving: start a selection there.
  for (auto& tt : touches_) {
    if (on_select_ && tt.id >= 0 && tt.term && !tt.moved && !tt.selecting && now - tt.down_ms >= SELECT_HOLD_MS) {
      tt.selecting = true;
      if (on_select_) on_select_(0, tt.cx, tt.cy);
    }
  }
  // Touches that vanished without a release report: treat as released.
  for (int s = 0; s < 5; ++s)
    if (touches_[s].id >= 0 && touches_[s].id < 100 && !present[s]) touch_up(touches_[s].id, hw_keyboard);
  if (!visible_) return;
  // Auto-repeat for ordinary keys.
  for (auto& tt : touches_) {
    if (tt.id < 0 || !tt.key) continue;
    const Key* k = tt.key;
    if (is_func(k->action) || mod_of(k->action) >= 0) continue;
    if ((int32_t)(now - tt.next_repeat) >= 0) {
      tt.next_repeat = now + REPEAT_MS;
      send(k->action);
    }
  }
  if (visible_ && mod_signature() != drawn_sig_) draw();
}

void TouchKeyboard::press(const Key* key) {
  const KeyDef* k = key;
  int m = mod_of(k->action);
  if (m >= 0) {
    ModState& s = mods_[m];
    s.held = true;
    s.used = false;
    s.down_ms = millis();
    if (mod_signature() != drawn_sig_) draw();
    return;
  }
  draw_key(key, true);
  if (!is_func(k->action)) send(k->action);
}

void TouchKeyboard::release(const Key* key, uint32_t held_ms) {
  const KeyDef* k = key;
  const uint32_t now = millis();
  int m = mod_of(k->action);
  if (m >= 0) {
    ModState& s = mods_[m];
    s.held = false;
    if (!s.used) {
      if (held_ms >= LONG_PRESS_MS) {  // long press: lock (or unlock)
        s.locked = !s.locked;
        s.oneshot = false;
      } else if (s.locked) {           // tap on a locked modifier: off
        s.locked = false;
        s.oneshot = false;
      } else if (s.oneshot && now - s.last_tap < DOUBLE_TAP_MS) {  // double tap: lock
        s.oneshot = false;
        s.locked = true;
      } else {
        s.oneshot = !s.oneshot;
      }
      s.last_tap = now;
    }
    if (mod_signature() != drawn_sig_) draw();
    return;
  }
  const char* a = k->action;
  if (!is_func(a)) {
    draw_key(key, false);
    return;
  }
  if (!strcmp(a, "@HIDE")) { hide(); return; }
  if (!strcmp(a, "@SYM")) page_ = P_SYM;
  else if (!strcmp(a, "@FN")) page_ = P_FN;
  else if (!strcmp(a, "@ABC")) page_ = P_ABC;
  else if (on_command_) {
    draw_key(key, false);
    if (!strcmp(a, "@REFRESH")) on_command_(CMD_REFRESH);
    else if (!strcmp(a, "@FONT-")) on_command_(CMD_FONT_SMALLER);
    else if (!strcmp(a, "@FONT+")) on_command_(CMD_FONT_BIGGER);
    else if (!strcmp(a, "@ROT")) on_command_(CMD_ROTATION_LOCK);
    else if (!strcmp(a, "@PASTE")) on_command_(CMD_PASTE);
    else if (!strcmp(a, "@LOCK")) on_command_(CMD_LOCK);
    return;
  }
  draw();
}

void TouchKeyboard::send(const char* a) {
  bool shift = mods_[M_SHIFT].active(), ctrl = mods_[M_CTRL].active(), alt = mods_[M_ALT].active();
  VTermModifier alt_only = alt ? VTERM_MOD_ALT : VTERM_MOD_NONE;
  struct Tok { const char* name; VTermKey key; };
  static const Tok toks[] = {
      {"ESC", VTERM_KEY_ESCAPE}, {"TAB", VTERM_KEY_TAB},   {"ENTER", VTERM_KEY_ENTER},
      {"BS", VTERM_KEY_BACKSPACE}, {"DEL", VTERM_KEY_DEL}, {"INS", VTERM_KEY_INS},
      {"UP", VTERM_KEY_UP},      {"DOWN", VTERM_KEY_DOWN}, {"LEFT", VTERM_KEY_LEFT},
      {"RIGHT", VTERM_KEY_RIGHT}, {"HOME", VTERM_KEY_HOME}, {"END", VTERM_KEY_END},
      {"PGUP", VTERM_KEY_PAGEUP}, {"PGDN", VTERM_KEY_PAGEDOWN},
  };
  int vmod = (shift ? VTERM_MOD_SHIFT : 0) | (ctrl ? VTERM_MOD_CTRL : 0) | (alt ? VTERM_MOD_ALT : 0);
  bool done = false;
  if (a[0] == '^' && a[1]) {
    vterm_keyboard_unichar(vt_, (uint32_t)(a[1] & 0x1F), alt_only);
    done = true;
  }
  for (int i = 0; !done && i < (int)(sizeof(toks) / sizeof(toks[0])); ++i) {
    if (!strcmp(a, toks[i].name)) {
      VTermKey key = toks[i].key;
      // Enter, Backspace and Esc are plain characters: with Shift or Ctrl libvterm would send them
      // as CSI-u sequences, which shells and the console do not read (Enter "did nothing" while
      // Shift was on for capitals).
      bool literal = key == VTERM_KEY_ENTER || key == VTERM_KEY_BACKSPACE || key == VTERM_KEY_ESCAPE;
      vterm_keyboard_key(vt_, key, literal ? alt_only : (VTermModifier)vmod);
      done = true;
    }
  }
  if (!done && a[0] == 'F' && isdigit((unsigned char)a[1])) {
    vterm_keyboard_key(vt_, (VTermKey)VTERM_KEY_FUNCTION(atoi(a + 1)), (VTermModifier)vmod);
    done = true;
  }
  if (!done) {
    uint32_t cp = (uint8_t)a[0];
    if (shift && cp >= 'a' && cp <= 'z') cp -= 32;
    char u = (char)toupper((int)cp);
    if (ctrl && ((u >= '@' && u <= '_') || u == ' ' || u == '?')) {
      // Classic control characters (libvterm would send CSI-u for some of them).
      uint32_t code = u == '?' ? 0x7F : u == ' ' ? 0 : (uint32_t)(u & 0x1F);
      vterm_keyboard_unichar(vt_, code, alt_only);
    } else {
      vterm_keyboard_unichar(vt_, cp, (VTermModifier)((ctrl ? VTERM_MOD_CTRL : 0) | (alt ? VTERM_MOD_ALT : 0)));
    }
  }
  for (auto& s : mods_) {
    if (s.held) s.used = true;
    s.oneshot = false;
  }
}

}  // namespace term
