// Screen lock (PT_LOCK): a PIN or a password asked for at boot (before WiFi starts) and by
// "lock now" / the Lock key on the touch keyboard's Fn page.
//
// The passcode itself is never stored: NVS holds its type, a random 16-byte salt and an iterated
// SHA-256 of salt + passcode (ROUNDS rounds, a few hundred ms on the ESP32-S3), compared in
// constant time. Wrong attempts are counted iPhone-style: 5 are free, then each one locks the
// screen for 1, 5, 15 and from then on 60 minutes. The clock cannot be trusted before NTP, so a
// lockout is counted down while the device runs; the seconds left are saved every 10 s and at
// power off, and the attempt is counted before it is checked, so neither a reboot nor a power cut
// shortens anything.
#pragma once

#include <Arduino.h>

#include "features.h"

#if PT_LOCK
#include "view.h"

namespace term {
namespace lock {

enum Type : uint8_t { NONE = 0, PIN = 1, PASSWORD = 2 };
enum Result : uint8_t { OK, WRONG, LOCKED_OUT };

constexpr int FREE_FAILS = 5;  // wrong attempts in a row before the lockouts start

bool enabled();  // on, and a passcode is set
Type type();     // of the stored passcode (NONE = none set)
void set_enabled(bool on);
const char* type_name(Type t);  // "PIN" / "password"
int min_len(Type t);
int max_len(Type t);
// PIN: 4-16 digits; password: 6-32 letters and digits, at least one letter.
bool valid(Type t, const String& code, String& err);
bool set_passcode(Type t, const String& code);  // stores type + salt + hash
void clear();  // forgets the passcode, the switch and the attempt counters
// Checks a passcode, counting failures and starting lockouts (LOCKED_OUT: still waiting, not checked).
Result attempt(const String& code);
int failures();               // wrong attempts in a row
int attempts_left();          // wrong attempts until one starts a lockout (0: every one does)
uint32_t next_lockout();      // seconds the next wrong attempt locks for (0 = none)
uint32_t wait_left();         // lockout seconds still to wait
void tick();                  // counts the lockout down; call often
void save();                  // writes the lockout seconds left now (power off)
uint32_t last_check_ms();     // how long the last hash took (0 = none yet)
String mmss(uint32_t s);      // "4:59", "1:00:00"
void wipe(String& s);         // overwrite a passcode in memory

}  // namespace lock

// The lock screen. PIN: a full-screen keypad read straight from the touch panel (the touch keyboard
// is off, as for the reader). Password: the touch keyboard stays, with a masked field above it.
// Keys from every input source (USB serial, the touch keyboard, a BBQ20KBD) type into it too.
class LockScreen {
 public:
  void begin(View* view) { view_ = view; }
  void start(bool pad);     // a fresh entry; pad = the PIN keypad
  bool pad() const { return pad_; }
  // Draws the whole lock screen between y = top and y = bottom (after the layout changed).
  void draw(int top, int bottom);
  bool keys(const char* buf, int n);  // typed keys; true = unlocked
  bool poll_touch();                  // the keypad (after M5.update()); true = unlocked
  // Simulated touch (USB serial test hook), panel coordinates; state 0 up, 1 down, 2 move.
  void inject(int px, int py, int state);
  void tick();  // lockout countdown and its message, once a second

 private:
  struct Box {
    int x, y, w, h;
    Box(int x_ = 0, int y_ = 0, int w_ = 0, int h_ = 0) : x(x_), y(y_), w(w_), h(h_) {}
  };
  bool touch(int px, int py, int state);  // panel coordinates; true = unlocked
  bool button(int b);                     // keypad button pressed; true = unlocked
  bool submit();
  void type_char(char c);
  void erase();
  String message() const;
  void draw_info();
  void draw_entry();
  void draw_message();
  void draw_button(int b, bool pressed);
  Box button_box(int b) const;
  int button_at(int x, int y) const;
  int entry_y() const { return info_.y + info_.h * 60 / 100; }
  int message_y() const { return info_.y + info_.h * 82 / 100; }

  View* view_ = nullptr;
  bool pad_ = true;
  String entry_;
  bool wrong_ = false;      // the last attempt was wrong (shown until the next one)
  bool short_ = false;      // too short to be the passcode (not counted as an attempt)
  bool checking_ = false;
  bool waiting_ = false;    // a lockout was running at the last tick
  int esc_ = 0;             // escape-sequence state (arrow keys etc. are ignored)
  int pressed_ = -1;        // keypad button under the finger
  bool pressed_real_ = false;  // ... a real finger (not a simulated touch)
  String shown_msg_;
  Box info_, pad_box_;
  struct Ev { int16_t x, y; uint8_t state; };
  Ev inj_[8];
  uint8_t inj_head_ = 0, inj_tail_ = 0;
};

}  // namespace term
#endif  // PT_LOCK
