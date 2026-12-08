#include "console.h"

#include "features.h"
#if PT_NETTOOLS || PT_WEB
#include <HTTPClient.h>
#endif

#include <SD.h>

#include <memory>

#include <M5Unified.h>
#include <WiFi.h>

#if PT_BBQ20KBD
#include "keyboard.h"
#include "keymap.h"
#endif
#if PT_CLIPBOARD
#include "clipboard.h"
#endif
#if PT_VIEW
#include "rd_emoji.h"
#include "reader.h"
#endif
#include "console_tools.h"
#include "power.h"
#include "sdcard.h"
#include "pomodoro.h"
#include "store.h"
#include "tzdb.h"
#include "usblog.h"
#include "wifi_join.h"

namespace term {

static const char* PROMPT = "\x1b[1mpt>\x1b[0m ";

// Words split at spaces; "..." and '...' group (SSIDs with spaces), a backslash escapes the next
// character. A quote opens only at the start of a word, and one never closed is kept as it is:
// a pasted name like it's_mine keeps its apostrophe.
static std::vector<String> split(const String& s) {
  std::vector<String> out;
  String cur;
  char quote = 0;
  size_t open_at = 0;
  bool any = false;
  for (size_t i = 0;; ++i) {
    if (i >= s.length()) {
      if (!quote) break;
      // Never closed: back to it, as an ordinary character this time.
      cur = String(quote);
      quote = 0;
      any = true;
      i = open_at;
      continue;
    }
    char c = s[i];
    if (c == '\\' && i + 1 < s.length() && quote != '\'') { cur += s[++i]; any = true; continue; }
    if (quote) {
      if (c == quote) quote = 0;
      else cur += c;
      continue;
    }
    if ((c == '"' || c == '\'') && !any) {
      quote = c;
      open_at = i;
      any = true;
      continue;
    }
    if (c == ' ' || c == '\t') {
      if (any) { out.push_back(cur); cur = ""; any = false; }
      continue;
    }
    cur += c;
    any = true;
  }
  if (any) out.push_back(cur);
  return out;
}

// Terminal columns taken by UTF-8 text (CJK and other wide characters count 2).
static int display_width(const char* s, size_t n) {
  int w = 0;
  for (size_t i = 0; i < n;) {
    uint8_t c = s[i];
    uint32_t cp = c;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (extra) cp = c & (0x3F >> extra);
    for (int j = 1; j <= extra && i + j < n; ++j) cp = (cp << 6) | (s[i + j] & 0x3F);
    i += 1 + extra;
    bool wide = (cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0xA4CF) || (cp >= 0xAC00 && cp <= 0xD7A3) ||
                (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFE30 && cp <= 0xFE4F) || (cp >= 0xFF00 && cp <= 0xFF60) ||
                (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x1F300 && cp <= 0x1FAFF) || (cp >= 0x20000 && cp <= 0x3FFFD);
    w += wide ? 2 : 1;
  }
  return w;
}

static size_t utf8_prev(const String& s, size_t i) {  // start of the character before i
  if (i == 0) return 0;
  do { --i; } while (i > 0 && ((uint8_t)s[i] & 0xC0) == 0x80);
  return i;
}

static size_t utf8_next(const String& s, size_t i) {
  if (i >= s.length()) return s.length();
  do { ++i; } while (i < s.length() && ((uint8_t)s[i] & 0xC0) == 0x80);
  return i;
}

// "user@host[:port]" -> target. False if malformed.
static bool parse_target(const String& s, SshTarget& t) {
  int at = s.indexOf('@');
  if (at <= 0) return false;
  t.user = s.substring(0, at);
  String hp = s.substring(at + 1);
  int colon = hp.lastIndexOf(':');
  if (colon > 0) {
    t.host = hp.substring(0, colon);
    t.port = (uint16_t)hp.substring(colon + 1).toInt();
    if (!t.port) return false;
  } else {
    t.host = hp;
    t.port = 22;
  }
  return t.host.length() > 0;
}

void Console::begin(Vt* vt, View* view, SshClient* ssh, ReadFn read) {
  vt_ = vt;
  view_ = view;
  ssh_ = ssh;
  read_ = read;
}

void Console::banner() {
  vt_->print("\x1b[1mPaperTerminal\x1b[0m  standalone SSH terminal - type \x1b[1mhelp\x1b[0m\r\n");
  if (!sshkey::exists()) vt_->print("No device key yet: run \x1b[1mkeygen\x1b[0m, then \x1b[1mpubkey\x1b[0m.\r\n");
  if (store::wifi_nets().empty()) vt_->print("WiFi not configured: wifi \"<ssid>\"\r\n");
}

void Console::prompt() {
  line_ = "";
  cur_ = 0;
  line_row_ = 0;
  hist_pos_ = -1;
  show_prompt();
}

void Console::show_prompt() {
  if (g_sd_cwd == "/") vt_->print(PROMPT);
  else vt_->printf("\x1b[1mpt:%s>\x1b[0m ", g_sd_cwd.c_str());
}

void Console::pump() {
  vt_->render();
  view_->tick();
}

void Console::message(const char* text) {
  vt_->print(text);
  vt_->render();
  view_->flush();
}

int Console::read_input(char* buf, size_t len) {
  if (!read_more_.length()) return read_(buf, len);
  size_t n = std::min<size_t>(len, read_more_.length());
  memcpy(buf, read_more_.c_str(), n);
  read_more_.remove(0, n);
  return n;
}

String Console::read_line_blocking(bool echo, bool mask, bool newline) {
  String s;
  read_cancelled_ = false;
  int esc = 0;  // escape sequences (arrow keys etc.) are skipped, not typed
  for (;;) {
    char buf[32];
    int n = read_input(buf, sizeof(buf));
    for (int i = 0; i < n; ++i) {
      char c = buf[i];
      bool lf_after_cr = read_skip_lf_ && c == '\n';
      read_skip_lf_ = false;
      if (lf_after_cr) continue;
      if (esc == 1) {
        esc = 0;
        if (c == '[' || c == 'O') { esc = 2; continue; }
      }
      if (esc == 2) { if (c >= 0x40 && c <= 0x7E) esc = 0; continue; }
      if (c == 0x1B) { esc = 1; continue; }
      if (c == '\r' || c == '\n') {
        if (newline) vt_->print("\r\n");
        read_skip_lf_ = c == '\r';
        read_more_ = String(buf + i + 1, n - i - 1) + read_more_;  // pasted lines after this one
        return s;
      }
      if (c == 0x7F || c == 0x08) {
        if (s.length()) {
          s.remove(s.length() - 1);
          if (echo || mask) vt_->print("\b \b");
        }
      } else if (c == 0x03) {  // Ctrl-C
        vt_->print("^C\r\n");
        read_cancelled_ = true;
        return "";
      } else if (mask) {  // secrets: printable ASCII only, one * each
        if ((uint8_t)c >= 0x20 && (uint8_t)c < 0x7F) {
          s += c;
          vt_->print("*");
        }
      } else if ((uint8_t)c >= 0x20) {
        s += c;
        if (echo) vt_->write(&c, 1);
      }
    }
    pump();
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

// Pasted PEM text: `first` (its BEGIN line) and the lines after it, up to an empty line (or Ctrl-C:
// ""). Lines are not echoed, a dot each.
String Console::read_pem_blocking(const String& first) {
  String text = first + "\n";
  for (;;) {
    String l = read_line_blocking(false, false, false);
    if (read_cancelled_) return "";
    l.trim();
    if (!l.length()) {
      vt_->print("\r\n");
      return text;
    }
    vt_->print(".");
    text += l + "\n";
    if (text.length() > 32 * 1024) return text;  // runaway input: what came so far
  }
}

bool Console::confirm(const char* question) {
  vt_->print(question);
  pump();
  String a = read_line_blocking(true);
  a.trim();
  return a == "yes";
}

void Console::poll() {
  int st = WiFi.status() == WL_CONNECTED ? 1 : 0;
  if (st != wifi_state_) {
    if (wifi_state_ != -1 && !ssh_->is_open() && (int32_t)(millis() - wifi_quiet_until_) >= 0) {
      // Announce on its own line, then restore the prompt and the half-typed command.
      vt_->print("\r\x1b[K");
      if (st) vt_->printf("[wifi] connected: %s (%s)\r\n", WiFi.SSID().c_str(), WiFi.localIP().toString().c_str());
      else vt_->print("[wifi] disconnected\r\n");
      redraw_line();
    }
    // The clock (reader status line) comes from NTP, in the zone set with "tz" (default UTC).
    if (st) {
      String tz = store::tz();
      configTzTime(tz.length() ? tz.c_str() : "UTC0", "pool.ntp.org", "time.google.com");
    }
    wifi_state_ = st;
  }
#if PT_POMODORO
  String pm = pomo::take_message();  // a phase ended: say so (in a session only the bar and the beep)
  if (pm.length() && !ssh_->is_open()) {
    vt_->print("\r\x1b[K");
    vt_->printf("[pomodoro] %s\r\n", pm.c_str());
    redraw_line();
  }
#endif
}

void Console::feed(const char* data, size_t len) {
  for (size_t i = 0; i < len; ++i) key(data[i]);
}

#if PT_LOCK
void Console::run_command(const String& line) {
  if (menu_) menu_close(false);
  if (search_) search_end(false);
  String keep = line_;
  size_t at = cur_;
  if (cur_ != line_.length()) { cur_ = line_.length(); redraw_line(); }
  vt_->print("\r\n");
  show_prompt();
  vt_->printf("%s\r\n", line.c_str());
  run(line);
  if (ssh_->is_open()) return;
  prompt();
  line_ = keep;
  cur_ = at;
  redraw_line();
}
#endif

// Repaints the input line and puts the cursor back where it belongs.
int Console::prompt_width() const {
  return g_sd_cwd == "/" ? 4 : display_width(g_sd_cwd.c_str(), g_sd_cwd.length()) + 5;  // "pt> " / "pt:<dir>> "
}

// Repaints the input line, which may wrap over several screen rows: back to the prompt's row,
// everything below it cleared, then the cursor put where it belongs.
void Console::redraw_line() {
  const int cols = vt_->cols();
  if (line_row_ > 0) vt_->printf("\x1b[%dA", line_row_);
  vt_->print("\r");
  show_prompt();
  vt_->print(line_.c_str());
  vt_->print("\x1b[J");
  int total = prompt_width() + display_width(line_.c_str(), line_.length());
  int pos = prompt_width() + display_width(line_.c_str(), cur_);
  // At the very end of a full row the terminal holds the cursor in the last column.
  int end_row = total > 0 && total % cols == 0 ? total / cols - 1 : total / cols;
  if (cur_ == line_.length()) {
    line_row_ = end_row;
    return;
  }
  int row = pos / cols, col = pos % cols;
  if (end_row > row) vt_->printf("\x1b[%dA", end_row - row);
  vt_->print("\r");
  if (col) vt_->printf("\x1b[%dC", col);
  line_row_ = row;
}

void Console::key(char c) {
  // Escape sequences: ESC [ <params> <final> or ESC O <final> (arrows, Home/End, Delete).
  if (esc_ == 1) { esc_ = (c == '[' || c == 'O') ? 2 : 0; esc_param_ = 0; return; }
  if (esc_ == 2) {
    if (c >= '0' && c <= '9') { esc_param_ = esc_param_ * 10 + (c - '0'); return; }
    if (c == ';') return;
    esc_ = 0;
    if (menu_) {  // in the Tab menu, arrows / Shift-Tab move the selection
      if (c == 'B' || c == 'C') { menu_move(1); return; }
      if (c == 'A' || c == 'D' || c == 'Z') { menu_move(-1); return; }
      menu_close(true);
    }
    if (search_) {  // arrows leave the search with the match on the line, ready to edit
      search_end(true);
      return;
    }
    if (c == 'A' || c == 'B') {
      hist_step(c == 'A' ? -1 : 1);
    } else if (c == 'D') {  // left
      cur_ = utf8_prev(line_, cur_);
      redraw_line();
    } else if (c == 'C') {  // right
      cur_ = utf8_next(line_, cur_);
      redraw_line();
    } else if (c == 'H' || (c == '~' && (esc_param_ == 1 || esc_param_ == 7))) {  // Home
      cur_ = 0;
      redraw_line();
    } else if (c == 'F' || (c == '~' && (esc_param_ == 4 || esc_param_ == 8))) {  // End
      cur_ = line_.length();
      redraw_line();
    } else if (c == '~' && esc_param_ == 3 && cur_ < line_.length()) {  // Delete
      line_.remove(cur_, utf8_next(line_, cur_) - cur_);
      redraw_line();
    }
    return;
  }
  if (search_ && c != 0x1B) {  // Ctrl-R search: typing refines it
    if (c == 0x12) { search_find(search_idx_ - 1); return; }          // Ctrl-R: older match
    if (c == 0x07 || c == 0x03) { search_end(false); return; }        // Ctrl-G / Ctrl-C: cancel
    if (c == '\t') { search_end(true); return; }                      // take it out to edit
    if (c == 0x7F || c == 0x08) {
      if (search_query_.length()) search_query_.remove(utf8_prev(search_query_, search_query_.length()));
      search_find(history_.size() - 1);
      return;
    }
    if (c == '\r' || c == '\n') { search_end(true); }                  // run it (falls through)
    else if ((uint8_t)c >= 0x20) {
      search_query_ += c;
      if (((uint8_t)c & 0xC0) != 0xC0) search_find(search_idx_ >= 0 ? search_idx_ : history_.size() - 1);
      return;
    } else { search_end(true); }
  }
  if (c == 0x12 && !menu_) {  // Ctrl-R: start a reverse incremental search
    hist_load();
    search_ = true;
    search_query_ = "";
    search_saved_ = line_;
    search_idx_ = -1;
    search_draw();
    return;
  }
  if (menu_ && c != 0x1B) {
    if (c == '\t') { menu_move(1); return; }
    if (c == '\r' || c == '\n') { menu_close(true); return; }  // accept the path, don't run yet
    if (c == 0x03 || c == 0x07) { menu_close(false); return; }  // Ctrl-C / Ctrl-G: as typed
    menu_close(true);                                           // anything else: keep it, go on
  }
  switch (c) {
    case 0x1B: esc_ = 1; return;
    case '\r':
    case '\n': {
      if (cur_ != line_.length()) { cur_ = line_.length(); redraw_line(); }  // below a wrapped line
      vt_->print("\r\n");
      String l = line_;
      line_space_ = l.startsWith(" ");
      l.trim();
      line_ = "";
      cur_ = 0;
      hist_pos_ = -1;
      if (l.length() && expand_bang(l)) {
        // zsh-like: no history for lines starting with a space, or carrying a WiFi password
        // (wifi <ssid> <password>; the password prompt is not part of the line)
        std::vector<String> w = split(l);
        bool secret = w.size() > 2 && w[0] == "wifi" && w[1] != "-e" && w[1] != "-d";
#if PT_LOCK
        secret |= w.size() > 2 && w[0] == "lock";  // a passcode typed after it by mistake
#endif
        if (!line_space_ && !secret) hist_add(l);
        run(l);
      }
      if (!ssh_->is_open()) prompt();
      return;
    }
    case 0x7F:
    case 0x08:
      if (cur_ > 0) {
        size_t p = utf8_prev(line_, cur_);
        line_.remove(p, cur_ - p);
        cur_ = p;
        redraw_line();
      }
      return;
    case '\t': complete(); return;
    case 0x01: cur_ = 0; redraw_line(); return;                           // Ctrl-A
    case 0x05: cur_ = line_.length(); redraw_line(); return;              // Ctrl-E
    case 0x02: cur_ = utf8_prev(line_, cur_); redraw_line(); return;      // Ctrl-B
    case 0x06: cur_ = utf8_next(line_, cur_); redraw_line(); return;      // Ctrl-F
    case 0x0B: line_.remove(cur_); redraw_line(); return;                 // Ctrl-K
    case 0x17: {                                                          // Ctrl-W
      size_t p = cur_;
      while (p > 0 && line_[p - 1] == ' ') --p;
      while (p > 0 && line_[p - 1] != ' ') --p;
      line_.remove(p, cur_ - p);
      cur_ = p;
      redraw_line();
      return;
    }
    case 0x03: vt_->print("^C\r\n"); line_ = ""; cur_ = 0; prompt(); return;          // Ctrl-C
    case 0x15: line_.remove(0, cur_); cur_ = 0; redraw_line(); return;                  // Ctrl-U
    case 0x0C: {  // Ctrl-L: clear the screen, keep the line
      String keep = line_;
      size_t at = cur_;
      vt_->print("\x1b[H\x1b[2J");
      prompt();
      line_ = keep;
      cur_ = at;
      redraw_line();
      return;
    }
    default:
      if ((uint8_t)c >= 0x20) {
        if (cur_ == line_.length()) {
          line_ += c;
          cur_ = line_.length();
          vt_->write(&c, 1);
          int total = prompt_width() + display_width(line_.c_str(), line_.length());
          line_row_ = total > 0 && total % vt_->cols() == 0 ? total / vt_->cols() - 1 : total / vt_->cols();
        } else {
          line_ = line_.substring(0, cur_) + c + line_.substring(cur_);
          ++cur_;
          // Mid-line: repaint once the UTF-8 sequence is complete (continuation bytes come next).
          if (((uint8_t)c & 0xC0) != 0xC0) redraw_line();
        }
      }
  }
}

void Console::run(const String& line) {
  auto a = split(line);
  if (a.empty()) return;
  const String& cmd = a[0];
  if (cmd == "help" || cmd == "?") cmd_help();
  else if (cmd == "wifi") cmd_wifi(a);
  else if (cmd == "scan") cmd_scan();
  else if (cmd == "status") cmd_status();
  else if (cmd == "keygen") cmd_keygen(a);
  else if (cmd == "pubkey") cmd_pubkey();
  else if (cmd == "hosts") cmd_hosts();
  else if (cmd == "host") cmd_host(a);
  else if (cmd == "ssh") cmd_ssh(a);
  else if (cmd == "known" || cmd == "forget") cmd_known(a);
#if PT_BBQ20KBD
  else if (cmd == "keymap" || cmd == "kbd") cmd_keymap(a);
#endif
  else if (cmd == "font") cmd_font(a);
  else if (cmd == "rotate" || cmd == "rot") cmd_rotate(a);
  else if (cmd == "standby") cmd_standby(a);
  else if (cmd == "bell") cmd_bell(a);
  else if (cmd == "epd") cmd_epd(a);
  else if (cmd == "tz") cmd_tz(a);
  else if (cmd == "date") cmd_date(a);
  else if (cmd == "statusbar") cmd_statusbar(a);
#if PT_POMODORO
  else if (cmd == "pomodoro" || cmd == "pomo") cmd_pomodoro(a);
#endif
#if PT_LOCK
  else if (cmd == "lock") cmd_lock(a);
#endif
#if PT_NETTOOLS
  else if (cmd == "ping") cmd_ping(a);
  else if (cmd == "nslookup") cmd_nslookup(a);
  else if (cmd == "scp") cmd_scp(a);
  else if (cmd == "wget" || cmd == "curl") cmd_wget(a);
#endif
#if PT_SDFILES
  else if (cmd == "ls") cmd_ls(a);
  else if (cmd == "cd") cmd_cd(a);
  else if (cmd == "pwd") vt_->printf("%s\r\n", g_sd_cwd.c_str());
  else if (cmd == "cat") cmd_cat(a);
  else if (cmd == "rm") cmd_rm(a);
  else if (cmd == "mv") cmd_mv(a);
  else if (cmd == "cp") cmd_cp(a);
  else if (cmd == "mkdir") cmd_mkdir(a);
  else if (cmd == "df") cmd_df(a);
#endif
#if PT_COVER
  else if (cmd == "cover") cmd_cover(a);
#endif
#if PT_CLIPBOARD
  else if (cmd == "clip") cmd_clip(a);
#endif
  else if (cmd == "history") cmd_history(a);
  else if (cmd == "poweroff" || cmd == "shutdown" || cmd == "off") cmd_poweroff(a);
#if PT_VIEW
  else if (cmd == "view") cmd_view(a);
#endif
#if PT_WEB
  else if (cmd == "web") cmd_web(a);
#endif
#if PT_DEBUG
  else if (cmd == "bench") cmd_bench();
  else if (cmd == "mirror") {
    mirror_all = a.size() > 1 && a[1] == "on";
    vt_->printf("SSH output mirrored to USB serial: %s\r\n", mirror_all ? "on" : "off");
  }
#endif
  else if (cmd == "clear") vt_->print("\x1b[H\x1b[2J");
  else if (cmd == "refresh") view_->clean_refresh();
  else if (cmd == "reboot") ESP.restart();
  else vt_->printf("unknown command: %s (try help)\r\n", cmd.c_str());
}

#if PT_DEBUG
// Rendering cost per cell.
void Console::cmd_bench() {
  CellStyle st;
  uint32_t chars[6] = {'A', 0, 0, 0, 0, 0};
  uint32_t t0 = micros();
  for (int i = 0; i < 1000; ++i) view_->draw_cell(i / view_->cols() % view_->rows(), i % view_->cols(), chars, 6, 1, st);
  uint32_t t1 = micros();
  st.bold = true;
  for (int i = 0; i < 1000; ++i) view_->draw_cell(i / view_->cols() % view_->rows(), i % view_->cols(), chars, 6, 1, st);
  uint32_t t2 = micros();
  chars[0] = ' ';
  st.bold = false;
  for (int i = 0; i < 1000; ++i) view_->draw_cell(i / view_->cols() % view_->rows(), i % view_->cols(), chars, 6, 1, st);
  uint32_t t3 = micros();
  vt_->redraw_all();
  vt_->render();
  uint32_t t4 = micros();
  chars[0] = 0x3023;  // CJK: efont path
  for (int i = 0; i < 20; ++i) view_->draw_cell(0, i * 2, chars, 6, 2, st);
  uint32_t t5 = micros();
  vt_->printf("CJK cell %lu us\r\n", (unsigned long)(t5 - t4) / 20);
  vt_->printf("per cell: glyph %lu us, bold %lu us, blank %lu us; full redraw %lu ms\r\n", (unsigned long)(t1 - t0) / 1000,
              (unsigned long)(t2 - t1) / 1000, (unsigned long)(t3 - t2) / 1000, (unsigned long)(t4 - t3) / 1000);
}
#endif  // PT_DEBUG

// Font sizes compiled in, as cell widths: "8|10|12|14|16".
static String font_sizes(const char* sep) {
  int n;
  const Font* const* all = font_list(n);
  String s;
  for (int i = 0; i < n; ++i) s += (i ? sep : "") + String(all[i]->w);
  return s;
}

// Only the commands this build has (see features.h); the Tab list below follows the same flags.
void Console::cmd_help() {
  vt_->print(
      "  wifi \"<ssid>\"                 save and join a network (asks for the password), or switch to a saved one\r\n"
      "  wifi -e \"<ssid>\" [pap]        join a WPA2-Enterprise network, e.g. eduroam (asks for the login)\r\n"
      "  wifi                          show state and the saved networks   wifi -d \"<ssid>\": forget one\r\n"
      "  scan                          list networks\r\n"
      "  keygen [-f]                   create the device ed25519 key (-f replaces it)\r\n"
      "  pubkey                        show the public key (+ QR, + USB serial)\r\n"
      "  hosts                         saved hosts\r\n"
      "  host add <name> <user@host[:port]> [via <name> | via cloudflare]   host rm <name>\r\n"
      "  host token <name> [clear]     Cloudflare Access service token for a via cloudflare host\r\n"
      "  ssh <name> | ssh <user@host[:port]> [via <name> | via cloudflare]   (~. disconnects)\r\n"
      "  known                         trusted host keys        forget <host:port>\r\n"
#if PT_BBQ20KBD
      "  kbd | keymap [reset]           BBQ20KBD state / key map\r\n"
#endif
  );
  String fs = "  font [" + font_sizes("|") + "|+|-]";
  while (fs.length() < 32) fs += ' ';
  vt_->printf("%sterminal font size (cell width in px)\r\n", fs.c_str());
  vt_->print(
      "  rotate [auto|lock|0|90|180|270]  screen rotation (auto = follow the IMU)\r\n"
      "  standby [now | off | <minutes>]  sleep after that long without input (default 10)\r\n"
      "  bell [on|off]                 beep on the terminal bell (^G)\r\n"
      "  epd [period ms]               e-ink frame period: longer = cleaner, shorter = faster\r\n"
      "  tz [city | detect | utc]      time zone: interactive search, e.g. tz london / tz 上海\r\n"
      "  date                          current date and time\r\n"
      "  statusbar [on|off]            the bar at the top: time, host, WiFi, battery\r\n"
#if PT_POMODORO
      "  pomo [start [min] | pause | resume | skip | stop | status | set ...]   pomodoro timer (plain pomo: the timer page)\r\n"
#endif
#if PT_LOCK
      "  lock [on | off | now | passcode | clear]   screen lock with a PIN or password (Fn page: Lock)\r\n"
#endif
#if PT_VIEW
      "  view [<file> | <dir>/ | <name>:<path> | <n>]  read txt/md/epub/cbz (SD or host), pdf (host); plain view: books\r\n"
#endif
#if PT_NETTOOLS
      "  ping <host> [n] | nslookup <name>   network checks (Ctrl-C stops)\r\n"
      "  scp [-r] <host>:<path> [sd path] | scp [-r] <sd path> <host>:[path] | scp <h1>:<p> <h2>:[p]\r\n"
      "  wget <url> [sd path]          download to the microSD card\r\n"
#endif
#if PT_WEB
      "  web [<address> | <search words>]  simple text web browser (plain web: last page)\r\n"
#endif
#if PT_SDFILES
      "  cd pwd ls cat cp mv rm mkdir df   files on the microSD card (Tab completes)\r\n"
      "  history [n | -c]            past commands (Up/Down: by prefix, Ctrl-R: search, !! !n !abc)\r\n"
#else
      "  history [n | -c]            past commands since boot (Up/Down, Ctrl-R, !! !n !abc)\r\n"
#endif
#if PT_CLIPBOARD
      "  clip [text | clear]          the clipboard (long press + drag copies; Fn page Paste)\r\n"
#endif
#if PT_COVER
      "  poweroff | cover [<picture> | off]   power off, showing the cover picture (plain cover: preview)\r\n"
#if PT_LOCK
      "  cover lock [<picture> | off]   the cover shown instead while the lock is on (plain: preview)\r\n"
#endif
#else
      "  poweroff                      power off (the power button does the same)\r\n"
#endif
#if PT_DEBUG
      "  bench | mirror [on|off]       developer: cell rendering cost / SSH output on USB serial\r\n"
#endif
      "  status | clear | refresh | reboot\r\n");
}

void Console::cmd_wifi(const std::vector<String>& a) {
  if (a.size() == 1) {
    bool up = WiFi.status() == WL_CONNECTED;
    if (up)
      vt_->printf("connected to %s, %s, RSSI %d dBm\r\n", WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(),
                  WiFi.RSSI());
    else
      vt_->print("not connected\r\n");
    auto nets = store::wifi_nets();
    if (nets.empty()) vt_->print("no network saved: wifi \"<ssid>\"\r\n");
    else vt_->print("saved, most recent first (the strongest one in range is joined):\r\n");
    for (auto& n : nets) {
      const store::WifiEap& e = n.eap;
      vt_->printf(" %s %s", up && n.ssid == WiFi.SSID() ? "*" : " ", n.ssid.c_str());
      if (e.inner.length())
        vt_->printf("  802.1X: %s as %s%s%s, %s", wifi_eap_name(e.inner), e.user.c_str(),
                    e.anon.length() ? ", outer identity " : "", e.anon.c_str(),
                    e.ca.length() ? "server checked against the saved CA" : "server NOT checked (no CA)");
      else if (!n.pass.length())
        vt_->print("  (open)");
      vt_->print("\r\n");
    }
    int r = wifi_last_reason();
    if (!up && r) {
      const char* t = wifi_reason_text(r);
      vt_->printf("last error: %d%s%s\r\n", r, *t ? ", " : "", t);
    }
    return;
  }
  if (a[1] == "-e") {
    cmd_wifi_eap(a);
    return;
  }
  if (a[1] == "-d") {
    if (a.size() != 3) { vt_->print("usage: wifi -d \"<ssid>\"\r\n"); return; }
    if (!store::remove_wifi(a[2])) { vt_->printf("%s is not saved\r\n", a[2].c_str()); return; }
    vt_->printf("forgot %s\r\n", a[2].c_str());
    if (WiFi.SSID() == a[2] || WiFi.status() != WL_CONNECTED) {
      WiFi.disconnect();
      wifi_join();  // another saved one, if any
    }
    return;
  }
  if (a.size() > 3) { vt_->print("usage: wifi \"<ssid>\" [password]   (quote a name with spaces)\r\n"); return; }
  store::WifiNet n;
  bool saved = store::find_wifi(a[1], n);
  String pass;
  if (a.size() > 2) {
    pass = a[2];
  } else {
    vt_->print(saved ? "password (not shown, Enter: the saved settings): "
                     : "password (not shown, empty for an open network): ");
    pump();
    pass = read_line_blocking(false);
    if (read_cancelled_) return;
  }
  if (!saved || pass.length()) {
    n = store::WifiNet();
    n.ssid = a[1];
    n.pass = pass;
  }
  store::put_wifi(n);  // as the most recent (a personal network has no CA: always fits)
  WiFi.disconnect();
  wifi_join(n.ssid);
  wait_wifi(n.ssid);
}

// wifi -e <ssid> [pap]: a WPA2-Enterprise network (eduroam and the like).
void Console::cmd_wifi_eap(const std::vector<String>& a) {
  if (a.size() < 3 || a.size() > 4 || (a.size() == 4 && a[3] != "pap" && a[3] != "mschapv2")) {
    vt_->print("usage: wifi -e \"<ssid>\" [pap]   (pap: TTLS-PAP; default PEAP or TTLS with MSCHAPv2)\r\n");
    return;
  }
  String ssid = a[2];
  store::WifiEap e;
  e.inner = a.size() == 4 ? a[3] : String("mschapv2");
  vt_->print("username (often the full address, user@example.edu): ");
  pump();
  e.user = read_line_blocking(true);
  e.user.trim();
  if (!e.user.length()) { vt_->print("cancelled\r\n"); return; }
  vt_->print("password (not shown): ");
  pump();
  String pass = read_line_blocking(false);
  if (!pass.length()) { vt_->print("cancelled\r\n"); return; }
  vt_->print("outer identity, e.g. anonymous@example.edu (Enter: the username): ");
  pump();
  e.anon = read_line_blocking(true);
  if (read_cancelled_) return;
  e.anon.trim();
  vt_->print("CA certificate: a .pem/.crt/.cer file on the microSD card, or paste the PEM text\r\n"
             "and an empty line (Enter: none): ");
  pump();
  String path = read_line_blocking(true);
  if (read_cancelled_) return;
  path.trim();
  if (path.startsWith("-----BEGIN")) {
    String text = read_pem_blocking(path);
    if (read_cancelled_) return;
    String err;
    if (!wifi_ca_pem((const uint8_t*)text.c_str(), text.length(), e.ca, err)) {
      vt_->printf("%s: nothing saved\r\n", err.c_str());
      return;
    }
    if (e.ca.length() > 6000) {
      vt_->print("more than 6000 bytes of certificates: paste only the root CA. Nothing saved\r\n");
      return;
    }
  } else if (path.length()) {
    String err;
    if (!sd_mount(err)) { vt_->printf("%s: nothing saved\r\n", err.c_str()); return; }
    File f = SD.open(sd_abs(path), FILE_READ);
    if (!f || f.isDirectory()) { vt_->printf("%s: not found, nothing saved\r\n", path.c_str()); return; }
    size_t n = f.size();
    if (n > 32 * 1024) { vt_->print("file too large for a CA certificate: nothing saved\r\n"); return; }
    std::unique_ptr<uint8_t[]> buf(new uint8_t[n ? n : 1]);
    n = f.read(buf.get(), n);
    f.close();
    if (!wifi_ca_pem(buf.get(), n, e.ca, err)) { vt_->printf("%s: nothing saved\r\n", err.c_str()); return; }
    if (e.ca.length() > 6000) {
      vt_->print("more than 6000 bytes of certificates: keep only the root CA in the file. Nothing saved\r\n");
      return;
    }
  } else {
    vt_->print("\x1b[1mwarning:\x1b[0m without a CA certificate the server is not checked: a fake access point\r\n"
               "with the same name could capture this password. Your IT pages usually offer the CA.\r\n");
  }
  store::WifiNet n;
  n.ssid = ssid;
  n.pass = pass;
  n.eap = e;
  if (!store::put_wifi(n)) {
    vt_->print("not enough room in the settings storage for the CA: nothing saved\r\n");
    return;
  }
  WiFi.disconnect();
  wifi_join(ssid);
  wait_wifi(ssid);
}

// After joining: wait for the address (up to 20 s, q stops waiting) and say how it went.
void Console::wait_wifi(const String& ssid) {
  vt_->printf("joining %s ... (q: stop waiting)\r\n", ssid.c_str());
  pump();
  for (uint32_t t0 = millis(); millis() - t0 < 20000;) {
    if (WiFi.status() == WL_CONNECTED) {
      vt_->printf("connected to %s, %s\r\n", WiFi.SSID().c_str(), WiFi.localIP().toString().c_str());
      return;
    }
    wifi_poll();  // not around: another saved network
    if (interrupted()) break;
    vTaskDelay(pdMS_TO_TICKS(100));
  }
  int r = wifi_last_reason();
  const char* t = wifi_reason_text(r);
  if (r)
    vt_->printf("not connected yet: %d%s%s (it keeps trying; wifi shows the state)\r\n", r, *t ? ", " : "", t);
  else
    vt_->print("not connected yet (it keeps trying; wifi shows the state)\r\n");
}

void Console::cmd_scan() {
  vt_->print("scanning ...\r\n");
  pump();
  view_->flush();
  WiFi.mode(WIFI_STA);
  // A scan for another saved network may be running (wifi_poll): let it finish.
  for (uint32_t t0 = millis(); WiFi.scanComplete() == WIFI_SCAN_RUNNING && millis() - t0 < 10000;) delay(100);
  // The driver refuses to scan while it is trying to join (a saved network out of range keeps it
  // trying): stop that first, and join again afterwards.
  bool idle = WiFi.status() != WL_CONNECTED;
  if (idle) {
    WiFi.setAutoReconnect(false);  // its retry would abort the scan; wifi_join turns it back on
    WiFi.disconnect();
  }
  int n = WiFi.scanNetworks();
  for (int i = 0; n == WIFI_SCAN_FAILED && i < 3; ++i) {
    delay(300);
    n = WiFi.scanNetworks();
  }
  for (int i = 0; i < n && i < 20; ++i) {
    wifi_auth_mode_t m = WiFi.encryptionType(i);
    vt_->printf("  %4d dBm  %s%s\r\n", WiFi.RSSI(i), WiFi.SSID(i).c_str(),
                m == WIFI_AUTH_OPEN                                         ? "  (open)"
                : m == WIFI_AUTH_ENTERPRISE || m == WIFI_AUTH_WPA3_ENT_192 ? "  (enterprise: wifi -e)"
                                                                            : "");
  }
  if (n == 0) vt_->print("  nothing found\r\n");
  else if (n < 0) vt_->printf("  scan failed (%d)\r\n", n);
  WiFi.scanDelete();
  if (idle) wifi_join();
}

void Console::cmd_status() {
  vt_->printf("battery %d%% (%d mV)%s\r\n", M5.Power.getBatteryLevel(), M5.Power.getBatteryVoltage(),
              M5.Power.isCharging() == m5::Power_Class::is_charging ? ", charging" : "");
  if (WiFi.status() == WL_CONNECTED)
    vt_->printf("wifi %s, %s, RSSI %d dBm\r\n", WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(), WiFi.RSSI());
  else
    vt_->print("wifi not connected\r\n");
  vt_->printf("heap %u internal, %u psram free\r\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
              (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
  vt_->printf("last boot: %s\r\n", store::last_boot().c_str());
  vt_->printf("%s\r\n", power_info().c_str());
#if PT_VIEW
  vt_->printf("%s\r\n", rd::emoji_info());
#endif
  if (disp_) vt_->printf("font %s, rotation %s\r\n", disp_->font_info().c_str(), disp_->rotation_info().c_str());
  String fp = sshkey::fingerprint();
  vt_->printf("device key %s\r\n", fp.length() ? fp.c_str() : "(none: run keygen)");
}

void Console::cmd_keygen(const std::vector<String>& a) {
  bool force = a.size() > 1 && a[1] == "-f";
  if (sshkey::exists() && !force) {
    vt_->print("a device key already exists (keygen -f replaces it; machines that trust the old key\r\n"
               "will then refuse this device)\r\n");
    return;
  }
  vt_->print("generating ed25519 key ...\r\n");
  pump();
  view_->flush();
  String e;
  if (!sshkey::generate(e)) {
    vt_->printf("failed: %s\r\n", e.c_str());
    return;
  }
  vt_->printf("done: %s\r\nrun pubkey to show it\r\n", sshkey::fingerprint().c_str());
}

void Console::cmd_pubkey() {
  String pub = sshkey::public_line();
  if (!pub.length()) {
    vt_->print("no device key yet: run keygen\r\n");
    return;
  }
  // Also on USB serial, ready to paste into authorized_keys.
  usb_printf("\r\n%s\r\n", pub.c_str());

  // Full-screen page: wrapped key text and a QR code. Any key returns to the terminal.
  view_->flush();
  auto& c = view_->canvas();
  const int W = view_->width(), H = view_->height();
  const bool portrait = H > W;
  c.fillScreen(c.color888(255, 255, 255));
  c.setFont(&fonts::efontCN_16);
  c.setTextColor(c.color888(0, 0, 0));
  c.drawString("Device public key - add this line to ~/.ssh/authorized_keys", 12, 12);
  c.setFont(&fonts::efontCN_24);
  const int per_line = portrait ? 42 : 46;
  int y = 44;
  for (size_t i = 0; i < pub.length(); i += per_line, y += 28)
    c.drawString(pub.substring(i, std::min(pub.length(), i + per_line)).c_str(), 12, y);
  c.drawString(sshkey::fingerprint().c_str(), 12, y + 16);
  c.drawString("Also printed on USB serial.  Press any key.", 12, H - 40);
  if (portrait) c.qrcode(pub.c_str(), (W - 400) / 2, y + 70, 400, 1);
  else c.qrcode(pub.c_str(), 600, 60, 340, 1);
  view_->clean_refresh();

  for (;;) {  // wait for a key
    char buf[16];
    if (read_(buf, sizeof(buf)) > 0) break;
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  if (disp_ && disp_->redraw) disp_->redraw();
  else { view_->fill(255); vt_->redraw_all(); vt_->render(); }
  view_->clean_refresh();
}

void Console::cmd_hosts() {
  auto hs = store::hosts();
  if (hs.empty()) vt_->print("no saved hosts (host add <name> <user@host[:port]> [via <name> | via cloudflare])\r\n");
  int width = 10;  // the names column fits the longest name
  for (auto& h : hs) width = std::max(width, (int)h.name.length());
  for (auto& h : hs) {
    String id, secret;
    String via = h.cf ? String("  via cloudflare") + (store::cf_token(h.name, id, secret) ? " (service token)" : "")
                 : h.jump.length() ? "  via " + h.jump
                                   : String();
    vt_->printf("  %-*s %s@%s:%u%s\r\n", width, h.name.c_str(), h.user.c_str(), h.host.c_str(), h.port, via.c_str());
  }
}

void Console::cmd_host(const std::vector<String>& a) {
  if (a.size() >= 3 && a[1] == "rm") {
    vt_->print(store::remove_host(a[2]) ? "removed\r\n" : "no such host\r\n");
    return;
  }
  if (a.size() >= 3 && a[1] == "token") {
    store::Host h;
    if (!store::find_host(a[2], h) || !h.cf) {
      vt_->printf("%s is not a saved host reached via cloudflare\r\n", a[2].c_str());
      return;
    }
    if (a.size() == 4 && a[3] == "clear") {
      store::set_cf_token(h.name, "", "");
      vt_->print("service token removed\r\n");
      return;
    }
    if (a.size() != 3) {
      vt_->print("usage: host token <name> [clear]\r\n");
      return;
    }
    vt_->print("Cloudflare Access service token, client ID: ");
    pump();
    String id = read_line_blocking(true);
    id.trim();
    if (!id.length()) { vt_->print("cancelled\r\n"); return; }
    vt_->print("client secret (not shown): ");
    pump();
    String secret = read_line_blocking(false);
    secret.trim();
    if (!secret.length() || id.indexOf(' ') >= 0 || secret.indexOf(' ') >= 0) { vt_->print("cancelled\r\n"); return; }
    store::set_cf_token(h.name, id, secret);
    vt_->print("saved\r\n");
    return;
  }
  SshTarget t;
  if (a.size() < 4 || a[1] != "add" || !parse_target(a[3], t) || (a.size() > 4 && (a.size() != 6 || a[4] != "via"))) {
    vt_->print("usage: host add <name> <user@host[:port]> [via <name> | via cloudflare]   |   host rm <name>\r\n"
               "       host token <name> [clear]   (Cloudflare Access service token)\r\n");
    return;
  }
  if (a[2] == "cloudflare") {
    vt_->print("\"cloudflare\" is reserved for via cloudflare: pick another name\r\n");
    return;
  }
  store::Host h;
  h.name = a[2];
  h.user = t.user;
  h.host = t.host;
  h.port = t.port;
  if (a.size() == 6 && a[5] == "cloudflare") {
    h.cf = true;
  } else if (a.size() == 6) {
    store::Host j;
    if (!store::find_host(a[5], j)) {
      vt_->printf("unknown jump host %s\r\n", a[5].c_str());
      return;
    }
    h.jump = a[5];
  }
  String id, secret;
  if (!h.cf && store::cf_token(h.name, id, secret)) store::set_cf_token(h.name, "", "");
  store::put_host(h);
  vt_->print("saved\r\n");
}

void Console::cmd_ssh(const std::vector<String>& a) {
  if (a.size() < 2) {
    vt_->print("usage: ssh <name> | ssh <user@host[:port]> [via <name> | via cloudflare]\r\n");
    return;
  }
  if (WiFi.status() != WL_CONNECTED) {
    vt_->print("wifi not connected\r\n");
    return;
  }
  SshTarget t, j;
  bool has_jump = false;
  store::Host h;
  if (store::find_host(a[1], h)) {
    t = target_of(h);
    if (h.jump.length()) {
      store::Host jh;
      if (!store::find_host(h.jump, jh)) {
        vt_->printf("jump host %s is not saved\r\n", h.jump.c_str());
        return;
      }
      j = target_of(jh);
      has_jump = true;
    }
  } else if (!parse_target(a[1], t)) {
    vt_->printf("unknown host %s (hosts lists saved ones)\r\n", a[1].c_str());
    return;
  }
  if (a.size() == 4 && a[2] == "via" && a[3] == "cloudflare") {
    t.cf = true;
  } else if (a.size() == 4 && a[2] == "via") {
    store::Host jh;
    if (!store::find_host(a[3], jh)) {
      vt_->printf("unknown jump host %s\r\n", a[3].c_str());
      return;
    }
    j = target_of(jh);
    has_jump = true;
  }
  if (ssh_->open(t, has_jump ? &j : nullptr, *this, vt_->cols(), vt_->rows())) {
    ssh_->set_label(a[1]);  // the saved name (or user@host as typed) for the status bar
    vt_->reset();  // the remote side owns the screen now
  }
}

#if PT_BBQ20KBD
void Console::cmd_keymap(const std::vector<String>& a) {
  if (!kbd_ || !km_) return;
  if (a.size() > 1 && a[1] == "reset") {
    store::set_keymap("");
    km_->load_default();
    vt_->print("key map reset to the built-in default\r\n");
    return;
  }
  if (kbd_->connected())
    vt_->printf("BBQ20KBD connected (i2c_puppet %u.%u)\r\n", kbd_->firmware_version() >> 4, kbd_->firmware_version() & 15);
  else
    vt_->print("BBQ20KBD not found on the back connector (G2 = SDA, G1 = SCL, 3V3, GND)\r\n");
  vt_->printf("key map: %s, %d entries\r\n", km_->is_default() ? "built-in default" : "custom", km_->entries());
}
#endif  // PT_BBQ20KBD

void Console::cmd_known(const std::vector<String>& a) {
  if (a[0] == "forget") {
    if (a.size() < 2) { vt_->print("usage: forget <host:port>\r\n"); return; }
    String hp = a[1].indexOf(':') < 0 ? a[1] + ":22" : a[1];
    vt_->print(store::forget(hp) ? "forgotten\r\n" : "not known\r\n");
    return;
  }
  auto ks = store::known_all();
  if (ks.empty()) vt_->print("no trusted host keys yet\r\n");
  for (auto& k : ks) vt_->printf("  %s  %s\r\n", k.first.c_str(), k.second.c_str());
}

void Console::cmd_font(const std::vector<String>& a) {
  if (!disp_) return;
  if (a.size() > 1) {
    bool ok;
    if (a[1] == "+") ok = disp_->set_font(1, 0);
    else if (a[1] == "-") ok = disp_->set_font(-1, 0);
    else ok = disp_->set_font(0, a[1].toInt());
    if (!ok) vt_->printf("sizes: %s (cell width), or + / -\r\n", font_sizes(" ").c_str());
  }
  vt_->printf("font %s\r\n", disp_->font_info().c_str());
}

// Standby: WiFi off and the chip in light sleep, the screen as it was; a touch wakes it. Not with
// an SSH session open, a command or full-screen page running, the pomodoro timer counting or a
// computer on the USB port (the main loop decides; "now" skips the last check).
void Console::cmd_standby(const std::vector<String>& a) {
  if (!disp_ || !disp_->standby) return;
  if (a.size() > 1) {
    const String& v = a[1];
    int m = v == "now" ? -1 : v == "off" || v == "0" ? 0 : v.toInt();
    if (m == 0 && v != "off" && v != "0") m = -3;  // not a number
    if (m < -1 || m > 1440) {
      vt_->print("standby now | off | <minutes, 1-1440>\r\n");
      return;
    }
    if (m == -1) {
      vt_->print("standby: touch the screen to wake up\r\n");
      pump();
      disp_->standby(-1);
      vt_->print("awake\r\n");
      return;
    }
    disp_->standby(m);
  }
  int m = disp_->standby(-2);
  if (m) vt_->printf("standby after %d min without input (not with an SSH session, a command running, the pomodoro\r\n"
                     "timer counting or a computer on USB); touch the screen to wake up\r\n", m);
  else vt_->print("standby off\r\n");
}

void Console::cmd_rotate(const std::vector<String>& a) {
  if (!disp_) return;
  if (a.size() > 1) {
    const String& v = a[1];
    if (v == "auto") disp_->set_rotation(-1);
    else if (v == "lock") disp_->set_rotation(4);
    else if (v == "0" || v == "90" || v == "180" || v == "270") disp_->set_rotation(v.toInt() / 90);
    else vt_->print("rotate auto | lock | 0 | 90 | 180 | 270\r\n");
  }
  vt_->printf("rotation %s\r\n", disp_->rotation_info().c_str());
}

void Console::cmd_bell(const std::vector<String>& a) {
  if (!disp_ || !disp_->bell) return;
  int on = -1;
  if (a.size() > 1) on = a[1] == "on" ? 1 : a[1] == "off" ? 0 : -1;
  vt_->printf("bell %s\r\n", disp_->bell(on) ? "on" : "off");
}

void Console::cmd_epd(const std::vector<String>& a) {
  if (!disp_ || !disp_->epd_period) return;
  int ms = a.size() > 1 ? a[1].toInt() : 0;
  if (a.size() > 1 && (ms < 4 || ms > 40)) {
    vt_->print("epd <4..40>   frame period in ms (default 15)\r\n");
    return;
  }
  vt_->printf("e-ink frame period %d ms (a key press takes ~5 frames)\r\n", disp_->epd_period(ms));
}

// ---------------------------------------------------------------------------
// Time zone. Stored as a POSIX TZ rule (what the C library understands, summer time included),
// picked from a built-in list by city or zone name; the clock itself comes from NTP over WiFi.

static void print_now(Vt* vt) {
  time_t now = time(nullptr);
  if (now < 1600000000) {
    vt->print("clock not set yet (it comes from NTP once WiFi is connected)\r\n");
    return;
  }
  char buf[48];
  strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S %Z (UTC%z)", localtime(&now));
  vt->printf("%s\r\n", buf);
}

static String lower(String s) {
  s.toLowerCase();
  return s;
}

void Console::tz_set(const String& posix, const String& name) {
  store::set_tz(posix == "UTC0" ? String() : posix);
  store::set_tz_name(name);
  setenv("TZ", posix.length() ? posix.c_str() : "UTC0", 1);
  tzset();
  vt_->printf("time zone: %s\r\n", name.length() ? name.c_str() : posix.c_str());
  print_now(vt_);
}

bool Console::tz_pick(const String& query) {
  String q = lower(query);
  q.trim();
  // Whole-word matches win ("london"); "new" matches New York and New Zealand alike, so
  // several of them still ask.
  std::vector<int> exact, partial;
  for (int i = 0; i < kTzZoneCount; ++i) {
    String name = lower(kTzZones[i].name), alias = String(" ") + kTzZones[i].aliases + " ";
    if (name == q || alias.indexOf(" " + q + " ") >= 0) exact.push_back(i);
    else if (name.indexOf(q) >= 0 || alias.indexOf(q) >= 0) partial.push_back(i);
  }
  std::vector<int> hits = exact.empty() ? partial : exact;
  if (hits.empty()) {
    vt_->printf("no time zone matches \"%s\" (try a big city or country name, or detect)\r\n", query.c_str());
    return false;
  }
  int pick = hits[0];
  if (hits.size() > 1) {
    for (size_t k = 0; k < hits.size() && k < 30; ++k) {
      const TzZone& z = kTzZones[hits[k]];
      vt_->printf("  %2u  %-32s %s\r\n", (unsigned)k + 1, z.name, z.posix);
    }
    vt_->print("number (Enter cancels): ");
    pump();
    String a = read_line_blocking(true);
    a.trim();
    int n = a.toInt();
    if (n < 1 || n > (int)std::min<size_t>(hits.size(), 30)) return false;
    pick = hits[n - 1];
  }
  tz_set(kTzZones[pick].posix, kTzZones[pick].name);
  return true;
}

// Asks a public geolocation service which zone the device's public IP is in (only when the user
// chooses "detect": it sends the IP address to that service).
void Console::tz_detect() {
#if PT_NETTOOLS || PT_WEB
  if (WiFi.status() != WL_CONNECTED) { vt_->print("wifi not connected\r\n"); return; }
  vt_->print("asking ip-api.com for this network's time zone ...\r\n");
  pump();
  WiFiClient c;
  HTTPClient http;
  http.setTimeout(8000);
  String zone;
  if (http.begin(c, "http://ip-api.com/json/?fields=timezone") && http.GET() == 200) {
    String body = http.getString();
    int k = body.indexOf("\"timezone\":\"");
    if (k >= 0) zone = body.substring(k + 12, body.indexOf('"', k + 12));
  }
  http.end();
  if (!zone.length()) { vt_->print("could not detect the time zone\r\n"); return; }
  for (int i = 0; i < kTzZoneCount; ++i) {
    if (zone == kTzZones[i].name) {
      vt_->printf("detected %s - use it? (yes/no) ", zone.c_str());
      pump();
      String a = read_line_blocking(true);
      a.trim();
      if (a == "yes" || a == "y") tz_set(kTzZones[i].posix, kTzZones[i].name);
      return;
    }
  }
  vt_->printf("detected %s, which is not in the built-in list: search for a nearby city instead\r\n", zone.c_str());
#else
  vt_->print("detect needs a build with PT_NETTOOLS or PT_WEB\r\n");
#endif
}

void Console::cmd_tz(const std::vector<String>& a) {
  String arg;
  for (size_t i = 1; i < a.size(); ++i) arg += (i > 1 ? " " : "") + a[i];
  if (!arg.length()) {  // interactive
    String name = store::tz_name(), tz = store::tz();
    vt_->printf("time zone: %s%s%s\r\n", name.length() ? name.c_str() : (tz.length() ? tz.c_str() : "UTC"),
                name.length() && tz.length() ? "  " : "", name.length() ? tz.c_str() : "");
    print_now(vt_);
    vt_->print("city / country / zone to search (e.g. london, 上海, tokyo), 'detect', or Enter to keep: ");
    pump();
    arg = read_line_blocking(true);
    arg.trim();
    if (!arg.length()) return;
  }
  if (arg == "detect") { tz_detect(); return; }
  if (lower(arg) == "utc") { tz_set("UTC0", "UTC"); return; }
  // A POSIX rule typed in directly, e.g. CET-1CEST,M3.5.0,M10.5.0/3
  // (a name or <+hh> offset followed by digits; city names never contain digits)
  bool rule = (isalpha((uint8_t)arg[0]) || arg[0] == '<') && arg.indexOf('/') < 0 && arg.indexOf(' ') < 0 &&
              (arg.indexOf(',') >= 0 || isdigit((uint8_t)arg[arg.length() - 1]));
  if (rule) { tz_set(arg, ""); return; }
  tz_pick(arg);
}

void Console::cmd_statusbar(const std::vector<String>& a) {
  if (!disp_ || !disp_->statusbar) return;
  int on = -1;
  if (a.size() > 1) on = a[1] == "on" ? 1 : a[1] == "off" ? 0 : -1;
  vt_->printf("status bar %s\r\n", disp_->statusbar(on) ? "on" : "off");
}

void Console::cmd_date(const std::vector<String>&) {
  String name = store::tz_name();
  print_now(vt_);
  if (name.length()) vt_->printf("time zone %s\r\n", name.c_str());
}

#if PT_VIEW
void Console::cmd_view(const std::vector<String>& a) {
  ViewerIo io{view_, read_, this, disp_ ? disp_->set_rotation : nullptr};
  view_opened_ = false;
  if (a.size() == 1) {  // plain "view": the books screen; closing a book comes back to it
    for (;;) {
      if (disp_ && disp_->fullscreen) disp_->fullscreen(true);
      String err, pick;
      {
        Viewer shelf(io);
        pick = shelf.library("", err);
      }
      if (disp_ && disp_->fullscreen) disp_->fullscreen(false);
      if (disp_ && disp_->redraw) disp_->redraw();
      else { view_->fill(255); vt_->redraw_all(); vt_->render(); }
      view_->clean_refresh();
      if (err.length()) vt_->printf("view: %s\r\n", err.c_str());
      if (!pick.length()) return;
      cmd_view({"view", pick});
      if (!view_opened_) return;  // it said why on the terminal
    }
  }
  String arg = a[1];
  bool number = arg.length() > 0;
  for (size_t i = 0; i < arg.length(); ++i) number &= isdigit((uint8_t)arg[i]) != 0;
  if (number) {
    int k = arg.toInt();
    if (k < 1 || k > (int)view_list_.size()) {
      vt_->print("no such entry in the last listing (view <folder>/ lists one)\r\n");
      return;
    }
    arg = view_list_[k - 1];
  }
  ViewSource src;
  String err;
  std::vector<ViewEntry> list;
  String shown;  // what the listing is of, and the prefix of its entries
  store::Host h;
  int colon = arg.indexOf(':');
  if (colon > 0 && store::find_host(arg.substring(0, colon), h)) {
    if (WiFi.status() != WL_CONNECTED) {
      vt_->print("wifi not connected\r\n");
      return;
    }
    src.remote = true;
    src.host = h.name;
    src.target = target_of(h);
    if (h.jump.length()) {
      store::Host jh;
      if (!store::find_host(h.jump, jh)) {
        vt_->printf("jump host %s is not saved\r\n", h.jump.c_str());
        return;
      }
      src.jump = target_of(jh);
      src.has_jump = true;
    }
    src.path = arg.substring(colon + 1);
    if (!src.path.length() || src.path.endsWith("/")) {
      if (!viewer_list_remote(src, list, io, err)) {
        vt_->printf("view: %s\r\n", err.c_str());
        return;
      }
      shown = h.name + ":" + src.path;
    }
  } else {
    String dir = arg;
    bool is_dir = !arg.length() || arg.endsWith("/");
    if (!is_dir && !viewer_sd_resolve(dir, is_dir, err)) {
      vt_->printf("view: %s\r\n", err.c_str());
      return;
    }
    if (is_dir) {
      if (dir.endsWith("/") && dir.length() > 1) dir.remove(dir.length() - 1);
      if (!viewer_list_sd(dir, list, err)) {
        vt_->printf("view: %s\r\n", err.c_str());
        return;
      }
      shown = dir == "/" ? String("/") : dir + "/";
    }
    src.path = dir;
  }
  if (shown.length()) {  // a listing
    view_list_.clear();
    size_t first = 0;
    vt_->printf("%s\r\n", shown.c_str());
    if (list.empty()) vt_->print("  (no txt / md / epub / cbz / pdf files)\r\n");
    for (size_t i = 0; i < list.size(); ++i) {
      view_list_.push_back(shown + list[i].name);
      unsigned no = (unsigned)(first + i + 1);
      if (list[i].size >= (1u << 20)) vt_->printf("  %2u  %-40s %5.1f MB\r\n", no, list[i].name.c_str(), list[i].size / 1048576.0);
      else if (list[i].size) vt_->printf("  %2u  %-40s %5u KB\r\n", no, list[i].name.c_str(), (unsigned)((list[i].size + 1023) >> 10));
      else vt_->printf("  %2u  %s\r\n", no, list[i].name.c_str());
    }
    if (!view_list_.empty()) vt_->print("view <number> opens one\r\n");
    return;
  }

  vt_->printf("opening %s ...\r\n", src.path.c_str());
  pump();
  view_->flush();
  auto* v = new Viewer(io);
  if (!v->load(src, err)) {
    vt_->printf("view: %s\r\n", err.c_str());
    delete v;
    return;
  }
  if (disp_ && disp_->fullscreen) disp_->fullscreen(true);
  view_opened_ = true;
  v->run();
  String next = v->next_book();  // picked from the viewer's own book list
  delete v;
  if (disp_ && disp_->fullscreen) disp_->fullscreen(false);
  if (disp_ && disp_->redraw) disp_->redraw();
  else { view_->fill(255); vt_->redraw_all(); vt_->render(); }
  view_->clean_refresh();
  if (next.length()) cmd_view({"view", next});
}
#endif  // PT_VIEW

// ---------------------------------------------------------------------------
// Tab completion: commands for the first word, then saved host names ("myserver:") and microSD
// paths (relative to the current directory). One candidate: completed (a space after files and
// commands, "/" after directories). Several: completed to their common prefix; a second Tab
// lists them.

// The same flags as Console::run() and cmd_help().
static const char* const kCommands[] = {
    "help", "wifi", "scan", "status", "keygen", "pubkey", "hosts", "host", "ssh", "known", "forget",
    "font", "rotate", "standby", "bell", "epd", "tz", "date", "statusbar", "history", "poweroff", "clear", "refresh", "reboot",
#if PT_BBQ20KBD
    "keymap", "kbd",
#endif
#if PT_VIEW
    "view",
#endif
#if PT_POMODORO
    "pomo", "pomodoro",
#endif
#if PT_WEB
    "web",
#endif
#if PT_NETTOOLS
    "ping", "nslookup", "scp", "wget", "curl",
#endif
#if PT_SDFILES
    "cd", "pwd", "ls", "cat", "cp", "mv", "rm", "mkdir", "df",
#endif
#if PT_COVER
    "cover",
#endif
#if PT_CLIPBOARD
    "clip",
#endif
#if PT_LOCK
    "lock",
#endif
#if PT_DEBUG
    "bench", "mirror",
#endif
};

static String escape_word(const String& w) {  // spaces and quotes get a backslash
  String o;
  for (size_t i = 0; i < w.length(); ++i) {
    char c = w[i];
    if (c == ' ' || c == '"' || c == '\'' || c == '\\') o += '\\';
    o += c;
  }
  return o;
}

void Console::complete() {
  // The word before the cursor (a backslash-escaped space does not end it).
  size_t ws = cur_;
  while (ws > 0 && !(line_[ws - 1] == ' ' && (ws < 2 || line_[ws - 2] != '\\'))) --ws;
  String raw = line_.substring(ws, cur_), word;
  for (size_t i = 0; i < raw.length(); ++i) {
    if (raw[i] == '\\' && i + 1 < raw.length()) ++i;
    word += raw[i];
  }
  String before = line_.substring(0, ws);
  before.trim();
  bool first = before.length() == 0;

  struct Cand { String text; bool dir; };
  std::vector<Cand> cands;
  if (first) {
    for (const char* c : kCommands)
      if (String(c).startsWith(word)) cands.push_back({c, false});
  } else {
    // By command and argument position: its keywords, what was typed there before (history), and
    // the things it takes (saved networks, hosts, books, microSD paths).
    std::vector<String> args = split(before);
    if (args.empty()) return;
    String cmd = args[0];
    if (cmd == "rot") cmd = "rotate";
    if (cmd == "pomodoro") cmd = "pomo";
    if (cmd == "curl") cmd = "wget";
    const size_t pos = args.size();  // 1 = the first argument
    const String prev = args.back();
    const bool by_name = cmd == "view";  // the same book typed with and without its directory
    auto base_of = [](const String& t) { return t.substring(t.lastIndexOf('/') + 1); };
    auto add = [&](const String& t, bool dir) {
      if (!t.startsWith(word)) return;
      for (auto& c : cands)
        if (c.text == t || (by_name && !dir && !c.dir && base_of(c.text) == base_of(t))) return;
      cands.push_back({t, dir});
    };
    auto keywords = [&](const char* list) {  // space-separated
      String l = list;
      for (int a = 0; a < (int)l.length();) {
        int b = l.indexOf(' ', a);
        if (b < 0) b = l.length();
        if (b > a) add(l.substring(a, b), false);
        a = b + 1;
      }
    };
    auto from_history = [&]() {  // most recent first
      hist_load();
      for (int i = (int)history_.size() - 1; i >= 0; --i) {
        if (!history_[i].startsWith(args[0] + " ") && !history_[i].startsWith(cmd + " ")) continue;
        std::vector<String> h = split(history_[i]);
        if (h.size() <= pos) continue;
        const String& w = h[pos];
        // view 3: a number in a listing of that moment; ._x: macOS metadata files
        bool number = w.length() > 0;
        for (size_t k = 0; k < w.length(); ++k) number &= isdigit((unsigned char)w[k]) != 0;
        if (by_name && (number || base_of(w).startsWith("._"))) continue;
        add(w, false);
      }
    };
    auto hosts = [&](bool colon) {
      for (auto& h : store::hosts()) add(colon ? h.name + ":" : h.name, colon);
    };
    auto sd_paths = [&]() {
#if PT_SD_PATHS
      String err;
      if (!sd_mount(err)) return;
      int slash = word.lastIndexOf('/');
      String dirpart = slash >= 0 ? word.substring(0, slash + 1) : String();
      String base = slash >= 0 ? word.substring(slash + 1) : word;
      File d = SD.open(sd_abs(dirpart.length() ? dirpart : String(".")));
      for (File e = d && d.isDirectory() ? d.openNextFile() : File(); e; e = d.openNextFile()) {
        String n = e.name();
        n = n.substring(n.lastIndexOf('/') + 1);
        if (n.startsWith(base) && (base.startsWith(".") || !n.startsWith(".")))
          add(dirpart + n, e.isDirectory());
      }
#endif
    };
    const bool path_like = word.indexOf('/') >= 0;
    if (cmd == "wifi") {
      if (pos == 1) keywords("-e -d");
      if (pos == 1 || (pos == 2 && (prev == "-e" || prev == "-d")))
        for (auto& n : store::wifi_nets()) add(n.ssid, false);
      if (pos == 3 && args[1] == "-e") keywords("pap");
    } else if (cmd == "ssh") {
      if (pos == 1) hosts(false);
      else if (prev == "via") { hosts(false); keywords("cloudflare"); }
      else keywords("via");
      from_history();
    } else if (cmd == "host") {
      if (pos == 1) keywords("add rm token");
      else if (pos == 2 && (args[1] == "rm" || args[1] == "token")) hosts(false);
      else if (pos == 3 && args[1] == "token") keywords("clear");
      else if (args[1] == "add" && prev == "via") { hosts(false); keywords("cloudflare"); }
      else if (args[1] == "add" && pos == 4) keywords("via");
      else from_history();
    } else if (pos == 1 && cmd == "rotate") {
      keywords("auto lock 0 90 180 270");
    } else if (pos == 1 && cmd == "standby") {
      keywords("now off 5 10 30");
    } else if (pos == 1 && (cmd == "bell" || cmd == "statusbar" || cmd == "mirror")) {
      keywords("on off");
    } else if (pos == 1 && cmd == "font") {
      keywords((font_sizes(" ") + " + -").c_str());
    } else if (pos == 1 && cmd == "history") {
      keywords("-c");
    } else if (pos == 1 && cmd == "keygen") {
      keywords("-f");
    } else if (pos == 1 && (cmd == "keymap" || cmd == "kbd")) {
      keywords("reset");
    } else if (pos == 1 && cmd == "clip") {
      keywords("clear");
    } else if (pos == 1 && cmd == "tz") {
      keywords("detect utc");
      from_history();
    } else if (pos == 1 && cmd == "pomo") {
      keywords("start pause resume skip stop status set sound show");
    } else if (pos == 1 && cmd == "lock") {
      keywords("on off now passcode clear");
    } else if (cmd == "cover") {
      if (pos == 1) keywords("lock auto off show");
      if (pos == 2 && args[1] == "lock") keywords("off show");
      if (!path_like) from_history();
      sd_paths();
    } else if (cmd == "view") {
      // Books read before (as typed for view) first, then files; hosts only for a host:path.
#if PT_VIEW
      if (pos == 1)
        for (auto& b : viewer_recent()) add(b.arg, false);
#endif
      from_history();
      if (path_like || cands.empty()) sd_paths();
    } else if (cmd == "scp") {
      if (!path_like) { from_history(); hosts(true); }
      sd_paths();
    } else if (cmd == "cd" || cmd == "ls" || cmd == "cat" || cmd == "cp" || cmd == "mv" || cmd == "rm" ||
               cmd == "mkdir" || (cmd == "wget" && pos >= 2)) {
      sd_paths();
    } else {
      from_history();  // ping, nslookup, web, wget's URL, known/forget, epd, ...
    }
  }
  if (cands.empty()) return;

  String common = cands[0].text;
  for (auto& c : cands) {
    size_t k = 0;
    while (k < common.length() && k < c.text.length() && common[k] == c.text[k]) ++k;
    common.remove(k);
  }
  String add;
  if (cands.size() == 1) add = escape_word(common) + (cands[0].dir ? (common.endsWith(":") ? "" : "/") : " ");
  else if (common.length() > word.length()) add = escape_word(common);
  if (add.length()) {
    line_ = line_.substring(0, ws) + add + line_.substring(cur_);
    cur_ = ws + add.length();
    redraw_line();
    last_tab_ms_ = 0;
    return;
  }
  // Nothing more in common: a menu of the candidates under the prompt.
  menu_ = true;
  menu_idx_ = -1;
  menu_ws_ = ws;
  menu_orig_ = line_.substring(ws, cur_);
  menu_tail_ = line_.substring(cur_);
  menu_insert_.clear();
  menu_label_.clear();
  for (auto& c : cands) {
    menu_insert_.push_back(escape_word(c.text) + (c.dir ? (c.text.endsWith(":") ? "" : "/") : " "));
    menu_label_.push_back(c.text.substring(c.text.lastIndexOf('/') + 1) + (c.dir && !c.text.endsWith(":") ? "/" : ""));
  }
  menu_draw();
}

// The candidate list below the input line (the selected one in reverse video). Enough blank
// lines are printed first so the screen scrolls before anything is drawn below the prompt.
void Console::menu_draw() {
  int width = 0;
  for (auto& l : menu_label_) width = std::max<int>(width, display_width(l.c_str(), l.length()));
  width = std::min(width + 2, vt_->cols());
  int per_line = std::max(1, vt_->cols() / width);
  int rows = ((int)menu_label_.size() + per_line - 1) / per_line;
  int max_rows = std::max(1, vt_->rows() - 2);
  int first_row = 0;
  if (rows > max_rows && menu_idx_ >= 0) first_row = std::max(0, std::min(menu_idx_ / per_line - max_rows / 2, rows - max_rows));
  int shown = std::min(rows, max_rows);
  // Rows the input line takes below the cursor (it may wrap).
  auto rows_below = [&]() {
    int total = prompt_width() + display_width(line_.c_str(), line_.length());
    int end_row = total > 0 && total % vt_->cols() == 0 ? total / vt_->cols() - 1 : total / vt_->cols();
    return std::max(0, end_row - line_row_);
  };
  if (shown > menu_rows_) {  // make room (the screen scrolls now, not while the list is drawn)
    int below = rows_below();
    for (int i = 0; i < below + shown; ++i) vt_->print("\r\n");
    vt_->printf("\x1b[%dA", below + shown);
  }
  menu_rows_ = shown;
  redraw_line();
  vt_->print("\x1b" "7");
  if (int below = rows_below()) vt_->printf("\x1b[%dB", below);
  vt_->print("\r\n\x1b[J");
  for (int r = first_row; r < first_row + shown; ++r) {
    for (int c = 0; c < per_line; ++c) {
      int i = r * per_line + c;
      if (i >= (int)menu_label_.size()) break;
      const String& l = menu_label_[i];
      if (i == menu_idx_) vt_->print("\x1b[7m");
      vt_->print(l.c_str());
      if (i == menu_idx_) vt_->print("\x1b[0m");
      for (int k = display_width(l.c_str(), l.length()); k < width && c + 1 < per_line; ++k) vt_->print(" ");
    }
    if (r + 1 < first_row + shown) vt_->print("\r\n");
  }
  vt_->print("\x1b" "8");
}

void Console::menu_move(int step) {
  int n = menu_insert_.size();
  menu_idx_ = menu_idx_ < 0 ? (step > 0 ? 0 : n - 1) : (menu_idx_ + step + n) % n;
  line_ = line_.substring(0, menu_ws_) + menu_insert_[menu_idx_] + menu_tail_;
  cur_ = menu_ws_ + menu_insert_[menu_idx_].length();
  menu_draw();
}

// keep: leave the selected candidate in the line; otherwise put back what was typed.
void Console::menu_close(bool keep) {
  if (!keep) {
    line_ = line_.substring(0, menu_ws_) + menu_orig_ + menu_tail_;
    cur_ = menu_ws_ + menu_orig_.length();
  }
  menu_ = false;
  menu_idx_ = -1;
  menu_rows_ = 0;
  vt_->print("\x1b" "7\r\n\x1b[J\x1b" "8");  // wipe the list
  redraw_line();
}


#if PT_CLIPBOARD
void Console::cmd_clip(const std::vector<String>& a) {
  String& c = clipboard();
  if (a.size() > 1) {
    if (a[1] == "clear" && a.size() == 2) c = "";
    else {
      c = "";
      for (size_t i = 1; i < a.size(); ++i) c += (i > 1 ? " " : "") + a[i];
    }
  }
  if (!c.length()) { vt_->print("clipboard empty\r\n"); return; }
  vt_->printf("clipboard (%u bytes):\r\n", (unsigned)c.length());
  String shown = c.substring(0, 600);
  shown.replace("\n", "\r\n");
  vt_->print(shown.c_str());
  vt_->print(c.length() > 600 ? "\r\n...\r\n" : "\r\n");
}
#endif  // PT_CLIPBOARD

// ---------------------------------------------------------------------------
// History, zsh style: every command is appended to /.pt_history on the microSD card as soon as
// it runs (PT_SDFILES; otherwise it is kept in memory only); the last HIST_KEEP come back after a
// restart. Up/Down search by the typed prefix, Ctrl-R searches incrementally, !! / !n / !prefix
// repeat a command.

static constexpr const char* HIST_FILE = "/.pt_history";
static constexpr int HIST_KEEP = 300, HIST_FILE_MAX = 2000;

void Console::hist_load() {
#if PT_SDFILES
  if (hist_loaded_) return;
  String err;
  if (!sd_mount(err)) return;  // no card: memory only, tried again next time
  hist_loaded_ = true;
  std::vector<String> lines;
  File f = SD.open(HIST_FILE, FILE_READ);
  if (f) {
    while (f.available()) {
      String l = f.readStringUntil('\n');
      l.trim();
      if (l.length()) lines.push_back(l);
    }
    f.close();
  }
  if ((int)lines.size() > HIST_FILE_MAX) {  // keep the file from growing without end
    lines.erase(lines.begin(), lines.end() - HIST_FILE_MAX / 2);
    File w = SD.open(HIST_FILE, FILE_WRITE);
    for (auto& l : lines) { w.print(l); w.print('\n'); }
    w.close();
  }
  int total = lines.size();
  std::vector<String> mem;  // commands typed before the card was there come after the file's
  int start = std::max(0, total - HIST_KEEP);
  for (int i = start; i < total; ++i) mem.push_back(lines[i]);
  for (auto& l : history_) mem.push_back(l);
  if ((int)mem.size() > HIST_KEEP) mem.erase(mem.begin(), mem.end() - HIST_KEEP);
  hist_base_ = std::max(1, total + (int)history_.size() - (int)mem.size() + 1);
  history_ = mem;
#endif
}

void Console::hist_add(const String& line) {
  hist_load();
  if (!history_.empty() && history_.back() == line) return;  // like HIST_IGNORE_DUPS
  history_.push_back(line);
  if ((int)history_.size() > HIST_KEEP) { history_.erase(history_.begin()); ++hist_base_; }
#if PT_SDFILES
  if (hist_loaded_) {
    File f = SD.open(HIST_FILE, FILE_APPEND);
    if (f) { f.print(line); f.print('\n'); f.close(); }
  }
#endif
}

// Up (-1) / Down (+1): through the commands that start with what was typed before.
void Console::hist_step(int dir) {
  hist_load();
  if (history_.empty()) return;
  if (hist_pos_ < 0) {
    if (dir > 0) return;
    hist_prefix_ = line_;
    hist_pos_ = history_.size();
  }
  int i = hist_pos_;
  for (;;) {
    i += dir;
    if (i < 0) return;  // nothing older: stay
    if (i >= (int)history_.size()) {  // past the newest: back to what was typed
      hist_pos_ = -1;
      line_ = hist_prefix_;
      break;
    }
    if (history_[i].startsWith(hist_prefix_) && history_[i] != line_) {
      hist_pos_ = i;
      line_ = history_[i];
      break;
    }
  }
  cur_ = line_.length();
  redraw_line();
}

// !! (last), !n (number from `history`), !-n (n back), !abc (last starting with abc).
bool Console::expand_bang(String& line) {
  if (!line.startsWith("!") || line == "!") return true;
  hist_load();
  int sp = line.indexOf(' ');
  String ref = line.substring(1, sp < 0 ? line.length() : sp), rest = sp < 0 ? String() : line.substring(sp);
  String found;
  if (ref == "!" && !history_.empty()) found = history_.back();
  else if (ref.length() && (isdigit((uint8_t)ref[0]) || (ref[0] == '-' && ref.length() > 1))) {
    int n = ref.toInt();
    int i = n < 0 ? (int)history_.size() + n : n - hist_base_;
    if (i >= 0 && i < (int)history_.size()) found = history_[i];
  } else {
    for (int i = history_.size() - 1; i >= 0 && !found.length(); --i)
      if (history_[i].startsWith(ref)) found = history_[i];
  }
  if (!found.length()) {
    vt_->printf("no such event: %s\r\n", ref.c_str());
    return false;
  }
  line = found + rest;
  vt_->printf("%s\r\n", line.c_str());  // show what runs, as zsh does
  return true;
}

void Console::search_draw() {
  const String& match = search_idx_ >= 0 ? history_[search_idx_] : line_;
  if (line_row_ > 0) vt_->printf("\x1b[%dA", line_row_);
  vt_->printf("\r\x1b[J(%sreverse-i-search)`%s': %s", search_idx_ < 0 && search_query_.length() ? "failing " : "",
              search_query_.c_str(), match.c_str());
  line_row_ = 0;
}

void Console::search_find(int from) {
  int found = -1;
  for (int i = std::min(from, (int)history_.size() - 1); i >= 0; --i)
    if (history_[i].indexOf(search_query_) >= 0) { found = i; break; }
  if (found >= 0 || !search_query_.length()) search_idx_ = found;
  else search_idx_ = -1;
  search_draw();
}

void Console::search_end(bool keep) {
  search_ = false;
  line_ = keep && search_idx_ >= 0 ? history_[search_idx_] : search_saved_;
  cur_ = line_.length();
  vt_->print("\r\x1b[J");
  line_row_ = 0;
  redraw_line();
}

void Console::cmd_history(const std::vector<String>& a) {
  hist_load();
  if (a.size() > 1 && a[1] == "-c") {
    history_.clear();
#if PT_SDFILES
    if (hist_loaded_) SD.remove(HIST_FILE);
#endif
    vt_->print("history cleared\r\n");
    return;
  }
  int n = a.size() > 1 ? std::max(1, (int)a[1].toInt()) : 30;
  int start = std::max(0, (int)history_.size() - n);
  for (int i = start; i < (int)history_.size(); ++i) vt_->printf("%5d  %s\r\n", hist_base_ + i, history_[i].c_str());
#if PT_SDFILES
  if (!hist_loaded_) vt_->print("(no microSD card: history is not saved)\r\n");
#endif
}

}  // namespace term
