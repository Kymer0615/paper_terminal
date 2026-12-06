// On-screen keyboard for the PaperS3 touch panel (hidden while a BBQ20KBD is plugged in, in builds
// with PT_BBQ20KBD).
//
// It takes the bottom of the screen (4 rows of keys) and the terminal shrinks to the rows above
// it, so the line being typed stays visible. Three pages: letters, digits/symbols, and F-keys /
// navigation; together they cover every key of a PC keyboard that a terminal can use.
//
// Modifiers (Shift, Ctrl, Alt): tap = applies to the next key, double tap or long press = locked
// until tapped again, and holding one while touching other keys with another finger = combo.
// Keys go out through libvterm's keyboard encoder.
#pragma once

#include <Arduino.h>

#include "view.h"
#include "vterm/vterm.h"

namespace term {

class TouchKeyboard {
 public:
  struct Key {
    const char* label;
    const char* action;  // character, key token, "^X" control character or "@..." keyboard function
    uint8_t w;           // width in half units (a row is 26 half units)
  };
  using LayoutFn = void (*)();  // keyboard shown/hidden: the terminal must re-layout
  // Extra functions on the Fn page.
  enum Command : uint8_t { CMD_REFRESH, CMD_FONT_SMALLER, CMD_FONT_BIGGER, CMD_ROTATION_LOCK, CMD_PASTE, CMD_LOCK };
  using CommandFn = void (*)(Command c);
  using LockedFn = bool (*)();  // rotation lock state, for the key's look

  void begin(View* view, VTerm* vt, LayoutFn on_layout, CommandFn on_command, LockedFn rotation_locked);
  // Vertical drags on the terminal area: `lines` > 0 = towards older content (finger moving down).
  using ScrollFn = void (*)(int lines);
  void set_scroll_handler(ScrollFn fn) { on_scroll_ = fn; }
  // Long press on the terminal, then drag: text selection (phase 0 start, 1 move, 2 lift),
  // canvas coordinates.
  using SelectFn = void (*)(int phase, int x, int y);
  void set_select_handler(SelectFn fn) { on_select_ = fn; }
  // Call often (after M5.update()). `hw_keyboard`: a BBQ20KBD is connected, so a stray touch
  // must not pop the keyboard up (it then needs a double tap). Always false without PT_BBQ20KBD.
  void poll(bool hw_keyboard);
  // Simulated touch (USB serial test hook), panel coordinates; state 0 up, 1 down, 2 move.
  void inject(int px, int py, int state);

  void show();
  void hide();
  void home();  // back to the letters page, modifiers off (redrawn with the next draw())
  bool visible() const { return visible_; }
  // Height it takes at the bottom of the screen when visible (depends on the orientation).
  int height() const;
  // Redraws the whole keyboard (after the view was cleared or re-laid out).
  void draw();

 private:
  enum Mod : uint8_t { M_SHIFT, M_CTRL, M_ALT, M_COUNT };
  enum Page : uint8_t { P_ABC, P_SYM, P_FN, P_COUNT };
  struct ModState {
    bool held = false, used = false, oneshot = false, locked = false;
    uint32_t down_ms = 0, last_tap = 0;
    bool active() const { return held || oneshot || locked; }
  };
  struct Touch {
    int id = -1;
    const Key* key = nullptr;
    uint32_t down_ms = 0, next_repeat = 0;
    bool term = false, moved = false;  // on the terminal area: scroll gesture / tap
    bool selecting = false;            // ... or a long press that turned into a selection
    int x0 = 0, y0 = 0, last_y = 0;    // canvas coordinates
    int cx = 0, cy = 0;                // latest position
  };

  const Key* key_at(int x, int y, int* row_out = nullptr) const;
  bool key_rect(const Key* k, int& x, int& y, int& w, int& h) const;
  void draw_key(const Key* k, bool pressed);
  void draw_label(const Key* k, int x, int y, int w, int h, uint32_t fg);
  void touch_down(int id, int px, int py);
  void touch_move(int id, int px, int py);
  void touch_up(int id, bool hw_keyboard);
  void press(const Key* k);
  void release(const Key* k, uint32_t held_ms);
  void send(const char* action);
  int mod_of(const char* action) const;
  uint32_t mod_signature() const;

  View* view_ = nullptr;
  VTerm* vt_ = nullptr;
  LayoutFn on_layout_ = nullptr;
  CommandFn on_command_ = nullptr;
  LockedFn rotation_locked_ = nullptr;
  uint32_t drawn_sig_ = 0;
  bool visible_ = false;
  Page page_ = P_ABC;
  ModState mods_[M_COUNT];
  Touch touches_[5];
  ScrollFn on_scroll_ = nullptr;
  SelectFn on_select_ = nullptr;
  uint32_t last_tap_ms_ = 0;
};

}  // namespace term
