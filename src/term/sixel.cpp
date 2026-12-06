#pragma GCC optimize("O2")
#include "features.h"
#if PT_SIXEL

#include "sixel.h"

#include <esp_heap_caps.h>
#include <string.h>

#include <algorithm>

namespace term {

// VT340 default palette (first 16 entries), as percent RGB.
static const uint8_t kDefaultRgb[16][3] = {
    {0, 0, 0},    {20, 20, 80}, {80, 13, 13}, {20, 80, 20}, {80, 20, 80}, {20, 80, 80},
    {80, 80, 20}, {53, 53, 53}, {26, 26, 26}, {33, 33, 60}, {60, 26, 26}, {33, 60, 33},
    {60, 33, 60}, {33, 60, 60}, {60, 60, 33}, {80, 80, 80},
};

SixelDecoder::~SixelDecoder() {
  if (px_) heap_caps_free(px_);
}

uint8_t SixelDecoder::gray(int r, int g, int b) {
  int v = (299 * r + 587 * g + 114 * b) * 255 / 100000;
  v = std::max(0, std::min(255, v));
  return v == TRANSPARENT ? 2 : (uint8_t)v;
}

bool SixelDecoder::begin() {
  if (!px_) px_ = (uint8_t*)heap_caps_malloc(MAX_W * MAX_H, MALLOC_CAP_SPIRAM);
  if (!px_) return false;
  memset(px_, TRANSPARENT, MAX_W * MAX_H);
  for (int i = 0; i < 256; ++i) {
    const uint8_t* c = kDefaultRgb[i & 15];
    palette_[i] = gray(c[0], c[1], c[2]);
  }
  color_ = 0;
  x_ = y_ = w_ = h_ = 0;
  st_ = S_DATA;
  nargs_ = 0;
  cur_ = -1;
  repeat_ = 1;
  return true;
}

void SixelDecoder::put_sixel(int bits) {
  int n = repeat_;
  repeat_ = 1;
  if (bits) {
    uint8_t v = palette_[color_];
    int x1 = std::min(x_ + n, MAX_W);
    for (int b = 0; b < 6; ++b) {
      if (!(bits & (1 << b))) continue;
      int y = y_ + b;
      if (y >= MAX_H) break;
      uint8_t* row = px_ + y * MAX_W;
      for (int x = x_; x < x1; ++x) row[x] = v;
      if (y + 1 > h_) h_ = y + 1;
    }
    if (x1 > w_) w_ = x1;
  }
  x_ += n;
}

void SixelDecoder::number_done() {
  if (cur_ >= 0 && nargs_ < 5) args_[nargs_++] = cur_;
  cur_ = -1;
}

void SixelDecoder::feed(const char* s, size_t n) {
  if (!px_) return;
  for (size_t i = 0; i < n; ++i) {
    char c = s[i];
    if (st_ != S_DATA) {
      if (c >= '0' && c <= '9') {
        cur_ = (cur_ < 0 ? 0 : cur_ * 10) + (c - '0');
        if (cur_ > 100000) cur_ = 100000;
        continue;
      }
      if (c == ';') {
        if (cur_ < 0) cur_ = 0;
        number_done();
        continue;
      }
      // end of the numeric arguments: act on them, then handle c as data
      number_done();
      if (st_ == S_REPEAT) {
        repeat_ = nargs_ ? std::max(1, args_[0]) : 1;
      } else if (st_ == S_COLOR) {
        if (nargs_ >= 1) {
          int idx = args_[0] & 255;
          if (nargs_ >= 5) {
            if (args_[1] == 2) {
              palette_[idx] = gray(args_[2], args_[3], args_[4]);
            } else if (args_[1] == 1) {  // HLS: lightness is all that matters for gray
              int l = args_[3];
              palette_[idx] = gray(l, l, l);
            }
          }
          color_ = idx;
        }
      }  // S_RASTER ("Pan;Pad;Ph;Pv): size hints only, the drawn extent is what counts
      st_ = S_DATA;
      nargs_ = 0;
    }
    if (c >= '?' && c <= '~') put_sixel(c - '?');
    else if (c == '!') st_ = S_REPEAT;
    else if (c == '#') st_ = S_COLOR;
    else if (c == '"') st_ = S_RASTER;
    else if (c == '$') x_ = 0;
    else if (c == '-') { x_ = 0; y_ += 6; }
  }
}

void SixelDecoder::finish() {
  number_done();
  st_ = S_DATA;
}

}  // namespace term

#endif  // PT_SIXEL
