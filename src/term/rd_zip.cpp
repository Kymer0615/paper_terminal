#include "features.h"
#if PT_VIEW

#include "rd_zip.h"

#ifdef ARDUINO
#include "rom/miniz.h"
#else
#include <zlib.h>
#endif

namespace rd {

static uint16_t le16(const uint8_t* p) { return p[0] | p[1] << 8; }
static uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

bool inflate_raw(const uint8_t* in, uint32_t in_len, uint8_t* out, uint32_t out_len) {
#ifdef ARDUINO
  // The decompressor state is ~11 KB: PSRAM, not the stack.
  auto* d = (tinfl_decompressor*)big_alloc(sizeof(tinfl_decompressor));
  if (!d) return false;
  tinfl_init(d);
  size_t in_sz = in_len, out_sz = out_len;
  tinfl_status st = tinfl_decompress(d, in, &in_sz, out, out, &out_sz, TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
  big_free(d);
  return st == TINFL_STATUS_DONE && out_sz == out_len;
#else
  z_stream z = {};
  if (inflateInit2(&z, -15) != Z_OK) return false;
  z.next_in = (Bytef*)in;
  z.avail_in = in_len;
  z.next_out = out;
  z.avail_out = out_len;
  int rc = inflate(&z, Z_FINISH);
  inflateEnd(&z);
  return rc == Z_STREAM_END && z.total_out == out_len;
#endif
}

void Zip::close() {
  entries_.clear();
  entries_.shrink_to_fit();
  big_free(names_);
  names_ = nullptr;
  src_ = nullptr;
}

bool Zip::open(ZipSource* src) {
  close();
  src_ = src;
  uint32_t size = src->size();
  if (size < 22) return false;
  // End of central directory: in the last 22 bytes + up to 64 KB of comment.
  uint32_t tail = size < 66000 ? size : 66000;
  auto* buf = (uint8_t*)big_alloc(tail);
  if (!buf || !src->read(size - tail, buf, tail)) { big_free(buf); return false; }
  int eocd = -1;
  for (int i = (int)tail - 22; i >= 0; --i) {
    if (le32(buf + i) == 0x06054b50) { eocd = i; break; }
  }
  if (eocd < 0) { big_free(buf); return false; }
  uint32_t n = le16(buf + eocd + 10), cd_size = le32(buf + eocd + 12), cd_off = le32(buf + eocd + 16);
  big_free(buf);
  if (cd_off > size || cd_size > size - cd_off) return false;
  auto* cd = (uint8_t*)big_alloc(cd_size);
  names_ = (char*)big_alloc(cd_size);  // names + NULs never exceed the directory itself
  if (!cd || !names_ || !src->read(cd_off, cd, cd_size)) { big_free(cd); close(); return false; }
  entries_.reserve(n);
  uint32_t p = 0, np = 0;
  for (uint32_t i = 0; i < n && p + 46 <= cd_size; ++i) {
    const uint8_t* h = cd + p;
    if (le32(h) != 0x02014b50) break;
    uint16_t nl = le16(h + 28), xl = le16(h + 30), cl = le16(h + 32);
    if (p + 46 + nl > cd_size) break;
    Entry e;
    e.method = le16(h + 10);
    e.csize = le32(h + 20);
    e.usize = le32(h + 24);
    e.local_off = le32(h + 42);
    e.name_off = np;
    e.name_len = nl;
    memcpy(names_ + np, h + 46, nl);
    names_[np + nl] = 0;
    np += nl + 1;
    entries_.push_back(e);
    p += 46 + nl + xl + cl;
  }
  big_free(cd);
  return !entries_.empty();
}

int Zip::find(const char* name) const {
  for (size_t i = 0; i < entries_.size(); ++i)
    if (strcmp(names_ + entries_[i].name_off, name) == 0) return (int)i;
  return -1;
}

char* Zip::extract(int i, uint32_t* len, uint32_t max) {
  if (i < 0 || i >= count()) return nullptr;
  const Entry& e = entries_[i];
  if (e.usize > max || (e.method != 0 && e.method != 8)) return nullptr;
  uint8_t lh[30];
  if (!src_->read(e.local_off, lh, 30) || le32(lh) != 0x04034b50) return nullptr;
  uint32_t data = e.local_off + 30 + le16(lh + 26) + le16(lh + 28);
  char* out = (char*)big_alloc(e.usize + 1);
  if (!out) return nullptr;
  bool ok;
  if (e.method == 0) {
    ok = e.csize == e.usize && src_->read(data, out, e.usize);
  } else {
    auto* in = (uint8_t*)big_alloc(e.csize);
    ok = in && src_->read(data, in, e.csize) && inflate_raw(in, e.csize, (uint8_t*)out, e.usize);
    big_free(in);
  }
  if (!ok) { big_free(out); return nullptr; }
  out[e.usize] = 0;
  if (len) *len = e.usize;
  return out;
}

}  // namespace rd

#endif  // PT_VIEW
