#include "ssh.h"

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <lwip/sockets.h>
#include <mbedtls/base64.h>

#include <algorithm>
#include <new>

#include "store.h"
#include "usblog.h"

// While a connection is set up, malloc() puts blocks from 256 bytes up in PSRAM (normally from
// 4 KB, CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL): libssh's session state and buffers, times three
// for a jump host behind a Cloudflare Tunnel, otherwise use up the internal RAM that the AES
// hardware's DMA and the tasks' stacks need.
namespace {
struct PsramMallocs {
  PsramMallocs() { heap_caps_malloc_extmem_enable(256); }
  ~PsramMallocs() { heap_caps_malloc_extmem_enable(CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL); }
};
}  // namespace

namespace term {

// ---------------------------------------------------------------------------
// Device key

namespace sshkey {

static ssh_key load_private() {
  String b64 = store::private_key();
  if (!b64.length()) return nullptr;
  ssh_key key = nullptr;
  if (ssh_pki_import_privkey_base64(b64.c_str(), nullptr, nullptr, nullptr, &key) != SSH_OK) return nullptr;
  return key;
}

bool exists() { return store::private_key().length() > 0; }

bool generate(String& error) {
  // The hardware RNG is only a true RNG while the radio is on.
  if (WiFi.getMode() == WIFI_OFF) WiFi.mode(WIFI_STA);
  ssh_key key = nullptr;
  if (ssh_pki_generate(SSH_KEYTYPE_ED25519, 0, &key) != SSH_OK) {
    error = "key generation failed";
    return false;
  }
  char* b64 = nullptr;
  int rc = ssh_pki_export_privkey_base64(key, nullptr, nullptr, nullptr, &b64);
  ssh_key_free(key);
  if (rc != SSH_OK || !b64) {
    error = "private key export failed";
    return false;
  }
  store::set_private_key(String(b64));
  ssh_string_free_char(b64);
  return true;
}

String public_line() {
  ssh_key priv = load_private();
  if (!priv) return "";
  ssh_key pub = nullptr;
  String out;
  char* b64 = nullptr;
  if (ssh_pki_export_privkey_to_pubkey(priv, &pub) == SSH_OK && ssh_pki_export_pubkey_base64(pub, &b64) == SSH_OK) {
    out = String(ssh_key_type_to_char(ssh_key_type(pub))) + " " + b64 + " paperterminal";
  }
  if (b64) ssh_string_free_char(b64);
  if (pub) ssh_key_free(pub);
  ssh_key_free(priv);
  return out;
}

static String fingerprint_of(ssh_key key) {
  unsigned char* hash = nullptr;
  size_t len = 0;
  String out;
  if (ssh_get_publickey_hash(key, SSH_PUBLICKEY_HASH_SHA256, &hash, &len) == SSH_OK) {
    char* fp = ssh_get_fingerprint_hash(SSH_PUBLICKEY_HASH_SHA256, hash, len);
    if (fp) { out = fp; ssh_string_free_char(fp); }
    ssh_clean_pubkey_hash(&hash);
  }
  return out;
}

String fingerprint() {
  ssh_key priv = load_private();
  if (!priv) return "";
  String fp = fingerprint_of(priv);
  ssh_key_free(priv);
  return fp;
}

}  // namespace sshkey

// ---------------------------------------------------------------------------
// Session

static String err(ssh_session s) { return String(ssh_get_error(s)); }

// Connects `s` (host options already set), verifies the host key and authenticates.
bool SshClient::start_session(ssh_session s, const SshTarget& t, SshUi& ui) {
  usb_printf("[ssh] connecting %s\r\n", t.hostport().c_str());
  if (ssh_connect(s) != SSH_OK) {
    ui.message(("connect failed: " + err(s) + "\r\n").c_str());
    return false;
  }

  // Host key: trust on first use, refuse on change.
  ssh_key srv = nullptr;
  if (ssh_get_server_publickey(s, &srv) != SSH_OK) {
    ui.message("could not read the server's host key\r\n");
    return false;
  }
  String fp = String(ssh_key_type_to_char(ssh_key_type(srv))) + " " + sshkey::fingerprint_of(srv);
  ssh_key_free(srv);
  String known = store::known(t.hostport());
  if (known.length() == 0) {
    ui.message(("The authenticity of host '" + t.hostport() + "' can't be established.\r\n" +
                "Host key fingerprint: " + fp + "\r\n").c_str());
    if (!ui.confirm("Are you sure you want to continue connecting (yes/no)? ")) return false;
    store::set_known(t.hostport(), fp);
  } else if (known != fp) {
    ui.message(("\r\n@@@ WARNING: HOST KEY FOR " + t.hostport() + " HAS CHANGED! @@@\r\n" +
                "expected: " + known + "\r\n" + "received: " + fp + "\r\n" +
                "Someone could be intercepting the connection. If the change is expected, run\r\n" +
                "  forget " + t.hostport() + "\r\nand connect again.\r\n").c_str());
    return false;
  }

  usb_printf("[ssh] authenticating %s (internal free %u, largest %u; stack left: this %u, bridge %u, tunnel %u)\r\n",
                t.hostport().c_str(), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                (unsigned)uxTaskGetStackHighWaterMark(nullptr),
                bridge_task_ ? (unsigned)uxTaskGetStackHighWaterMark(bridge_task_) : 0u,
                cf_task_ ? (unsigned)uxTaskGetStackHighWaterMark(cf_task_) : 0u);
  int rc = ssh_userauth_publickey(s, nullptr, key_);
  if (rc != SSH_AUTH_SUCCESS) {
    ui.message(("authentication failed for " + t.user + "@" + t.hostport() +
                " - is the device key in ~/.ssh/authorized_keys? (pubkey)\r\n").c_str());
    return false;
  }
  return true;
}

static ssh_session new_session(const SshTarget& t) {
  ssh_session s = ssh_new();
  if (!s) return nullptr;
  bool no = false;
  long timeout = 15;
  int port = t.port;
  ssh_options_set(s, SSH_OPTIONS_PROCESS_CONFIG, &no);  // no ~/.ssh/config on this device
  ssh_options_set(s, SSH_OPTIONS_HOST, t.host.c_str());
  ssh_options_set(s, SSH_OPTIONS_USER, t.user.c_str());
  ssh_options_set(s, SSH_OPTIONS_PORT, &port);
  ssh_options_set(s, SSH_OPTIONS_TIMEOUT, &timeout);
  return s;
}

// A loopback TCP connection: `bridge_end` is the bridge's end, `fd` the session's socket
// (libssh only speaks over fds).
bool SshClient::loopback(SshUi& ui, int& bridge_end, int& fd) {
  int lst = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a = {};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = 0;
  socklen_t alen = sizeof(a);
  if (lst < 0 || bind(lst, (sockaddr*)&a, sizeof(a)) || listen(lst, 1) || getsockname(lst, (sockaddr*)&a, &alen)) {
    if (lst >= 0) ::close(lst);
    ui.message("loopback socket failed\r\n");
    return false;
  }
  int cli = socket(AF_INET, SOCK_STREAM, 0);
  if (cli < 0 || connect(cli, (sockaddr*)&a, sizeof(a))) {
    ::close(lst);
    if (cli >= 0) ::close(cli);
    ui.message("loopback connect failed\r\n");
    return false;
  }
  bridge_end = accept(lst, nullptr, nullptr);
  ::close(lst);
  if (bridge_end < 0) {
    ::close(cli);
    ui.message("loopback accept failed\r\n");
    return false;
  }
  int one = 1;
  setsockopt(cli, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  setsockopt(bridge_end, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  fd = cli;
  return true;
}

// Jump host: outer session + direct-tcpip channel to the target, bridged to a loopback TCP
// connection whose other end becomes the inner session's socket (libssh only speaks over fds).
// The jump host may itself be reached through a Cloudflare Tunnel: its session then runs over the
// tunnel's loopback socket.
bool SshClient::open_jump(const SshTarget& jump, const SshTarget& target, SshUi& ui, int& fd) {
  int jfd = -1;
  if (jump.cf && !open_cf(jump, ui, jfd)) return false;
  ui.message(("via " + jump.user + "@" + jump.hostport() + " ...\r\n").c_str());
  jump_session_ = new_session(jump);
  if (jump_session_ && jfd >= 0) ssh_options_set(jump_session_, SSH_OPTIONS_FD, &jfd);
  else if (jfd >= 0) ::close(jfd);
  if (!jump_session_ || !start_session(jump_session_, jump, ui)) return false;
  jump_channel_ = ssh_channel_new(jump_session_);
  if (!jump_channel_ ||
      ssh_channel_open_forward(jump_channel_, target.host.c_str(), target.port, "127.0.0.1", 22) != SSH_OK) {
    ui.message(("jump host could not reach " + target.hostport() + ": " + err(jump_session_) + "\r\n").c_str());
    return false;
  }

  int cli = -1;
  if (!loopback(ui, bridge_fd_, cli)) return false;
  bridge_stop_ = false;
  if (xTaskCreatePinnedToCore(&SshClient::bridge_main, "sshjump", 12 * 1024, this, 3, &bridge_task_, 1) != pdPASS) {
    bridge_task_ = nullptr;  // without the bridge the inner session would only wait for its timeout
    ::close(cli);
    ui.message(("jump host bridge: out of memory (" + String(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)) +
                " B internal block free)\r\n").c_str());
    return false;
  }
  fd = cli;
  usb_printf("[ssh] jump bridge up (internal free %u, largest %u)\r\n",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
  return true;
}

// Owns jump_session_/jump_channel_ once started: pumps channel <-> loopback socket.
void SshClient::bridge_main(void* arg) {
  auto* self = static_cast<SshClient*>(arg);
  static char a[2048], b[2048];
  uint32_t busy_turns = 0;
  while (!self->bridge_stop_) {
    bool idle = true;
    int n = ssh_channel_read_nonblocking(self->jump_channel_, a, sizeof(a), 0);
    if (n > 0) {
      idle = false;
      for (int off = 0; off < n;) {
        int k = send(self->bridge_fd_, a + off, n - off, 0);
        if (k <= 0) goto done;
        off += k;
      }
    } else if (n == SSH_ERROR || ssh_channel_is_eof(self->jump_channel_)) {
      break;
    }
    int m = recv(self->bridge_fd_, b, sizeof(b), MSG_DONTWAIT);
    if (m > 0) {
      idle = false;
      if (ssh_channel_write(self->jump_channel_, b, m) == SSH_ERROR) break;
    } else if (m == 0) {
      break;
    }
    // Higher priority than the UI and SSH I/O tasks on this core: never spin without a break,
    // or a busy stream would starve them.
    if (idle) vTaskDelay(pdMS_TO_TICKS(2));
    else if (++busy_turns % 8 == 0) vTaskDelay(1);
  }
done:
  shutdown(self->bridge_fd_, SHUT_RDWR);  // the inner session sees EOF
  self->bridge_task_ = nullptr;
  vTaskDelete(nullptr);
}

void SshClient::stop_bridge() {
  if (bridge_task_) {
    bridge_stop_ = true;
    for (int i = 0; i < 200 && bridge_task_; ++i) vTaskDelay(pdMS_TO_TICKS(5));
  }
  if (bridge_fd_ >= 0) { ::close(bridge_fd_); bridge_fd_ = -1; }
  if (jump_channel_) { ssh_channel_free(jump_channel_); jump_channel_ = nullptr; }
  // A jump host behind the tunnel says goodbye through it: the tunnel goes last.
  if (jump_session_) { ssh_disconnect(jump_session_); ssh_free(jump_session_); jump_session_ = nullptr; }
  if (cf_task_) {
    cf_stop_ = true;
    for (int i = 0; i < 200 && cf_task_; ++i) vTaskDelay(pdMS_TO_TICKS(5));
  }
  if (cf_fd_ >= 0) { ::close(cf_fd_); cf_fd_ = -1; }
  if (cf_tls_) { cf_tls_->stop(); delete cf_tls_; cf_tls_ = nullptr; }
}

bool SshClient::open_transport(const SshTarget& target, const SshTarget* jump, SshUi& ui, int& fd) {
  fd = -1;
  if (jump && target.cf) {
    ui.message("a host reached via cloudflare cannot also have a jump host (the jump host can be)\r\n");
    return false;
  }
  if (jump) return open_jump(*jump, target, ui, fd);
  if (target.cf) return open_cf(target, ui, fd);
  return true;
}

// ---------------------------------------------------------------------------
// Cloudflare Tunnel: an HTTP/1.1 WebSocket upgrade on https://host, then the SSH byte stream in
// binary messages, both ways (the protocol of `cloudflared access ssh`). The https certificate is
// not checked (there is no CA store on the device); SSH's own host key check covers the path.

// One client frame (masked, as RFC 6455 requires of clients), payload at most 2048 bytes.
static bool ws_send(WiFiClientSecure* tls, uint8_t op, const uint8_t* data, size_t len) {
  static uint8_t buf[8 + 2048];
  if (len > 2048) return false;
  size_t h = 0;
  buf[h++] = 0x80 | op;  // FIN
  if (len < 126) {
    buf[h++] = 0x80 | len;
  } else {
    buf[h++] = 0x80 | 126;
    buf[h++] = len >> 8;
    buf[h++] = len & 0xff;
  }
  uint32_t mk = esp_random();
  const uint8_t* m = (const uint8_t*)&mk;
  memcpy(buf + h, m, 4);
  h += 4;
  for (size_t i = 0; i < len; ++i) buf[h + i] = data[i] ^ m[i & 3];
  for (size_t off = 0, total = h + len; off < total;) {
    int k = tls->write(buf + off, total - off);
    if (k <= 0) return false;
    off += k;
  }
  return true;
}

// Server frames, parsed as they stream in: data payloads go straight to the loopback socket.
struct WsReader {
  uint8_t hdr[14];
  size_t hlen = 0;
  bool in_payload = false, masked = false;
  uint8_t op = 0, mask[4] = {0, 0, 0, 0};
  uint64_t left = 0, pos = 0;
  uint8_t ctrl[125];
  size_t clen = 0;
  String why;  // set when feed() returns false

  static size_t header_len(const uint8_t* h) {
    size_t l = 2;
    uint8_t b = h[1] & 0x7f;
    if (b == 126) l += 2;
    else if (b == 127) l += 8;
    if (h[1] & 0x80) l += 4;
    return l;
  }

  // False when the tunnel closed or broke.
  bool feed(uint8_t* d, size_t n, int fd, WiFiClientSecure* tls) {
    size_t i = 0;
    while (i < n || (in_payload && left == 0)) {
      if (!in_payload) {
        hdr[hlen++] = d[i++];
        if (hlen < 2 || hlen < header_len(hdr)) continue;
        op = hdr[0] & 0x0f;
        uint8_t b = hdr[1] & 0x7f;
        size_t p = 2;
        if (b == 126) {
          left = (uint64_t)hdr[2] << 8 | hdr[3];
          p = 4;
        } else if (b == 127) {
          left = 0;
          for (int k = 0; k < 8; ++k) left = left << 8 | hdr[2 + k];
          p = 10;
        } else {
          left = b;
        }
        masked = hdr[1] & 0x80;
        if (masked) memcpy(mask, hdr + p, 4);
        hlen = 0;
        pos = 0;
        clen = 0;
        in_payload = true;
        if (op >= 8 && left > sizeof(ctrl)) { why = "bad WebSocket frame"; return false; }
      }
      size_t take = (size_t)std::min<uint64_t>(left, n - i);
      uint8_t* c = d + i;
      if (masked)
        for (size_t k = 0; k < take; ++k) c[k] ^= mask[(pos + k) & 3];
      if (op >= 8) {
        memcpy(ctrl + clen, c, take);
        clen += take;
      } else {
        for (size_t off = 0; off < take;) {
          int k = send(fd, c + off, take - off, 0);
          if (k <= 0) { why = "session closed"; return false; }
          off += k;
        }
      }
      i += take;
      pos += take;
      left -= take;
      if (left == 0) {
        in_payload = false;
        if (op == 8) { why = "the tunnel closed the connection"; return false; }
        if (op == 9 && !ws_send(tls, 0xA, ctrl, clen)) { why = "tunnel write failed"; return false; }
      }
    }
    return true;
  }
};

bool SshClient::open_cf(const SshTarget& t, SshUi& ui, int& fd) {
  ui.message(("via Cloudflare Tunnel https://" + t.host + " ...\r\n").c_str());
  usb_printf("[ssh] before the tunnel: internal free %u, largest %u\r\n",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
  cf_tls_ = new (std::nothrow) WiFiClientSecure;
  if (!cf_tls_) {
    ui.message("out of memory for the tunnel\r\n");
    return false;
  }
  cf_tls_->setInsecure();
  cf_tls_->setHandshakeTimeout(15);
  if (!cf_tls_->connect(t.host.c_str(), 443)) {
    ui.message(("could not reach https://" + t.host + "\r\n").c_str());
    return false;
  }
  usb_printf("[ssh] tunnel TLS up (internal free %u, largest %u)\r\n",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
  uint8_t nonce[16];
  esp_fill_random(nonce, sizeof(nonce));
  unsigned char key[32];
  size_t klen = 0;
  mbedtls_base64_encode(key, sizeof(key), &klen, nonce, sizeof(nonce));
  String req = "GET / HTTP/1.1\r\nHost: " + t.host +
               "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " + String((const char*)key) +
               "\r\nSec-WebSocket-Version: 13\r\nUser-Agent: PaperTerminal\r\n";
  if (t.cf_id.length())
    req += "CF-Access-Client-Id: " + t.cf_id + "\r\nCF-Access-Client-Secret: " + t.cf_secret + "\r\n";
  req += "\r\n";
  if (cf_tls_->write((const uint8_t*)req.c_str(), req.length()) != req.length()) {
    ui.message("tunnel: request failed\r\n");
    return false;
  }
  // The response head, read byte by byte so nothing after it is taken from the stream.
  String head;
  for (uint32_t t0 = millis(); head.indexOf("\r\n\r\n") < 0;) {
    int c = cf_tls_->read();
    if (c >= 0) {
      head += (char)c;
      if (head.length() > 8192) break;
      continue;
    }
    if (!cf_tls_->connected() || millis() - t0 > 15000) break;
    vTaskDelay(pdMS_TO_TICKS(5));
  }
  String status = head.substring(0, std::max(0, head.indexOf("\r\n")));
  int sp = status.indexOf(' ');
  int code = sp > 0 ? status.substring(sp + 1).toInt() : 0;
  if (code != 101) {
    usb_printf("[ssh] tunnel answered: %s\r\n", status.c_str());
    if (!code) {
      ui.message("tunnel: no answer\r\n");
    } else if (code == 302 || code == 401 || code == 403) {
      ui.message(t.cf_id.length()
                     ? ("tunnel: Cloudflare Access refused the service token (HTTP " + String(code) + ")\r\n").c_str()
                     : ("tunnel: Cloudflare Access wants a login (HTTP " + String(code) +
                        "): set a service token with host token <name>\r\n").c_str());
    } else {
      ui.message(("tunnel: no WebSocket (" + status + ")\r\n").c_str());
    }
    return false;
  }
  int cli = -1;
  if (!loopback(ui, cf_fd_, cli)) return false;
  cf_stop_ = false;
  // Its stack: TLS records only (no key exchange in this task), under 2 KB used.
  if (xTaskCreatePinnedToCore(&SshClient::cf_bridge_main, "sshcf", 5 * 1024, this, 3, &cf_task_, 1) != pdPASS) {
    cf_task_ = nullptr;
    ::close(cli);
    ui.message(("tunnel bridge: out of memory (" + String(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)) +
                " B internal block free)\r\n").c_str());
    return false;
  }
  fd = cli;
  return true;
}

// Owns cf_tls_ once started: pumps WebSocket <-> loopback socket.
void SshClient::cf_bridge_main(void* arg) {
  auto* self = static_cast<SshClient*>(arg);
  WiFiClientSecure* tls = self->cf_tls_;
  static uint8_t in[2048], out[2048];
  WsReader ws;
  uint32_t busy_turns = 0;
  while (!self->cf_stop_) {
    bool idle = true;
    int avail = tls->available();
    if (avail > 0) {
      int n = tls->read(in, std::min<size_t>(avail, sizeof(in)));
      if (n > 0) {
        idle = false;
        if (!ws.feed(in, n, self->cf_fd_, tls)) break;
      }
    } else if (avail < 0 || !tls->connected()) {
      ws.why = "the tunnel connection dropped";
      break;
    }
    int m = recv(self->cf_fd_, out, sizeof(out), MSG_DONTWAIT);
    if (m > 0) {
      idle = false;
      if (!ws_send(tls, 0x2, out, m)) { ws.why = "tunnel write failed"; break; }
    } else if (m == 0) {
      ws_send(tls, 0x8, nullptr, 0);  // the session ended: say goodbye
      break;
    }
    if (idle) vTaskDelay(pdMS_TO_TICKS(2));
    else if (++busy_turns % 8 == 0) vTaskDelay(1);
  }
  if (ws.why.length()) usb_printf("[ssh] tunnel: %s\r\n", ws.why.c_str());
  shutdown(self->cf_fd_, SHUT_RDWR);  // the inner session sees EOF
  self->cf_task_ = nullptr;
  vTaskDelete(nullptr);
}

bool SshClient::open(const SshTarget& target, const SshTarget* jump, SshUi& ui, int cols, int rows) {
  label_ = target.host;
  close();
  end_reason_ = "";
  key_ = sshkey::load_private();
  if (!key_) {
    ui.message("no device key yet: run keygen first\r\n");
    return false;
  }
  PsramMallocs psram;
  int fd = -1;
  if (!open_transport(target, jump, ui, fd)) {
    close();
    return false;
  }
  ui.message(("connecting to " + target.user + "@" + target.hostport() + " ...\r\n").c_str());
  session_ = new_session(target);
  if (fd >= 0) ssh_options_set(session_, SSH_OPTIONS_FD, &fd);
  if (!session_ || !start_session(session_, target, ui)) {
    close();
    return false;
  }
  channel_ = ssh_channel_new(session_);
  if (!channel_ || ssh_channel_open_session(channel_) != SSH_OK ||
      ssh_channel_request_pty_size(channel_, "xterm-256color", cols, rows) != SSH_OK ||
      ssh_channel_request_shell(channel_) != SSH_OK) {
    ui.message(("could not start a shell: " + err(session_) + "\r\n").c_str());
    close();
    return false;
  }
  ssh_channel_request_env(channel_, "LANG", "en_US.UTF-8");  // usually refused by sshd: harmless
  start_io();
  if (!io_active_) {
    ui.message("could not start the I/O task\r\n");
    close();
    return false;
  }
  return true;
}

bool SshClient::begin() {
  // Buffers in PSRAM: internal RAM is scarce and the key exchange needs lots of small blocks of it.
  constexpr size_t RX = 32 * 1024, TX = 2048;
  static StaticStreamBuffer_t rx_ctl, tx_ctl;
  auto* rx_mem = (uint8_t*)heap_caps_malloc(RX + 1, MALLOC_CAP_SPIRAM);
  auto* tx_mem = (uint8_t*)heap_caps_malloc(TX + 1, MALLOC_CAP_SPIRAM);
  if (!rx_mem || !tx_mem) return false;
  rx_ = xStreamBufferCreateStatic(RX, 1, rx_mem, &rx_ctl);
  tx_ = xStreamBufferCreateStatic(TX, 1, tx_mem, &tx_ctl);
  // The stack must be internal; a re-key runs the key exchange (mbedTLS) in this task.
  if (rx_ && tx_) xTaskCreatePinnedToCore(&SshClient::io_main, "sshio", 24 * 1024, this, 2, &io_task_, 1);  // core 1, away from the EPD task
  return io_task_ != nullptr;
}

void SshClient::start_io() {
  if (!io_task_) return;
  xStreamBufferReset(rx_);
  xStreamBufferReset(tx_);
  io_stop_ = false;
  io_done_ = false;
  resize_pending_ = false;
  io_active_ = true;
  xTaskNotifyGive(io_task_);
}

void SshClient::stop_io() {
  if (!io_active_) return;
  io_stop_ = true;
  for (int i = 0; i < 400 && io_active_; ++i) vTaskDelay(pdMS_TO_TICKS(5));
}

// Owns session_/channel_ while a session is open; sleeps otherwise.
void SshClient::io_main(void* arg) {
  auto* self = static_cast<SshClient*>(arg);
  static char in[4096];
  char out[256];
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    if (!self->io_active_) continue;
    ssh_channel ch = self->channel_;
    uint32_t started = millis();
    bool logged = false;
    while (!self->io_stop_) {
      if (!logged && millis() - started > 20000) {
        logged = true;
        usb_printf("[ssh] session: io stack left %u, bridge stack left %u, internal free %u, largest %u\r\n",
                      (unsigned)uxTaskGetStackHighWaterMark(nullptr),
                      self->bridge_task_ ? (unsigned)uxTaskGetStackHighWaterMark(self->bridge_task_) : 0u,
                      (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
      }
      size_t m;
      bool failed = false;
      while ((m = xStreamBufferReceive(self->tx_, out, sizeof(out), 0)) > 0) {
        if (ssh_channel_write(ch, out, m) == SSH_ERROR) {
          self->end_reason_ = "error: " + err(self->session_);
          failed = true;
          break;
        }
      }
      if (failed) break;
      if (self->resize_pending_) {
        self->resize_pending_ = false;
        ssh_channel_change_pty_size(ch, self->resize_cols_, self->resize_rows_);
      }
      int n = ssh_channel_read_timeout(ch, in, sizeof(in), 0, 10);
      if (n == 0) n = ssh_channel_read_nonblocking(ch, in, sizeof(in), 1);  // stderr
      if (n > 0) {
        for (int off = 0; off < n && !self->io_stop_;)
          off += xStreamBufferSend(self->rx_, in + off, n - off, pdMS_TO_TICKS(20));
        continue;
      }
      if (n == SSH_ERROR) {
        self->end_reason_ = "error: " + err(self->session_);
        break;
      }
      if (n == SSH_EOF || ssh_channel_is_eof(ch)) {
        int st = ssh_channel_get_exit_status(ch);
        self->end_reason_ = st >= 0 ? "remote shell exited with status " + String(st) : String("remote side closed the channel");
        break;
      }
      if (!ssh_channel_is_open(ch)) {
        self->end_reason_ = "channel closed";
        break;
      }
    }
    self->io_done_ = true;
    self->io_active_ = false;
  }
}

int SshClient::read(char* buf, size_t len) {
  if (!channel_ || !rx_) return -1;
  size_t n = xStreamBufferReceive(rx_, buf, len, 0);
  if (n > 0) return (int)n;
  return io_done_ ? -1 : 0;  // everything received was handed over first
}

bool SshClient::write(const char* data, size_t len) {
  if (!channel_ || io_done_) return false;
  for (size_t off = 0; off < len;) {
    size_t k = xStreamBufferSend(tx_, data + off, len - off, pdMS_TO_TICKS(200));
    if (k == 0) return false;
    off += k;
  }
  return true;
}

void SshClient::resize(int cols, int rows) {
  resize_cols_ = cols;
  resize_rows_ = rows;
  resize_pending_ = true;
}

void SshClient::close() {
  stop_io();
  if (channel_) {
    ssh_channel_close(channel_);
    ssh_channel_free(channel_);
    channel_ = nullptr;
  }
  if (session_) {
    ssh_disconnect(session_);
    ssh_free(session_);
    session_ = nullptr;
  }
  stop_bridge();
  if (key_) { ssh_key_free(key_); key_ = nullptr; }
}

// ---------------------------------------------------------------------------
// One-off commands

bool SshClient::connect_exec(const SshTarget& target, const SshTarget* jump, SshUi& ui) {
  disconnect();
  end_reason_ = "";
  key_ = sshkey::load_private();
  if (!key_) {
    ui.message("no device key yet: run keygen first\r\n");
    return false;
  }
  PsramMallocs psram;
  int fd = -1;
  if (!open_transport(target, jump, ui, fd)) {
    close();
    return false;
  }
  ui.message(("connecting to " + target.user + "@" + target.hostport() + " ...\r\n").c_str());
  session_ = new_session(target);
  if (session_ && fd >= 0) ssh_options_set(session_, SSH_OPTIONS_FD, &fd);
  if (!session_ || !start_session(session_, target, ui)) {
    close();
    return false;
  }
  return true;
}

bool SshClient::exec_start(const char* cmd) {
  exec_cancel();
  exec_err_ = "";
  exec_status_ = -1;
  if (!session_) {
    exec_err_ = "not connected";
    return false;
  }
  // A non-interactive SSH command gets a minimal PATH (no Homebrew, no ~/.local/bin). `env` works
  // the same under sh, bash, zsh and csh login shells; the commands used here are single programs.
  String full = String("env PATH=\"$PATH:/opt/homebrew/bin:/usr/local/bin:$HOME/.local/bin:$HOME/bin\" ") + cmd;
  exec_ch_ = ssh_channel_new(session_);
  if (!exec_ch_ || ssh_channel_open_session(exec_ch_) != SSH_OK ||
      ssh_channel_request_exec(exec_ch_, full.c_str()) != SSH_OK) {
    exec_err_ = "could not run the command: " + err(session_);
    exec_cancel();
    return false;
  }
  return true;
}

int SshClient::exec_poll(ExecSink sink, void* ctx) {
  if (!exec_ch_) return exec_status_ >= 0 ? 1 : -1;
  char buf[2048];
  uint32_t start = millis();
  // Drain what has arrived, but give the caller its loop back every ~30 ms.
  while (millis() - start < 30) {
    int n = ssh_channel_read_nonblocking(exec_ch_, buf, sizeof(buf), 0);
    if (n > 0) {
      if (!sink(ctx, buf, n)) {
        exec_err_ = "output too large";
        exec_cancel();
        return -1;
      }
      continue;
    }
    if (n == SSH_ERROR) {
      exec_err_ = "error: " + err(session_);
      exec_cancel();
      return -1;
    }
    int m = ssh_channel_read_nonblocking(exec_ch_, buf, sizeof(buf) - 1, 1);  // stderr
    if (m > 0) {
      buf[m] = 0;
      if (exec_err_.length() < 400) exec_err_ += buf;
      continue;
    }
    if (ssh_channel_is_eof(exec_ch_) || !ssh_channel_is_open(exec_ch_)) {
      uint32_t code = 0;
      char* sig = nullptr;
      int rc = ssh_channel_get_exit_state(exec_ch_, &code, &sig, nullptr);
      exec_status_ = rc == SSH_OK ? (sig ? 128 : (int)code) : 0;  // no status sent: the output ended normally
      if (sig) ssh_string_free_char(sig);
      ssh_channel_close(exec_ch_);
      ssh_channel_free(exec_ch_);
      exec_ch_ = nullptr;
      return 1;
    }
    break;  // nothing more yet
  }
  return 0;
}

int SshClient::exec(const char* cmd, ExecSink sink, void* ctx, uint32_t timeout_ms) {
  if (!exec_start(cmd)) return -1;
  uint32_t start = millis();
  for (;;) {
    int r = exec_poll(sink, ctx);
    if (r > 0) return exec_status_;
    if (r < 0) return -1;
    if (millis() - start > timeout_ms) {
      exec_err_ = "timed out";
      exec_cancel();
      return -1;
    }
    vTaskDelay(pdMS_TO_TICKS(2));
  }
}

bool SshClient::exec_write(const char* data, size_t len) {
  return exec_ch_ && ssh_channel_write(exec_ch_, data, len) == (int)len;
}

void SshClient::exec_send_eof() {
  if (exec_ch_) ssh_channel_send_eof(exec_ch_);
}

void SshClient::exec_cancel() {
  if (!exec_ch_) return;
  ssh_channel_close(exec_ch_);
  ssh_channel_free(exec_ch_);
  exec_ch_ = nullptr;
}

void SshClient::disconnect() {
  exec_cancel();
  close();
}

}  // namespace term
