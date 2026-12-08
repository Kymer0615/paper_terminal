// Status bar across the top of the screen: time, the SSH host, WiFi signal and battery.
//
// Pure black and white (no 16-gray pass), redrawn only when something it shows changes: the
// minute, the battery level, the WiFi state or signal step, the session.
#pragma once

#include <Arduino.h>

#include "view.h"

namespace term {

class StatusBar {
 public:
  static constexpr int HEIGHT = 22;

  void begin(View* view) { view_ = view; }
  bool enabled() const { return on_; }
  void set_enabled(bool on) { on_ = on; }
  int height() const { return on_ ? HEIGHT : 0; }

  // Call often; `session` is the SSH host ("" = local console). Redraws when needed.
  void tick(const String& session);
  void draw();  // now (after the screen was cleared / re-laid out)
  // Standby: "standby" where the clock is (the clock would stand still).
  void set_standby(bool on) { standby_ = on; }

 private:
  View* view_ = nullptr;
  bool on_ = true;
  String session_;
  String shown_;  // signature of what is on the glass
  uint32_t next_poll_ = 0;
  int battery_ = -1;
  bool charging_ = false;
  bool standby_ = false;
  String signature() const;
};

}  // namespace term
