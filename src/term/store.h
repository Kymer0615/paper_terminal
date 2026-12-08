// Persistent settings in NVS: WiFi credentials, the device SSH key, saved hosts and known host keys.
#pragma once

#include <Arduino.h>

#include <vector>

#include "features.h"

namespace store {

struct Host {
  String name;  // short alias, no spaces
  String user;
  String host;
  uint16_t port = 22;
  String jump;  // name of another saved host to go through (ProxyJump), or empty
  bool cf = false;  // reached through a Cloudflare Tunnel (WebSocket over https to `host`)
};

void begin();

// Saved WiFi networks, up to kMaxWifi, the most recently joined first. A personal (or open) network
// has an empty eap.inner. WPA2-Enterprise (802.1X, e.g. eduroam): `inner` is "mschapv2" (PEAP, or
// TTLS with MSCHAPv2) or "pap" (TTLS-PAP); `anon` is the outer identity ("" = the username); `ca` the
// server's CA as PEM ("" = the server is not checked).
struct WifiEap {
  String inner, user, anon, ca;
};
struct WifiNet {
  String ssid, pass;
  WifiEap eap;
};
constexpr int kMaxWifi = 20;  // each is ~150 bytes of the 20 KB settings storage, more with a CA
std::vector<WifiNet> wifi_nets();
bool find_wifi(const String& ssid, WifiNet& out);
// Adds the network (or replaces the one with that SSID) as the most recent; with kMaxWifi saved
// the least recent one makes room. False: no room in the settings storage for its CA, nothing changed.
bool put_wifi(const WifiNet& n);
bool remove_wifi(const String& ssid);
void wifi_used(const String& ssid);  // joined: it becomes the most recent

String private_key();  // OpenSSH private key text, empty if none
void set_private_key(const String& key);

// Custom BBQ20KBD key map (device text format), empty = built-in default. Only used with
// PT_BBQ20KBD.
String keymap();
bool set_keymap(const String& text);

// Display: terminal font (cell width in pixels, see font.h) and screen rotation (-1 = follow the
// IMU, 0..3 = fixed quarter turns from the native landscape).
int font_width(int def);
void set_font_width(int w);
// Time zone for the clock (POSIX TZ string, e.g. "CET-1CEST,M3.5.0,M10.5.0/3"), "" = UTC.
String tz();
void set_tz(const String& tz);
String cover_auto();  // "host:path" fetched as the cover at power-off, "" = off
void set_cover_auto(const String& spec);
bool statusbar();  // default on
void set_statusbar(bool on);
String tz_name();  // IANA name shown next to the rule, "" for a typed-in rule
void set_tz_name(const String& name);
// "Running" mark for the power button (see main.cpp) and what the last boot saw, for status.
bool alive();
void set_alive(bool on);
String last_boot();
void set_last_boot(const String& s);
int epd_period_ms();  // 0 = default
void set_epd_period_ms(int ms);
// Pomodoro (pomodoro.cpp): "work short long every sound", e.g. "25 5 15 4 1" ("" = defaults), and
// the work sessions finished on one day (YYYYMMDD).
String pomodoro();
void set_pomodoro(const String& s);
uint32_t pomo_day();
int pomo_done();
void set_pomo_done(uint32_t day, int n);
bool bell();  // beep on BEL, default on
void set_bell(bool on);
int rotation();
void set_rotation(int r);
int standby_min();  // minutes without input before standby, 0 = never (default 10)
void set_standby_min(int m);

// E-book viewer: reading position per book (keyed by a hash of "sd:/path" or "host:path", as
// NVS keys are at most 15 characters) and the text size index.
uint32_t book_pos(const String& book);
void set_book_pos(const String& book, uint32_t pos);
int reader_size(int def);  // old six-step size index (read once to migrate to "rdpx")
void set_reader_size(int idx);
// Viewer settings as small integers under short NVS keys ("rdpx", "rdlh", ...); -1 = unset.
int reader_opt(const char* key, int def);
void set_reader_opt(const char* key, int v);
// Recently opened books, one per line ("id<TAB>permille<TAB>title"), most recent first.
String reader_recent();
void set_reader_recent(const String& text);
// Web browser: the last page opened (plain "web" goes back there).
String web_last();
void set_web_last(const String& url);

#if PT_LOCK
// Screen lock (lock.cpp). Never the passcode itself: its type (0 none, 1 PIN, 2 password), a random
// salt and the iterated SHA-256 of it. Plus the on/off switch, the wrong attempts in a row and the
// lockout seconds still to wait.
struct LockData {
  uint8_t type = 0;
  uint8_t salt[16] = {0};
  uint8_t hash[32] = {0};
  uint32_t rounds = 0;
};
bool lock_data(LockData& d);  // false = no passcode set
void set_lock_data(const LockData& d);
bool lock_on();
void set_lock_on(bool on);
int lock_fails();
void set_lock_fails(int n);
uint32_t lock_wait();
void set_lock_wait(uint32_t s);
void clear_lock_data();  // removes every lock key
#endif

std::vector<Host> hosts();
bool find_host(const String& name, Host& out);
void put_host(const Host& h);  // adds or replaces by name
bool remove_host(const String& name);  // also drops its Cloudflare Access service token
// Cloudflare Access service token for a host reached through a Cloudflare Tunnel ("" = none).
bool cf_token(const String& name, String& id, String& secret);
void set_cf_token(const String& name, const String& id, const String& secret);  // empty id: remove

// Known host keys, keyed "host:port" -> "ssh-ed25519 SHA256:..."
String known(const String& hostport);
void set_known(const String& hostport, const String& fingerprint);
bool forget(const String& hostport);
std::vector<std::pair<String, String>> known_all();

}  // namespace store
