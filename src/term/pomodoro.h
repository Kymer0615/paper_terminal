// Pomodoro timer: work / short break, a long break after every N work sessions.
//
// Runs in the background whatever is on the screen (console, SSH session, lock screen): the UI
// loop calls tick(), which beeps when a phase ends and moves on to the next one. The status bar
// shows bar_text(); the console prints take_message(); "pomo show" (Console::pomo_page) is a
// full-screen timer. Timing is by millis(), so it stops at power-off / deep sleep.
#pragma once

#include <Arduino.h>

#include "features.h"

#if PT_POMODORO
namespace pomo {

enum Phase : uint8_t { IDLE, WORK, BREAK, LONG_BREAK };

struct Config {
  int work = 25, brk = 5, long_brk = 15;  // minutes
  int every = 4;                          // work sessions before a long break
  bool sound = true;                      // beep at the end of a phase
};

Config config();
void set_config(const Config& c);

void start(int work_min = 0);  // a work session now (0 = the configured length)
void stop();
void pause();
void resume();
void skip();  // ends the current phase now: on to the next one

Phase phase();
bool paused();
const char* phase_name(Phase p);
uint32_t left_s();
uint32_t total_s();
int set_done();    // work sessions finished in the current set (0..every)
int done_today();  // work sessions finished today (by the clock; since boot without one)

bool tick();            // call often; true when a phase just ended
String take_message();  // the last phase change, once ("" = none or older than a minute)
String bar_text();      // e.g. "work 24m 2/4", "" when idle
bool alerting();        // a phase ended in the last 20 s (the status bar shows it inverted)

}  // namespace pomo
#endif
