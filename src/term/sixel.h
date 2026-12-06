// Streaming Sixel decoder (DEC graphics as used by yazi, chafa, img2sixel, timg, ...).
//
// Fed the data of a DCS ... q <data> ST sequence in fragments; produces an 8-bit gray image in
// PSRAM. Unset pixels stay "transparent" (TRANSPARENT), so the caller can leave the cells under
// them alone.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace term {

class SixelDecoder {
 public:
  static constexpr uint8_t TRANSPARENT = 1;  // never produced by a palette color (see gray())
  static constexpr int MAX_W = 1024, MAX_H = 1024;

  ~SixelDecoder();
  bool begin();  // start a new image (the DCS P1;P2;P3 parameters are ignored)
  void feed(const char* s, size_t n);
  void finish();

  int width() const { return w_; }   // extent actually drawn
  int height() const { return h_; }
  const uint8_t* pixels() const { return px_; }
  int stride() const { return MAX_W; }

 private:
  void put_sixel(int bits);
  void number_done();
  static uint8_t gray(int r, int g, int b);  // 0..100 percent each

  uint8_t* px_ = nullptr;
  uint8_t palette_[256];
  int color_ = 0;
  int x_ = 0, y_ = 0, w_ = 0, h_ = 0;
  // parser state
  enum State : uint8_t { S_DATA, S_REPEAT, S_COLOR, S_RASTER } st_ = S_DATA;
  int args_[5];
  int nargs_ = 0;
  int cur_ = -1;  // number being parsed, -1 = none
  int repeat_ = 1;
};

}  // namespace term
