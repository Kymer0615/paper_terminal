// Emoji for the reader: Noto Emoji (monochrome) outlines from the "emoji" flash partition
// (assets/emoji.bin, made by tools/mkemoji.py), drawn with stb_truetype at any text size.
//
// A document keeps the characters that only build emoji (zero width joiner, variation selector
// 16, tag characters, keycap, skin tones); the layout asks emoji_at() at each character whether a
// whole emoji sequence starts there and then treats it as one wide character. Without the
// partition's data (an older partition table, or only the app was flashed) nothing is matched and
// emoji are drawn as before (hollow boxes).
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace rd {

// The layout's "code point" for an emoji: EMOJI_BASE + glyph (above Unicode's range).
constexpr uint32_t EMOJI_BASE = 0x110000;

// Characters that only shape emoji; kept in documents, never drawn on their own.
inline bool emoji_part(uint32_t c) {
  return c == 0x200D || c == 0xFE0F || c == 0x20E3 || (c >= 0xE0020 && c <= 0xE007F) || (c >= 0x1F3FB && c <= 0x1F3FF);
}

// Uses this data (host tests); false if it is not a valid emoji.bin.
bool emoji_use(const uint8_t* data, size_t len);
// The data is there (the partition is looked up and checked on the first call).
bool emoji_ready();
// One line for `status`: how many emoji, or why there are none.
const char* emoji_info();
// The emoji sequence starting at p (before e): its length in bytes, with trailing U+FE0F and
// skin tones, and its glyph; 0 if none starts there.
size_t emoji_at(const char* p, const char* e, uint16_t* glyph);
// Draws a glyph into a size x size coverage box (0..255), placed like a CJK character.
bool emoji_render(uint16_t glyph, int size, uint8_t* box);

}  // namespace rd
