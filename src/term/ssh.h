// SSH client: device key management, host key checking (trust on first use), optional jump host
// or Cloudflare Tunnel, interactive shell channel.
#pragma once

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/stream_buffer.h>
#include <libssh/libssh.h>

class WiFiClientSecure;

namespace term {

// What the SSH code needs from the user interface while connecting.
struct SshUi {
  virtual void message(const char* text) = 0;      // shown as is (may contain \r\n)
  virtual bool confirm(const char* question) = 0;  // true for "yes"
};

struct SshTarget {
  String user, host;
  uint16_t port = 22;
  // Through a Cloudflare Tunnel: SSH inside a WebSocket to https://host (what `cloudflared access
  // ssh` does), with an optional Cloudflare Access service token.
  bool cf = false;
  String cf_id, cf_secret;
  String hostport() const { return host + ":" + String(port); }
};

namespace sshkey {
// Generates an ed25519 key pair and stores the private key. Returns false on failure.
bool generate(String& error);
bool exists();
// "ssh-ed25519 AAAA... paperterminal" or empty.
String public_line();
// "SHA256:..." of the device key or empty.
String fingerprint();
}  // namespace sshkey

class SshClient {
 public:
  // Creates the I/O task and its buffers; call early in setup(), while internal RAM is still in one
  // piece (the task's stack must be internal).
  bool begin();
  // Blocking. Connects (through `jump` if not null), checks host keys, authenticates with the
  // device key and starts a shell on a cols x rows "xterm-256color" pty.
  bool open(const SshTarget& target, const SshTarget* jump, SshUi& ui, int cols, int rows);
  // Once open, a background task owns the libssh session (network reads can stall for seconds,
  // e.g. through the jump host) and talks to the UI through stream buffers, so these never block:
  // Shell output received so far; returns bytes read, 0 if none, -1 when the session is over.
  int read(char* buf, size_t len);
  bool write(const char* data, size_t len);
  // Tells the remote side the terminal changed size (SIGWINCH for the shell).
  void resize(int cols, int rows);
  void close();
  bool is_open() const { return channel_ != nullptr; }
  // Why the last read() reported the end of the session.
  const String& end_reason() const { return end_reason_; }
  const String& label() const { return label_; }
  void set_label(const String& l) { label_ = l; }

  // One-off commands (the viewer fetching files): a separate SshClient that never gets begin()
  // or open(). Blocking, on the calling task (the key exchange needs the UI task's deep stack).
  // Connects like open() (host key check, device key, jump host) but starts no shell.
  bool connect_exec(const SshTarget& target, const SshTarget* jump, SshUi& ui);
  bool connected() const { return session_ != nullptr; }
  // Starts `cmd` on a new exec channel (one at a time).
  bool exec_start(const char* cmd);
  // Pumps the running command without blocking: stdout goes to `sink` (false from it aborts),
  // stderr is kept (exec_stderr). 1 = finished (exec_status), 0 = still running, -1 = failed
  // (exec_stderr says why).
  using ExecSink = bool (*)(void* ctx, const char* data, size_t len);
  int exec_poll(ExecSink sink, void* ctx);
  // Runs a command to the end; returns its exit status, or -1.
  int exec(const char* cmd, ExecSink sink, void* ctx, uint32_t timeout_ms = 60000);
  void exec_cancel();
  // stdin of the running command (e.g. "cat > file" for uploads), then end of input.
  bool exec_write(const char* data, size_t len);
  void exec_send_eof();
  bool exec_running() const { return exec_ch_ != nullptr; }
  int exec_status() const { return exec_status_; }
  const String& exec_stderr() const { return exec_err_; }
  void disconnect();  // exec channel + session

 private:
  bool start_session(ssh_session s, const SshTarget& t, SshUi& ui);
  bool open_transport(const SshTarget& target, const SshTarget* jump, SshUi& ui, int& fd);
  bool open_jump(const SshTarget& jump, const SshTarget& target, SshUi& ui, int& fd);
  bool open_cf(const SshTarget& target, SshUi& ui, int& fd);
  bool loopback(SshUi& ui, int& bridge_end, int& fd);
  void stop_bridge();
  void start_io();
  void stop_io();
  static void io_main(void* arg);

  ssh_session session_ = nullptr;
  ssh_channel channel_ = nullptr;
  String end_reason_;
  String label_;  // host of the open session, for the status bar
  ssh_key key_ = nullptr;
  // Jump host: an outer session whose direct-tcpip channel is bridged to a loopback socket that
  // the inner session uses as its transport.
  ssh_session jump_session_ = nullptr;
  ssh_channel jump_channel_ = nullptr;
  int bridge_fd_ = -1;
  TaskHandle_t bridge_task_ = nullptr;
  volatile bool bridge_stop_ = false;
  static void bridge_main(void* arg);
  // Cloudflare Tunnel: the TLS connection carrying the WebSocket, bridged the same way (its own
  // bridge: a jump host reached through the tunnel uses both).
  WiFiClientSecure* cf_tls_ = nullptr;
  int cf_fd_ = -1;
  TaskHandle_t cf_task_ = nullptr;
  volatile bool cf_stop_ = false;
  static void cf_bridge_main(void* arg);
  // I/O task
  StreamBufferHandle_t rx_ = nullptr, tx_ = nullptr;
  TaskHandle_t io_task_ = nullptr;
  volatile bool io_stop_ = false, io_done_ = false, io_active_ = false, resize_pending_ = false;
  volatile int resize_cols_ = 0, resize_rows_ = 0;
  // One-off commands
  ssh_channel exec_ch_ = nullptr;
  int exec_status_ = -1;
  String exec_err_;
};

}  // namespace term
