#include "sdcard.h"

#include <SD.h>
#include <SPI.h>

#include <vector>

namespace term {

// microSD (PaperS3: SPI on SCK 39, MOSI 38, MISO 40, CS 47, from M5Unified's board table)

static SPIClass g_sd_spi(HSPI);
static bool g_sd_mounted = false;

bool sd_mount(String& err) {
  if (g_sd_mounted && SD.cardType() != CARD_NONE) return true;
  if (g_sd_mounted) { SD.end(); g_sd_mounted = false; }
  static bool spi_started = false;
  if (!spi_started) { g_sd_spi.begin(39, 40, 38, 47); spi_started = true; }
  g_sd_mounted = SD.begin(47, g_sd_spi, 10000000, "/sd", 3);  // 10 MHz: 20 gave occasional write errors
  if (!g_sd_mounted) err = "no microSD card (FAT32) found";
  return g_sd_mounted;
}

String g_sd_cwd = "/";

String sd_abs(const String& path) {
  String in = path.startsWith("/") ? path : g_sd_cwd + "/" + path;
  std::vector<String> parts;
  int start = 0;
  for (int i = 0; i <= (int)in.length(); ++i) {
    if (i < (int)in.length() && in[i] != '/') continue;
    String part = in.substring(start, i);
    start = i + 1;
    if (!part.length() || part == ".") continue;
    if (part == "..") { if (!parts.empty()) parts.pop_back(); continue; }
    parts.push_back(part);
  }
  String out;
  for (auto& part : parts) out += "/" + part;
  return out.length() ? out : String("/");
}
}  // namespace term
