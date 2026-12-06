// microSD file commands for the local console: cd, pwd, ls, cat, cp, mv, rm, mkdir, df. Built with
// PT_SDFILES.
#include "features.h"
#if PT_SDFILES

#include <SD.h>
#include <esp_heap_caps.h>

#include "console.h"
#include "console_tools.h"
#include "sdcard.h"

namespace term {

void Console::cmd_cd(const std::vector<String>& a) {
  if (!sd_ready()) return;
  String dir = sd_path(a.size() > 1 ? a[1] : String("/"));
  File d = SD.open(dir);
  if (!d || !d.isDirectory()) { vt_->printf("cd: no such directory %s\r\n", dir.c_str()); return; }
  g_sd_cwd = dir;
}

void Console::cmd_ls(const std::vector<String>& a) {
  if (!sd_ready()) return;
  String dir = sd_path(a.size() > 1 ? a[1] : String());
  File d = SD.open(dir);
  if (!d) { vt_->printf("ls: no such file or directory %s\r\n", dir.c_str()); return; }
  if (!d.isDirectory()) { vt_->printf("%10s  %s\r\n", human(d.size()).c_str(), dir.c_str()); return; }
  for (File e = d.openNextFile(); e; e = d.openNextFile()) {
    String n = basename_of(e.name());
    if (e.isDirectory()) vt_->printf("%10s  %s/\r\n", "", n.c_str());
    else vt_->printf("%10s  %s\r\n", human(e.size()).c_str(), n.c_str());
    pump();
  }
}

void Console::cmd_cat(const std::vector<String>& a) {
  if (a.size() < 2) { vt_->print("cat <sd file>\r\n"); return; }
  if (!sd_ready()) return;
  File f = SD.open(sd_path(a[1]), FILE_READ);
  if (!f || f.isDirectory()) { vt_->print("cat: no such file\r\n"); return; }
  char buf[512];
  for (int n; (n = f.read((uint8_t*)buf, sizeof(buf))) > 0;) {
    for (int i = 0; i < n; ++i) {  // bare LF -> CRLF for the terminal
      if (buf[i] == '\n') vt_->write("\r\n", 2);
      else vt_->write(&buf[i], 1);
    }
    pump();
    if (interrupted()) break;
  }
  f.close();
  vt_->print("\r\n");
}

void Console::cmd_rm(const std::vector<String>& a) {
  if (a.size() < 2) { vt_->print("rm <sd file>   (rm -r <dir> for an empty directory)\r\n"); return; }
  if (!sd_ready()) return;
  for (size_t i = 1; i < a.size(); ++i) {
    if (a[i] == "-r") continue;
    String p = sd_path(a[i]);
    File f = SD.open(p);
    bool dir = f && f.isDirectory();
    f.close();
    bool ok = dir ? SD.rmdir(p) : SD.remove(p);
    if (!ok) vt_->printf("rm: cannot remove %s%s\r\n", p.c_str(), dir ? " (not empty?)" : "");
  }
}

void Console::cmd_mv(const std::vector<String>& a) {
  if (a.size() < 3) { vt_->print("mv <from> <to>   (on the microSD card)\r\n"); return; }
  if (!sd_ready()) return;
  String from = sd_path(a[1]), to = sd_path(a[2]);
  File t = SD.open(to);
  if (t && t.isDirectory()) to = (to.endsWith("/") ? to : to + "/") + basename_of(from);
  t.close();
  if (!SD.rename(from, to)) vt_->printf("mv: cannot move %s to %s\r\n", from.c_str(), to.c_str());
}

void Console::cmd_cp(const std::vector<String>& a) {
  if (a.size() < 3) { vt_->print("cp <from> <to>   (on the microSD card; scp for hosts)\r\n"); return; }
#if PT_NETTOOLS
  if (a[1].indexOf(':') > 0 || a[2].indexOf(':') > 0) { cmd_scp(a); return; }
#endif
  if (!sd_ready()) return;
  String from = sd_path(a[1]), to = sd_path(a[2]);
  File in = SD.open(from, FILE_READ);
  if (!in || in.isDirectory()) { vt_->printf("cp: no such file %s\r\n", from.c_str()); return; }
  File t = SD.open(to);
  if (t && t.isDirectory()) to = (to.endsWith("/") ? to : to + "/") + basename_of(from);
  t.close();
  File out = SD.open(to, FILE_WRITE);
  if (!out) { vt_->printf("cp: cannot create %s\r\n", to.c_str()); return; }
  static uint8_t chunk[4096];
  for (int n; (n = in.read(chunk, sizeof(chunk))) > 0;) {
    if (out.write(chunk, n) != (size_t)n) { vt_->print("cp: write error on the card (full?)\r\n"); break; }
  }
  in.close();
  out.close();
}

void Console::cmd_mkdir(const std::vector<String>& a) {
  if (a.size() < 2) { vt_->print("mkdir <dir>\r\n"); return; }
  if (!sd_ready()) return;
  if (!SD.mkdir(sd_path(a[1]))) vt_->printf("mkdir: cannot create %s\r\n", a[1].c_str());
}

void Console::cmd_df(const std::vector<String>&) {
  if (!sd_ready()) return;
  uint64_t total = SD.totalBytes(), used = SD.usedBytes();
  vt_->printf("microSD: %s used of %s, %s free\r\n", human(used).c_str(), human(total).c_str(),
              human(total - used).c_str());
  vt_->printf("PSRAM free %s, internal free %s\r\n", human(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)).c_str(),
              human(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)).c_str());
}

}  // namespace term

#endif  // PT_SDFILES
