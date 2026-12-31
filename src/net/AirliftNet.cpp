#include "AirliftNet.h"

#if PICOSPECCY_AIRLIFT

#include "AirliftSpi.h"
#include "NetCancel.h"
#include "app/Config.h"
#include "app/Debug.h"
#include "app/TryAlloc.h"
#include "drivers/board/BoardDesc.h"
#include "speccy/devices/storage/RTC.h"

#include <pico/time.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>

namespace {

AirliftNet::LogCb s_log = nullptr;
char     s_ssid[33] = {0};
uint8_t  s_ip[4]    = {0};
bool     s_conn     = false;
uint32_t s_nextLinkCheck = 0;   // nowMs() of the next background link check

void wlog(const char* fmt, ...) {
    char b[128];
    va_list a; va_start(a, fmt);
    vsnprintf(b, sizeof(b), fmt, a);
    va_end(a);
    Debug::log("%s", b);
    if (s_log) s_log(b);
}

inline uint32_t nowMs() { return to_ms_since_boot(get_absolute_time()); }

// Howard Hinnant's civil-from-days (same as WifiNet.cpp; avoids newlib localtime/tzset).
void civilFrom(uint32_t secs, int tz_h, int& Y, int& M, int& D, int& h, int& m, int& sec) {
    int64_t t = (int64_t)secs + (int64_t)tz_h * 3600;
    int64_t days = t / 86400; int64_t rem = t % 86400;
    if (rem < 0) { rem += 86400; days--; }
    h = (int)(rem / 3600); m = (int)((rem % 3600) / 60); sec = (int)(rem % 60);
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t  y   = (int64_t)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp  = (5 * doy + 2) / 153;
    unsigned d   = doy - (153 * mp + 2) / 5 + 1;
    unsigned mo  = mp < 10 ? mp + 3 : mp - 9;
    Y = (int)(y + (mo <= 2)); M = (int)mo; D = (int)d;
}

bool applyEpoch(uint32_t epoch, int tz, std::string* out_str) {
    int Y, M, D, h, m, sec;
    civilFrom(epoch, tz, Y, M, D, h, m, sec);
    if (Y < 2020) return false;
    RTC::setDateTime(Y, M, D, h, m, sec);
    char buf[32];
    snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d", Y, M, D, h, m, sec);
    wlog("SNTP: time set %s (UTC%+d)", buf, tz);
    if (out_str) *out_str = buf;
    return true;
}

bool refreshLink() {
    if (!AirliftSpi::ready()) { s_conn = false; return false; }
    if (AirliftSpi::getConnStatus() == AirliftSpi::WL_CONNECTED && AirliftSpi::getIpAddr(s_ip)) {
        s_conn = true;
        return true;
    }
    s_conn = false;
    memset(s_ip, 0, sizeof(s_ip));
    return false;
}

// ── Background boot auto-join + SNTP FSM (non-blocking, polled periodically) ──
enum AutoState { A_IDLE, A_JOIN, A_SNTP, A_DONE, A_FAIL };
AutoState a_state    = A_IDLE;
uint32_t  a_deadline = 0;
uint32_t  a_nextPoll = 0;
int       a_tz       = 0;
int       a_tries    = 0;
bool      a_sntp     = true;
char      a_pass[65] = {0};

void autoCancel() { a_state = A_IDLE; }

void autoStartJoin() {
    a_tries++;
    const bool ok = a_pass[0] ? AirliftSpi::setPassphrase(s_ssid, a_pass)
                              : AirliftSpi::setNet(s_ssid);
    wlog("WiFi(bg): join \"%s\" try %d %s", s_ssid, a_tries, ok ? "sent" : "err");
    a_state    = A_JOIN;
    a_deadline = nowMs() + 20000;
    a_nextPoll = nowMs() + 300;
}

}  // namespace

namespace AirliftNet {

bool selected() {
    return BOARD_IS(FRUIT_JAM) && Config::zifi_transport == 2;
}

bool init() {
    if (!BOARD_IS(FRUIT_JAM)) return false;
    return AirliftSpi::init();
}

bool ready()     { return AirliftSpi::ready(); }
bool radioDead() { return AirliftSpi::dead(); }
void setLog(LogCb cb) { s_log = cb; }
const char* ssid() { return s_ssid; }

bool isConnected() {
    return s_conn && AirliftSpi::ready();
}

bool ipString(char* out, size_t cap, bool refresh) {
    if (refresh) {
        if (!refreshLink()) return false;
    } else {
        if (!s_conn || !AirliftSpi::ready()) return false;
    }
    snprintf(out, cap, "%u.%u.%u.%u",
             (unsigned)s_ip[0], (unsigned)s_ip[1], (unsigned)s_ip[2], (unsigned)s_ip[3]);
    return true;
}

int connect(const char* ssid_, const char* pass, uint32_t timeout_ms) {
    if (!AirliftSpi::init()) {
        wlog("WiFi: ESP32-C6 not responding on SPI1");
        return -1;
    }
    autoCancel();
    snprintf(s_ssid, sizeof(s_ssid), "%s", ssid_ ? ssid_ : "");
    wlog("WiFi: joining \"%s\" (nina-fw %s) ...", s_ssid, AirliftSpi::fwVersion());

    const bool has_pass = (pass && pass[0] != '\0');
    const bool sent = has_pass ? AirliftSpi::setPassphrase(s_ssid, pass)
                               : AirliftSpi::setNet(s_ssid);
    if (!sent) {
        wlog("WiFi: join command failed");
        s_conn = false;
        return -1;
    }

    absolute_time_t dl = make_timeout_time_ms(timeout_ms);
    uint8_t last_st = AirliftSpi::WL_IDLE_STATUS;
    while (!time_reached(dl)) {
        NetCancel::poll();
        if (NetCancel::abortIo()) { s_conn = false; return -1; }

        const uint8_t st = AirliftSpi::getConnStatus();
        last_st = st;
        if (st == AirliftSpi::WL_CONNECTED) {
            if (AirliftSpi::getIpAddr(s_ip)) {
                s_conn = true;
                int32_t rssi = 0;
                AirliftSpi::getCurrentRssi(rssi);
                wlog("WiFi: connected, IP %u.%u.%u.%u, RSSI %d dBm",
                     (unsigned)s_ip[0], (unsigned)s_ip[1], (unsigned)s_ip[2], (unsigned)s_ip[3],
                     (int)rssi);
                return 0;
            }
        } else if (st == AirliftSpi::WL_CONNECT_FAILED) {
            wlog("WiFi: join failed (bad password / auth)");
            s_conn = false;
            return -1;
        } else if (st == AirliftSpi::WL_NO_SSID_AVAIL) {
            wlog("WiFi: network \"%s\" not found", s_ssid);
            s_conn = false;
            return -1;
        }
        sleep_ms(150);
    }

    wlog("WiFi: join timeout (status=%u)", (unsigned)last_st);
    s_conn = false;
    return PICO_ERROR_TIMEOUT;
}

void disconnect() {
    if (!AirliftSpi::ready()) return;
    autoCancel();
    AirliftSpi::disconnect();
    s_conn = false;
    memset(s_ip, 0, sizeof(s_ip));
    wlog("WiFi: disconnected");
}

int scan(std::string* out, int maxn, uint32_t timeout_ms) {
    (void)timeout_ms;
    if (!AirliftSpi::init()) {
        wlog("WiFi: ESP32-C6 not responding on SPI1");
        return 0;
    }
    autoCancel();
    wlog("WiFi: scanning (ESP32-C6) ...");
    if (!AirliftSpi::startScan()) {
        wlog("WiFi: scan start failed");
        return 0;
    }

    // Wait briefly for the ESP32-C6 to finish scanning before fetching the table.
    // GET_SCAN_NETWORKS also waits on BUSY until results are ready.
    // 24 x 33 bytes: on the heap, this runs under the menu on core0's 8 KB stack.
    constexpr int MAX_RAW = 24;
    char (*raw)[33] = (char (*)[33])tryMalloc(MAX_RAW * 33);
    if (!raw) {
        wlog("WiFi: no memory for the scan list");
        return 0;
    }
    const int nraw = AirliftSpi::getScanSsids(raw, MAX_RAW);

    int count = 0;
    for (int i = 0; i < nraw; i++) {
        if (!raw[i][0]) continue;
        std::string name(raw[i]);
        bool dup = false;
        for (int j = 0; j < count; j++) {
            if (out[j] == name) { dup = true; break; }
        }
        if (dup) continue;

        int32_t rssi = 0;
        uint8_t enc  = 0;
        AirliftSpi::getIdxRssi((uint8_t)i, rssi);
        AirliftSpi::getIdxEnc((uint8_t)i, enc);
        wlog("  %-32s %4d dBm %s", name.c_str(), (int)rssi, (enc == 7) ? "(open)" : "");
        if (count < maxn) out[count++] = name;
    }
    free(raw);
    wlog("WiFi: %d network(s)", count);
    return count;
}

bool sntpSync(int tz, std::string& out_str) {
    if (!refreshLink()) {
        wlog("SNTP: not connected");
        return false;
    }
    wlog("SNTP: waiting for ESP32-C6 NTP ...");
    // nina-fw syncs NTP automatically after association; GET_TIME returns 0 until synced.
    absolute_time_t dl = make_timeout_time_ms(12000);
    while (!time_reached(dl)) {
        NetCancel::poll();
        if (NetCancel::abortIo()) return false;
        uint32_t epoch = 0;
        if (AirliftSpi::getTime(epoch) && applyEpoch(epoch, tz, &out_str)) {
            return true;
        }
        sleep_ms(500);
    }
    wlog("SNTP: timeout");
    return false;
}

void autoBegin(const char* ssid_, const char* pass, int tz, bool sntp) {
    if (!AirliftSpi::init()) { a_state = A_FAIL; return; }
    snprintf(s_ssid, sizeof(s_ssid), "%s", ssid_ ? ssid_ : "");
    snprintf(a_pass, sizeof(a_pass), "%s", pass ? pass : "");
    a_tz = tz; a_sntp = sntp; a_tries = 0;

    if (refreshLink()) {
        if (!a_sntp) { a_state = A_DONE; return; }
        a_state    = A_SNTP;
        a_deadline = nowMs() + 15000;
        a_nextPoll = nowMs();
        return;
    }
    autoStartJoin();
}

bool autoBusy() { return a_state == A_JOIN || a_state == A_SNTP; }

void autoPoll() {
    if (AirliftSpi::pending()) return;   // don't force pendFinish() while AtEmu connect is in flight
    const uint32_t now = nowMs();
    if (!autoBusy()) {
        // ipString() / isConnected() are RAM reads, so a lost AP would go unseen:
        // ask the ESP every few seconds while the link is believed up. A failed
        // answer drops s_conn, which also stops these checks (a hung ESP costs one
        // timeout, not one per period); the open paths re-check live on demand.
        if (s_conn && (int32_t)(now - s_nextLinkCheck) >= 0) {
            s_nextLinkCheck = now + 3000;
            if (!refreshLink()) wlog("WiFi: link lost");
        }
        return;
    }
    if ((int32_t)(now - a_nextPoll) < 0) return;

    if (a_state == A_JOIN) {
        const uint8_t st = AirliftSpi::getConnStatus();
        if (st == AirliftSpi::WL_CONNECTED && AirliftSpi::getIpAddr(s_ip)) {
            s_conn = true;
            wlog("WiFi(bg): up, IP %u.%u.%u.%u",
                 (unsigned)s_ip[0], (unsigned)s_ip[1], (unsigned)s_ip[2], (unsigned)s_ip[3]);
            if (!a_sntp) { a_state = A_DONE; return; }
            a_state    = A_SNTP;
            a_deadline = now + 15000;
            a_nextPoll = now + 500;
            return;
        }
        if (st == AirliftSpi::WL_CONNECT_FAILED || st == AirliftSpi::WL_NO_SSID_AVAIL ||
            (int32_t)(now - a_deadline) >= 0) {
            wlog("WiFi(bg): join try %d ended status=%u", a_tries, (unsigned)st);
            if (a_tries < 3) autoStartJoin();
            else a_state = A_FAIL;
            return;
        }
        a_nextPoll = now + 300;
        return;
    }

    // A_SNTP
    uint32_t epoch = 0;
    if (AirliftSpi::getTime(epoch) && applyEpoch(epoch, a_tz, nullptr)) {
        a_state = A_DONE;
        return;
    }
    if ((int32_t)(now - a_deadline) >= 0) {
        wlog("SNTP(bg): gave up");
        a_state = A_FAIL;
        return;
    }
    a_nextPoll = now + 1000;
}

}  // namespace AirliftNet

#endif  // PICOSPECCY_AIRLIFT
