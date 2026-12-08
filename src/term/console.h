// Local command line shown when no SSH session is running: WiFi, keys, hosts, ssh, and the
// optional tools (see features.h). console.cpp has the line editor, history, Tab completion and
// the core commands; console_tools.cpp the shared helpers, power off and the cover; net_tools.cpp
// ping / nslookup / scp / wget; sd_files.cpp the microSD file commands; web.cpp the browser;
// lock.cpp the screen lock.
#pragma once

#include <Arduino.h>
#include <FS.h>

#include "features.h"
#include "ssh.h"
#include "view.h"
#include "vt.h"

namespace term {

#if PT_BBQ20KBD
class Keyboard;
class Keymap;
#endif

// Display settings the console can change (implemented in main.cpp).
// "cpu ... MHz now, ...": the power-saving state (main.cpp).
String power_info();

struct DisplayHooks {
  String (*font_info)();        // e.g. "12x24 (80x22)"
  bool (*set_font)(int step, int cell_w);  // step -1/+1, or cell_w > 0 for an exact size
  String (*rotation_info)();    // e.g. "auto (now 90)"
  void (*set_rotation)(int r);  // -1 auto, 0..3 fixed, 4 = lock the current one
  void (*redraw)();             // repaint terminal + touch keyboard after a full-screen page
  bool (*bell)(int on);         // buzzer on BEL: 1 on, 0 off, -1 query; returns the state
  int (*epd_period)(int ms);    // e-ink frame period in ms (0 = query); returns the current one
  // A full-screen page that reads touches itself (the viewer): the touch keyboard stops taking
  // them while on. Afterwards, redraw() repaints it.
  void (*fullscreen)(bool on);
  bool (*statusbar)(int on);    // status bar: 1 on, 0 off, -1 query; returns the state
  // Standby: -1 now, 0 never, n > 0 after n idle minutes; -2 only queries. Returns the minutes.
  int (*standby)(int minutes);
#if PT_LOCK
  void (*lock_now)();           // shows the lock screen; returns once the passcode was entered
#endif
};

struct Progress;

class Console : public SshUi {
 public:
  void set_display(const DisplayHooks* d) { disp_ = d; }
  using ReadFn = int (*)(char* buf, size_t len);  // non-blocking keyboard read

  void begin(Vt* vt, View* view, SshClient* ssh, ReadFn read);
#if PT_BBQ20KBD
  void set_keyboard(Keyboard* kbd, Keymap* km) { kbd_ = kbd; km_ = km; }
#endif
  void banner();
  void prompt();
  void feed(const char* data, size_t len);  // keystrokes while no session is open
  void poll();                              // background status (WiFi changes)
  // No [wifi] connected/disconnected lines for a while (standby turns WiFi off and on).
  void quiet_wifi(uint32_t ms) { wifi_quiet_until_ = millis() + ms; }
  void pump();                              // render + push the screen (while blocking)
#if PT_LOCK
  // Runs a command as if typed (the Fn page's Lock key), keeping the half-typed line.
  void run_command(const String& line);
#endif

  bool mirror_all = false;  // also copy SSH session output to USB serial (PT_DEBUG "mirror")

  // SshUi
  void message(const char* text) override;
  bool confirm(const char* question) override;

 private:
  void key(char c);
  void run(const String& line);
  void cmd_help();
  void cmd_wifi(const std::vector<String>& a);
  void cmd_wifi_eap(const std::vector<String>& a);
  void wait_wifi(const String& ssid);
  void cmd_scan();
  void cmd_status();
  void cmd_keygen(const std::vector<String>& a);
  void cmd_pubkey();
  void cmd_hosts();
  void cmd_host(const std::vector<String>& a);
  void cmd_ssh(const std::vector<String>& a);
  void cmd_known(const std::vector<String>& a);
#if PT_BBQ20KBD
  void cmd_keymap(const std::vector<String>& a);
#endif
  void cmd_font(const std::vector<String>& a);
  void cmd_standby(const std::vector<String>& a);
  void cmd_rotate(const std::vector<String>& a);
  void cmd_bell(const std::vector<String>& a);
  void cmd_epd(const std::vector<String>& a);
  void cmd_tz(const std::vector<String>& a);
  void cmd_date(const std::vector<String>& a);
  void cmd_statusbar(const std::vector<String>& a);
#if PT_POMODORO
  // pomodoro.cpp
  void cmd_pomodoro(const std::vector<String>& a);
  void pomo_page();
#endif
#if PT_LOCK
  // lock.cpp
  void cmd_lock(const std::vector<String>& a);
  bool lock_verify();
  bool lock_new_passcode();
  bool lock_turn_on();
  String read_secret(const char* prompt);
#endif
  bool tz_pick(const String& query);   // search the built-in list, ask when several match
  void tz_set(const String& posix, const String& name);
  void tz_detect();
#if PT_DEBUG
  void cmd_bench();
#endif
  // net_tools.cpp
  void cmd_ping(const std::vector<String>& a);
  void cmd_nslookup(const std::vector<String>& a);
  void cmd_scp(const std::vector<String>& a);
  void cmd_wget(const std::vector<String>& a);
  // sd_files.cpp
  void cmd_ls(const std::vector<String>& a);
  void cmd_cd(const std::vector<String>& a);
  void cmd_cat(const std::vector<String>& a);
  void cmd_rm(const std::vector<String>& a);
  void cmd_mv(const std::vector<String>& a);
  void cmd_cp(const std::vector<String>& a);
  void cmd_mkdir(const std::vector<String>& a);
  void cmd_df(const std::vector<String>& a);
  void complete();          // Tab
  void show_prompt();       // prompt with the current directory
  uint32_t last_tab_ms_ = 0;
  // Tab menu: several candidates listed under the prompt; Tab / arrows pick one into the line.
  bool menu_ = false;
  int menu_idx_ = -1, menu_rows_ = 0;
  size_t menu_ws_ = 0;                   // where the completed word starts in line_
  String menu_orig_, menu_tail_;         // the word as typed, and the text after the cursor
  std::vector<String> menu_insert_, menu_label_;
  void menu_draw();
  void menu_move(int step);
  void menu_close(bool keep);
  // console_tools.cpp
  bool interrupted();
  bool sd_ready();
  // deadline: millis() value after which the command is abandoned (0 = none)
  int run_exec(SshClient& c, SshClient::ExecSink sink, void* ctx, uint32_t deadline = 0);
  void cmd_cover(const std::vector<String>& a);
  void cmd_clip(const std::vector<String>& a);
  void cmd_poweroff(const std::vector<String>& a);
 public:
  // Cover, then off (battery) or deep sleep (USB power); does not return. With the lock on, the
  // lock cover instead (and no "cover auto" refresh).
  void power_off(bool refresh_cover = true);
 private:
  bool draw_cover(bool lock_cover = false);
  uint8_t* fetch_file(const String& spec, size_t& len, String& err, uint32_t timeout_ms = 0);
  // picture -> /cover.bin (or /cover_lock.bin, the cover shown while the lock is on)
  bool save_cover(const uint8_t* data, size_t len, String& err, bool lock_cover = false);
  void cover_preview(bool lock_cover, const char* done);
  void update_cover_auto();  // fetch the "cover auto" picture before powering off
  void scp_recursive(const String& src, const String& dst, bool src_remote, const SshTarget& t, const SshTarget* j,
                     const String& rpath);
  bool upload(SshClient& c, const String& rpath, const uint8_t* mem, size_t len, fs::File* f, Progress& p);
  void cmd_view(const std::vector<String>& a);
  void cmd_web(const std::vector<String>& a);  // web.cpp
  // mask: a * per character; newline: end the line on the screen too
  String read_line_blocking(bool echo, bool mask = false, bool newline = true);
  bool read_cancelled_ = false;  // the last read_line_blocking ended with Ctrl-C
  String read_more_;             // input after the Enter that ended a line (a paste): read next
  bool read_skip_lf_ = false;    // the line ended with \r: a \n right after it is part of it
  int read_input(char* buf, size_t len);
  String read_pem_blocking(const String& first);  // pasted PEM text, up to an empty line

  Vt* vt_ = nullptr;
  View* view_ = nullptr;
  SshClient* ssh_ = nullptr;
#if PT_BBQ20KBD
  Keyboard* kbd_ = nullptr;
  Keymap* km_ = nullptr;
#endif
  const DisplayHooks* disp_ = nullptr;
  ReadFn read_ = nullptr;
  String line_;
  size_t cur_ = 0;   // cursor in line_ (byte offset, on a UTF-8 boundary)
  int esc_param_ = 0;
  void redraw_line();
  int prompt_width() const;
  int line_row_ = 0;  // screen row of the cursor, counted from the prompt's row (long lines wrap)
  std::vector<String> history_;
  int hist_pos_ = -1;
  String hist_prefix_;        // what was typed before Up/Down started (prefix search)
  bool hist_loaded_ = false;  // history file read from the microSD card
  bool line_space_ = false;   // the line started with a space: not recorded
  int hist_base_ = 1;         // number of history_[0] (as `history` shows it)
  // Ctrl-R incremental search
  bool search_ = false;
  String search_query_, search_saved_;
  int search_idx_ = -1;
  void hist_load();
  void hist_add(const String& line);
  void hist_step(int dir);
  bool expand_bang(String& line);
  void search_draw();
  void search_find(int from);
  void search_end(bool keep);
  void cmd_history(const std::vector<String>& a);
  int esc_ = 0;  // escape-sequence parser state
  int wifi_state_ = -1;
  uint32_t wifi_quiet_until_ = 0;
  std::vector<String> view_list_;  // last "view" listing, for "view <number>"
  bool view_opened_ = false;       // the last "view <book>" showed it (else it printed why not)
};

}  // namespace term
