#include "epd_blit.h"

namespace pt_epd {

bool update(lgfx::PaperEPD& epd, const uint8_t* src, int stride, int x, int y, int w, int h,
            const uint8_t to_level[256], uint8_t mode, bool dither) {
  uint8_t* buf = epd.buffer();
  const uint8_t rot = epd.internal_rotation();
  const int W = epd.config().panel_width, H = epd.config().panel_height;
  if (!buf || (rot != 0 && rot != 2) || w <= 0 || h <= 0) return false;

  // Output level per [Y&3][X&3][source byte]. M5GFX quantises a level-g pixel from the 8-bit
  // value 16g+8 (0 and 255 for the extremes); fast modes threshold it or compare it against the
  // Bayer matrix, exactly as Panel_EPD::_draw_pixels does.
  static constexpr uint8_t bayer[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
  static uint8_t lut[4][4][256];  // only ever used from one task per firmware
  const bool fast = mode == MODE_FAST || mode == MODE_FASTEST;
  for (int s = 0; s < 256; ++s) {
    int g = to_level[s] & 15;
    int v = g == 0 ? 0 : g == 15 ? 255 : 16 * g + 8;
    for (int i = 0; i < 16; ++i) {
      uint8_t o;
      if (!fast) o = g;
      else if (!dither) o = g < 8 ? 0 : 15;
      else o = v + bayer[i] * 16 < 248 ? 0 : 15;
      lut[i >> 2][i & 3][s] = o;
    }
  }

  const int pstride = W / 2;
  auto put = [](uint8_t* row, int X, uint8_t v) {
    uint8_t& b = row[X >> 1];
    b = (X & 1) ? (b & 0xF0) | v : (b & 0x0F) | (v << 4);
  };
  for (int r = 0; r < h; ++r) {
    const uint8_t* s = src + (size_t)(y + r) * stride + x;
    int Y = rot == 0 ? y + r : H - 1 - (y + r);
    uint8_t* row = buf + Y * pstride;
    const auto& L = lut[Y & 3];
    int i = 0;
    if (rot == 0) {  // X = x + i: whole bytes are (pixel i, pixel i+1) with x+i even
      if (x & 1) { put(row, x, L[x & 3][s[0]]); i = 1; }
      for (; i + 1 < w; i += 2) {
        int X = x + i;
        row[X >> 1] = (uint8_t)(L[X & 3][s[i]] << 4 | L[(X + 1) & 3][s[i + 1]]);
      }
      if (i < w) put(row, x + i, L[(x + i) & 3][s[i]]);
    } else {  // X = W-1-x-i runs backwards: whole bytes are (pixel i+1, pixel i) with X odd
      int X0 = W - 1 - x;
      if (!(X0 & 1)) { put(row, X0, L[X0 & 3][s[0]]); i = 1; }
      for (; i + 1 < w; i += 2) {
        int X = X0 - i;
        row[X >> 1] = (uint8_t)(L[(X - 1) & 3][s[i + 1]] << 4 | L[X & 3][s[i]]);
      }
      if (i < w) put(row, X0 - i, L[(X0 - i) & 3][s[i]]);
    }
  }

  epd.setEpdMode((epd_mode_t)mode);
  epd.display(x, y, w, h);
  return true;
}

}  // namespace pt_epd
