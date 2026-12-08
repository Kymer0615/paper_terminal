// PaperTerminal: standalone SSH terminal on the M5Stack PaperS3.
//
// WiFi + libssh + libvterm, drawn on the e-ink panel through the optimised PaperEPD driver.
// Input: the on-screen touch keyboard, USB serial (host/ptkeys.py on a computer) and, when built
// with PT_BBQ20KBD, a BBQ20KBD over I2C (the touch keyboard then hides while it is plugged in).
// The screen follows the IMU (portrait / landscape) unless the rotation is locked.

#include <M5Unified.h>
#include <WiFi.h>
#include <driver/gpio.h>
#include <esp_sleep.h>
#include <esp_wifi.h>
#include <esp_heap_caps.h>
#include <mbedtls/platform.h>
#include <libssh_esp32.h>
#include <lgfx/v1/platforms/esp32/Panel_EPD.hpp>

#include "../epd/paper_epd.h"
#include "features.h"
#include "console.h"
#if PT_BBQ20KBD
#include "keyboard.h"
#include "keymap.h"
#endif
#include "ssh.h"
#include "store.h"
#if PT_LOCK
#include "lock.h"
#endif
#include "usblog.h"
#include "touchkbd.h"
#include "statusbar.h"
#include "pomodoro.h"
#include "power.h"
#include "clipboard.h"
#include "view.h"
#include "vt.h"
#include "wifi_join.h"

#if !defined(CONFIG_SPIRAM_MODE_OCT)
#error "PaperS3 needs the OPI PSRAM build (memory_type = qio_opi)"
#endif

using namespace term;

static lgfx::PaperEPD g_epd;
static volatile bool g_shot_requested = false;
static View g_view;
static Vt g_vt;
static SshClient g_ssh;
static Console g_console;
#if PT_BBQ20KBD
static Keymap g_keymap;
static Keyboard g_kbd;
#endif
static TouchKeyboard g_touch;
static StatusBar g_bar;
static esp_reset_reason_t g_reset_reason;  // see setup(): the power button
static bool g_power_key = false;
static int g_font = 0;        // index into font_list(), smallest first
static int g_rot_setting = -1;  // -1 = follow the IMU, 0..3 fixed
static Orient g_imu_orient = O_LAND;
static String g_term_out;  // bytes from libvterm's keyboard encoder / query replies, dispatched in the loop
static String g_ssh_end_reason;
static bool g_debug_timing = true;  // log slow UI loop iterations to USB serial
static bool g_fullscreen = false;   // a console page (the viewer) reads the touches itself
#if PT_LOCK
static LockScreen g_lock;
static bool g_locked = false;              // the lock screen is up: nothing else gets input
static bool g_boot_locked = false;         // locked at boot: WiFi and the console wait for the passcode
static bool g_lock_key = false;            // Lock on the Fn page, handled in the UI loop
#endif

// Terminal bell -> the PaperS3 buzzer, like a Mac terminal's alert sound (rate-limited).
static bool g_bell_on = true;
static void on_bell() {
  static uint32_t last = 0;
  uint32_t now = millis();
  if (!g_bell_on || now - last < 200) return;
  last = now;
  M5.Speaker.tone(2200, 60);
}

// Reads exactly n bytes from USB serial (for the framed commands below).
static bool serial_read_exact(uint8_t* buf, size_t n, uint32_t timeout_ms) {
  uint32_t start = millis();
  for (size_t i = 0; i < n;) {
    int c = Serial.read();
    if (c >= 0) { buf[i++] = (uint8_t)c; continue; }
    if (millis() - start > timeout_ms) return false;
    vTaskDelay(1);
  }
  return true;
}

// A hardware keyboard is plugged in (always false without PT_BBQ20KBD).
static bool hw_keyboard() {
#if PT_BBQ20KBD
  return g_kbd.connected();
#else
  return false;
#endif
}

#if PT_BBQ20KBD
static volatile bool g_menu_requested = false;
static void on_menu() { g_menu_requested = true; }

// "\0M" + u32 length + key map text: store it (length 0 = back to the default).
static void receive_keymap() {
  uint8_t len_b[4];
  if (!serial_read_exact(len_b, 4, 1000)) return;
  uint32_t len = len_b[0] | len_b[1] << 8 | len_b[2] << 16 | (uint32_t)len_b[3] << 24;
#if PT_LOCK
  if (g_locked) {  // nothing changes behind the lock screen (the payload is still read, not typed)
    if (len <= 3800) { std::unique_ptr<uint8_t[]> skip(new uint8_t[len + 1]); serial_read_exact(skip.get(), len, 3000); }
    Serial.print("PTKEYMAP ERROR locked\r\n");
    return;
  }
#endif
  if (len == 0) {
    store::set_keymap("");
    g_keymap.load_default();
    Serial.print("PTKEYMAP OK default\r\n");
    return;
  }
  if (len > 3800) { Serial.print("PTKEYMAP ERROR too large\r\n"); return; }
  String text;
  text.reserve(len);
  std::unique_ptr<uint8_t[]> buf(new uint8_t[len + 1]);
  if (!serial_read_exact(buf.get(), len, 3000)) { Serial.print("PTKEYMAP ERROR timeout\r\n"); return; }
  buf[len] = 0;
  String err;
  Keymap test;
  if (!test.load((const char*)buf.get(), err)) { Serial.printf("PTKEYMAP ERROR %s\r\n", err.c_str()); return; }
  if (!store::set_keymap(String((const char*)buf.get()))) { Serial.print("PTKEYMAP ERROR storage\r\n"); return; }
  g_keymap.load((const char*)buf.get(), err);
  Serial.printf("PTKEYMAP OK %d entries\r\n", g_keymap.entries());
}
#endif

// Keys from USB serial (host/ptkeys.py). A NUL starts a developer hook: "\0S" screenshot
// (host/ptshot.py), "\0T<x16><y16><state>" simulated touch; with PT_BBQ20KBD also
// "\0K<raw><state>" simulated BBQ20KBD event and "\0M..." key map upload. "\0" + anything else is
// a NUL key (Ctrl-@).
static int read_keys(char* buf, size_t len) {
  int n = 0;
  static bool nul = false;
  while (n < (int)len && Serial.available() > 0) {
    char c = (char)Serial.read();
    if (nul) {
      nul = false;
      if (c == 'S') { g_shot_requested = true; continue; }
#if PT_BBQ20KBD
      if (c == 'K') {
        uint8_t ev[2];
        if (serial_read_exact(ev, 2, 200)) g_kbd.raw_event(ev[0], ev[1]);
        continue;
      }
      if (c == 'M') { receive_keymap(); continue; }
#endif
      if (c == 'T') {  // simulated touch: u16 x, u16 y (panel coordinates), u8 0 up / 1 down / 2 move
        uint8_t ev[5];
        if (!serial_read_exact(ev, 5, 200)) continue;
#if PT_LOCK
        if (g_locked && g_fullscreen) {  // the PIN keypad
          g_lock.inject(ev[0] | ev[1] << 8, ev[2] | ev[3] << 8, ev[4]);
          continue;
        }
#endif
        g_touch.inject(ev[0] | ev[1] << 8, ev[2] | ev[3] << 8, ev[4]);
        continue;
      }
      buf[n++] = 0;
      if (n == (int)len) break;
    }
    if (c == 0) { nul = true; continue; }
    buf[n++] = c;
  }
  return n;
}

// Every input source, as bytes for the session / console: USB serial keys, then the touch keyboard
// (and the BBQ20KBD), encoded by libvterm into g_term_out together with replies to terminal
// queries. Also used by the console while it blocks (password prompt, host key question).
static void send_screenshot();

static int read_input(char* buf, size_t len) {
  int n = read_keys(buf, len);
  if (g_shot_requested) {  // also while the console blocks or a full-screen page (view) is open
    g_shot_requested = false;
    send_screenshot();
  }
  M5.update();
#if PT_BBQ20KBD
  g_kbd.poll();
#endif
  if (!g_fullscreen) g_touch.poll(hw_keyboard());
  if (n > 0 || M5.Touch.getCount() > 0) g_view.note_input();  // typing or touching: no 16-gray redraw yet
  if (g_term_out.length() && n < (int)len) {
    int m = std::min<int>(len - n, g_term_out.length());
    memcpy(buf + n, g_term_out.c_str(), m);
    g_term_out.remove(0, m);
    n += m;
  }
  return n;
}

// ---------------------------------------------------------------------------
// Layout: orientation, font, touch keyboard -> terminal grid

static Orient wanted_orientation() {
  if (hw_keyboard()) return O_LAND;  // the BBQ20KBD slider is landscape
  if (g_rot_setting >= 0) return (Orient)g_rot_setting;
  return g_imu_orient;
}

static void relayout() {
  int n;
  const Font* const* all = font_list(n);
  g_font = std::max(0, std::min(g_font, n - 1));
  Orient o = wanted_orientation();
  bool rotated = o != g_view.orientation();
  g_view.set_orientation(o);
  g_view.set_font(all[g_font]);
  g_view.fill(255);
  g_view.set_term_area(g_bar.height(), g_view.height() - (g_touch.visible() ? g_touch.height() : 0));
  g_bar.draw();
  g_vt.resize(g_view.rows(), g_view.cols());
  if (g_ssh.is_open()) g_ssh.resize(g_view.cols(), g_view.rows());
#if PT_LOCK
  if (g_locked) {  // the lock screen instead of the terminal (the PIN keypad takes the keyboard's place too)
    bool kb = !g_lock.pad() && g_touch.visible();
    if (kb) g_touch.draw();
    g_lock.draw(g_bar.height(), g_view.height() - (kb ? g_touch.height() : 0));
    if (rotated) g_view.clean_refresh();
    return;
  }
#endif
  if (g_fullscreen) return;  // the viewer turned the screen: it redraws itself, the terminal comes later
  g_touch.draw();
  g_vt.render();
  if (rotated) g_view.clean_refresh();
}

static void on_touch_layout() { relayout(); }

// ---------------------------------------------------------------------------
// Clipboard

#if PT_CLIPBOARD
namespace term {
String& clipboard() {
  static String clip;
  return clip;
}

void paste_clipboard() {
  if (!clipboard().length()) { on_bell(); return; }
  g_vt.paste(clipboard());  // keys for the session / console, through g_term_out
}
}  // namespace term

static void on_clipboard(const String& text) {  // OSC 52 from the host
  clipboard() = text;
  M5.Speaker.tone(3000, 30);
}

// Long press + drag on the terminal: select cells, copy on lift.
static void on_touch_select(int phase, int x, int y) {
#if PT_LOCK
  if (g_locked) return;
#endif
  static VTermPos anchor;
  VTermPos p;
  g_view.cell_at(x, y, p.row, p.col);
  if (phase == 0) anchor = p;
  if (phase < 2) {
    g_vt.select(anchor, p);
    return;
  }
  String text = g_vt.selection_text();
  g_vt.clear_selection();
  if (text.length()) {
    clipboard() = text;
    M5.Speaker.tone(3000, 30);
  }
}
#endif  // PT_CLIPBOARD

// Vertical drag on the terminal: lines > 0 = towards older content.
static void on_touch_scroll(int lines) {
#if PT_LOCK
  if (g_locked) return;
#endif
  if (g_vt.mouse_reporting()) {
    g_vt.wheel(lines);  // the app scrolls itself (yazi, tmux/byobu, less --mouse, vim mouse=a)
  } else if (g_vt.altscreen()) {
    for (int i = 0; i < abs(lines); ++i)  // full-screen app without mouse support (less, man)
      vterm_keyboard_key(g_vt.vterm(), lines > 0 ? VTERM_KEY_UP : VTERM_KEY_DOWN, VTERM_MOD_NONE);
  } else {
    g_vt.scroll_view(lines);  // the shell: page back through the local scrollback
  }
}

// The stored size is the cell width, so it survives builds with a different set of sizes.
static int font_index_for_width(int cell_w) {
  int n;
  const Font* const* all = font_list(n);
  for (int i = 0; i < n; ++i) if (all[i]->w == cell_w) return i;
  return -1;
}

static bool step_font(int step, int cell_w) {
  int n;
  const Font* const* all = font_list(n);
  int f = g_font;
  if (cell_w > 0) {
    f = font_index_for_width(cell_w);
    if (f < 0) return false;
  } else {
    f = std::max(0, std::min(n - 1, f + step));
  }
  if (f != g_font) {
    g_font = f;
    store::set_font_width(all[f]->w);
    relayout();
  }
  return true;
}

static void set_rotation(int r) {  // -1 auto, 0..3 fixed, 4 = lock the current orientation
  if (r == 4) r = g_view.orientation();
  g_rot_setting = r;
  store::set_rotation(r);
  if (wanted_orientation() != g_view.orientation()) relayout();
  else if (!g_fullscreen) g_touch.draw();  // the lock key's look
}

static bool rotation_locked() { return g_rot_setting >= 0; }

static void on_touch_command(TouchKeyboard::Command c) {
#if PT_LOCK
  if (g_locked && (c == TouchKeyboard::CMD_PASTE || c == TouchKeyboard::CMD_LOCK)) return;
#endif
  switch (c) {
    case TouchKeyboard::CMD_REFRESH: g_view.clean_refresh(); break;
    case TouchKeyboard::CMD_FONT_SMALLER: step_font(-1, 0); break;
    case TouchKeyboard::CMD_FONT_BIGGER: step_font(1, 0); break;
    case TouchKeyboard::CMD_ROTATION_LOCK: set_rotation(g_rot_setting >= 0 ? -1 : 4); break;
#if PT_CLIPBOARD
    case TouchKeyboard::CMD_PASTE: paste_clipboard(); break;
#endif
#if PT_LOCK
    case TouchKeyboard::CMD_LOCK: g_lock_key = true; break;  // not from inside the touch poll
#endif
    default: break;
  }
}

static String font_info() {
  const Font* f = g_view.font();
  return String(f->w) + "x" + String(f->h) + " (" + String(g_vt.cols()) + "x" + String(g_vt.rows()) + ")";
}

static float g_ax, g_ay, g_az;

static String rotation_info() {
  static const char* deg[] = {"0", "90", "180", "270"};
  String s = g_rot_setting < 0 ? String("auto") : String("locked ") + deg[g_rot_setting];
  s += String(", showing ") + deg[g_view.orientation()];
  if (hw_keyboard()) s += " (BBQ20KBD: landscape)";
  if (M5.Imu.isEnabled()) s += String(", accel ") + String(g_ax, 2) + " " + String(g_ay, 2) + " " + String(g_az, 2);
  else s += ", no IMU";
  return s;
}

static bool bell_hook(int on) {  // -1 = query
  if (on >= 0) {
    g_bell_on = on;
    store::set_bell(on);
    if (on) on_bell();
  }
  return g_bell_on;
}

static int epd_period_hook(int ms) {
  if (ms > 0) {
    g_epd.set_frame_period_us(ms * 1000);
    store::set_epd_period_ms(ms);
  }
  return (int)(g_epd.frame_period_us() / 1000);
}

static void fullscreen_hook(bool on) { g_fullscreen = on; }

static bool statusbar_hook(int on) {
  if (on >= 0 && (bool)on != g_bar.enabled()) {
    g_bar.set_enabled(on);
    store::set_statusbar(on);
    relayout();
  }
  return g_bar.enabled();
}

#if PT_LOCK
static void run_lock();
static int standby_hook(int minutes);
static const DisplayHooks g_display_hooks = {&font_info, &step_font, &rotation_info, &set_rotation, &relayout,
                                             &bell_hook, &epd_period_hook, &fullscreen_hook, &statusbar_hook,
                                             &standby_hook, &run_lock};
#else
static int standby_hook(int minutes);
static const DisplayHooks g_display_hooks = {&font_info, &step_font, &rotation_info, &set_rotation, &relayout,
                                             &bell_hook, &epd_period_hook, &fullscreen_hook, &statusbar_hook,
                                             &standby_hook};
#endif

// Gravity -> orientation, with hysteresis: the in-plane component must clearly point one way, the
// device must not lie flat, and the reading must hold for a moment.
// IMU_X / IMU_Y: which sensor axis (and sign) points along the panel's native +X (right) and +Y
// (down). At rest the sensor reads the reaction to gravity, i.e. "up".
static constexpr int IMU_X_AXIS = 0, IMU_X_SIGN = -1, IMU_Y_AXIS = 1, IMU_Y_SIGN = -1;  // checked on the device

static void poll_imu() {
  static uint32_t next_ms = 0, since_ms = 0;
  static Orient candidate = O_LAND;
  uint32_t now = millis();
  if (!M5.Imu.isEnabled() || (int32_t)(now - next_ms) < 0) return;
  next_ms = now + 100;
  float a[3];
  if (!M5.Imu.getAccel(&a[0], &a[1], &a[2])) return;
  g_ax = a[0]; g_ay = a[1]; g_az = a[2];
  float px = a[IMU_X_AXIS] * IMU_X_SIGN, py = a[IMU_Y_AXIS] * IMU_Y_SIGN;  // "up" in panel coords
  if (fabsf(a[2]) > 0.8f) return;  // lying flat: keep the current orientation
  Orient o;
  if (fabsf(py) >= fabsf(px)) {
    if (fabsf(py) < 0.55f) return;
    o = py < 0 ? O_LAND : O_LAND_FLIP;  // up = -Y: native landscape upright
  } else {
    if (fabsf(px) < 0.55f) return;
    o = px < 0 ? O_PORT : O_PORT_FLIP;  // up = -X: USB-C side on top
  }
  if (o != candidate) { candidate = o; since_ms = now; return; }
  if (now - since_ms < 600 || o == g_imu_orient) return;
  g_imu_orient = o;
  if (wanted_orientation() != g_view.orientation()) relayout();
}

// Screenshot: "PTSHOT" + u16 width + u16 height + 4-bit gray levels (high nibble first).
static void send_screenshot() {
  auto& c = g_view.canvas();
  const uint8_t* px = (const uint8_t*)c.getBuffer();
  const int W = g_view.width(), H = g_view.height();
  Serial.setTxTimeoutMs(2000);
  uint8_t hdr[10] = {'P', 'T', 'S', 'H', 'O', 'T', (uint8_t)(W & 255), (uint8_t)(W >> 8),
                     (uint8_t)(H & 255), (uint8_t)(H >> 8)};
  Serial.write(hdr, sizeof(hdr));
  static uint8_t line[PANEL_W / 2];
  for (int y = 0; y < H; ++y) {
    const uint8_t* p = px + y * W;
    for (int x = 0; x < W; x += 2) line[x / 2] = (uint8_t)(((p[x] * 15 + 127) / 255) << 4 | ((p[x + 1] * 15 + 127) / 255));
    Serial.write(line, W / 2);
  }
  Serial.flush();
  Serial.setTxTimeoutMs(2);  // never 0: see usblog.h
}

// libvterm output: encoded keys and replies to terminal queries. Queued here and sent from the
// loop (to the SSH session, or to the local console).
static void vt_output(const char* data, size_t len, void*) { g_term_out.concat(data, len); }

// The local console's output is mirrored to USB serial (host/ptkeys.py shows it); SSH sessions
// are not, to keep the USB link free. Never block on it when nobody is listening.
static void vt_mirror(const char* data, size_t len, void*) {
  if (!g_ssh.is_open() || g_console.mirror_all) usb_write(data, len);
}

// ssh-style escapes after a newline: "~." disconnects, "~~" sends one "~".
static void forward_keys(const char* buf, int n) {
  static int state = 1;  // 0 = mid-line, 1 = after newline, 2 = after newline + "~"
  for (int i = 0; i < n; ++i) {
    char c = buf[i];
    if (state == 2) {
      state = 0;
      if (c == '.') {
        g_ssh.close();
        return;
      }
      if (c != '~') g_ssh.write("~", 1);
    } else if (state == 1 && c == '~') {
      state = 2;
      continue;
    }
    g_ssh.write(&c, 1);
    state = (c == '\r' || c == '\n') ? 1 : 0;
  }
}

// WiFi, the banner and the prompt: at boot, or once the passcode was entered.
static void start_console() {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  wifi_join();
  g_console.banner();
  usb_printf("[boot] reset reason %d\r\n", (int)g_reset_reason);
  g_console.prompt();
}

#if PT_LOCK
// The lock screen: blocks the UI task until the passcode is entered. Nothing else runs meanwhile
// (an open SSH session just waits) and keys from every source go to the passcode field only.
static void run_lock() {
  g_locked = true;
  g_term_out = "";  // nothing typed before goes into the passcode (or after it, to the terminal)
#if PT_CLIPBOARD
  g_vt.clear_selection();
#endif
  g_lock.start(lock::type() == lock::PIN);
  g_fullscreen = g_lock.pad();  // the PIN keypad reads the touch panel itself
  g_touch.home();
  if (!g_lock.pad() && !g_touch.visible() && !hw_keyboard()) g_touch.show();
  relayout();
  g_view.clean_refresh();  // a full flashing refresh: no ghost of the terminal stays on the glass
  usb_printf("[lock] locked\r\n");
  for (;;) {
    char keys[64];
    int n = read_input(keys, sizeof(keys));
    if (g_lock.keys(keys, n) || g_lock.poll_touch()) break;
    poll_imu();
    static uint32_t next_bar = 0;
    if ((int32_t)(millis() - next_bar) >= 0) {
      next_bar = millis() + 500;
      g_bar.tick("locked");
    }
#if PT_POMODORO
    pomo::tick();
#endif
    g_lock.tick();
    g_view.tick();
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  g_locked = false;
  g_fullscreen = false;
  g_term_out = "";
  usb_printf("[lock] unlocked\r\n");
  relayout();
  g_view.clean_refresh();
}
#endif  // PT_LOCK

// ---------------------------------------------------------------------------
// Power saving. The framework is built without automatic frequency scaling or light sleep
// (CONFIG_PM_ENABLE), so this is done by hand:
// - busy (input, SSH output, drawing, a waveform on the panel) within the last second: the loop
//   runs every 1 ms at 240 MHz; otherwise every 25 ms at 80 MHz;
// - WiFi: modem sleep that wakes only every few beacons (WIFI_PS_MAX_MODEM) unless an SSH session
//   is open or there was input within 10 s;
// - standby after store::standby_min() minutes without input: WiFi off, the chip in light sleep,
//   the screen as it was ("standby" in the status bar); the touch controller's interrupt line
//   (GPIO48, low while a finger is down) wakes it. Never with an SSH session open, the pomodoro
//   timer counting or a computer on the USB port; commands and full-screen pages run inside the
//   loop, so they are never interrupted by it.

static constexpr gpio_num_t TOUCH_INT = GPIO_NUM_48;
static uint32_t g_input_ms = 0;  // last key or touch
static uint32_t g_busy_ms = 0;   // last anything that wants the fast loop
static bool g_fast = true;
static int g_standby_min = 10;
static int g_wifi_ps = -1;

static uint32_t g_slow_ms = 0, g_slow_since = 0;  // time at 80 MHz (for status)
static uint32_t g_standbys = 0;

static void cpu_fast(bool fast) {
  if (fast == g_fast) return;
  g_fast = fast;
  if (fast) g_slow_ms += millis() - g_slow_since;
  else g_slow_since = millis();
  setCpuFrequencyMhz(fast ? 240 : 80);
}

namespace term {
String power_info() {
  uint32_t slow = g_slow_ms + (g_fast ? 0 : millis() - g_slow_since);
  char b[200];
  snprintf(b, sizeof(b),
           "cpu %u MHz now, at 80 MHz %u%% of the time since boot; standby %u time%s since boot\r\n"
           "usb: computer %s, charging %s (no standby with either)",
           (unsigned)getCpuFrequencyMhz(), (unsigned)(millis() ? (uint64_t)slow * 100 / millis() : 0),
           (unsigned)g_standbys, g_standbys == 1 ? "" : "s", HWCDC::isPlugged() ? "yes" : "no",
           M5.Power.isCharging() == m5::Power_Class::is_charging ? "yes" : "no");
  return b;
}
}  // namespace term

static void wifi_power(bool responsive) {
  if (WiFi.getMode() == WIFI_OFF) { g_wifi_ps = -1; return; }
  int ps = responsive ? WIFI_PS_MIN_MODEM : WIFI_PS_MAX_MODEM;
  if (ps == g_wifi_ps) return;
  if (esp_wifi_set_ps((wifi_ps_type_t)ps) == ESP_OK) g_wifi_ps = ps;
}

// A computer on the USB port (start-of-frame packets), or charging: power is plentiful, and the
// light sleep would drop the USB serial link. A full battery on a charger looks like battery.
static bool on_usb() {
  return HWCDC::isPlugged() || M5.Power.isCharging() == m5::Power_Class::is_charging;
}

static bool standby_blocked() {
  if (g_ssh.is_open() || hw_keyboard()) return true;  // a BBQ20KBD key could not wake it
#if PT_POMODORO
  if (pomo::phase() != pomo::IDLE && !pomo::paused()) return true;
#endif
  return false;
}

static void standby() {
  usb_printf("[power] standby\r\n");
  ++g_standbys;
  cpu_fast(true);
  if (!g_fullscreen) {  // a full-screen page (a book) stays exactly as it is
    g_bar.set_standby(true);
    g_bar.tick(String());
  }
  g_view.flush();
  // The screen settles, then the panel supply goes off (2 s after the last frame): its timer
  // does not run while the chip sleeps.
  for (uint32_t t0 = millis(); (g_epd.working() || g_epd.powered()) && millis() - t0 < 10000;) vTaskDelay(pdMS_TO_TICKS(20));
  const bool wifi = WiFi.getMode() != WIFI_OFF;
  g_console.quiet_wifi(30000);
  if (wifi) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
  }
  g_wifi_ps = -1;
  // Asleep until a finger is on the glass (the controller pulls its INT line low).
  for (;;) {
    gpio_wakeup_enable(TOUCH_INT, GPIO_INTR_LOW_LEVEL);
    esp_sleep_enable_gpio_wakeup();
    Serial.flush();
    esp_light_sleep_start();
    gpio_wakeup_disable(TOUCH_INT);
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_GPIO);
    if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_GPIO) break;
  }
  usb_printf("[power] awake\r\n");
  // The waking touch types nothing: wait until the finger is lifted (at most 3 s).
  for (uint32_t t0 = millis(); millis() - t0 < 3000;) {
    M5.update();
    if (M5.Touch.getCount() == 0 && millis() - t0 > 60) break;
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  M5.update();
  if (!g_fullscreen) {
    g_bar.set_standby(false);
    g_bar.tick(String());
  }
  if (wifi) wifi_join();
  g_input_ms = g_busy_ms = millis();
}

// The DisplayHooks entry: -1 now, 0 never, n minutes; -2 only asks.
static int standby_hook(int minutes) {
  if (minutes == -1) {
    standby();
  } else if (minutes >= 0) {
    g_standby_min = minutes;
    store::set_standby_min(minutes);
  }
  return g_standby_min;
}

// Once per loop: the CPU clock, WiFi power save and standby. Returns the delay before the next turn.
static TickType_t power_tick(bool busy, bool may_standby = true) {
  const uint32_t now = millis();
  if (busy || g_epd.working()) g_busy_ms = now;
  const bool idle = now - g_busy_ms > 1000;
  cpu_fast(!idle);
  wifi_power(g_ssh.is_open() || now - g_input_ms < 10000);
  if (may_standby && g_standby_min > 0 && idle && now - g_input_ms >= (uint32_t)g_standby_min * 60000u &&
      !standby_blocked() && !on_usb())
    standby();
  return idle ? pdMS_TO_TICKS(25) : 1;
}

namespace term {
TickType_t power_poll(bool input, bool busy, bool may_standby) {
  if (input) {
    g_input_ms = g_busy_ms = millis();
    cpu_fast(true);
  }
  return power_tick(busy, may_standby);
}
}  // namespace term

static void ui_task(void*) {
  // Power button pressed while running (see setup): power off from here, not from setup(). The
  // "cover auto" refresh needs SSH, whose key exchange overflows the 8 KB setup/loop task stack.
  // With the lock on it shows the lock cover, without asking for the passcode.
  if (g_power_key) {
    usb_printf("[boot] power button (reset reason %d): powering off\r\n", (int)g_reset_reason);
    g_console.power_off();  // refreshes a "cover auto" picture first (WiFi + SSH, up to ~20 s)
  }
#if PT_LOCK
  if (g_boot_locked) {  // the passcode first; WiFi, the console and SSH only after it
    run_lock();
    start_console();
  }
#endif
  bool was_open = false;
#if PT_BBQ20KBD
  bool had_kbd = g_kbd.connected();
#endif
  static char buf[4096];
  for (;;) {
    char keys[256];
    uint32_t t0 = millis();
    int nk = read_input(keys, sizeof(keys));
#if PT_LOCK
    lock::tick();  // a lockout started from the console counts down here
    if (g_lock_key) {  // Lock on the Fn page: lock now, or (lock off) set it up in the console
      g_lock_key = false;
      if (lock::enabled()) run_lock();
      else if (!g_ssh.is_open()) g_console.run_command("lock on");
      else on_bell();  // the terminal belongs to the session: "lock on" in the console
      g_lock_key = false;  // pressed again while that ran: already handled
      t0 = millis();       // not a slow loop iteration
    }
#endif
    uint32_t t1 = millis();
    uint32_t ssh_bytes = 0;
#if PT_BBQ20KBD
    // BBQ20KBD plugged in / out: the touch keyboard and the rotation follow.
    if (g_kbd.connected() != had_kbd) {
      had_kbd = g_kbd.connected();
      if (had_kbd) g_touch.hide();
      else g_touch.show();
      if (wanted_orientation() != g_view.orientation()) relayout();
    }
    if (g_menu_requested) {  // MENU key: for now, a flashing clean redraw
      g_menu_requested = false;
      g_view.clean_refresh();
    }
#endif
    if (nk > 0 || M5.Touch.getCount() > 0) {  // input: full speed before handling it
      g_input_ms = g_busy_ms = millis();
      cpu_fast(true);
    }
    poll_imu();
    wifi_poll();  // another saved network when the one tried is not around
#if PT_POMODORO
    pomo::tick();  // beeps / moves on when a phase ends; the bar below shows it
#endif
    {  // status bar: checked twice a second, redrawn only when what it shows changed
      static uint32_t next_bar = 0;
      if ((int32_t)(millis() - next_bar) >= 0) {
        next_bar = millis() + 500;
        g_bar.tick(g_ssh.is_open() ? g_ssh.label() : String());
      }
    }
    if (nk > 0 && g_vt.scrolled()) g_vt.scroll_view(-1 << 20);  // typing: back to the live screen
    if (g_ssh.is_open()) {
      was_open = true;
      if (nk > 0) forward_keys(keys, nk);
      // Drain what is available, but come back for keys and the screen regularly.
      for (int i = 0; i < 8 && g_ssh.is_open(); ++i) {
        int n = g_ssh.read(buf, sizeof(buf));
        if (n < 0) {
          String why = g_ssh.end_reason();
          g_ssh.close();
          g_ssh_end_reason = why;
          break;
        }
        if (n == 0) break;
        ssh_bytes += n;
        g_vt.write(buf, n);
      }
    } else {
      if (was_open) {
        was_open = false;
        g_vt.printf("\r\n\x1b[0m[connection closed%s%s]\r\n", g_ssh_end_reason.length() ? ": " : "",
                    g_ssh_end_reason.c_str());
        g_ssh_end_reason = "";
        g_console.prompt();
      }
      if (nk > 0) g_console.feed(keys, nk);
      g_console.poll();
    }
    uint32_t t2 = millis();
    g_vt.cells_drawn = 0;
    g_vt.render();
    uint32_t t3 = millis();
    g_view.tick();
    uint32_t t4 = millis();
    if (g_debug_timing && t4 - t0 > 100)
      usb_printf("[slow %lu ms] input %lu, ssh %lu (%lu B), render %lu (%lu cells), push %lu\r\n",
                    (unsigned long)(t4 - t0), (unsigned long)(t1 - t0), (unsigned long)(t2 - t1),
                    (unsigned long)ssh_bytes, (unsigned long)(t3 - t2), (unsigned long)g_vt.cells_drawn,
                    (unsigned long)(t4 - t3));
    if (g_shot_requested) {
      g_shot_requested = false;
      send_screenshot();
    }
    vTaskDelay(power_tick(ssh_bytes > 0 || g_vt.cells_drawn > 0));
  }
}

// Power button: on the PaperS3 it is not readable by software, and pressed while the device runs
// it cuts the power for a moment (the chip starts again with a power-on reset; RTC memory is
// lost). So a "running" mark is kept in NVS: set once the terminal is up, cleared by power_off()
// and reboot. Finding it still set after a power-on reset means "the power button was pressed":
// shut down instead of starting (Console::power_off). Side effect: after the battery runs flat
// the first press only completes that shutdown.

static const char* reset_name(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_EXT: return "external";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "crash";
    case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT: return "watchdog";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    case ESP_RST_BROWNOUT: return "brownout";
    default: return "other";
  }
}

// mbedTLS allocates from internal RAM only in this framework build (CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC).
// A TLS connection's record buffers alone are over 20 KB of it, which left an SSH session inside
// a TLS tunnel (Cloudflare) without the internal block the AES hardware needs for its DMA. Large
// blocks go to PSRAM instead; small ones stay internal (faster), falling back to PSRAM when full.
static void* mbedtls_calloc_pt(size_t n, size_t size) {
  if (size && n > SIZE_MAX / size) return nullptr;
  size_t total = n * size;
  constexpr uint32_t INT = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, EXT = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  void* p = heap_caps_calloc(1, total, total >= 4096 ? EXT : INT);
  return p ? p : heap_caps_calloc(1, total, total >= 4096 ? INT : EXT);
}
static void mbedtls_free_pt(void* p) { heap_caps_free(p); }

void setup() {
  mbedtls_platform_set_calloc_free(mbedtls_calloc_pt, mbedtls_free_pt);
  g_reset_reason = esp_reset_reason();
  Serial.setRxBufferSize(4096);
  Serial.setTxTimeoutMs(2);  // never 0: see usblog.h
  Serial.begin(115200);
  auto cfg = M5.config();
  cfg.clear_display = true;
  M5.begin(cfg);
  M5.Display.setRotation(1);  // landscape, USB-C on the left
  M5.Display.setAutoDisplay(false);
  {
    auto* orig = M5.Display.getPanel();
    uint8_t padding = static_cast<lgfx::Panel_EPD*>(orig)->config_detail().line_padding;
    if (!g_epd.adopt(orig, padding)) {
      M5.Display.drawString("display init failed", 20, 20);
      M5.Display.display();
      for (;;) delay(1000);
    }
    M5.Display.setPanel(&g_epd);
    M5.Display.setRotation(1);
  }

  store::begin();
  {
    bool was_running = store::alive();
    g_power_key = was_running && g_reset_reason == ESP_RST_POWERON;
    store::set_last_boot(String(reset_name(g_reset_reason)) + " reset (" + String((int)g_reset_reason) + "), " +
                         (was_running ? "was running" : "was off") + (g_power_key ? " -> power button: off" : ""));
    if (g_power_key) store::set_alive(false);
  }
  if (int ms = store::epd_period_ms()) g_epd.set_frame_period_us(ms * 1000);
  libssh_begin();
  g_ssh.begin();  // before WiFi etc. fragment internal RAM
  {
    int n;
    const Font* const* all = font_list(n);
    g_font = font_index_for_width(store::font_width(12));
    if (g_font < 0) g_font = std::max(0, font_index_for_width(12));
    g_rot_setting = store::rotation();
    g_standby_min = store::standby_min();
    if (g_rot_setting > 3) g_rot_setting = -1;
    g_view.begin(&g_epd, all[g_font]);
  }
  g_vt.begin(&g_view);
  g_vt.set_output(&vt_output, nullptr);
  g_vt.set_mirror(&vt_mirror, nullptr);
  g_vt.set_bell(&on_bell);
  g_bell_on = store::bell();
  M5.Speaker.begin();
  M5.Speaker.setVolume(160);
  g_console.begin(&g_vt, &g_view, &g_ssh, &read_input);
  g_console.set_display(&g_display_hooks);
#if PT_BBQ20KBD
  String km = store::keymap(), km_err;
  if (!km.length() || !g_keymap.load(km.c_str(), km_err)) g_keymap.load_default();
  g_kbd.begin(g_vt.vterm(), &g_keymap, &on_menu);
  g_console.set_keyboard(&g_kbd, &g_keymap);
#endif
  g_bar.begin(&g_view);
  g_bar.set_enabled(store::statusbar());
#if PT_LOCK
  g_lock.begin(&g_view);
  g_boot_locked = lock::enabled();
#endif
  g_touch.begin(&g_view, g_vt.vterm(), &on_touch_layout, &on_touch_command, &rotation_locked);
  g_touch.set_scroll_handler(&on_touch_scroll);
#if PT_CLIPBOARD
  g_touch.set_select_handler(&on_touch_select);
  g_vt.set_clipboard_handler(&on_clipboard);
#if PT_BBQ20KBD
  g_kbd.set_paste_handler(&paste_clipboard);
#endif
#endif
  if (M5.Imu.isEnabled()) {  // start in the orientation the device is held in
    for (int i = 0; i < 8; ++i) { poll_imu(); delay(110); }
  }
  if (!hw_keyboard()) g_touch.show();  // also lays out the screen
  else relayout();

#if PT_LOCK
  if (!g_boot_locked) start_console();  // locked: in the UI task, after the passcode
#else
  start_console();
#endif
  store::set_alive(true);  // from here on a power-on reset means the power button
  // libssh (key exchange, mbedTLS) needs a deep stack; keep it in internal RAM because NVS
  // writes disable the PSRAM cache.
  xTaskCreatePinnedToCore(ui_task, "ui", 48 * 1024, nullptr, 2, nullptr, 1);
}

void loop() { vTaskDelete(nullptr); }
