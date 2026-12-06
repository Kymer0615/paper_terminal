// Minimal ZIP reader for EPUB and CBZ: central directory, stored and deflated entries. Inflate is
// the ESP32-S3 ROM's tinfl (no extra flash), or zlib in the host-side tests.
#pragma once

#include <stdint.h>

#include <vector>

#include "rd_mem.h"

namespace rd {

// Random access to the archive: a buffer in PSRAM (fetched over SSH) or a file on the SD card.
struct ZipSource {
  virtual ~ZipSource() {}
  virtual uint32_t size() const = 0;
  virtual bool read(uint32_t off, void* dst, uint32_t n) = 0;
};

struct MemSource : ZipSource {
  const uint8_t* p;
  uint32_t n;
  MemSource(const void* data, uint32_t len) : p((const uint8_t*)data), n(len) {}
  uint32_t size() const override { return n; }
  bool read(uint32_t off, void* dst, uint32_t k) override {
    if (off > n || k > n - off) return false;
    memcpy(dst, p + off, k);
    return true;
  }
};

class Zip {
 public:
  struct Entry {
    uint32_t name_off;  // into the names buffer
    uint16_t name_len, method;
    uint32_t local_off, csize, usize;
  };

  ~Zip() { close(); }
  bool open(ZipSource* src);  // reads the central directory; src must outlive the Zip
  void close();
  int count() const { return (int)entries_.size(); }
  const Entry& entry(int i) const { return entries_[i]; }
  const char* name(const Entry& e) const { return names_ + e.name_off; }  // NUL-terminated
  int find(const char* name) const;  // exact path; -1 if absent
  // Decompresses an entry into a new PSRAM buffer (NUL-terminated; big_free it). `max` refuses
  // entries that would not fit.
  char* extract(int i, uint32_t* len, uint32_t max = 32u << 20);

 private:
  ZipSource* src_ = nullptr;
  std::vector<Entry> entries_;
  char* names_ = nullptr;
};

// Raw deflate, whole buffer at once; false on corrupt data.
bool inflate_raw(const uint8_t* in, uint32_t in_len, uint8_t* out, uint32_t out_len);

}  // namespace rd
