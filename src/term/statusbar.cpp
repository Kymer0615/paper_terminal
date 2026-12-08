#include "statusbar.h"

#include <M5Unified.h>
#include <WiFi.h>
#include <time.h>

#include "pomodoro.h"

namespace term {

static int wifi_bars() {  // 0..4, -1 = not connected
  if (WiFi.status() != WL_CONNECTED) return -1;
  int r = WiFi.RSSI();
  return r >= -55 ? 4 : r >= -65 ? 3 : r >= -75 ? 2 : r >= -85 ? 1 : 0;
}

static String clock_text() {
  time_t now = time(nullptr);
  if (now < 1600000000) return "--:--";
  char buf[8];
  strftime(buf, sizeof(buf), "%H:%M", localtime(&now));
  return buf;
}

static String pomo_text() {
#if PT_POMODORO
  return pomo::bar_text() + (pomo::alerting() ? "!" : "");
#else
  return String();
#endif
}

String StatusBar::signature() const {
  return pomo_text() + "|" + (standby_ ? String("standby") : clock_text()) + "|" + session_ + "|" + String(wifi_bars()) + "|" + String(battery_) + (charging_ ? "c" : "");
}

void StatusBar::tick(const String& session) {
  if (!on_ || !view_) return;
  uint32_t now = millis();
  if ((int32_t)(now - next_poll_) >= 0) {  // the battery is read every 30 s (an ADC read)
    next_poll_ = now + 30000;
    battery_ = M5.Power.getBatteryLevel();
    charging_ = M5.Power.isCharging() == m5::Power_Class::is_charging;
  }
  session_ = session;
  if (signature() != shown_) draw();
}

void StatusBar::draw() {
  if (!on_ || !view_) return;
  auto& c = view_->canvas();
  const int W = view_->width(), H = HEIGHT;
  const uint32_t black = c.color888(0, 0, 0), white = c.color888(255, 255, 255);
  c.fillRect(0, 0, W, H, white);
  c.drawFastHLine(0, H - 1, W, black);
  c.setTextColor(black);
  c.setFont(&fonts::FreeSansBold9pt7b);
  c.setTextDatum(textdatum_t::middle_left);
  int cy = H / 2 - 1;
  // left: clock, then the session
  String clk = standby_ ? String("standby") : clock_text();
  c.drawString(clk.c_str(), 8, cy);
  int x = 8 + c.textWidth(clk.c_str()) + 14;
  c.setFont(&fonts::FreeSans9pt7b);
  String who = session_.length() ? session_ : String("local");
  c.drawString(who.c_str(), x, cy);
#if PT_POMODORO
  String pt = pomo::bar_text();
  if (pt.length()) {  // after the session; inverted for a while when a phase has just ended
    x += c.textWidth(who.c_str()) + 14;
    c.setFont(&fonts::FreeSansBold9pt7b);
    int tw = c.textWidth(pt.c_str());
    if (pomo::alerting()) {
      c.fillRoundRect(x - 5, 2, tw + 10, H - 5, 4, black);
      c.setTextColor(white);
      c.drawString(pt.c_str(), x, cy);
      c.setTextColor(black);
    } else {
      c.drawRoundRect(x - 5, 2, tw + 10, H - 5, 4, black);
      c.drawString(pt.c_str(), x, cy);
    }
    c.setFont(&fonts::FreeSans9pt7b);
  }
#endif
  // right: battery, then WiFi to its left
  int rx = W - 8;
  if (battery_ >= 0) {
    String pct = String(battery_) + "%";
    int tw = c.textWidth(pct.c_str());
    c.setTextDatum(textdatum_t::middle_right);
    c.drawString(pct.c_str(), rx, cy);
    rx -= tw + 6;
    // battery outline 22 x 11 with a tip, filled by level
    int bx = rx - 24, by = cy - 5;
    c.drawRect(bx, by, 22, 11, black);
    c.fillRect(bx + 22, by + 3, 2, 5, black);
    int fill = (18 * std::max(0, std::min(100, battery_)) + 50) / 100;
    c.fillRect(bx + 2, by + 2, fill, 7, black);
    if (charging_) {  // a lightning bolt over it, drawn in the inverse colour
      c.fillTriangle(bx + 12, by - 1, bx + 7, by + 6, bx + 11, by + 6, white);
      c.fillTriangle(bx + 10, by + 4, bx + 14, by + 4, bx + 9, by + 12, white);
      c.drawLine(bx + 12, by + 1, bx + 9, by + 5, black);
      c.drawLine(bx + 12, by + 5, bx + 10, by + 9, black);
    }
    rx = bx - 12;
  }
  int bars = wifi_bars();
  if (bars < 0) {
    c.setTextDatum(textdatum_t::middle_right);
    c.drawString("no wifi", rx, cy);
  } else {  // four rising bars, the ones above the signal level hollow
    for (int i = 0; i < 4; ++i) {
      int bh = 4 + i * 3, bx = rx - 4 * 5 + i * 5, by = cy + 6 - bh;
      if (i < bars) c.fillRect(bx, by, 3, bh, black);
      else c.drawRect(bx, by, 3, bh, black);
    }
  }
  c.setTextDatum(textdatum_t::top_left);
  view_->mark_dirty(0, 0, W, H, true);
  shown_ = signature();
}

}  // namespace term
