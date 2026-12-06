// microSD card, shared by everything that reads or writes files on it: the file commands (cd, ls,
// cp, ...), scp / wget, the reader, the browser's downloads, the cover picture and the command
// history. Mounted on first use, so the card can be inserted at any time.
#pragma once

#include <Arduino.h>

namespace term {

// Mounts the card at /sd (FAT32) if not mounted yet (or remounts it after it was swapped).
bool sd_mount(String& err);

// The console's current directory on the card ("cd"), and a typed path made absolute against it
// ("." and ".." resolved).
extern String g_sd_cwd;
String sd_abs(const String& path);

}  // namespace term
