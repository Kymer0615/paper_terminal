// Joining the saved WiFi network: a personal one (WPA/WPA2/WPA3 password, or open) or a
// WPA2-Enterprise one (802.1X with a username and password, e.g. eduroam: PEAP or TTLS).
#pragma once

#include <Arduino.h>

namespace term {

// Joins the most recently joined saved network (nothing saved: nothing happens). Used at boot and
// before the cover update at power-off. With several saved, wifi_poll moves on to the strongest
// one in range when that one is not around. Reconnects after a drop are done by the WiFi library.
void wifi_join();
// Joins this saved network now (false: not saved).
bool wifi_join(const String& ssid);
// Called from the main loop: notes the network joined (it becomes the most recent) and falls back
// to another saved network when the one tried does not connect.
void wifi_poll();

// Why the last attempt (or the connection) ended: the reason code of the last disconnect since
// wifi_join, 0 if none; and a short text for it ("" if it has none of its own).
int wifi_last_reason();
const char* wifi_reason_text(int reason);

// A CA certificate file (PEM, or DER as universities often hand out .cer/.crt) as PEM text with
// only the certificate blocks. False with `err` if it holds no certificate.
bool wifi_ca_pem(const uint8_t* data, size_t len, String& pem, String& err);

// "PEAP / TTLS (MSCHAPv2)" or "TTLS-PAP" for a saved inner method.
const char* wifi_eap_name(const String& inner);

}  // namespace term
