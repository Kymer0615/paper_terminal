// Writing a logical (landscape, 960x540) image rectangle straight into PaperEPD's panel buffer.
#pragma once

#include <stdint.h>

#include "paper_epd.h"

namespace pt_epd {

// Same numbering as M5GFX's epd_mode_t.
enum Mode : uint8_t { MODE_QUALITY = 1, MODE_TEXT = 2, MODE_FAST = 3, MODE_FASTEST = 4 };

// Quantises the rectangle (x, y, w, h) of `src` (one byte per pixel, `stride` bytes per row;
// `to_level` maps each byte to a gray level 0 = black .. 15 = white) the way M5GFX's drawing
// path would for `mode` (fast modes are 1 bit: threshold at 8, or 4x4 Bayer when `dither`),
// writes it into the panel buffer and queues the panel update.
// Returns false (nothing done) for a panel rotation other than the two landscapes.
bool update(lgfx::PaperEPD& epd, const uint8_t* src, int stride, int x, int y, int w, int h,
            const uint8_t to_level[256], uint8_t mode, bool dither);

}  // namespace pt_epd
