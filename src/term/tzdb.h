// Built-in time zones for the "tz" command: IANA name -> POSIX TZ rule (what the C library
// understands; daylight saving included), with search aliases in English and Chinese.
#pragma once

namespace term {

struct TzZone {
  const char* name;     // IANA name
  const char* posix;    // POSIX TZ string
  const char* aliases;  // lowercase words / city names, space separated
};

extern const TzZone kTzZones[];
extern const int kTzZoneCount;

}  // namespace term
