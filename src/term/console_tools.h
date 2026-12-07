// Helpers shared by the console's tool files (console_tools.cpp, net_tools.cpp, sd_files.cpp).
#pragma once

#include <Arduino.h>

#include "ssh.h"
#include "store.h"
#include "vt.h"

namespace term {

String shq(const String& s);         // single-quoted for a remote shell; a leading ~/ still expands
String basename_of(const String& p);
String sd_path(const String& p);     // user path -> absolute path on the microSD card (from the cwd)
String human(uint64_t n);            // "12.3 KB"
// A saved host as a connection target (Cloudflare Tunnel and its service token included).
SshTarget target_of(const store::Host& h);
// "name:path" with a saved host name -> target (+ jump host). False if `spec` is not remote.
bool remote_of(const String& spec, SshTarget& t, SshTarget& j, bool& has_jump, String& path, String& err);

// Progress line, at most every 300 ms.
struct Progress {
  explicit Progress(Vt* v) : vt(v) {}
  Vt* vt;
  uint64_t bytes = 0;
  uint32_t start = millis(), last = 0;
  void add(size_t n) {
    bytes += n;
    uint32_t now = millis();
    if (now - last < 300) return;
    last = now;
    show();
  }
  void show() {
    float s = (millis() - start) / 1000.0f;
    vt->printf("\r%s  %s/s   ", human(bytes).c_str(), human(s > 0 ? (uint64_t)(bytes / s) : 0).c_str());
  }
};

// An exec channel's output collected in a fixed buffer (false = full).
struct MemSink {
  MemSink(uint8_t* b, size_t c, Progress* prog) : buf(b), cap(c), p(prog) {}
  uint8_t* buf;
  size_t cap, len = 0;
  Progress* p;
};
inline bool to_mem(void* ctx, const char* d, size_t n) {
  auto* s = static_cast<MemSink*>(ctx);
  if (s->len + n > s->cap) return false;
  memcpy(s->buf + s->len, d, n);
  s->len += n;
  s->p->add(n);
  return true;
}

}  // namespace term
