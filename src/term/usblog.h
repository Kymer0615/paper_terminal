// USB serial output that never blocks.
//
// With the USB cable plugged into a computer but no program reading the port, the HWCDC driver
// waits for the host once its buffer is full; with a TX timeout of 0 its retry counter even wraps
// and it waits forever, freezing whichever task logged. Logs and the console mirror therefore only
// write what fits right now and drop the rest.
#pragma once

#include <Arduino.h>
#include <stdarg.h>

namespace term {

inline void usb_write(const char* data, size_t len) {
  int room = Serial.availableForWrite();
  if (room <= 0) return;
  Serial.write((const uint8_t*)data, std::min<size_t>(len, room));
}

inline void usb_printf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
inline void usb_printf(const char* fmt, ...) {
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n > 0 && Serial.availableForWrite() >= std::min<int>(n, sizeof(buf) - 1))
    Serial.write((const uint8_t*)buf, std::min<int>(n, sizeof(buf) - 1));
}

}  // namespace term
