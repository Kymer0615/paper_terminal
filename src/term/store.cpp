#include "store.h"

#include <Preferences.h>

#include <vector>

namespace store {

static Preferences prefs;

// Lists are kept as one string per list ("\n"-separated lines, space-separated fields): NVS keys
// are limited to 15 characters and the Arduino wrapper cannot enumerate them.
static std::vector<String> lines(const char* key) {
  std::vector<String> out;
  String all = prefs.getString(key, "");
  int start = 0;
  while (start < (int)all.length()) {
    int nl = all.indexOf('\n', start);
    if (nl < 0) nl = all.length();
    if (nl > start) out.push_back(all.substring(start, nl));
    start = nl + 1;
  }
  return out;
}

static void set_lines(const char* key, const std::vector<String>& ls) {
  String all;
  for (auto& l : ls) { all += l; all += '\n'; }
  prefs.putString(key, all);
}

static std::vector<String> fields(const String& line) {
  std::vector<String> out;
  int start = 0;
  while (start <= (int)line.length()) {
    int sp = line.indexOf(' ', start);
    if (sp < 0) sp = line.length();
    out.push_back(line.substring(start, sp));
    start = sp + 1;
  }
  return out;
}

static void migrate_wifi();

void begin() {
  prefs.begin("pt", false);
  migrate_wifi();
}

// WiFi networks: slot i (0..kMaxWifi-1) is "wn<i>" = ssid, password, inner method, username and
// outer identity separated by \x1f, plus its CA as the blob "wc<i>" (NVS strings stop at 4000
// bytes). "wslots" lists the used slots as letters ('a' = slot 0), the most recent first.
static String slot_key(const char* p, int i) { return String(p) + String(i); }

static String wifi_order() {
  String o = prefs.getString("wslots", ""), out;
  for (char c : o)
    if (c >= 'a' && c < 'a' + kMaxWifi && out.indexOf(c) < 0) out += c;
  return out;
}

static bool read_slot(int i, WifiNet& n) {
  String rec = prefs.getString(slot_key("wn", i).c_str(), "");
  String f[5];
  int k = 0, start = 0;
  for (; k < 5; ++k) {
    int sep = rec.indexOf('\x1f', start);
    if (sep < 0) sep = rec.length();
    f[k] = rec.substring(start, sep);
    start = sep + 1;
    if (start > (int)rec.length()) { ++k; break; }
  }
  if (!f[0].length()) return false;
  n = WifiNet();
  n.ssid = f[0];
  n.pass = f[1];
  n.eap.inner = f[2];
  n.eap.user = f[3];
  n.eap.anon = f[4];
  String ck = slot_key("wc", i);
  size_t len = prefs.isKey(ck.c_str()) ? prefs.getBytesLength(ck.c_str()) : 0;
  if (len && n.eap.inner.length()) {
    std::vector<char> buf(len + 1, 0);
    prefs.getBytes(ck.c_str(), buf.data(), len);
    n.eap.ca = String(buf.data());
  }
  return true;
}

std::vector<WifiNet> wifi_nets() {
  std::vector<WifiNet> out;
  WifiNet n;
  for (char c : wifi_order())
    if (read_slot(c - 'a', n)) out.push_back(n);
  return out;
}

bool find_wifi(const String& ssid, WifiNet& out) {
  for (auto& n : wifi_nets())
    if (n.ssid == ssid) { out = n; return true; }
  return false;
}

static int slot_of(const String& ssid) {
  WifiNet n;
  for (char c : wifi_order())
    if (read_slot(c - 'a', n) && n.ssid == ssid) return c - 'a';
  return -1;
}

bool put_wifi(const WifiNet& n) {
  String order = wifi_order();
  int slot = slot_of(n.ssid);
  if (slot < 0)
    for (int i = 0; i < kMaxWifi && slot < 0; ++i)
      if (order.indexOf(char('a' + i)) < 0) slot = i;
  if (slot < 0) slot = order[order.length() - 1] - 'a';  // full: the least recent one goes
  String ck = slot_key("wc", slot);
  const String& ca = n.eap.inner.length() ? n.eap.ca : String();
  if (ca.length()) {
    if (prefs.putBytes(ck.c_str(), ca.c_str(), ca.length()) != ca.length()) return false;
  } else if (prefs.isKey(ck.c_str())) {
    prefs.remove(ck.c_str());
  }
  String rec = n.ssid + '\x1f' + n.pass + '\x1f' + n.eap.inner + '\x1f' + n.eap.user + '\x1f' + n.eap.anon;
  prefs.putString(slot_key("wn", slot).c_str(), rec);
  order.replace(String(char('a' + slot)), "");
  prefs.putString("wslots", String(char('a' + slot)) + order);
  return true;
}

bool remove_wifi(const String& ssid) {
  int slot = slot_of(ssid);
  if (slot < 0) return false;
  String order = wifi_order();
  order.replace(String(char('a' + slot)), "");
  prefs.putString("wslots", order);
  for (const char* p : {"wn", "wc"}) {
    String k = slot_key(p, slot);
    if (prefs.isKey(k.c_str())) prefs.remove(k.c_str());
  }
  return true;
}

void wifi_used(const String& ssid) {
  int slot = slot_of(ssid);
  String order = wifi_order();
  if (slot < 0 || order[0] == 'a' + slot) return;
  order.replace(String(char('a' + slot)), "");
  prefs.putString("wslots", String(char('a' + slot)) + order);
}

// Before several networks could be saved: one, under "ssid"/"pass" (+ "weap", "wuser", "wanon", "wca").
static void migrate_wifi() {
  if (!prefs.isKey("ssid")) return;
  WifiNet n;
  n.ssid = prefs.getString("ssid", "");
  n.pass = prefs.getString("pass", "");
  n.eap.inner = prefs.getString("weap", "");
  n.eap.user = prefs.getString("wuser", "");
  n.eap.anon = prefs.getString("wanon", "");
  size_t len = prefs.isKey("wca") ? prefs.getBytesLength("wca") : 0;
  if (len) {
    std::vector<char> buf(len + 1, 0);
    prefs.getBytes("wca", buf.data(), len);
    n.eap.ca = String(buf.data());
  }
  for (const char* k : {"ssid", "pass", "weap", "wuser", "wanon", "wca"})
    if (prefs.isKey(k)) prefs.remove(k);
  if (n.ssid.length()) put_wifi(n);
}

String private_key() { return prefs.getString("key", ""); }
void set_private_key(const String& key) { prefs.putString("key", key); }

String keymap() { return prefs.isKey("kmap") ? prefs.getString("kmap", "") : String(); }
bool set_keymap(const String& text) {
  if (!text.length()) { prefs.remove("kmap"); return true; }
  return prefs.putString("kmap", text) == text.length();
}

int font_width(int def) { return prefs.getChar("fontw", (int8_t)def); }
void set_font_width(int w) { prefs.putChar("fontw", (int8_t)w); }
String tz() { return prefs.getString("tz", ""); }
void set_tz(const String& tz) { prefs.putString("tz", tz); }
String cover_auto() { return prefs.getString("coverauto", ""); }
void set_cover_auto(const String& spec) {
  if (spec.length()) prefs.putString("coverauto", spec);
  else prefs.remove("coverauto");
}
String pomodoro() { return prefs.getString("pomo", ""); }
void set_pomodoro(const String& s) { prefs.putString("pomo", s); }
uint32_t pomo_day() { return prefs.getUInt("pomoday", 0); }
int pomo_done() { return prefs.getUShort("pomon", 0); }
void set_pomo_done(uint32_t day, int n) {
  if (pomo_day() != day) prefs.putUInt("pomoday", day);
  prefs.putUShort("pomon", (uint16_t)n);
}
bool statusbar() { return prefs.getBool("sbar", true); }
void set_statusbar(bool on) { prefs.putBool("sbar", on); }
String tz_name() { return prefs.getString("tzname", ""); }
void set_tz_name(const String& name) { prefs.putString("tzname", name); }
bool alive() { return prefs.getUChar("alive", 0) != 0; }
void set_alive(bool on) { if (alive() != on) prefs.putUChar("alive", on ? 1 : 0); }
String last_boot() { return prefs.getString("lastboot", ""); }
void set_last_boot(const String& s) { prefs.putString("lastboot", s); }
int epd_period_ms() { return prefs.getChar("epdp", 0); }
void set_epd_period_ms(int ms) { prefs.putChar("epdp", (int8_t)ms); }
bool bell() { return prefs.getBool("bell", true); }
void set_bell(bool on) { prefs.putBool("bell", on); }
int rotation() { return prefs.getChar("rot", -1); }
void set_rotation(int r) { prefs.putChar("rot", (int8_t)r); }
int standby_min() { return prefs.getShort("standby", 10); }
void set_standby_min(int m) { prefs.putShort("standby", (int16_t)m); }

// "bk" + FNV-1a of the book's id: 10 characters.
static String book_key(const String& book) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < book.length(); ++i) h = (h ^ (uint8_t)book[i]) * 16777619u;
  char k[12];
  snprintf(k, sizeof(k), "bk%08x", (unsigned)h);
  return String(k);
}

uint32_t book_pos(const String& book) { return prefs.getUInt(book_key(book).c_str(), 0); }
void set_book_pos(const String& book, uint32_t pos) {
  String k = book_key(book);
  if (prefs.getUInt(k.c_str(), UINT32_MAX) != pos) prefs.putUInt(k.c_str(), pos);
}
int reader_size(int def) { return prefs.getChar("rdsize", (int8_t)def); }
void set_reader_size(int idx) { prefs.putChar("rdsize", (int8_t)idx); }
int reader_opt(const char* key, int def) { return prefs.getShort(key, (int16_t)def); }
void set_reader_opt(const char* key, int v) {
  if (prefs.getShort(key, INT16_MIN) != v) prefs.putShort(key, (int16_t)v);
}
String web_last() { return prefs.getString("weblast", ""); }
void set_web_last(const String& url) {
  if (url.length() < 1000 && prefs.getString("weblast", "") != url) prefs.putString("weblast", url);
}
String reader_recent() { return prefs.getString("rdrecent", ""); }
void set_reader_recent(const String& text) {
  if (prefs.getString("rdrecent", "") != text) prefs.putString("rdrecent", text);
}

#if PT_LOCK
// Keys: lktype, lksalt, lkhash, lkrounds, lkon, lkfail, lkwait (NVS keys: at most 15 characters).
bool lock_data(LockData& d) {
  d = LockData();
  d.type = prefs.getUChar("lktype", 0);
  if (!d.type) return false;
  if (prefs.getBytes("lksalt", d.salt, sizeof(d.salt)) != sizeof(d.salt) ||
      prefs.getBytes("lkhash", d.hash, sizeof(d.hash)) != sizeof(d.hash)) {
    d.type = 0;
    return false;
  }
  d.rounds = prefs.getUInt("lkrounds", 0);
  return d.rounds > 0 && d.rounds <= 1000000;
}

void set_lock_data(const LockData& d) {
  prefs.putBytes("lksalt", d.salt, sizeof(d.salt));
  prefs.putBytes("lkhash", d.hash, sizeof(d.hash));
  prefs.putUInt("lkrounds", d.rounds);
  prefs.putUChar("lktype", d.type);  // last: it marks the record complete
}

bool lock_on() { return prefs.getUChar("lkon", 0) != 0; }
void set_lock_on(bool on) { prefs.putUChar("lkon", on ? 1 : 0); }
int lock_fails() { return prefs.getUShort("lkfail", 0); }
void set_lock_fails(int n) {
  if (lock_fails() != n) prefs.putUShort("lkfail", (uint16_t)std::min(n, 65535));
}
uint32_t lock_wait() { return prefs.getUInt("lkwait", 0); }
void set_lock_wait(uint32_t s) {
  if (lock_wait() != s) prefs.putUInt("lkwait", s);
}
void clear_lock_data() {
  for (const char* k : {"lktype", "lkon", "lksalt", "lkhash", "lkrounds", "lkfail", "lkwait"}) prefs.remove(k);
}
#endif  // PT_LOCK

// hosts: "name user host port [jump | @cf]"
std::vector<Host> hosts() {
  std::vector<Host> out;
  for (auto& l : lines("hosts")) {
    auto f = fields(l);
    if (f.size() < 4) continue;
    Host h;
    h.name = f[0];
    h.user = f[1];
    h.host = f[2];
    h.port = (uint16_t)f[3].toInt();
    if (f.size() > 4) {
      if (f[4] == "@cf") h.cf = true;
      else h.jump = f[4];
    }
    out.push_back(h);
  }
  return out;
}

bool find_host(const String& name, Host& out) {
  for (auto& h : hosts()) {
    if (h.name == name) { out = h; return true; }
  }
  return false;
}

static void save_hosts(const std::vector<Host>& hs) {
  std::vector<String> ls;
  for (auto& h : hs) {
    String l = h.name + " " + h.user + " " + h.host + " " + String(h.port);
    if (h.cf) l += " @cf";
    else if (h.jump.length()) l += " " + h.jump;
    ls.push_back(l);
  }
  set_lines("hosts", ls);
}

void put_host(const Host& h) {
  auto hs = hosts();
  bool replaced = false;
  for (auto& x : hs) {
    if (x.name == h.name) { x = h; replaced = true; }
  }
  if (!replaced) hs.push_back(h);
  save_hosts(hs);
}

bool remove_host(const String& name) {
  auto hs = hosts();
  size_t n = hs.size();
  for (size_t i = 0; i < hs.size(); ++i) {
    if (hs[i].name == name) { hs.erase(hs.begin() + i); break; }
  }
  if (hs.size() == n) return false;
  save_hosts(hs);
  set_cf_token(name, "", "");
  return true;
}

// cftok: "name client-id client-secret"
bool cf_token(const String& name, String& id, String& secret) {
  for (auto& l : lines("cftok")) {
    auto f = fields(l);
    if (f.size() == 3 && f[0] == name) {
      id = f[1];
      secret = f[2];
      return true;
    }
  }
  id = secret = "";
  return false;
}

void set_cf_token(const String& name, const String& id, const String& secret) {
  std::vector<String> keep;
  for (auto& l : lines("cftok"))
    if (fields(l)[0] != name) keep.push_back(l);
  if (id.length()) keep.push_back(name + " " + id + " " + secret);
  if (keep.empty() && !prefs.isKey("cftok")) return;
  set_lines("cftok", keep);
}

// known: "host:port fingerprint..."
std::vector<std::pair<String, String>> known_all() {
  std::vector<std::pair<String, String>> out;
  for (auto& l : lines("known")) {
    int sp = l.indexOf(' ');
    if (sp > 0) out.push_back({l.substring(0, sp), l.substring(sp + 1)});
  }
  return out;
}

String known(const String& hostport) {
  for (auto& k : known_all()) {
    if (k.first == hostport) return k.second;
  }
  return "";
}

static void save_known(const std::vector<std::pair<String, String>>& ks) {
  std::vector<String> ls;
  for (auto& k : ks) ls.push_back(k.first + " " + k.second);
  set_lines("known", ls);
}

void set_known(const String& hostport, const String& fingerprint) {
  auto ks = known_all();
  bool replaced = false;
  for (auto& k : ks) {
    if (k.first == hostport) { k.second = fingerprint; replaced = true; }
  }
  if (!replaced) ks.push_back({hostport, fingerprint});
  save_known(ks);
}

bool forget(const String& hostport) {
  auto ks = known_all();
  size_t n = ks.size();
  for (size_t i = 0; i < ks.size(); ++i) {
    if (ks[i].first == hostport) { ks.erase(ks.begin() + i); break; }
  }
  if (ks.size() == n) return false;
  save_known(ks);
  return true;
}

}  // namespace store
