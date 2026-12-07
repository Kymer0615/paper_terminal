// JPEG / PNG / WebP pictures on the e-ink canvas: used by the reader (comics, pictures, PDF pages) and
// for the power-off cover.
#pragma once

#include <Arduino.h>

#include "view.h"

namespace term {

// A JPEG/PNG/WebP fitted to the whole canvas (white around it), contrast-stretched and dithered for
// the panel's 16 grays; the caller pushes it.
bool picture_render(View* view, const uint8_t* data, size_t len, String& err);
// Pixel size from the JPEG SOF / PNG IHDR / WebP header, without decoding.
bool picture_size(const uint8_t* data, size_t len, int& w, int& h);

}  // namespace term
