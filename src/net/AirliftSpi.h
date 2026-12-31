#pragma once

// Low-level SPI transport for the onboard ESP32-C6 AirLift (nina-fw) coprocessor
// on Adafruit Fruit Jam (RP2350B).
//
// Hardware wiring (Fruit Jam):
//   SPI1: MISO=GP28, SCK=GP30, MOSI=GP31  (microSD is on SPI0 GP34-39)
//   CS  = GP46
//   BUSY= GP3  (two-phase handshake: LOW when idle/ready, HIGH once CS asserts)
//   RST = GP22 (PERIPH_RESET, shared with TLV320DAC3100 — pulsed ONCE at boot)
//
// Compiled out entirely when PICOSPECCY_AIRLIFT is 0.

#if PICOSPECCY_AIRLIFT

#include <stdint.h>
#include <stddef.h>

namespace AirliftSpi {

// nina-fw WiFi connection status codes (GET_CONN_STATUS_CMD 0x20)
enum WifiStatus : uint8_t {
    WL_IDLE_STATUS     = 0,
    WL_NO_SSID_AVAIL   = 1,
    WL_SCAN_COMPLETED  = 2,
    WL_CONNECTED       = 3,
    WL_CONNECT_FAILED  = 4,
    WL_CONNECTION_LOST = 5,
    WL_DISCONNECTED    = 6,
    WL_AP_LISTENING    = 7,
    WL_AP_CONNECTED    = 8,
    WL_AP_FAILED       = 9,
    WL_NO_SHIELD       = 255,
};

// nina-fw TCP client socket states (GET_CLIENT_STATE_TCP_CMD 0x2F)
enum SockState : uint8_t {
    SOCK_CLOSED      = 0,
    SOCK_LISTEN      = 1,
    SOCK_SYN_SENT    = 2,
    SOCK_SYN_RCVD    = 3,
    SOCK_ESTABLISHED = 4,
    SOCK_FIN_WAIT_1  = 5,
    SOCK_FIN_WAIT_2  = 6,
    SOCK_CLOSE_WAIT  = 7,
    SOCK_CLOSING     = 8,
    SOCK_LAST_ACK    = 9,
    SOCK_TIME_WAIT   = 10,
};

static constexpr uint8_t  NO_SOCKET      = 255;
static constexpr uint16_t MAX_TCP_CHUNK  = 1460;   // 1 TCP MSS, well under SPI_MAX_DMA_LEN (~4 KB)

// One-shot hardware reset on GP22 (PERIPH_RESET) early in main(), BEFORE
// ESPectrum::setup() / init_sound(). Sets CS=HIGH, pulses RST LOW 10 ms -> HIGH,
// letting the ESP32-C6 boot nina-fw in parallel with setup(). Idempotent per boot.
void periphResetOnce();

// Initialize SPI1 and verify the ESP32-C6 answers GET_FW_VERSION (0x37).
// Safe to call repeatedly; once ready returns true immediately.
bool init();
bool ready();
bool dead();

// Firmware version string (e.g. "3.3.0") read at init().
const char* fwVersion();

// WiFi station commands
bool    startScan();
// Returns number of scanned APs (up to maxOut); writes SSID strings (NUL-terminated)
// into ssids[i] (each 33 bytes).
int     getScanSsids(char ssids[][33], int maxOut);
bool    getIdxRssi(uint8_t idx, int32_t& rssi);
bool    getIdxEnc(uint8_t idx, uint8_t& enc);
bool    setNet(const char* ssid);
bool    setPassphrase(const char* ssid, const char* pass);
bool    disconnect();
uint8_t getConnStatus();
bool    getIpAddr(uint8_t ip[4]);
bool    getMacAddr(uint8_t mac[6]);
bool    getCurrentRssi(int32_t& rssi);

// DNS & SNTP time (nina-fw runs background NTP; returns 0 until synced)
bool    resolveHost(const char* host, uint8_t ip[4]);
bool    getTime(uint32_t& unix_secs);

// The same lookup and connect in two halves, for the guest NIC (AtEmu), which
// must not stop the Z80 while nina-fw works: Begin sends the command, Poll
// returns 0 = still working, 1 = done, -1 = failed. One such command at a time;
// any other call here first waits for its answer.
bool    parseIp(const char* s, uint8_t ip[4]);     // dotted quad, no lookup
bool    pending();                                 // async Begin command currently in flight
bool    resolveHostBegin(const char* host);
int     resolveHostPoll(uint8_t ip[4]);
bool    startClientTcpBegin(const uint8_t ip[4], uint16_t port, uint8_t sock);
int     startClientTcpPoll();

// TCP client socket commands
uint8_t  getSocket();
bool     startClientTcp(const uint8_t ip[4], uint16_t port, uint8_t sock);
uint8_t  getClientState(uint8_t sock);
bool     stopClientTcp(uint8_t sock);
uint16_t availDataTcp(uint8_t sock);
// Sends up to MAX_TCP_CHUNK bytes in one SPI transaction; returns bytes accepted by ESP.
uint16_t sendDataTcp(uint8_t sock, const uint8_t* data, uint16_t len);
// Reads up to maxLen (clamped to MAX_TCP_CHUNK) bytes into out; returns bytes read.
uint16_t getDataBufTcp(uint8_t sock, uint8_t* out, uint16_t maxLen);

// TCP server socket commands (Ftpd)
bool     startServerTcp(uint16_t port, uint8_t sock);
// Poll a listening server socket for a pending incoming client (lwip_accept).
// Returns the accepted client socket id, or NO_SOCKET (255) if none yet.
uint8_t  availServerTcp(uint8_t server_sock);

}  // namespace AirliftSpi

#endif  // PICOSPECCY_AIRLIFT
