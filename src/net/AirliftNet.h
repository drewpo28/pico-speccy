#pragma once

// On-chip WiFi station + SNTP over the Adafruit Fruit Jam's ESP32-C6 (nina-fw / AirLift).
// Mirrors WifiNet's contract so ZiFiAT dispatches here whenever
// BOARD_IS(FRUIT_JAM) && Config::zifi_transport == 2 ("On-chip WiFi (ESP32)").
//
// Compiled out entirely when PICOSPECCY_AIRLIFT is 0.

#if PICOSPECCY_AIRLIFT

#include <stdint.h>
#include <stddef.h>
#include <string>

namespace AirliftNet {

bool init();
bool ready();
bool selected();
bool radioDead();

// Station
int  connect(const char* ssid, const char* pass, uint32_t timeout_ms);
void disconnect();
bool isConnected();
// Cached IP from RAM (zero SPI traffic) unless refresh=true queries the ESP live.
bool ipString(char* out, size_t cap, bool refresh = false);
const char* ssid();
int  scan(std::string* out, int maxn, uint32_t timeout_ms);

// SNTP (uses nina-fw's background NTP via GET_TIME 0x3B)
bool sntpSync(int tz, std::string& out_str);

// Non-blocking boot-time auto-join + SNTP (stepped from ESPectrum::loop via ZiFiAT)
void autoBegin(const char* ssid, const char* pass, int tz, bool sntp = true);
void autoPoll();
bool autoBusy();

typedef void (*LogCb)(const char* line);
void setLog(LogCb cb);

}  // namespace AirliftNet

#endif  // PICOSPECCY_AIRLIFT
