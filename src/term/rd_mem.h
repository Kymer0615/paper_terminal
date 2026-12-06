// Memory helpers for the e-book viewer: everything big lives in PSRAM (internal RAM is ~60 KB
// free and the SSH key exchange needs it). Also builds on a computer for the host-side tests.
#pragma once

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef ARDUINO
#include <esp_heap_caps.h>
#endif

namespace rd {

inline void* big_alloc(size_t n) {
#ifdef ARDUINO
  return heap_caps_malloc(n ? n : 1, MALLOC_CAP_SPIRAM);
#else
  return malloc(n ? n : 1);
#endif
}

inline void* big_realloc(void* p, size_t n) {
#ifdef ARDUINO
  return heap_caps_realloc(p, n ? n : 1, MALLOC_CAP_SPIRAM);
#else
  return realloc(p, n ? n : 1);
#endif
}

inline void big_free(void* p) { free(p); }

// Growable byte buffer in PSRAM. `limit` caps its size: appends beyond it set `overflow`.
struct Buf {
  char* p = nullptr;
  size_t n = 0, cap = 0, limit = 16u << 20;
  bool overflow = false;

  Buf() = default;
  Buf(const Buf&) = delete;
  Buf& operator=(const Buf&) = delete;
  ~Buf() { clear(); }

  void clear() {
    big_free(p);
    p = nullptr;
    n = cap = 0;
    overflow = false;
  }
  bool reserve(size_t k) {
    if (k <= cap) return true;
    if (k > limit) { overflow = true; return false; }
    size_t c = cap ? cap : 4096;
    while (c < k) c += c / 2;
    if (c > limit) c = limit;
    char* q = (char*)big_realloc(p, c + 1);  // +1: room for a terminating NUL
    if (!q) { overflow = true; return false; }
    p = q;
    cap = c;
    return true;
  }
  bool put(const void* s, size_t k) {
    if (!reserve(n + k)) return false;
    memcpy(p + n, s, k);
    n += k;
    return true;
  }
  bool put(char c) { return put(&c, 1); }
  bool put(const char* s) { return put(s, strlen(s)); }
  // Hands the memory over (big_free it); the buffer is empty afterwards.
  char* release() {
    char* q = p;
    if (q) q[n] = 0;
    p = nullptr;
    n = cap = 0;
    return q;
  }
  char last() const { return n ? p[n - 1] : 0; }
  void swap(Buf& o) {
    char* q = p; p = o.p; o.p = q;
    size_t t = n; n = o.n; o.n = t;
    t = cap; cap = o.cap; o.cap = t;
    t = limit; limit = o.limit; o.limit = t;
    bool b = overflow; overflow = o.overflow; o.overflow = b;
  }
};

// UTF-8 -> code point; advances *s. Invalid bytes come out as U+FFFD, one byte each.
inline uint32_t utf8_next(const char*& s, const char* end) {
  uint8_t c = (uint8_t)*s++;
  if (c < 0x80) return c;
  int k = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : -1;
  if (k < 0 || s + k > end) return 0xFFFD;
  uint32_t cp = c & (0x3F >> k);
  for (int i = 0; i < k; ++i) {
    uint8_t d = (uint8_t)s[i];
    if ((d & 0xC0) != 0x80) return 0xFFFD;
    cp = cp << 6 | (d & 0x3F);
  }
  s += k;
  return cp;
}

inline int utf8_put(char* out, uint32_t cp) {
  if (cp < 0x80) { out[0] = (char)cp; return 1; }
  if (cp < 0x800) { out[0] = (char)(0xC0 | cp >> 6); out[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
  if (cp < 0x10000) {
    out[0] = (char)(0xE0 | cp >> 12); out[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
  }
  out[0] = (char)(0xF0 | cp >> 18); out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
  out[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[3] = (char)(0x80 | (cp & 0x3F));
  return 4;
}

}  // namespace rd
