// Network tools for the local console: ping, nslookup, scp (also -r, as a tar stream over an exec
// channel) and wget. Built with PT_NETTOOLS.
#include "features.h"
#if PT_NETTOOLS

#include <HTTPClient.h>
#include <SD.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>
#include <lwip/inet.h>
#include <ping/ping_sock.h>

#include "console.h"
#include "console_tools.h"
#include "sdcard.h"
#include "store.h"

namespace term {

// ---------------------------------------------------------------------------
// ping / nslookup

namespace {
struct PingResult {
  uint8_t kind;  // 0 reply, 1 timeout, 2 end
  uint16_t seq;
  uint8_t ttl;
  uint32_t ms, bytes;
};
QueueHandle_t g_ping_q = nullptr;

void ping_ok(esp_ping_handle_t h, void*) {
  PingResult r{0, 0, 0, 0, 0};
  esp_ping_get_profile(h, ESP_PING_PROF_SEQNO, &r.seq, sizeof(r.seq));
  esp_ping_get_profile(h, ESP_PING_PROF_TTL, &r.ttl, sizeof(r.ttl));
  esp_ping_get_profile(h, ESP_PING_PROF_TIMEGAP, &r.ms, sizeof(r.ms));
  esp_ping_get_profile(h, ESP_PING_PROF_SIZE, &r.bytes, sizeof(r.bytes));
  xQueueSend(g_ping_q, &r, 0);
}
void ping_timeout(esp_ping_handle_t h, void*) {
  PingResult r{1, 0, 0, 0, 0};
  esp_ping_get_profile(h, ESP_PING_PROF_SEQNO, &r.seq, sizeof(r.seq));
  xQueueSend(g_ping_q, &r, 0);
}
void ping_end(esp_ping_handle_t, void*) {
  PingResult r{2, 0, 0, 0, 0};
  xQueueSend(g_ping_q, &r, 0);
}
}  // namespace

void Console::cmd_ping(const std::vector<String>& a) {
  if (a.size() < 2) { vt_->print("ping <host> [count]   (Ctrl-C stops)\r\n"); return; }
  if (WiFi.status() != WL_CONNECTED) { vt_->print("wifi not connected\r\n"); return; }
  String name = a[1];
  store::Host h;  // a saved host name works too
  if (store::find_host(name, h)) name = h.host;
  IPAddress ip;
  if (!WiFi.hostByName(name.c_str(), ip)) { vt_->printf("ping: cannot resolve %s\r\n", name.c_str()); return; }
  int count = a.size() > 2 ? a[2].toInt() : 4;
  if (!g_ping_q) g_ping_q = xQueueCreate(16, sizeof(PingResult));
  xQueueReset(g_ping_q);
  esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
  IP_ADDR4(&cfg.target_addr, ip[0], ip[1], ip[2], ip[3]);
  cfg.count = count > 0 ? count : ESP_PING_COUNT_INFINITE;
  cfg.interval_ms = 1000;
  esp_ping_callbacks_t cbs = {};
  cbs.on_ping_success = ping_ok;
  cbs.on_ping_timeout = ping_timeout;
  cbs.on_ping_end = ping_end;
  esp_ping_handle_t ph;
  if (esp_ping_new_session(&cfg, &cbs, &ph) != ESP_OK) { vt_->print("ping: cannot start\r\n"); return; }
  vt_->printf("PING %s (%s)\r\n", name.c_str(), ip.toString().c_str());
  esp_ping_start(ph);
  int sent = 0, got = 0;
  uint32_t tmin = UINT32_MAX, tmax = 0, tsum = 0;
  for (bool done = false; !done;) {
    PingResult r;
    while (xQueueReceive(g_ping_q, &r, 0)) {
      if (r.kind == 2) { done = true; break; }
      ++sent;
      if (r.kind == 0) {
        ++got;
        tmin = std::min(tmin, r.ms); tmax = std::max(tmax, r.ms); tsum += r.ms;
        vt_->printf("%u bytes from %s: seq=%u ttl=%u time=%u ms\r\n", (unsigned)r.bytes, ip.toString().c_str(),
                    r.seq, r.ttl, (unsigned)r.ms);
      } else {
        vt_->printf("timeout seq=%u\r\n", r.seq);
      }
    }
    if (!done && interrupted()) { esp_ping_stop(ph); done = true; }
    pump();
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  esp_ping_delete_session(ph);
  vt_->printf("%d sent, %d received, %d%% loss", sent, got, sent ? (sent - got) * 100 / sent : 0);
  if (got) vt_->printf(", time min/avg/max %u/%u/%u ms", (unsigned)tmin, (unsigned)(tsum / got), (unsigned)tmax);
  vt_->print("\r\n");
}

void Console::cmd_nslookup(const std::vector<String>& a) {
  if (a.size() < 2) { vt_->print("nslookup <name>\r\n"); return; }
  IPAddress ip;
  if (WiFi.hostByName(a[1].c_str(), ip)) vt_->printf("%s -> %s\r\n", a[1].c_str(), ip.toString().c_str());
  else vt_->printf("nslookup: cannot resolve %s\r\n", a[1].c_str());
  vt_->printf("DNS server %s\r\n", WiFi.dnsIP().toString().c_str());
}

// ---------------------------------------------------------------------------
// scp

namespace {
struct FileSink {
  FileSink(File* file, Progress* prog, const String& where = String()) : f(file), p(prog), path(where) {}
  File* f;
  Progress* p;
  String path;
  bool ok = true;
};
bool to_file(void* ctx, const char* d, size_t n) {
  auto* s = static_cast<FileSink*>(ctx);
  size_t done = s->f->write((const uint8_t*)d, n);
  for (int attempt = 0; done < n && attempt < 3 && s->path.length(); ++attempt) {  // see TarReader::write_retry
    size_t keep = s->f->size();
    s->f->close();
    delay(50);
    *s->f = SD.open(s->path, FILE_APPEND);
    if (!*s->f || s->f->size() != keep) break;
    done += s->f->write((const uint8_t*)d + done, n - done);
  }
  if (done != n) { s->ok = false; return false; }
  s->p->add(n);
  return true;
}
bool discard(void*, const char*, size_t) { return true; }
}  // namespace

bool Console::upload(SshClient& c, const String& rpath, const uint8_t* mem, size_t len, fs::File* f, Progress& p) {
  if (!c.exec_start(("cat > " + shq(rpath)).c_str())) return false;
  static uint8_t chunk[4096];
  size_t off = 0;
  for (;;) {
    size_t n;
    if (f) n = f->read(chunk, sizeof(chunk));
    else { n = std::min(sizeof(chunk), len - off); memcpy(chunk, mem + off, n); off += n; }
    if (n == 0) break;
    if (!c.exec_write((const char*)chunk, n)) return false;
    p.add(n);
    if (interrupted()) { c.exec_cancel(); vt_->print("\r\ninterrupted\r\n"); return false; }
  }
  c.exec_send_eof();
  int st = run_exec(c, discard, nullptr);
  if (st != 0) vt_->printf("\r\nremote: %s (status %d)\r\n", c.exec_stderr().c_str(), st);
  return st == 0;
}

// ---------------------------------------------------------------------------
// tar streams for scp -r (ustar, with GNU long names and pax "path" records)

namespace {
uint64_t octal(const char* p, size_t n) {
  uint64_t v = 0;
  for (size_t i = 0; i < n && p[i]; ++i)
    if (p[i] >= '0' && p[i] <= '7') v = v * 8 + (p[i] - '0');
  return v;
}

// Makes every directory along `path` (an absolute SD path) exist.
void sd_mkdirs(const String& path) {
  for (int i = 1; i <= (int)path.length(); ++i) {
    if (i == (int)path.length() || path[i] == '/') {
      String d = path.substring(0, i);
      if (d.length() > 1 && !SD.exists(d)) SD.mkdir(d);
    }
  }
}

// Unpacks a tar stream onto the SD card under `base` (absolute, no trailing slash).
struct TarReader {
  String base;
  Progress* p;
  uint8_t hdr[512];
  size_t hdr_n = 0;
  uint64_t left = 0, pad = 0;  // data bytes of the current entry still to come, then padding
  char type = 0;
  String longname, data_name;
  String meta;                 // contents of an 'L' / 'x' entry
  String cur_path;             // file being written (removed if the copy stops half-way)
  File out;
  int files = 0, zero_blocks = 0;
  bool failed = false;
  String error;

  String safe(String n) {  // tar member name -> SD path, or "" if it must be skipped
    while (n.startsWith("./")) n = n.substring(2);
    while (n.startsWith("/")) n = n.substring(1);
    while (n.endsWith("/")) n.remove(n.length() - 1);
    if (!n.length() || n == "." || n.indexOf("../") >= 0 || n == ".." || n.endsWith("/..")) return "";
    return base + "/" + n;
  }
  // A failed write leaves the FatFs file in an error state: reopen it for appending and carry on
  // where the data stopped (SD over SPI occasionally drops a write).
  bool write_retry(const char* d, size_t k) {
    size_t done = out.write((const uint8_t*)d, k);
    for (int attempt = 0; done < k && attempt < 3; ++attempt) {
      size_t keep = out.size();
      out.close();
      delay(50);
      out = SD.open(cur_path, FILE_APPEND);
      if (!out) return false;
      if (out.size() != keep) return false;  // the card lost more than the last write
      done += out.write((const uint8_t*)d + done, k - done);
    }
    return done == k;
  }
  void start_entry() {
    String name;
    if (longname.length()) { name = longname; longname = ""; }
    else {
      char nm[101], pre[156];
      memcpy(nm, hdr, 100); nm[100] = 0;
      memcpy(pre, hdr + 345, 155); pre[155] = 0;
      name = (memcmp(hdr + 257, "ustar", 5) == 0 && pre[0]) ? String(pre) + "/" + nm : String(nm);
    }
    type = hdr[156];
    left = octal((const char*)hdr + 124, 12);
    pad = (512 - left % 512) % 512;
    meta = "";
    if (type == 'L' || type == 'x') return;  // metadata for the next entry
    String path = safe(name);
    if (type == '5') { if (path.length()) sd_mkdirs(path); return; }
    if ((type == '0' || type == 0 || type == '7') && path.length()) {
      int slash = path.lastIndexOf('/');
      if (slash > 0) sd_mkdirs(path.substring(0, slash));
      out = SD.open(path, FILE_WRITE);
      if (!out) { failed = true; error = "cannot create " + path; }
      else { ++files; cur_path = path; }
    }
  }
  void end_entry() {
    if (out) { out.close(); cur_path = ""; }
    if (type == 'L') {  // the name, NUL-terminated
      longname = meta;
      int z = longname.indexOf('\0');
      if (z >= 0) longname.remove(z);
    }
    if (type == 'x') {  // pax records "len key=value\n": only the path matters here
      int k = meta.indexOf(" path=");
      if (k >= 0) {
        int e = meta.indexOf('\n', k);
        longname = meta.substring(k + 6, e > 0 ? e : meta.length());
      }
    }
    type = 0;
  }
  bool feed(const char* d, size_t n) {
    while (n && !failed) {
      if (left) {
        size_t k = (size_t)std::min<uint64_t>(left, n);
        if (type == 'L' || type == 'x') { if (meta.length() < 4096) meta.concat(d, k); }
        else if (out && !write_retry(d, k)) { failed = true; error = "write error on the card"; break; }
        p->add(k);
        d += k; n -= k; left -= k;
        if (!left && !pad) end_entry();
        continue;
      }
      if (pad) {
        size_t k = (size_t)std::min<uint64_t>(pad, n);
        d += k; n -= k; pad -= k;
        if (!pad) end_entry();
        continue;
      }
      size_t k = std::min(n, sizeof(hdr) - hdr_n);
      memcpy(hdr + hdr_n, d, k);
      hdr_n += k; d += k; n -= k;
      if (hdr_n < sizeof(hdr)) continue;
      hdr_n = 0;
      bool zero = true;
      for (uint8_t b : hdr) if (b) { zero = false; break; }
      if (zero) { ++zero_blocks; continue; }
      start_entry();
      if (!left && !pad) end_entry();
    }
    return !failed;
  }
};
bool to_tar(void* ctx, const char* d, size_t n) { return static_cast<TarReader*>(ctx)->feed(d, n); }

// Writes a tar stream of an SD directory to an exec channel.
struct TarWriter {
  SshClient* c;
  Progress* p;
  bool ok = true;
  int files = 0;
  bool put(const void* d, size_t n) {
    if (ok && !c->exec_write((const char*)d, n)) ok = false;
    return ok;
  }
  bool header(const String& name, char type, uint64_t size) {
    if (name.length() >= 100) {  // GNU long name entry first
      String ln = name;
      if (!header("././@LongLink", 'L', ln.length() + 1)) return false;
      put(ln.c_str(), ln.length() + 1);
      static const uint8_t zeros[512] = {0};
      put(zeros, (512 - (ln.length() + 1) % 512) % 512);
    }
    uint8_t h[512];
    memset(h, 0, sizeof(h));
    memcpy(h, name.c_str(), std::min<size_t>(name.length(), 99));
    snprintf((char*)h + 100, 8, "%07o", type == '5' ? 0755 : 0644);
    snprintf((char*)h + 108, 8, "%07o", 0);
    snprintf((char*)h + 116, 8, "%07o", 0);
    snprintf((char*)h + 124, 12, "%011llo", (unsigned long long)size);
    snprintf((char*)h + 136, 12, "%011o", 0);
    h[156] = type;
    memcpy(h + 257, "ustar", 6);
    memcpy(h + 263, "00", 2);
    memset(h + 148, ' ', 8);
    unsigned sum = 0;
    for (uint8_t b : h) sum += b;
    snprintf((char*)h + 148, 8, "%06o", sum);
    return put(h, sizeof(h));
  }
  bool add(const String& sd, const String& name, Console* con) {
    File f = SD.open(sd);
    if (!f) return true;
    if (f.isDirectory()) {
      header(name + "/", '5', 0);
      for (File e = f.openNextFile(); e && ok; e = f.openNextFile()) {
        String n = e.name();
        n = n.substring(n.lastIndexOf('/') + 1);
        e.close();
        add(sd + "/" + n, name + "/" + n, con);
      }
      return ok;
    }
    header(name, '0', f.size());
    static uint8_t chunk[4096];
    uint64_t sent = 0;
    for (int n; ok && (n = f.read(chunk, sizeof(chunk))) > 0;) {
      put(chunk, n);
      sent += n;
      p->add(n);
    }
    static const uint8_t zeros[512] = {0};
    put(zeros, (512 - sent % 512) % 512);
    ++files;
    return ok;
  }
};
}  // namespace

// Remote directory size in bytes (du -sk), 0 if unknown.
static uint64_t remote_size(SshClient& c, const String& path) {
  struct B { char s[64]; size_t n = 0; } b;
  auto sink = [](void* ctx, const char* d, size_t n) {
    auto* bb = static_cast<B*>(ctx);
    size_t k = std::min(n, sizeof(bb->s) - 1 - bb->n);
    memcpy(bb->s + bb->n, d, k);
    bb->n += k;
    return true;
  };
  if (c.exec(("du -sk -- " + shq(path)).c_str(), sink, &b, 60000) != 0) return 0;
  b.s[b.n] = 0;
  return strtoull(b.s, nullptr, 10) * 1024;
}

void Console::scp_recursive(const String& src, const String& dst, bool src_remote, const SshTarget& t,
                            const SshTarget* j, const String& rpath) {
  Progress p(vt_);
  if (src_remote) {  // host:dir -> SD
    String r = rpath;
    while (r.length() > 1 && r.endsWith("/")) r.remove(r.length() - 1);
    int slash = r.lastIndexOf('/');
    String parent = slash > 0 ? r.substring(0, slash) : (slash == 0 ? String("/") : String("."));
    String name = slash >= 0 ? r.substring(slash + 1) : r;
    String base = sd_path(dst);
    while (base.length() > 1 && base.endsWith("/")) base.remove(base.length() - 1);
    if (base == "/") base = "";
    SshClient c;
    if (!c.connect_exec(t, j, *this)) return;
    uint64_t total = remote_size(c, r);
    if (total) vt_->printf("%s in %s:%s\r\n", human(total).c_str(), src.substring(0, src.indexOf(':')).c_str(), r.c_str());
    uint64_t freeb = SD.totalBytes() - SD.usedBytes();
    if (total && total > freeb) {
      vt_->printf("scp: only %s free on the card\r\n", human(freeb).c_str());
      c.disconnect();
      return;
    }
    TarReader tr;
    tr.base = base;
    tr.p = &p;
    // macOS leaves ._* (AppleDouble) and .DS_Store files on shared disks: not worth the card space.
    if (!c.exec_start(("tar cf - --exclude='._*' --exclude=.DS_Store -C " + shq(parent) + " -- " + shq(name)).c_str())) {
      vt_->printf("scp: %s\r\n", c.exec_stderr().c_str());
      c.disconnect();
      return;
    }
    int rc = run_exec(c, to_tar, &tr);
    if (tr.out) {  // stopped in the middle of a file: don't leave half of it
      tr.out.close();
      if (tr.cur_path.length()) SD.remove(tr.cur_path);
    }
    p.show();
    if (total) vt_->printf(" %d%%", (int)(p.bytes * 100 / total));
    if (rc == 0 && !tr.failed) vt_->printf("\r\n%d files -> %s/%s\r\n", tr.files, base.c_str(), name.c_str());
    else if (rc != -2) vt_->printf("\r\nscp failed: %s\r\n", tr.failed ? tr.error.c_str() : c.exec_stderr().c_str());
    c.disconnect();
    return;
  }
  // SD dir -> host:dir
  String local = sd_path(src);
  while (local.length() > 1 && local.endsWith("/")) local.remove(local.length() - 1);
  File d = SD.open(local);
  if (!d || !d.isDirectory()) { vt_->printf("scp: not a directory: %s\r\n", local.c_str()); return; }
  d.close();
  String rdir = rpath.length() ? rpath : String(".");
  SshClient c;
  if (!c.connect_exec(t, j, *this)) return;
  if (!c.exec_start(("mkdir -p -- " + shq(rdir) + " && tar xf - -C " + shq(rdir)).c_str())) {
    vt_->printf("scp: %s\r\n", c.exec_stderr().c_str());
    c.disconnect();
    return;
  }
  TarWriter tw;
  tw.c = &c;
  tw.p = &p;
  tw.add(local, basename_of(local), this);
  static const uint8_t zeros[1024] = {0};
  tw.put(zeros, sizeof(zeros));  // end of archive
  c.exec_send_eof();
  int rc = tw.ok ? run_exec(c, discard, nullptr) : -1;
  p.show();
  if (rc == 0) vt_->printf("\r\n%d files -> %s\r\n", tw.files, rdir.c_str());
  else if (rc != -2) vt_->printf("\r\nscp failed: %s\r\n", c.exec_stderr().c_str());
  c.disconnect();
}

void Console::cmd_scp(const std::vector<String>& args) {
  std::vector<String> a;
  bool recursive = false;
  for (const String& x : args) {
    if (x == "-r" || x == "-R") recursive = true;
    else if (x.length() > 1 && x[0] == '-' && a.size() >= 1) { vt_->printf("scp: unknown option %s\r\n", x.c_str()); return; }
    else a.push_back(x);
  }
  if (a.size() < 3) {
    vt_->print("scp [-r] <host>:<path> [sd path]   download to the microSD card\r\n"
               "scp [-r] <sd path> <host>:[path]   upload from the card (-r: directories)\r\n"
               "scp <host>:<path> <host2>:[path]   copy between hosts (through the device's memory, a few MB)\r\n");
    if (a.size() < 2) return;
  }
  String src = a[1], dst = a.size() > 2 ? a[2] : String();
  SshTarget st, sj, dt, dj;
  bool sjump = false, djump = false;
  String spath, dpath, err;
  bool src_remote = remote_of(src, st, sj, sjump, spath, err);
  bool dst_remote = dst.length() && remote_of(dst, dt, dj, djump, dpath, err);
  if (err.length()) { vt_->printf("scp: %s\r\n", err.c_str()); return; }
  if (!src_remote && !dst_remote) { vt_->print("scp: one side must be <saved host>:<path> (see `hosts`)\r\n"); return; }
  if ((src_remote || dst_remote) && WiFi.status() != WL_CONNECTED) { vt_->print("wifi not connected\r\n"); return; }
  if (!(src_remote && dst_remote) && !sd_ready()) return;
  if (recursive) {
    if (src_remote && dst_remote) { vt_->print("scp -r between two hosts is not supported\r\n"); return; }
    if (src_remote) scp_recursive(src, dst, true, st, sjump ? &sj : nullptr, spath);
    else scp_recursive(src, dst, false, dt, djump ? &dj : nullptr, dpath);
    return;
  }

  Progress p(vt_);
  if (src_remote && !dst_remote) {  // download
    String local = sd_path(dst);
    if ((!dst.length() || dst.endsWith("/")) && !local.endsWith("/")) local += "/";
    if (local.endsWith("/") || (SD.exists(local) && SD.open(local).isDirectory())) {
      if (!local.endsWith("/")) local += "/";
      local += basename_of(spath);
    }
    SshClient c;
    if (!c.connect_exec(st, sjump ? &sj : nullptr, *this)) return;
    File f = SD.open(local, FILE_WRITE);
    if (!f) { vt_->printf("scp: cannot create %s\r\n", local.c_str()); c.disconnect(); return; }
    FileSink fs(&f, &p, local);
    if (!c.exec_start(("cat -- " + shq(spath)).c_str())) { vt_->printf("scp: %s\r\n", c.exec_stderr().c_str()); }
    int rc = run_exec(c, to_file, &fs);
    f.close();
    c.disconnect();
    p.show();
    if (rc == 0 && fs.ok) vt_->printf("\r\n-> %s\r\n", local.c_str());
    else {
      SD.remove(local);
      if (rc != -2) vt_->printf("\r\nscp failed: %s\r\n", fs.ok ? c.exec_stderr().c_str() : "write error on the card");
    }
    return;
  }
  if (!src_remote && dst_remote) {  // upload
    String local = sd_path(src);
    File f = SD.open(local, FILE_READ);
    if (!f || f.isDirectory()) { vt_->printf("scp: no such file %s\r\n", local.c_str()); return; }
    if (!dpath.length() || dpath.endsWith("/")) dpath += basename_of(local);
    SshClient c;
    if (!c.connect_exec(dt, djump ? &dj : nullptr, *this)) { f.close(); return; }
    bool ok = upload(c, dpath, nullptr, 0, &f, p);
    f.close();
    c.disconnect();
    p.show();
    vt_->print(ok ? "\r\ndone\r\n" : "\r\nscp failed\r\n");
    return;
  }
  // host -> host through PSRAM (jump-host bridges can't run two sessions at once)
  // As much as PSRAM has in one piece (up to 4 MB), keeping some for everything else.
  size_t cap = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
  cap = cap > 512 * 1024 ? std::min<size_t>(cap - 256 * 1024, 4 * 1024 * 1024) : 0;
  auto* buf = cap ? (uint8_t*)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM) : nullptr;
  if (!buf) { vt_->print("scp: out of memory\r\n"); return; }
  MemSink ms(buf, cap, &p);
  int rc;
  {
    SshClient c;
    if (!c.connect_exec(st, sjump ? &sj : nullptr, *this)) { heap_caps_free(buf); return; }
    c.exec_start(("cat -- " + shq(spath)).c_str());
    rc = run_exec(c, to_mem, &ms);
    if (rc != 0 && rc != -2) vt_->printf("\r\nscp: %s\r\n", ms.len >= cap ? ("file larger than " + human(cap) + " (copy through the card instead)").c_str() : c.exec_stderr().c_str());
    c.disconnect();
  }
  if (rc == 0) {
    vt_->printf("\r\nreceived %s, sending ...\r\n", human(ms.len).c_str());
    if (!dpath.length() || dpath.endsWith("/")) dpath += basename_of(spath);
    SshClient c;
    Progress p2(vt_);
    if (c.connect_exec(dt, djump ? &dj : nullptr, *this)) {
      bool ok = upload(c, dpath, buf, ms.len, nullptr, p2);
      p2.show();
      vt_->print(ok ? "\r\ndone\r\n" : "\r\nscp failed\r\n");
      c.disconnect();
    }
  }
  heap_caps_free(buf);
}

// ---------------------------------------------------------------------------
// wget

void Console::cmd_wget(const std::vector<String>& a) {
  if (a.size() < 2) { vt_->print("wget <url> [sd path]   download to the microSD card\r\n"); return; }
  if (WiFi.status() != WL_CONNECTED) { vt_->print("wifi not connected\r\n"); return; }
  if (!sd_ready()) return;
  String url = a[1];
  String name = basename_of(url.substring(0, url.indexOf('?') >= 0 ? url.indexOf('?') : url.length()));
  if (!name.length() || (name.indexOf('.') < 0 && url.endsWith("/"))) name = "index.html";
  String local = sd_path(a.size() > 2 ? a[2] : String());
  if ((a.size() <= 2 || a[2].endsWith("/")) && !local.endsWith("/")) local += "/";
  if (local.endsWith("/")) local += name;
  WiFiClientSecure tls;
  tls.setInsecure();  // no CA bundle on the device; this is a convenience downloader
  WiFiClient plain;
  HTTPClient http;
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(15000);
  bool ok = url.startsWith("https://") ? http.begin(tls, url) : http.begin(plain, url);
  if (!ok) { vt_->print("wget: bad url\r\n"); return; }
  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    vt_->printf("wget: HTTP %d %s\r\n", code, code < 0 ? http.errorToString(code).c_str() : "");
    http.end();
    return;
  }
  int total = http.getSize();
  File f = SD.open(local, FILE_WRITE);
  if (!f) { vt_->printf("wget: cannot create %s\r\n", local.c_str()); http.end(); return; }
  if (total > 0) vt_->printf("%s -> %s\r\n", human(total).c_str(), local.c_str());
  WiFiClient* s = http.getStreamPtr();
  static uint8_t chunk[4096];
  Progress p(vt_);
  bool failed = false;
  uint32_t idle = millis();
  while (http.connected() && (total < 0 || (int)p.bytes < total)) {
    size_t avail = s->available();
    if (!avail) {
      if (millis() - idle > 20000) { failed = true; break; }
      if (interrupted()) { failed = true; vt_->print("\r\ninterrupted"); break; }
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }
    idle = millis();
    int n = s->readBytes(chunk, std::min(avail, sizeof(chunk)));
    if (n <= 0) break;
    if (f.write(chunk, n) != (size_t)n) { failed = true; vt_->print("\r\nwrite error on the card (full?)"); break; }
    p.add(n);
  }
  f.close();
  http.end();
  p.show();
  if (failed || (total > 0 && (int)p.bytes != total)) {
    SD.remove(local);
    vt_->print("\r\nwget failed\r\n");
  } else {
    vt_->printf("\r\n-> %s\r\n", local.c_str());
  }
}

}  // namespace term

#endif  // PT_NETTOOLS
