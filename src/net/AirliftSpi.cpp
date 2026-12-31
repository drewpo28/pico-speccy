#include "AirliftSpi.h"

#if PICOSPECCY_AIRLIFT

#include "NetCancel.h"
#include "app/Debug.h"
#include "drivers/board/BoardDesc.h"

#include <hardware/spi.h>
#include <hardware/gpio.h>
#include <pico/time.h>
#include <string.h>
#include <stdlib.h>

// Fruit Jam defaults (overridable via cmake/board-pins.cmake or BoardUniversal.h)
#ifndef AIRLIFT_SPI_PORT
#define AIRLIFT_SPI_PORT spi1
#endif
#ifndef AIRLIFT_MISO_PIN
#define AIRLIFT_MISO_PIN 28
#endif
#ifndef AIRLIFT_SCK_PIN
#define AIRLIFT_SCK_PIN  30
#endif
#ifndef AIRLIFT_MOSI_PIN
#define AIRLIFT_MOSI_PIN 31
#endif
#ifndef AIRLIFT_CS_PIN
#define AIRLIFT_CS_PIN   46
#endif
#ifndef AIRLIFT_BUSY_PIN
#define AIRLIFT_BUSY_PIN 3
#endif
#ifndef AIRLIFT_RST_PIN
#define AIRLIFT_RST_PIN  22
#endif

namespace {

// nina-fw SPI wire framing constants (wifi_spi.h / adafruit_esp32spi.py)
constexpr uint8_t START_CMD  = 0xE0;
constexpr uint8_t END_CMD    = 0xEE;
constexpr uint8_t ERR_CMD    = 0xEF;
constexpr uint8_t REPLY_FLAG = 0x80;
constexpr uint8_t DUMMY_DATA = 0xFF;

// Command opcodes
constexpr uint8_t CMD_SET_NET              = 0x10;
constexpr uint8_t CMD_SET_PASSPHRASE       = 0x11;
constexpr uint8_t CMD_GET_CONN_STATUS      = 0x20;
constexpr uint8_t CMD_GET_IPADDR           = 0x21;
constexpr uint8_t CMD_GET_MACADDR          = 0x22;
constexpr uint8_t CMD_GET_CURR_RSSI        = 0x24;
constexpr uint8_t CMD_SCAN_NETWORKS        = 0x27;
constexpr uint8_t CMD_START_SERVER_TCP     = 0x28;
constexpr uint8_t CMD_AVAIL_DATA_TCP       = 0x2B;
constexpr uint8_t CMD_START_CLIENT_TCP     = 0x2D;
constexpr uint8_t CMD_STOP_CLIENT_TCP      = 0x2E;
constexpr uint8_t CMD_GET_CLIENT_STATE_TCP = 0x2F;
constexpr uint8_t CMD_DISCONNECT           = 0x30;
constexpr uint8_t CMD_GET_IDX_RSSI         = 0x32;
constexpr uint8_t CMD_GET_IDX_ENCT         = 0x33;
constexpr uint8_t CMD_REQ_HOST_BY_NAME     = 0x34;
constexpr uint8_t CMD_GET_HOST_BY_NAME     = 0x35;
constexpr uint8_t CMD_START_SCAN_NETWORKS  = 0x36;
constexpr uint8_t CMD_GET_FW_VERSION       = 0x37;
constexpr uint8_t CMD_GET_TIME             = 0x3B;
constexpr uint8_t CMD_GET_SOCKET           = 0x3F;
constexpr uint8_t CMD_SEND_DATA_TCP        = 0x44;
constexpr uint8_t CMD_GET_DATABUF_TCP      = 0x45;

constexpr uint8_t TCP_MODE = 0;

// Conservative 4 MHz SPI clock (well within ESP32-C6 SPI slave margin at all clk_sys).
constexpr uint32_t SPI_BAUD_HZ = 4u * 1000u * 1000u;

bool     s_resetDone = false;
bool     s_spiInited = false;
bool     s_ready     = false;
bool     s_dead      = false;
char     s_fwVer[16] = {0};

inline void csHigh() { gpio_put(AIRLIFT_CS_PIN, 1); }
inline void csLow()  { gpio_put(AIRLIFT_CS_PIN, 0); }
inline bool isBusy() { return gpio_get(AIRLIFT_BUSY_PIN) != 0; }

// Wait for ESP_BUSY to reach `want_high` within timeout_ms.
bool waitBusyLevel(bool want_high, uint32_t timeout_ms) {
    absolute_time_t dl = make_timeout_time_ms(timeout_ms);
    while (isBusy() != want_high) {
        if (time_reached(dl)) return false;
        // Brief sleep only when waiting longer than a few microseconds
        tight_loop_contents();
    }
    return true;
}

// Two-phase AirLift select:
//   1) Wait for BUSY == LOW (ESP32 idle / ready to accept CS)
//   2) Pull CS LOW
//   3) Wait for BUSY == HIGH (ESP32 armed its SPI slave DMA)
bool spiSelect(uint32_t idle_timeout_ms = 5000) {
    // Poll idle with tiny sleeps so long commands (scan/DNS) don't hot-spin
    absolute_time_t dl = make_timeout_time_ms(idle_timeout_ms);
    while (isBusy()) {
        if (time_reached(dl)) return false;
        sleep_us(200);
        NetCancel::poll();
        if (NetCancel::abortIo()) return false;
    }
    csLow();
    if (!waitBusyLevel(true, idle_timeout_ms < 1000 ? idle_timeout_ms : 1000)) {
        csHigh();
        return false;
    }
    return true;
}

inline void spiDeselect() {
    csHigh();
    // Brief guard so ESP32 post_trans_cb can drop BUSY before the next select
    sleep_us(5);
}

inline uint8_t spiReadByte() {
    uint8_t rx = DUMMY_DATA;
    spi_read_blocking(AIRLIFT_SPI_PORT, DUMMY_DATA, &rx, 1);
    return rx;
}

inline void spiWriteByte(uint8_t b) {
    spi_write_blocking(AIRLIFT_SPI_PORT, &b, 1);
}

struct TxParam {
    const uint8_t* data;
    uint16_t       len;
};

// Stream a framed command packet directly over SPI (padded to 4-byte multiple).
bool sendCommand(uint8_t cmd, const TxParam* params, uint8_t nparams,
                 bool len16 = false, uint32_t idle_timeout_ms = 5000) {
    if (!spiSelect(idle_timeout_ms)) return false;

    uint32_t sent = 0;
    const uint8_t hdr[3] = { START_CMD, (uint8_t)(cmd & ~REPLY_FLAG), nparams };
    spi_write_blocking(AIRLIFT_SPI_PORT, hdr, 3);
    sent += 3;

    for (uint8_t i = 0; i < nparams; i++) {
        if (len16) {
            const uint8_t lb[2] = { (uint8_t)(params[i].len >> 8), (uint8_t)(params[i].len & 0xFF) };
            spi_write_blocking(AIRLIFT_SPI_PORT, lb, 2);
            sent += 2;
        } else {
            const uint8_t lb = (uint8_t)params[i].len;
            spi_write_blocking(AIRLIFT_SPI_PORT, &lb, 1);
            sent += 1;
        }
        if (params[i].len > 0 && params[i].data) {
            spi_write_blocking(AIRLIFT_SPI_PORT, params[i].data, params[i].len);
            sent += params[i].len;
        }
    }

    spiWriteByte(END_CMD);
    sent += 1;
    // ESP32 SPI slave DMA requires 32-bit (4-byte) aligned transactions
    while (sent & 3u) {
        spiWriteByte(DUMMY_DATA);
        sent++;
    }

    spiDeselect();
    return true;
}

struct RxParam {
    uint8_t* buf;
    uint16_t cap;
    uint16_t got;
};

// Clock back the framed response to `cmd`. Fills up to `max_params` entries in
// `out` and sets `*out_nparams` to the total number of params the ESP sent.
// Excess bytes in any param (or extra params beyond `max_params`) are drained
// cleanly so the SPI stream stays synchronized.
bool waitResponse(uint8_t cmd, RxParam* out, uint8_t max_params, uint8_t* out_nparams,
                  bool len16 = false, uint32_t idle_timeout_ms = 5000) {
    if (out_nparams) *out_nparams = 0;
    for (uint8_t i = 0; i < max_params; i++) out[i].got = 0;

    if (!spiSelect(idle_timeout_ms)) return false;

    // Wait for START_CMD (skip leading dummy/zero bytes)
    uint8_t b = 0;
    bool got_start = false;
    for (int tries = 0; tries < 64; tries++) {
        b = spiReadByte();
        if (b == START_CMD) { got_start = true; break; }
        if (b == ERR_CMD)   { spiDeselect(); return false; }
    }
    if (!got_start) { spiDeselect(); return false; }

    const uint8_t rcmd = spiReadByte();
    if (rcmd == ERR_CMD || rcmd != (uint8_t)(cmd | REPLY_FLAG)) {
        spiDeselect();
        return false;
    }

    const uint8_t nparams = spiReadByte();
    if (out_nparams) *out_nparams = nparams;

    for (uint8_t i = 0; i < nparams; i++) {
        uint16_t plen = 0;
        if (len16) {
            const uint8_t hi = spiReadByte();
            const uint8_t lo = spiReadByte();
            plen = (uint16_t)(((uint16_t)hi << 8) | lo);
        } else {
            plen = spiReadByte();
        }

        uint16_t to_store = 0;
        if (i < max_params && out[i].buf && out[i].cap > 0) {
            to_store = (plen < out[i].cap) ? plen : out[i].cap;
            if (to_store > 0) {
                spi_read_blocking(AIRLIFT_SPI_PORT, DUMMY_DATA, out[i].buf, to_store);
            }
            out[i].got = to_store;
        }
        // Drain any remaining bytes for this param
        uint16_t rem = plen - to_store;
        uint8_t sink[32];
        while (rem > 0) {
            uint16_t n = rem < sizeof(sink) ? rem : (uint16_t)sizeof(sink);
            spi_read_blocking(AIRLIFT_SPI_PORT, DUMMY_DATA, sink, n);
            rem -= n;
        }
    }

    const uint8_t endb = spiReadByte();
    spiDeselect();
    return endb == END_CMD;
}

// One command whose answer is collected later (the guest NIC's DNS lookup and
// TCP connect: nina-fw holds BUSY high for seconds while it works on them, and
// the Z80 must keep running meanwhile). The ESP takes one command at a time, so
// every other transaction first collects this answer (pendFinish).
struct {
    uint8_t         cmd    = 0;       // 0 = none
    bool            active = false;   // sent, answer not collected yet
    int16_t         res    = -1;      // collected: the 1-byte answer, -1 = failed
    absolute_time_t dl     = 0;
} s_pend;

void pendCollect(uint32_t idle_timeout_ms) {
    uint8_t b = 0;
    RxParam rx = { &b, 1, 0 };
    const bool ok = waitResponse(s_pend.cmd, &rx, 1, nullptr, false, idle_timeout_ms);
    s_pend.res    = (ok && rx.got == 1) ? (int16_t)b : (int16_t)-1;
    s_pend.active = false;
}

void pendFinish() {
    if (!s_pend.active) return;
    const int64_t left = absolute_time_diff_us(get_absolute_time(), s_pend.dl) / 1000;
    pendCollect(left > 100 ? (uint32_t)left : 100);
}

bool pendBegin(uint8_t cmd, const TxParam* tx, uint8_t ntx, uint32_t timeout_ms) {
    pendFinish();
    if (!sendCommand(cmd, tx, ntx, false, 5000)) return false;
    s_pend.cmd    = cmd;
    s_pend.active = true;
    s_pend.res    = -1;
    s_pend.dl     = make_timeout_time_ms(timeout_ms);
    return true;
}

// 0 = the ESP is still working, 1 = answered (*out = its byte), -1 = failed.
int pendPoll(uint8_t cmd, uint8_t* out) {
    if (s_pend.cmd != cmd) return -1;
    if (s_pend.active) {
        if (isBusy()) {
            if (!time_reached(s_pend.dl)) return 0;
            s_pend.active = false;            // gave up; the ESP frees itself later
            s_pend.cmd = 0;
            return -1;
        }
        pendCollect(1000);                    // BUSY low: the answer is queued
    }
    const int16_t r = s_pend.res;
    s_pend.cmd = 0;
    if (r < 0) return -1;
    if (out) *out = (uint8_t)r;
    return 1;
}

bool transact(uint8_t cmd,
              const TxParam* tx, uint8_t ntx,
              RxParam* rx, uint8_t max_rx, uint8_t* out_nrx = nullptr,
              bool tx_len16 = false, bool rx_len16 = false,
              uint32_t timeout_ms = 5000) {
    pendFinish();
    if (!sendCommand(cmd, tx, ntx, tx_len16, timeout_ms)) return false;
    return waitResponse(cmd, rx, max_rx, out_nrx, rx_len16, timeout_ms);
}

// Parse dotted IPv4 "a.b.c.d" without sscanf.
bool parseIpv4(const char* s, uint8_t ip[4]) {
    if (!s || !s[0]) return false;
    const char* p = s;
    for (int i = 0; i < 4; i++) {
        if (*p < '0' || *p > '9') return false;
        char* end = nullptr;
        long v = strtol(p, &end, 10);
        if (end == p || v < 0 || v > 255) return false;
        ip[i] = (uint8_t)v;
        p = end;
        if (i < 3) {
            if (*p != '.') return false;
            p++;
        }
    }
    return *p == '\0';
}

void setupSpiPins() {
    if (s_spiInited) return;
    s_spiInited = true;

    gpio_init(AIRLIFT_CS_PIN);
    gpio_set_dir(AIRLIFT_CS_PIN, GPIO_OUT);
    csHigh();

    gpio_init(AIRLIFT_BUSY_PIN);
    gpio_set_dir(AIRLIFT_BUSY_PIN, GPIO_IN);
    gpio_pull_down(AIRLIFT_BUSY_PIN);

    spi_init(AIRLIFT_SPI_PORT, SPI_BAUD_HZ);
    spi_set_format(AIRLIFT_SPI_PORT, 8, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);
    gpio_set_function(AIRLIFT_MISO_PIN, GPIO_FUNC_SPI);
    gpio_set_function(AIRLIFT_SCK_PIN,  GPIO_FUNC_SPI);
    gpio_set_function(AIRLIFT_MOSI_PIN, GPIO_FUNC_SPI);
}

}  // namespace

namespace AirliftSpi {

void periphResetOnce() {
    if (s_resetDone) return;
    s_resetDone = true;

    // Ensure CS is HIGH before releasing reset so nina-fw boots into SPI mode.
    gpio_init(AIRLIFT_CS_PIN);
    gpio_set_dir(AIRLIFT_CS_PIN, GPIO_OUT);
    csHigh();

    gpio_init(AIRLIFT_RST_PIN);
    gpio_set_dir(AIRLIFT_RST_PIN, GPIO_OUT);
    gpio_put(AIRLIFT_RST_PIN, 0);
    sleep_ms(10);
    gpio_put(AIRLIFT_RST_PIN, 1);
    sleep_ms(10);
}

bool init() {
    if (s_ready) return true;
    if (s_dead)  return false;
    if (!BOARD_IS(FRUIT_JAM)) { s_dead = true; return false; }

    // Ensure peripherals were brought out of reset if periphResetOnce wasn't called yet.
    periphResetOnce();
    setupSpiPins();

    // Probe GET_FW_VERSION; the ESP32-C6 takes ~500-750 ms after GP22 rises
    // (periphResetOnce() already ran before ESPectrum::setup()). Cap total wait
    // at ~2.5 s so a missing/non-nina-fw ESP doesn't stall boot for ~10 s.
    uint8_t ver[16] = {0};
    bool ok = false;
    const absolute_time_t dl = make_timeout_time_ms(2500);
    do {
        RxParam rx = { ver, sizeof(ver) - 1, 0 };
        if (transact(CMD_GET_FW_VERSION, nullptr, 0, &rx, 1, nullptr, false, false, 250) && rx.got > 0) {
            ver[rx.got] = '\0';
            ok = true;
            break;
        }
        if (time_reached(dl)) break;
        sleep_ms(150);
    } while (!time_reached(dl));

    if (!ok) {
        s_dead = true;
        Debug::log("AirLift: ESP32-C6 did not answer on SPI1 (CS=GP%u BUSY=GP%u RST=GP%u)",
                   (unsigned)AIRLIFT_CS_PIN, (unsigned)AIRLIFT_BUSY_PIN, (unsigned)AIRLIFT_RST_PIN);
        return false;
    }

    memcpy(s_fwVer, ver, sizeof(s_fwVer));
    s_fwVer[sizeof(s_fwVer) - 1] = '\0';
    s_ready = true;
    Debug::log("AirLift: ESP32-C6 ready (nina-fw %s, SPI1 %u MHz)",
               s_fwVer, (unsigned)(spi_get_baudrate(AIRLIFT_SPI_PORT) / 1000000u));
    return true;
}

bool ready() { return s_ready; }
bool dead()  { return s_dead; }
const char* fwVersion() { return s_fwVer; }

bool startScan() {
    if (!init()) return false;
    uint8_t ok = 0;
    RxParam rx = { &ok, 1, 0 };
    return transact(CMD_START_SCAN_NETWORKS, nullptr, 0, &rx, 1, nullptr, false, false, 5000)
           && rx.got == 1 && ok == 1;
}

int getScanSsids(char ssids[][33], int maxOut) {
    if (!init() || maxOut <= 0) return 0;
    pendFinish();
    if (!sendCommand(CMD_SCAN_NETWORKS, nullptr, 0, false, 10000)) return 0;

    // Variable number of SSID parameters — parse inline so we don't need a large RxParam array.
    if (!spiSelect(10000)) return 0;

    uint8_t b = 0;
    bool got_start = false;
    for (int tries = 0; tries < 64; tries++) {
        b = spiReadByte();
        if (b == START_CMD) { got_start = true; break; }
        if (b == ERR_CMD)   { spiDeselect(); return 0; }
    }
    if (!got_start) { spiDeselect(); return 0; }

    const uint8_t rcmd = spiReadByte();
    if (rcmd != (uint8_t)(CMD_SCAN_NETWORKS | REPLY_FLAG)) {
        spiDeselect();
        return 0;
    }
    const uint8_t nparams = spiReadByte();
    int count = 0;

    for (uint8_t i = 0; i < nparams; i++) {
        const uint8_t plen = spiReadByte();
        if (count < maxOut) {
            uint8_t take = plen < 32 ? plen : 32;
            if (take > 0) spi_read_blocking(AIRLIFT_SPI_PORT, DUMMY_DATA, (uint8_t*)ssids[count], take);
            ssids[count][take] = '\0';
            uint8_t rem = plen - take;
            while (rem--) (void)spiReadByte();
            count++;
        } else {
            uint8_t rem = plen;
            while (rem--) (void)spiReadByte();
        }
    }

    (void)spiReadByte(); // END_CMD
    spiDeselect();
    return count;
}

bool getIdxRssi(uint8_t idx, int32_t& rssi) {
    if (!init()) return false;
    TxParam tx = { &idx, 1 };
    uint8_t b[4] = {0};
    RxParam rx = { b, 4, 0 };
    if (!transact(CMD_GET_IDX_RSSI, &tx, 1, &rx, 1) || rx.got < 4) return false;
    rssi = (int32_t)((uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24));
    return true;
}

bool getIdxEnc(uint8_t idx, uint8_t& enc) {
    if (!init()) return false;
    TxParam tx = { &idx, 1 };
    RxParam rx = { &enc, 1, 0 };
    return transact(CMD_GET_IDX_ENCT, &tx, 1, &rx, 1) && rx.got == 1;
}

bool setNet(const char* ssid) {
    if (!init() || !ssid) return false;
    size_t slen = strlen(ssid);
    if (slen > 32) slen = 32;
    TxParam tx = { (const uint8_t*)ssid, (uint16_t)slen };
    uint8_t ok = 0;
    RxParam rx = { &ok, 1, 0 };
    return transact(CMD_SET_NET, &tx, 1, &rx, 1, nullptr, false, false, 10000) && rx.got == 1 && ok == 1;
}

bool setPassphrase(const char* ssid, const char* pass) {
    if (!init() || !ssid || !pass) return false;
    size_t slen = strlen(ssid); if (slen > 32) slen = 32;
    size_t plen = strlen(pass); if (plen > 64) plen = 64;
    TxParam tx[2] = {
        { (const uint8_t*)ssid, (uint16_t)slen },
        { (const uint8_t*)pass, (uint16_t)plen },
    };
    uint8_t ok = 0;
    RxParam rx = { &ok, 1, 0 };
    return transact(CMD_SET_PASSPHRASE, tx, 2, &rx, 1, nullptr, false, false, 10000) && rx.got == 1 && ok == 1;
}

bool disconnect() {
    if (!s_ready) return false;
    const uint8_t dummy = DUMMY_DATA;
    TxParam tx = { &dummy, 1 };
    uint8_t ok = 0;
    RxParam rx = { &ok, 1, 0 };
    return transact(CMD_DISCONNECT, &tx, 1, &rx, 1) && rx.got == 1;
}

uint8_t getConnStatus() {
    if (!s_ready) return WL_NO_SHIELD;
    uint8_t st = WL_NO_SHIELD;
    RxParam rx = { &st, 1, 0 };
    if (!transact(CMD_GET_CONN_STATUS, nullptr, 0, &rx, 1, nullptr, false, false, 2000) || rx.got != 1)
        return WL_NO_SHIELD;
    return st;
}

bool getIpAddr(uint8_t ip[4]) {
    if (!s_ready) return false;
    const uint8_t dummy = DUMMY_DATA;
    TxParam tx = { &dummy, 1 };
    uint8_t mask[4], gw[4];
    RxParam rx[3] = {
        { ip,   4, 0 },
        { mask, 4, 0 },
        { gw,   4, 0 },
    };
    if (!transact(CMD_GET_IPADDR, &tx, 1, rx, 3) || rx[0].got != 4) return false;
    return (ip[0] | ip[1] | ip[2] | ip[3]) != 0;
}

bool getMacAddr(uint8_t mac[6]) {
    if (!init()) return false;
    const uint8_t dummy = DUMMY_DATA;
    TxParam tx = { &dummy, 1 };
    uint8_t raw[6] = {0};
    RxParam rx = { raw, 6, 0 };
    if (!transact(CMD_GET_MACADDR, &tx, 1, &rx, 1) || rx.got != 6) return false;
    // nina-fw returns the 6 MAC bytes in reverse order (WiFiNINA / adafruit_esp32spi).
    for (int i = 0; i < 6; i++) mac[i] = raw[5 - i];
    return true;
}

bool getCurrentRssi(int32_t& rssi) {
    if (!s_ready) return false;
    const uint8_t dummy = DUMMY_DATA;
    TxParam tx = { &dummy, 1 };
    uint8_t b[4] = {0};
    RxParam rx = { b, 4, 0 };
    if (!transact(CMD_GET_CURR_RSSI, &tx, 1, &rx, 1) || rx.got < 4) return false;
    rssi = (int32_t)((uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24));
    return true;
}

bool resolveHost(const char* host, uint8_t ip[4]) {
    if (!host || !host[0]) return false;
    if (parseIpv4(host, ip)) return true;
    if (!s_ready) return false;

    const size_t hlen = strlen(host);
    if (hlen > 255) return false;
    TxParam tx = { (const uint8_t*)host, (uint16_t)hlen };
    uint8_t ok = 0;
    RxParam rx1 = { &ok, 1, 0 };
    if (!transact(CMD_REQ_HOST_BY_NAME, &tx, 1, &rx1, 1, nullptr, false, false, 10000)
        || rx1.got != 1 || ok != 1) {
        return false;
    }

    RxParam rx2 = { ip, 4, 0 };
    if (!transact(CMD_GET_HOST_BY_NAME, nullptr, 0, &rx2, 1, nullptr, false, false, 5000)
        || rx2.got != 4) {
        return false;
    }
    return (ip[0] | ip[1] | ip[2] | ip[3]) != 0;
}

bool resolveHostBegin(const char* host) {
    if (!s_ready || !host || !host[0]) return false;
    const size_t hlen = strlen(host);
    if (hlen > 255) return false;
    TxParam tx = { (const uint8_t*)host, (uint16_t)hlen };
    return pendBegin(CMD_REQ_HOST_BY_NAME, &tx, 1, 10000);
}

int resolveHostPoll(uint8_t ip[4]) {
    uint8_t ok = 0;
    const int r = pendPoll(CMD_REQ_HOST_BY_NAME, &ok);
    if (r <= 0) return r;
    if (ok != 1) return -1;
    RxParam rx = { ip, 4, 0 };
    if (!transact(CMD_GET_HOST_BY_NAME, nullptr, 0, &rx, 1, nullptr, false, false, 5000)
        || rx.got != 4) {
        return -1;
    }
    return (ip[0] | ip[1] | ip[2] | ip[3]) != 0 ? 1 : -1;
}

bool startClientTcpBegin(const uint8_t ip[4], uint16_t port, uint8_t sock) {
    if (!s_ready || sock == NO_SOCKET) return false;
    const uint8_t port_be[2] = { (uint8_t)(port >> 8), (uint8_t)(port & 0xFF) };
    const uint8_t mode = TCP_MODE;
    TxParam tx[4] = {
        { ip,      4 },
        { port_be, 2 },
        { &sock,   1 },
        { &mode,   1 },
    };
    return pendBegin(CMD_START_CLIENT_TCP, tx, 4, 15000);
}

int startClientTcpPoll() {
    uint8_t ok = 0;
    const int r = pendPoll(CMD_START_CLIENT_TCP, &ok);
    if (r <= 0) return r;
    return ok == 1 ? 1 : -1;
}

bool parseIp(const char* s, uint8_t ip[4]) { return parseIpv4(s, ip); }
// Past its deadline the command no longer holds anyone back: a link closed in
// the middle of a lookup never polls it again, and the next transaction's
// pendFinish() clears it (100 ms at most).
bool pending() { return s_pend.active && !time_reached(s_pend.dl); }

bool getTime(uint32_t& unix_secs) {
    if (!s_ready) return false;
    // nina-fw 1.x/2.x returns 4-byte little-endian uint32_t; nina-fw 3.3.0 (ESP-IDF 5 / C6)
    // returns 8-byte little-endian time_t. Accept both cleanly.
    uint8_t b[8] = {0};
    RxParam rx = { b, sizeof(b), 0 };
    if (!transact(CMD_GET_TIME, nullptr, 0, &rx, 1, nullptr, false, false, 3000)) return false;
    if (rx.got != 4 && rx.got != 8) return false;
    const uint32_t lo = (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
                        ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
    if (lo == 0) return false;
    unix_secs = lo;
    return true;
}

uint8_t getSocket() {
    if (!s_ready) return NO_SOCKET;
    uint8_t sock = NO_SOCKET;
    RxParam rx = { &sock, 1, 0 };
    if (!transact(CMD_GET_SOCKET, nullptr, 0, &rx, 1) || rx.got != 1) return NO_SOCKET;
    return sock;
}

bool startClientTcp(const uint8_t ip[4], uint16_t port, uint8_t sock) {
    if (!s_ready || sock == NO_SOCKET) return false;
    const uint8_t port_be[2] = { (uint8_t)(port >> 8), (uint8_t)(port & 0xFF) };
    const uint8_t mode = TCP_MODE;
    TxParam tx[4] = {
        { ip,      4 },
        { port_be, 2 },
        { &sock,   1 },
        { &mode,   1 },
    };
    uint8_t ok = 0;
    RxParam rx = { &ok, 1, 0 };
    return transact(CMD_START_CLIENT_TCP, tx, 4, &rx, 1, nullptr, false, false, 15000)
           && rx.got == 1 && ok == 1;
}

uint8_t getClientState(uint8_t sock) {
    if (!s_ready || sock == NO_SOCKET) return SOCK_CLOSED;
    TxParam tx = { &sock, 1 };
    uint8_t st = SOCK_CLOSED;
    RxParam rx = { &st, 1, 0 };
    if (!transact(CMD_GET_CLIENT_STATE_TCP, &tx, 1, &rx, 1, nullptr, false, false, 2000) || rx.got != 1)
        return SOCK_CLOSED;
    return st;
}

bool stopClientTcp(uint8_t sock) {
    if (!s_ready || sock == NO_SOCKET) return false;
    TxParam tx = { &sock, 1 };
    uint8_t ok = 0;
    RxParam rx = { &ok, 1, 0 };
    return transact(CMD_STOP_CLIENT_TCP, &tx, 1, &rx, 1, nullptr, false, false, 3000) && rx.got == 1;
}

uint16_t availDataTcp(uint8_t sock) {
    if (!s_ready || sock == NO_SOCKET) return 0;
    TxParam tx = { &sock, 1 };
    uint8_t b[2] = {0};
    RxParam rx = { b, 2, 0 };
    if (!transact(CMD_AVAIL_DATA_TCP, &tx, 1, &rx, 1, nullptr, false, false, 2000) || rx.got < 2)
        return 0;
    return (uint16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8));
}

uint16_t sendDataTcp(uint8_t sock, const uint8_t* data, uint16_t len) {
    if (!s_ready || sock == NO_SOCKET || !data || len == 0) return 0;
    if (len > MAX_TCP_CHUNK) len = MAX_TCP_CHUNK;
    TxParam tx[2] = {
        { &sock, 1 },
        { data,  len },
    };
    uint8_t b[2] = {0};
    RxParam rx = { b, 2, 0 };
    // SEND_DATA_TCP uses 16-bit big-endian param lengths on request, 8-bit on response.
    if (!transact(CMD_SEND_DATA_TCP, tx, 2, &rx, 1, nullptr, true, false, 10000) || rx.got < 2)
        return 0;
    return (uint16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8));
}

uint16_t getDataBufTcp(uint8_t sock, uint8_t* out, uint16_t maxLen) {
    if (!s_ready || sock == NO_SOCKET || !out || maxLen == 0) return 0;
    if (maxLen > MAX_TCP_CHUNK) maxLen = MAX_TCP_CHUNK;
    const uint8_t len_le[2] = { (uint8_t)(maxLen & 0xFF), (uint8_t)(maxLen >> 8) };
    TxParam tx[2] = {
        { &sock,  1 },
        { len_le, 2 },
    };
    RxParam rx = { out, maxLen, 0 };
    // GET_DATABUF_TCP (0x45 = DATA_FLAG | 0x05) uses 16-bit big-endian param lengths
    // on BOTH request (WiFiNINA sendBuffer) and response.
    if (!transact(CMD_GET_DATABUF_TCP, tx, 2, &rx, 1, nullptr, true, true, 5000)) {
        Debug::log("AirLift: getDataBufTcp(%u, %u) failed", (unsigned)sock, (unsigned)maxLen);
        return 0;
    }
    return rx.got;
}

bool startServerTcp(uint16_t port, uint8_t sock) {
    if (!s_ready || sock == NO_SOCKET) return false;
    const uint8_t port_be[2] = { (uint8_t)(port >> 8), (uint8_t)(port & 0xFF) };
    const uint8_t mode = TCP_MODE;
    TxParam tx[3] = {
        { port_be, 2 },
        { &sock,   1 },
        { &mode,   1 },
    };
    uint8_t ok = 0;
    RxParam rx = { &ok, 1, 0 };
    return transact(CMD_START_SERVER_TCP, tx, 3, &rx, 1, nullptr, false, false, 5000)
           && rx.got == 1 && ok == 1;
}

uint8_t availServerTcp(uint8_t server_sock) {
    if (!s_ready || server_sock == NO_SOCKET) return NO_SOCKET;
    // nina-fw >= 1.6.0 (PR #79) accepts a 2nd param (accept=1) on AVAIL_DATA_TCP
    // so servers like FTP (where the server speaks 220 first) accept immediately
    // without waiting for client bytes. Fall back to 1-param if rejected.
    static bool s_tryAcceptParam = true;
    uint8_t b[2] = { NO_SOCKET, 0 };
    RxParam rx = { b, 2, 0 };
    bool ok = false;
    if (s_tryAcceptParam) {
        const uint8_t accept = 1;
        TxParam tx2[2] = {
            { &server_sock, 1 },
            { &accept,      1 },
        };
        ok = transact(CMD_AVAIL_DATA_TCP, tx2, 2, &rx, 1, nullptr, false, false, 2000);
        if (!ok) {
            s_tryAcceptParam = false;
            Debug::log("AirLift: availServerTcp 2-param unsupported, falling back to 1-param");
        }
    }
    if (!ok) {
        TxParam tx1 = { &server_sock, 1 };
        ok = transact(CMD_AVAIL_DATA_TCP, &tx1, 1, &rx, 1, nullptr, false, false, 2000);
    }
    if (!ok || rx.got == 0) return NO_SOCKET;
    return b[0];
}

}  // namespace AirliftSpi

#endif  // PICOSPECCY_AIRLIFT
