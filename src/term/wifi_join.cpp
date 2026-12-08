#include "wifi_join.h"

#include <WiFi.h>
#include <esp_wpa2.h>
#include <mbedtls/base64.h>
#include <mbedtls/x509_crt.h>

#include <algorithm>
#include <memory>

#include "store.h"

namespace term {

// The supplicant keeps a pointer to the CA, not a copy: it has to live as long as the settings.
static String s_ca;
static volatile int s_reason = 0;

static void hook_events() {
  static bool hooked = false;
  if (hooked) return;
  hooked = true;
  WiFi.onEvent(
      [](WiFiEvent_t, WiFiEventInfo_t info) {
        int r = info.wifi_sta_disconnected.reason;
        if (r != WIFI_REASON_ASSOC_LEAVE) s_reason = r;  // ASSOC_LEAVE: our own disconnect
      },
      ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  WiFi.onEvent([](WiFiEvent_t, WiFiEventInfo_t) { s_reason = 0; }, ARDUINO_EVENT_WIFI_STA_GOT_IP);
}

// Falling back to another saved network: the one being joined gets some time first (the WiFi
// library retries it); if it is not around (or never connects), a scan picks the strongest saved
// network in range.
enum State { S_IDLE, S_TRYING, S_SCANNING, S_CONNECTED };
static State s_state = S_IDLE;
static uint32_t s_since = 0;
static int s_count = 0;   // networks saved when joining
static int s_rounds = 0;  // scans since the last connection

static void begin_net(const store::WifiNet& n) {
  WiFi.mode(WIFI_STA);
  s_reason = 0;
  esp_wifi_sta_wpa2_ent_disable();
  esp_wifi_sta_wpa2_ent_clear_identity();
  esp_wifi_sta_wpa2_ent_clear_username();
  esp_wifi_sta_wpa2_ent_clear_password();
  esp_wifi_sta_wpa2_ent_clear_ca_cert();
  s_ca = "";
  WiFi.setAutoReconnect(true);  // off during a fallback scan
  s_state = S_TRYING;
  s_since = millis();
  const store::WifiEap& e = n.eap;
  if (!e.inner.length()) {
    WiFi.begin(n.ssid.c_str(), n.pass.c_str());
    return;
  }
  const String& outer = e.anon.length() ? e.anon : e.user;
  esp_wifi_sta_wpa2_ent_set_identity((const uint8_t*)outer.c_str(), outer.length());
  esp_wifi_sta_wpa2_ent_set_username((const uint8_t*)e.user.c_str(), e.user.length());
  esp_wifi_sta_wpa2_ent_set_password((const uint8_t*)n.pass.c_str(), n.pass.length());
  if (e.ca.length()) {
    s_ca = e.ca;
    // + 1: mbedtls reads a PEM buffer only with its terminating NUL counted.
    esp_wifi_sta_wpa2_ent_set_ca_cert((const uint8_t*)s_ca.c_str(), s_ca.length() + 1);
  }
  // The clock may be unset when joining (it is set over the network), so the certificate dates
  // are not checked; the signature chain to the CA is.
  esp_wifi_sta_wpa2_ent_set_disable_time_check(true);
  esp_wifi_sta_wpa2_ent_set_ttls_phase2_method(e.inner == "pap" ? ESP_EAP_TTLS_PHASE2_PAP
                                                                 : ESP_EAP_TTLS_PHASE2_MSCHAPV2);
  esp_wifi_sta_wpa2_ent_enable();
  WiFi.begin(n.ssid.c_str());
}

void wifi_join() {
  hook_events();
  auto nets = store::wifi_nets();
  s_count = nets.size();
  s_rounds = 0;
  if (nets.empty()) {
    s_state = S_IDLE;
    return;
  }
  begin_net(nets[0]);
}

bool wifi_join(const String& ssid) {
  hook_events();
  auto nets = store::wifi_nets();
  for (auto& n : nets) {
    if (n.ssid != ssid) continue;
    s_count = nets.size();
    s_rounds = 0;
    begin_net(n);
    return true;
  }
  return false;
}

void wifi_poll() {
  if (s_state == S_IDLE) return;
  const uint32_t now = millis();
  if (s_state != S_SCANNING && WiFi.status() == WL_CONNECTED) {
    if (s_state != S_CONNECTED) {
      s_state = S_CONNECTED;
      s_rounds = 0;
      store::wifi_used(WiFi.SSID());
    }
    return;
  }
  if (s_state == S_CONNECTED) {  // lost: the library reconnects to it first
    s_state = S_TRYING;
    s_since = now;
    return;
  }
  if (s_state == S_TRYING) {
    if (s_count < 2) return;
    // Not in range: the driver says so after its own scan (~3 s). Else 10 s for the first
    // fallback, then a minute between scans while nothing works (scans cost battery).
    uint32_t wait = s_rounds ? 60000 : s_reason == WIFI_REASON_NO_AP_FOUND ? 3000 : 10000;
    if (now - s_since < wait) return;
    // The driver refuses to scan while it is trying to join, and the library's own retry (on the
    // "not found" event) would start joining again in the middle of the scan and abort it.
    WiFi.setAutoReconnect(false);
    WiFi.disconnect();
    if (WiFi.scanNetworks(true) == WIFI_SCAN_FAILED) {
      s_since = now - wait + 1000;  // again in a second, now that it has stopped
      return;
    }
    s_state = S_SCANNING;
    s_since = now;
    return;
  }
  int found = WiFi.scanComplete();
  // The library calls a scan failed after 6 s, but its result still arrives when it ends (it ends
  // late when the driver was busy joining): wait for it up to 15 s.
  if (found < 0 && now - s_since < 15000) return;
  auto nets = store::wifi_nets();
  s_count = nets.size();
  int best = -1, best_rssi = -1000;
  for (int i = 0; i < found; ++i) {
    String ssid = WiFi.SSID(i);
    for (int j = 0; j < (int)nets.size(); ++j)
      if (nets[j].ssid == ssid && WiFi.RSSI(i) > best_rssi) {
        best = j;
        best_rssi = WiFi.RSSI(i);
      }
  }
  WiFi.scanDelete();
  ++s_rounds;
  if (nets.empty()) {
    s_state = S_IDLE;
    return;
  }
  begin_net(nets[best >= 0 ? best : 0]);  // none in range: the most recent again (it may be hidden)
}

int wifi_last_reason() { return s_reason; }

const char* wifi_reason_text(int r) {
  switch (r) {
    case WIFI_REASON_NO_AP_FOUND: return "network not found (out of range, or 5 GHz only)";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_AUTH_EXPIRE: return "authentication failed";
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT: return "wrong password?";
    case WIFI_REASON_802_1X_AUTH_FAILED: return "802.1X login refused: username, password, method or CA";
    case WIFI_REASON_ASSOC_FAIL: return "association failed";
    case WIFI_REASON_CONNECTION_FAIL: return "connection failed";
    case WIFI_REASON_BEACON_TIMEOUT: return "signal lost";
    default: return "";
  }
}

const char* wifi_eap_name(const String& inner) {
  return inner == "pap" ? "TTLS-PAP" : "PEAP / TTLS (MSCHAPv2)";
}

// Each certificate must parse (a paste or a file cut short would make every login fail).
static bool ca_parses(const String& pem, String& err) {
  mbedtls_x509_crt crt;
  mbedtls_x509_crt_init(&crt);
  int r = mbedtls_x509_crt_parse(&crt, (const unsigned char*)pem.c_str(), pem.length() + 1);
  mbedtls_x509_crt_free(&crt);
  if (r == 0) return true;
  err = r > 0 ? String(r) + " of the certificates do not parse (damaged?)" : String("the certificate does not parse (damaged?)");
  return false;
}

bool wifi_ca_pem(const uint8_t* data, size_t len, String& pem, String& err) {
  static const char kBegin[] = "-----BEGIN CERTIFICATE-----";
  static const char kEnd[] = "-----END CERTIFICATE-----";
  pem = "";
  String text;
  text.reserve(len);
  for (size_t i = 0; i < len; ++i)
    if (data[i]) text += (char)data[i];
  // PEM: keep only the certificate blocks (openssl output carries subject/issuer lines too).
  for (int at = text.indexOf(kBegin); at >= 0; at = text.indexOf(kBegin, at)) {
    int end = text.indexOf(kEnd, at);
    if (end < 0) break;
    end += strlen(kEnd);
    String block = text.substring(at, end);
    block.replace("\r", "");
    pem += block + "\n";
    at = end;
  }
  if (pem.length()) return ca_parses(pem, err);
  // DER: one certificate (an ASN.1 SEQUENCE), turned into PEM.
  if (len > 16 && data[0] == 0x30) {
    size_t b64_len = 0;
    mbedtls_base64_encode(nullptr, 0, &b64_len, data, len);
    std::unique_ptr<unsigned char[]> b64(new unsigned char[b64_len + 1]);
    if (mbedtls_base64_encode(b64.get(), b64_len + 1, &b64_len, data, len) == 0) {
      pem = String(kBegin) + "\n";
      for (size_t i = 0; i < b64_len; i += 64) {
        size_t n = std::min<size_t>(64, b64_len - i);
        for (size_t j = 0; j < n; ++j) pem += (char)b64[i + j];
        pem += "\n";
      }
      pem += String(kEnd) + "\n";
      return ca_parses(pem, err);
    }
  }
  err = "no certificate in the file (PEM or DER expected)";
  return false;
}

}  // namespace term
