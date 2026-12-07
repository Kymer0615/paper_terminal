#include "picture.h"

#include <algorithm>

#include "rd_mem.h"
#include "src/webp/decode.h"  // lib/libwebp

namespace term {

static bool is_webp(const uint8_t* d, size_t n) {
  return n > 16 && memcmp(d, "RIFF", 4) == 0 && memcmp(d + 8, "WEBP", 4) == 0;
}

// Image dimensions from the JPEG SOF / PNG IHDR / WebP header.
static bool image_size(const uint8_t* d, size_t n, int& w, int& h, bool& png) {
  if (is_webp(d, n)) {
    png = false;
    return WebPGetInfo(d, n, &w, &h) && w > 0 && h > 0;
  }
  png = n > 24 && memcmp(d, "\x89PNG", 4) == 0;
  if (png) {
    w = d[16] << 24 | d[17] << 16 | d[18] << 8 | d[19];
    h = d[20] << 24 | d[21] << 16 | d[22] << 8 | d[23];
    return w > 0 && h > 0;
  }
  if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return false;
  for (size_t i = 2; i + 9 < n;) {
    if (d[i] != 0xFF) { ++i; continue; }
    uint8_t m = d[i + 1];
    if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7) || m == 0xFF) { ++i; continue; }
    int len = d[i + 2] << 8 | d[i + 3];
    if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
      h = d[i + 5] << 8 | d[i + 6];
      w = d[i + 7] << 8 | d[i + 8];
      return w > 0 && h > 0;
    }
    i += 2 + len;
  }
  return false;
}

// Contrast stretch (1st..99th percentile) and Floyd-Steinberg down to the panel's 16 grays, so
// gradients and screentones survive the 16-level quality waveform.
static void enhance(uint8_t* px, int stride, int x0, int y0, int w, int h) {
  uint32_t hist[256] = {0};
  for (int y = 0; y < h; ++y) {
    const uint8_t* r = px + (y0 + y) * stride + x0;
    for (int x = 0; x < w; ++x) ++hist[r[x]];
  }
  uint32_t total = (uint32_t)w * h, acc = 0;
  int lo = 0, hi = 255;
  for (int v = 0; v < 256; ++v) { acc += hist[v]; if (acc > total / 100) { lo = v; break; } }
  acc = 0;
  for (int v = 255; v >= 0; --v) { acc += hist[v]; if (acc > total / 100) { hi = v; break; } }
  uint8_t map[256];
  for (int v = 0; v < 256; ++v)
    map[v] = hi - lo < 32 ? v : (uint8_t)std::max(0, std::min(255, (v - lo) * 255 / (hi - lo)));
  const size_t row = (w + 2) * sizeof(int16_t);
  auto* rows = (int16_t*)rd::big_alloc(2 * row);
  if (!rows) return;
  memset(rows, 0, 2 * row);
  int16_t *cur = rows, *nxt = rows + w + 2;
  for (int y = 0; y < h; ++y) {
    uint8_t* r = px + (y0 + y) * stride + x0;
    memset(nxt, 0, row);
    for (int x = 0; x < w; ++x) {
      int v = map[r[x]] + cur[x + 1] / 16;
      v = std::max(0, std::min(255, v));
      int q = (v * 15 + 127) / 255 * 17;
      r[x] = (uint8_t)q;
      int e = v - q;
      cur[x + 2] += e * 7;
      nxt[x] += e * 3;
      nxt[x + 1] += e * 5;
      nxt[x + 2] += e;
    }
    std::swap(cur, nxt);
  }
  rd::big_free(rows);
}

// WebP (lossy, lossless, with or without alpha): libwebp scales while decoding (area average when
// shrinking), into premultiplied RGBA, then gray on a white background.
static bool render_webp(uint8_t* out, int stride, int x0, int y0, int dw, int dh, const uint8_t* data, size_t len,
                        String& err) {
  WebPDecoderConfig cfg;
  if (!WebPInitDecoderConfig(&cfg)) { err = "WebP decoder version mismatch"; return false; }
  if (WebPGetFeatures(data, len, &cfg.input) != VP8_STATUS_OK) { err = "cannot read this WebP"; return false; }
  if (cfg.input.has_animation) { err = "animated WebP is not supported"; return false; }
  const size_t size = (size_t)dw * dh * 4;
  auto* rgba = (uint8_t*)rd::big_alloc(size);
  if (!rgba) { err = "not enough memory for this WebP"; return false; }
  cfg.options.use_scaling = 1;
  cfg.options.scaled_width = dw;
  cfg.options.scaled_height = dh;
  cfg.output.colorspace = MODE_rgbA;  // premultiplied: transparent pixels come out as 0
  cfg.output.is_external_memory = 1;
  cfg.output.u.RGBA.rgba = rgba;
  cfg.output.u.RGBA.stride = dw * 4;
  cfg.output.u.RGBA.size = size;
  VP8StatusCode st = WebPDecode(data, len, &cfg);
  WebPFreeDecBuffer(&cfg.output);  // nothing to free with external memory, but harmless
  if (st != VP8_STATUS_OK) {
    rd::big_free(rgba);
    err = st == VP8_STATUS_OUT_OF_MEMORY ? "not enough memory for this WebP (too large?)"
          : st == VP8_STATUS_UNSUPPORTED_FEATURE ? "unsupported WebP feature"
                                                 : "cannot decode this WebP";
    return false;
  }
  for (int y = 0; y < dh; ++y) {
    const uint8_t* p = rgba + (size_t)y * dw * 4;
    uint8_t* o = out + (size_t)(y0 + y) * stride + x0;
    for (int x = 0; x < dw; ++x, p += 4) {
      int g = (p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8;  // premultiplied luma
      o[x] = (uint8_t)std::min(255, g + 255 - p[3]);      // ... over white
    }
  }
  rd::big_free(rgba);
  return true;
}

bool picture_render(View* view, const uint8_t* data, size_t len, String& err) {
  auto& c = view->canvas();
  const int W = view->width(), H = view->height();
  c.fillScreen(c.color888(255, 255, 255));
  int iw = 0, ih = 0;
  bool png = false;
  if (!image_size(data, len, iw, ih, png)) {
    err = "cannot decode this picture";
    return false;
  }
  float s = std::min((float)W / iw, (float)H / ih);
  int dw = std::max(1, (int)(iw * s)), dh = std::max(1, (int)(ih * s));
  int x0 = (W - dw) / 2, y0 = (H - dh) / 2;
  bool ok = false;
  if (is_webp(data, len)) {
    if (!render_webp((uint8_t*)c.getBuffer(), W, x0, y0, dw, dh, data, len, err)) return false;
    enhance((uint8_t*)c.getBuffer(), W, x0, y0, dw, dh);
    return true;
  }
  if (s < 0.5f) {
    // Big page: decode at twice the size and average 2x2 (the decoders sample, not filter).
    M5Canvas big;
    big.setColorDepth(lgfx::color_depth_t::grayscale_8bit);
    big.setPsram(true);
    if (big.createSprite(dw * 2, dh * 2)) {
      big.fillScreen(big.color888(255, 255, 255));
      ok = png ? big.drawPng(data, len, 0, 0, dw * 2, dh * 2, 0, 0, s * 2, s * 2)
               : big.drawJpg(data, len, 0, 0, dw * 2, dh * 2, 0, 0, s * 2, s * 2);
      const uint8_t* b = (const uint8_t*)big.getBuffer();
      uint8_t* out = (uint8_t*)c.getBuffer();
      for (int y = 0; y < dh; ++y) {
        const uint8_t* r0 = b + (2 * y) * (dw * 2);
        const uint8_t* r1 = r0 + dw * 2;
        uint8_t* o = out + (y0 + y) * W + x0;
        for (int x = 0; x < dw; ++x) o[x] = (uint8_t)((r0[2 * x] + r0[2 * x + 1] + r1[2 * x] + r1[2 * x + 1] + 2) >> 2);
      }
      big.deleteSprite();
    }
  }
  if (!ok) {
    ok = png ? c.drawPng(data, len, x0, y0, dw, dh, 0, 0, s, s) : c.drawJpg(data, len, x0, y0, dw, dh, 0, 0, s, s);
  }
  if (!ok) {
    err = png ? "cannot decode this PNG" : "cannot decode this JPEG (progressive JPEGs are not supported)";
    return false;
  }
  enhance((uint8_t*)c.getBuffer(), W, x0, y0, dw, dh);
  return true;
}

bool picture_size(const uint8_t* data, size_t len, int& w, int& h) {
  bool png;
  return image_size(data, len, w, h, png);
}
}  // namespace term
