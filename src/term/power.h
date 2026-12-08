// Power saving (main.cpp): the CPU clock, WiFi power save and standby, for the main loop and for
// loops of their own (the reader).
#pragma once

#include <Arduino.h>

namespace term {

// "cpu ... MHz now, ...": the power-saving state, for status.
String power_info();

// Once per turn of a loop that waits for input. `input`: a key or a touch since the last call;
// `busy`: work in progress that wants the fast clock; `may_standby`: standby is fine here after
// the idle time (the rest of the conditions are checked too). Returns extra ticks to wait.
TickType_t power_poll(bool input, bool busy, bool may_standby);

}  // namespace term
