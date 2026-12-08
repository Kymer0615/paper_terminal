#include "pomodoro.h"

#if PT_POMODORO
#include <M5Unified.h>
#include <time.h>

#include "console.h"
#include "store.h"

namespace pomo {

static Phase s_phase = IDLE;
static bool s_paused = false;
static uint32_t s_end_ms = 0;    // millis() the phase ends at (while running)
static uint32_t s_left_ms = 0;   // time left (while paused)
static uint32_t s_total_ms = 0;  // length of the phase
static int s_set_done = 0;
static int s_nodate_done = 0;    // finished while the clock was not set
static String s_msg;
static uint32_t s_msg_ms = 0;
static uint32_t s_alert_until = 0;
static int s_beeps = 0;          // still to play
static int s_beep_hz = 0;
static uint32_t s_beep_next = 0;
static bool s_skipping = false;  // skip(): a work session ended early is not counted
static Config s_cfg;
static bool s_cfg_loaded = false;

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

Config config() {
  if (!s_cfg_loaded) {
    s_cfg_loaded = true;
    int w, b, l, e, snd;
    String s = store::pomodoro();
    if (sscanf(s.c_str(), "%d %d %d %d %d", &w, &b, &l, &e, &snd) == 5) {
      s_cfg.work = clampi(w, 1, 180);
      s_cfg.brk = clampi(b, 1, 60);
      s_cfg.long_brk = clampi(l, 1, 120);
      s_cfg.every = clampi(e, 1, 12);
      s_cfg.sound = snd != 0;
    }
  }
  return s_cfg;
}

void set_config(const Config& c) {
  s_cfg = c;
  s_cfg_loaded = true;
  char b[40];
  snprintf(b, sizeof(b), "%d %d %d %d %d", c.work, c.brk, c.long_brk, c.every, c.sound ? 1 : 0);
  store::set_pomodoro(b);
}

static uint32_t today() {  // YYYYMMDD, 0 = clock not set
  time_t t = time(nullptr);
  if (t < 1600000000) return 0;
  struct tm lt;
  localtime_r(&t, &lt);
  return (lt.tm_year + 1900) * 10000 + (lt.tm_mon + 1) * 100 + lt.tm_mday;
}

int done_today() {
  uint32_t d = today();
  if (!d) return s_nodate_done;
  return store::pomo_day() == d ? store::pomo_done() : 0;
}

static void count_done() {
  uint32_t d = today();
  int n = done_today() + 1;
  if (d) store::set_pomo_done(d, n);
  else s_nodate_done = n;
}

static void enter(Phase p, uint32_t ms) {
  s_phase = p;
  s_paused = false;
  s_total_ms = s_left_ms = ms;
  s_end_ms = millis() + ms;
}

static void say(const String& m) {
  s_msg = m;
  s_msg_ms = millis();
}

static void alarm(int beeps, int hz) {
  s_alert_until = millis() + 20000;
  if (!config().sound) return;
  s_beeps = beeps;
  s_beep_hz = hz;
  s_beep_next = millis();
}

void start(int work_min) {
  Config c = config();
  if (s_phase == IDLE || s_phase == LONG_BREAK) s_set_done = 0;
  enter(WORK, (uint32_t)(work_min > 0 ? work_min : c.work) * 60000u);
  s_alert_until = 0;
}

void stop() {
  s_phase = IDLE;
  s_paused = false;
  s_set_done = 0;
  s_alert_until = 0;
  s_beeps = 0;
}

void pause() {
  if (s_phase == IDLE || s_paused) return;
  int32_t l = (int32_t)(s_end_ms - millis());
  s_left_ms = l > 0 ? l : 0;
  s_paused = true;
}

void resume() {
  if (s_phase == IDLE || !s_paused) return;
  s_paused = false;
  s_end_ms = millis() + s_left_ms;
}

void skip() {
  if (s_phase == IDLE) return;
  s_paused = false;
  s_end_ms = millis();
  s_skipping = true;
  tick();
  s_skipping = false;
}

Phase phase() { return s_phase; }
bool paused() { return s_paused; }
const char* phase_name(Phase p) {
  return p == WORK ? "work" : p == BREAK ? "break" : p == LONG_BREAK ? "long break" : "idle";
}
uint32_t total_s() { return s_total_ms / 1000; }
int set_done() { return s_set_done; }

uint32_t left_s() {
  if (s_phase == IDLE) return 0;
  if (s_paused) return (s_left_ms + 999) / 1000;
  int32_t l = (int32_t)(s_end_ms - millis());
  return l > 0 ? ((uint32_t)l + 999) / 1000 : 0;
}

bool tick() {
  uint32_t now = millis();
  if (s_beeps && (int32_t)(now - s_beep_next) >= 0) {
    M5.Speaker.tone(s_beep_hz, 180);
    --s_beeps;
    s_beep_next = now + 350;
  }
  if (s_phase == IDLE || s_paused || (int32_t)(now - s_end_ms) < 0) return false;
  Config c = config();
  if (s_phase == WORK) {
    if (!s_skipping) count_done();
    ++s_set_done;
    bool lng = s_set_done >= c.every;
    int m = lng ? c.long_brk : c.brk;
    enter(lng ? LONG_BREAK : BREAK, (uint32_t)m * 60000u);
    say(String(s_skipping ? "work skipped" : "work done") + " (" + String(done_today()) + " today): " + String(m) + " min " + (lng ? "long break" : "break"));
    if (!s_skipping) alarm(3, 2400);  // skipped by hand: no alarm needed
  } else {
    if (s_phase == LONG_BREAK) s_set_done = 0;
    enter(WORK, (uint32_t)c.work * 60000u);
    say("break over: work " + String(s_set_done + 1) + "/" + String(c.every) + ", " + String(c.work) + " min");
    if (!s_skipping) alarm(2, 1600);
  }
  return true;
}

String take_message() {
  String m = s_msg;
  s_msg = "";
  return m.length() && millis() - s_msg_ms < 60000 ? m : String();
}

String bar_text() {
  if (s_phase == IDLE) return "";
  String t = s_phase == WORK ? "work " : "break ";
  t += String((left_s() + 59) / 60) + "m";
  if (s_phase == WORK) t += " " + String(s_set_done + 1) + "/" + String(config().every);
  if (s_paused) t += " paused";
  return t;
}

bool alerting() { return s_alert_until && (int32_t)(millis() - s_alert_until) < 0; }

}  // namespace pomo

// ---------------------------------------------------------------------------
// "pomodoro" / "pomo" command

namespace term {

static String mmss(uint32_t s) {
  char b[12];
  snprintf(b, sizeof(b), "%02u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
  return b;
}

void Console::cmd_pomodoro(const std::vector<String>& a) {
  const String sub = a.size() > 1 ? a[1] : String();
  pomo::Config c = pomo::config();
  if (sub == "start") {
    int m = a.size() > 2 ? a[2].toInt() : 0;
    if (a.size() > 2 && (m < 1 || m > 180)) {
      vt_->print("minutes: 1-180\r\n");
      return;
    }
    pomo::start(m);
    vt_->printf("work %d min (%d/%d); pomo for the big timer\r\n", m ? m : c.work, pomo::set_done() + 1, c.every);
  } else if (sub == "stop") {
    pomo::stop();
    vt_->print("stopped\r\n");
  } else if (sub == "pause") {
    if (pomo::phase() == pomo::IDLE) vt_->print("not running\r\n");
    else { pomo::pause(); vt_->printf("paused, %s left\r\n", mmss(pomo::left_s()).c_str()); }
  } else if (sub == "resume") {
    if (pomo::phase() == pomo::IDLE) vt_->print("not running\r\n");
    else { pomo::resume(); vt_->printf("%s: %s left\r\n", pomo::phase_name(pomo::phase()), mmss(pomo::left_s()).c_str()); }
  } else if (sub == "skip") {
    if (pomo::phase() == pomo::IDLE) { vt_->print("not running\r\n"); return; }
    pomo::skip();
    pomo::take_message();
    vt_->printf("%s: %s\r\n", pomo::phase_name(pomo::phase()), mmss(pomo::left_s()).c_str());
  } else if (!sub.length() || sub == "show") {  // the timer page; its buttons start, pause, skip, stop
    pomo_page();
  } else if (sub == "sound") {
    if (a.size() > 2) {
      c.sound = a[2] == "on";
      pomo::set_config(c);
    }
    vt_->printf("pomodoro sound %s\r\n", c.sound ? "on" : "off");
  } else if (sub == "set") {
    if (a.size() < 3) {
      vt_->printf("pomo set <work> [break] [long break] [every]   now: %d %d %d %d\r\n", c.work, c.brk, c.long_brk, c.every);
      return;
    }
    int v[4] = {c.work, c.brk, c.long_brk, c.every};
    const int lo[4] = {1, 1, 1, 1}, hi[4] = {180, 60, 120, 12};
    for (size_t i = 2; i < a.size() && i < 6; ++i) {
      int x = a[i].toInt();
      if (x < lo[i - 2] || x > hi[i - 2]) {
        vt_->printf("out of range: %s (work 1-180, break 1-60, long break 1-120, every 1-12)\r\n", a[i].c_str());
        return;
      }
      v[i - 2] = x;
    }
    c.work = v[0], c.brk = v[1], c.long_brk = v[2], c.every = v[3];
    pomo::set_config(c);
    vt_->printf("work %d min, break %d min, long break %d min after every %d (from the next phase)\r\n",
                c.work, c.brk, c.long_brk, c.every);
  } else if (sub == "status") {
    pomo::Phase p = pomo::phase();
    if (p == pomo::IDLE) vt_->print("pomodoro: not running\r\n");
    else
      vt_->printf("pomodoro: %s%s, %s left of %u min (%d/%d done in this set)\r\n", pomo::phase_name(p),
                  pomo::paused() ? " (paused)" : "", mmss(pomo::left_s()).c_str(), (unsigned)(pomo::total_s() / 60),
                  pomo::set_done(), c.every);
    vt_->printf("today: %d done; work %d, break %d, long break %d min after every %d; sound %s\r\n",
                pomo::done_today(), c.work, c.brk, c.long_brk, c.every, c.sound ? "on" : "off");
    vt_->print("pomo start [min] | pause | resume | skip | stop | status | set <w> [b] [l] [n] | sound on|off\r\n");
  } else {
    vt_->print("usage: pomo [start [min] | pause | resume | skip | stop | status | set ... | sound on|off]\r\n");
  }
}

// ---------------------------------------------------------------------------
// Full-screen timer: phase, big mm:ss, progress, buttons. Pure black and white; the digits are
// redrawn once a second as a small update, the whole page (with a flash) when the phase changes.

namespace {
struct PBtn {
  const char* label;
  char act;
  int x, y, w, h;
};
}  // namespace

void Console::pomo_page() {
  if (disp_ && disp_->fullscreen) disp_->fullscreen(true);
  auto& c = view_->canvas();
  const int W = view_->width(), H = view_->height();
  const uint32_t black = c.color888(0, 0, 0), white = c.color888(255, 255, 255);
  const bool land = W > H;
  const int time_y = land ? H * 43 / 100 : H * 38 / 100;
  const int time_h = 170;
  const int bar_x = W / 8, bar_w = W - 2 * bar_x, bar_y = time_y + time_h / 2 + 24, bar_h = 18;
  const int info_y = bar_y + bar_h + 34;
  PBtn btn[4] = {{"", 'p', 0, 0, 0, 0}, {"Skip", 's', 0, 0, 0, 0}, {"Stop", 'x', 0, 0, 0, 0}, {"Close", 'q', 0, 0, 0, 0}};
  {
    const int gap = 16, bh = 72, bw = (W - 2 * 24 - 3 * gap) / 4;
    for (int i = 0; i < 4; ++i) btn[i].x = 24 + i * (bw + gap), btn[i].y = H - bh - 28, btn[i].w = bw, btn[i].h = bh;
  }

  auto draw_time = [&]() {
    c.fillRect(0, time_y - time_h / 2, W, time_h, white);
    c.setTextColor(black);
    c.setFont(&fonts::DejaVu72);
    c.setTextSize(2);
    c.setTextDatum(textdatum_t::middle_center);
    pomo::Phase p = pomo::phase();
    uint32_t s = p == pomo::IDLE ? (uint32_t)pomo::config().work * 60 : pomo::left_s();
    c.drawString(mmss(s).c_str(), W / 2, time_y);
    c.setTextSize(1);
    view_->mark_dirty(0, time_y - time_h / 2, W, time_h, true);
    // progress: the part of the phase already gone
    c.fillRect(bar_x, bar_y, bar_w, bar_h, white);
    c.drawRect(bar_x, bar_y, bar_w, bar_h, black);
    uint32_t tot = pomo::total_s();
    if (p != pomo::IDLE && tot) {
      int f = (int)((uint64_t)(bar_w - 4) * (tot - std::min(tot, s)) / tot);
      c.fillRect(bar_x + 2, bar_y + 2, f, bar_h - 4, black);
    }
    view_->mark_dirty(bar_x, bar_y, bar_w, bar_h, true);
  };

  auto draw_all = [&]() {
    c.fillRect(0, 0, W, H, white);
    pomo::Phase p = pomo::phase();
    pomo::Config cf = pomo::config();
    c.setTextColor(black);
    c.setTextDatum(textdatum_t::middle_center);
    c.setFont(&fonts::FreeSansBold24pt7b);
    String title = p == pomo::IDLE ? "POMODORO" : p == pomo::WORK ? "WORK" : p == pomo::BREAK ? "BREAK" : "LONG BREAK";
    if (pomo::paused()) title += "  (paused)";
    int ty = land ? 58 : 110;
    c.drawString(title.c_str(), W / 2, ty);
    c.setFont(&fonts::FreeSans12pt7b);
    String sub;
    if (p == pomo::WORK) sub = "session " + String(pomo::set_done() + 1) + " of " + String(cf.every);
    else if (p != pomo::IDLE) sub = String(pomo::set_done()) + " of " + String(cf.every) + " done";
    else sub = String(cf.work) + " min work, " + String(cf.brk) + " min break";
    sub += "   |   today: " + String(pomo::done_today());
    c.drawString(sub.c_str(), W / 2, ty + 46);
    String info;
    time_t now = time(nullptr);
    if (p == pomo::IDLE) info = "Start or Enter begins a work session";
    else if (pomo::paused()) info = "paused - Resume or space continues";
    else if (now > 1600000000) {
      time_t end = now + pomo::left_s();
      char b[8];
      strftime(b, sizeof(b), "%H:%M", localtime(&end));
      info = String("ends at ") + b;
    }
    c.drawString(info.c_str(), W / 2, info_y);
    btn[0].label = p == pomo::IDLE ? "Start" : pomo::paused() ? "Resume" : "Pause";
    c.setFont(&fonts::FreeSansBold12pt7b);
    for (auto& b : btn) {
      c.drawRoundRect(b.x, b.y, b.w, b.h, 10, black);
      c.drawRoundRect(b.x + 1, b.y + 1, b.w - 2, b.h - 2, 9, black);
      c.drawString(b.label, b.x + b.w / 2, b.y + b.h / 2);
    }
    c.setTextDatum(textdatum_t::top_left);
    view_->mark_dirty(0, 0, W, H, true);
    draw_time();
  };

  draw_all();
  view_->clean_refresh();
  pomo::take_message();
  bool armed = M5.Touch.getCount() == 0;  // a finger still down from the keyboard must lift first
  uint32_t shown_s = pomo::left_s();
  for (;;) {
    char buf[32];
    int n = read_(buf, sizeof(buf));  // also updates the touch panel
    char act = 0;
    for (int i = 0; i < n; ++i) {
      char k = buf[i];
      if (k == 0x1B && i + 1 < n && (buf[i + 1] == '[' || buf[i + 1] == 'O')) {  // arrow keys etc.
        i += 2;
        while (i < n && !(buf[i] >= 0x40 && buf[i] <= 0x7E)) ++i;
        continue;
      }
      if (k == 'q' || k == 0x1B || k == 0x03) act = 'q';
      else if (k == ' ' || k == 'p') act = 'p';
      else if (k == '\r' && pomo::phase() == pomo::IDLE) act = 'p';
      else if (k == 's') act = 's';
      else if (k == 'x') act = 'x';
    }
    int tn = M5.Touch.getCount();
    if (!armed) {
      if (tn == 0) armed = true;
    } else {
      for (int i = 0; i < tn && !act; ++i) {
        const auto& d = M5.Touch.getDetail(i);
        if (!d.wasReleased()) continue;
        int x0, y0, x1, y1;
        view_->panel_to_canvas(d.base_x, d.base_y, x0, y0);
        view_->panel_to_canvas(d.x, d.y, x1, y1);
        for (auto& b : btn)
          if (x0 >= b.x && x0 < b.x + b.w && y0 >= b.y && y0 < b.y + b.h && x1 >= b.x && x1 < b.x + b.w &&
              y1 >= b.y - 20 && y1 < b.y + b.h + 20)
            act = b.act;
      }
    }
    if (act == 'q') break;
    bool idle = pomo::phase() == pomo::IDLE;
    if (act == 'p') {
      if (idle) pomo::start();
      else if (pomo::paused()) pomo::resume();
      else pomo::pause();
    } else if ((act == 's' || act == 'x') && idle) {
      act = 0;
    } else if (act == 's') {
      pomo::skip();
    } else if (act == 'x') {
      pomo::stop();
    }
    bool ended = pomo::tick();
    if (ended) pomo::take_message();
    if (ended || act) {
      draw_all();
      if (ended || act == 's' || act == 'x') view_->clean_refresh();  // a flash: also the visual alarm
      shown_s = pomo::left_s();
    } else if (pomo::left_s() != shown_s) {
      shown_s = pomo::left_s();
      draw_time();
    }
    view_->tick();
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  if (disp_ && disp_->fullscreen) disp_->fullscreen(false);
  if (disp_ && disp_->redraw) disp_->redraw();
  else { view_->fill(255); vt_->redraw_all(); vt_->render(); }
  view_->clean_refresh();
}

}  // namespace term
#endif  // PT_POMODORO
