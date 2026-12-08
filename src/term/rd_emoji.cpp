#include "features.h"
#if PT_VIEW

#include "rd_emoji.h"

#include <math.h>
#include <algorithm>
#include <stdio.h>
#include <string.h>

#include "rd_mem.h"

#ifdef ARDUINO
#include <esp_partition.h>
#endif

// stb_truetype: its scratch memory (edge lists, a few KB per glyph) from PSRAM.
#define STBTT_malloc(x, u) ((void)(u), rd::big_alloc(x))
#define STBTT_free(x, u) ((void)(u), rd::big_free(x))
#define STBTT_assert(x) ((void)0)
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#include <stb_truetype.h>
#pragma GCC diagnostic pop

namespace rd {

namespace {

struct Ent {  // tools/mkemoji.py: 36 bytes
  uint32_t cp[8];
  uint16_t glyph;
  uint8_t len, flags;
};
static_assert(sizeof(Ent) == 36, "emoji table entry");
constexpr uint8_t NEEDS_FE0F = 1;

const Ent* g_ents = nullptr;
int g_n = 0;
int g_units = 2600, g_centre = 700;  // em box width and its vertical centre, font units
stbtt_fontinfo g_font;
bool g_tried = false;
char g_info[96] = "emoji: not loaded yet";
uint8_t* g_tmp = nullptr;  // glyph bitmap before it is placed in the box
constexpr int TMP = 112;

uint16_t rd16(const uint8_t* p) { return p[0] | p[1] << 8; }
uint32_t rd32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

uint32_t crc32(const uint8_t* p, size_t n) {  // as zlib's
  static uint32_t* table = nullptr;
  if (!table) {
    table = (uint32_t*)big_alloc(256 * sizeof(uint32_t));
    if (!table) return 0;
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      table[i] = c;
    }
  }
  uint32_t c = 0xFFFFFFFFu;
  while (n--) c = table[(c ^ *p++) & 0xFF] ^ (c >> 8);
  return c ^ 0xFFFFFFFFu;
}

bool may_start(uint32_t c) {
  return c == '#' || c == '*' || (c >= '0' && c <= '9') || c == 0xA9 || c == 0xAE || (c >= 0x203C && c <= 0x3299) ||
         (c >= 0x1F000 && c <= 0x1FAFF);
}

bool skin(uint32_t c) { return c >= 0x1F3FB && c <= 0x1F3FF; }

}  // namespace

bool emoji_use(const uint8_t* d, size_t len) {
  g_n = 0;
  if (len < 32 || memcmp(d, "PTEM", 4) != 0 || rd16(d + 4) != 1) {
    snprintf(g_info, sizeof(g_info), "emoji: no data (flash emoji.bin)");
    return false;
  }
  uint32_t n = rd16(d + 6), ents = rd32(d + 8), font = rd32(d + 12), font_len = rd32(d + 16), total = rd32(d + 24);
  if (total > len || total < 32 || ents + n * sizeof(Ent) > total || font + font_len > total || (ents & 3)) {
    snprintf(g_info, sizeof(g_info), "emoji: data damaged (flash emoji.bin again)");
    return false;
  }
  if (crc32(d + 32, total - 32) != rd32(d + 28)) {
    snprintf(g_info, sizeof(g_info), "emoji: data damaged (checksum; flash emoji.bin again)");
    return false;
  }
  if (!stbtt_InitFont(&g_font, d + font, 0)) {
    snprintf(g_info, sizeof(g_info), "emoji: the font in the data cannot be read");
    return false;
  }
  g_units = rd16(d + 20);
  g_centre = (int16_t)rd16(d + 22);
  g_ents = (const Ent*)(d + ents);
  g_n = (int)n;
  snprintf(g_info, sizeof(g_info), "emoji: %d (Noto Emoji)", g_n);
  return true;
}

bool emoji_ready() {
  if (g_n || g_tried) return g_n > 0;
  g_tried = true;
#ifdef ARDUINO
  const esp_partition_t* part =
      esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)0x40, "emoji");
  if (!part) {
    snprintf(g_info, sizeof(g_info), "emoji: no emoji partition (install with the web installer or the full image)");
    return false;
  }
  uint8_t head[32];
  if (esp_partition_read(part, 0, head, sizeof(head)) != ESP_OK || memcmp(head, "PTEM", 4) != 0) {
    snprintf(g_info, sizeof(g_info), "emoji: no data (flash emoji.bin at 0x%x)", (unsigned)part->address);
    return false;
  }
  size_t total = rd32(head + 24);
  if (total > part->size) total = part->size;
  const void* p = nullptr;
  spi_flash_mmap_handle_t h;
  if (esp_partition_mmap(part, 0, total, SPI_FLASH_MMAP_DATA, &p, &h) != ESP_OK) {
    // No room in the cache's address space: a copy in PSRAM instead.
    uint8_t* copy = (uint8_t*)big_alloc(total);
    if (!copy || esp_partition_read(part, 0, copy, total) != ESP_OK) {
      big_free(copy);
      snprintf(g_info, sizeof(g_info), "emoji: cannot map the partition");
      return false;
    }
    p = copy;
  }
  return emoji_use((const uint8_t*)p, total);
#else
  return false;
#endif
}

const char* emoji_info() {
  emoji_ready();
  return g_info;
}

size_t emoji_at(const char* p, const char* e, uint16_t* glyph) {
  if (p >= e) return 0;
  uint8_t b = (uint8_t)*p;
  if (b < 0x80) {  // only keycaps: "1" U+FE0F U+20E3
    if (!(b == '#' || b == '*' || (b >= '0' && b <= '9')) || p + 1 >= e || ((uint8_t)p[1] != 0xEF && (uint8_t)p[1] != 0xE2))
      return 0;
  } else if (b < 0xC2) {
    return 0;
  }
  if (!emoji_ready()) return 0;
  const char* q = p;
  uint32_t cps[16];
  const char* ends[16];
  int n = 0;
  cps[n] = utf8_next(q, e);
  ends[n++] = q;
  if (!may_start(cps[0]) && !skin(cps[0])) return 0;
  while (n < 16 && q < e && (uint8_t)*q >= 0x80) {
    const char* r = q;
    cps[n] = utf8_next(r, e);
    ends[n++] = r;
    q = r;
  }
  if (n > 1 && cps[1] == 0xFE0E) return 0;  // text presentation asked for
  // Entries are sorted by code points: those starting with cps[0] are together.
  int lo = 0, hi = g_n;
  while (lo < hi) {
    int mid = (lo + hi) / 2;
    if (g_ents[mid].cp[0] < cps[0]) lo = mid + 1;
    else hi = mid;
  }
  size_t best = 0;
  for (int i = lo; i < g_n && g_ents[i].cp[0] == cps[0]; ++i) {
    const Ent& en = g_ents[i];
    int j = 1, k = 1;
    for (; k < en.len; ++k, ++j) {
      while (j < n && (cps[j] == 0xFE0F || skin(cps[j]))) ++j;  // optional / not drawn
      if (j >= n || cps[j] != en.cp[k]) break;
    }
    if (k < en.len) continue;
    if (en.len == 1 && (en.flags & NEEDS_FE0F) && !(n > 1 && (cps[1] == 0xFE0F || skin(cps[1])))) continue;
    while (j < n && (cps[j] == 0xFE0F || skin(cps[j]))) ++j;
    size_t len = ends[j - 1] - p;
    if (len > best) {
      best = len;
      *glyph = en.glyph;
    }
  }
  return best;
}

bool emoji_render(uint16_t glyph, int size, uint8_t* box) {
  if (!emoji_ready() || size <= 0) return false;
  if (!g_tmp && !(g_tmp = (uint8_t*)big_alloc(TMP * TMP))) return false;
  memset(box, 0, size * size);
  // Most glyphs are 80% of the advance wide: 1.06 makes them about 85% of the box, like CJK
  // glyphs; the few widest lose a pixel or two at the edges.
  float sc = size * 1.06f / g_units;
  int x0, y0, x1, y1, adv, lsb;
  stbtt_GetGlyphBitmapBox(&g_font, glyph, sc, sc, &x0, &y0, &x1, &y1);
  stbtt_GetGlyphHMetrics(&g_font, glyph, &adv, &lsb);
  int w = std::min(x1 - x0, TMP), h = std::min(y1 - y0, TMP);
  if (w <= 0 || h <= 0) return true;
  stbtt_MakeGlyphBitmap(&g_font, g_tmp, w, h, w, sc, sc, glyph);
  // The pen: the advance centred in the box, the glyphs' middle on the box's middle.
  int ox = (int)lroundf((size - adv * sc) * 0.5f) + x0;
  int oy = (int)lroundf(size * 0.5f + g_centre * sc) + y0;
  for (int y = 0; y < h; ++y) {
    int by = oy + y;
    if (by < 0 || by >= size) continue;
    for (int x = 0; x < w; ++x) {
      int bx = ox + x;
      if (bx >= 0 && bx < size) box[by * size + bx] = g_tmp[y * w + x];
    }
  }
  return true;
}

}  // namespace rd

#endif  // PT_VIEW
