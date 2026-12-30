#include "ZiFiSock.h"

#if ZIFI_NET_CLIENT

#include "speccy/devices/zifi/ZiFi.h"
#include "WifiNet.h"
#include "WifiSock.h"
#include "AirliftNet.h"
#include "AirliftSock.h"
#include "NetCancel.h"
#include "app/Debug.h"
#include "app/Buffer.h"
#include <pico/time.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

// ── Static storage ───────────────────────────────────────────────────────────
// The 4 KB demux ring is tiered (heap when free, else butter PSRAM under pressure)
// and freed on session end. rx_buf caches the Buffer's addressable base.
static Buffer s_rxbuf;
uint8_t (*ZiFiSock::rx_buf)[ZiFiSock::RX_SZ] = nullptr;  // backed by s_rxbuf
int     ZiFiSock::rx_head[ZiFiSock::N_LINKS] = {0};
int     ZiFiSock::rx_tail[ZiFiSock::N_LINKS] = {0};
bool    ZiFiSock::closed[ZiFiSock::N_LINKS]  = {false};
bool    ZiFiSock::opened[ZiFiSock::N_LINKS]  = {false};
static uint32_t g_rx_buf_drops = 0;   // per-link ring overflow bytes lost (diagnostic)
uint32_t ZiFiSock::rxBufDropped() { return g_rx_buf_drops; }

// Demux accounting (see ZiFiSock.h). Bytes are counted at header-parse time —
// i.e. what the ESP delivered INTO the parser for that link — so a transfer's
// delta pinpoints the losing layer: ipdBytes short of the wire total = loss
// upstream (ESP/UART/CDC or a malformed header), ipdBytes complete but the
// consumer short = loss downstream (ring overflow, sock_recv logic).
static uint32_t g_ipd_bytes[ZiFiSock::N_LINKS]  = {0};
static uint32_t g_ipd_frames[ZiFiSock::N_LINKS] = {0};
static uint32_t g_ipd_malformed = 0;
uint32_t ZiFiSock::ipdBytes(int id)  { return (id >= 0 && id < N_LINKS) ? g_ipd_bytes[id]  : 0; }
uint32_t ZiFiSock::ipdFrames(int id) { return (id >= 0 && id < N_LINKS) ? g_ipd_frames[id] : 0; }
uint32_t ZiFiSock::ipdMalformed()    { return g_ipd_malformed; }
bool    ZiFiSock::mux_mode = false;
bool    ZiFiSock::is_ready = false;
int     ZiFiSock::accepted_link = -1;

// Lazy-alloc / free the demux ring through the tiered allocator. Idempotent.
bool ZiFiSock::ensureRxBuf() {
    if (rx_buf) return true;
    // Session-scoped (freed in end()/server_stop()) → may use the lent prevFB arena.
    if (!s_rxbuf.alloc((size_t)N_LINKS * RX_SZ, Buffer::NEED_POINTER | Buffer::USE_NET_ARENA)) return false;
    rx_buf = (uint8_t(*)[RX_SZ])s_rxbuf.data();
    Debug::log("ZiFiSock: rx_buf %uB tier=%s", (unsigned)s_rxbuf.size(), s_rxbuf.tierName());
    ZiFi::rxSession(true);    // the UART ring takes its 8 KB session depth
    return rx_buf != nullptr;
}
void ZiFiSock::freeRxBuf() {
    if (rx_buf) ZiFi::rxSession(false);   // ...and hands it back once it is quiet
    s_rxbuf.free();
    rx_buf = nullptr;
}

// ── +IPD demux state machine (file-scope) ───────────────────────────────────
// The ESP delivers inbound TCP as "\r\n+IPD,<len>:<bytes>" (single mode) or
// "\r\n+IPD,<id>,<len>:<bytes>" (mux). Payloads are binary (may contain CRLF or
// NUL), so they MUST be copied verbatim by length — never split on newlines.
// Status tokens (OK / SEND OK / CLOSED / ERROR / '>') are interleaved; we sniff
// them in SCAN state and expose them via the flags below for atCmd/sock_send.
namespace {
enum PState { ST_SCAN, ST_IPD_HDR, ST_IPD_PAYLOAD };
PState   st       = ST_SCAN;
char     linebuf[96];     // SCAN: accumulates a status line / "+IPD," prefix match
int      linelen  = 0;
int      ipd_len  = 0;     // payload bytes still to copy
int      ipd_link = 0;     // link id this payload belongs to
int      ipd_field= 0;     // header field accumulator (number being parsed)
int      ipd_nfld = 0;     // count of comma-separated fields parsed so far
int      ipd_tmp_id = 0;   // first field when two are present (mux: id)

// Status flags consumed by atCmd / sock_send (reset before each command).
char     last_line[96];    // last completed status line
bool     flag_prompt = false; // saw the CIPSEND '>' prompt
bool     flag_send_ok= false;
bool     flag_error  = false;
bool     flag_send_fail = false; // saw "SEND FAIL" — TCP buffer full, bytes NOT queued (retry-safe)
int      pending_close = -1;  // link id seen as CLOSED on the last status line, else -1
int      pending_connect = -1; // link id seen as "<id>,CONNECT" (server accept), else -1

// ── Passive receive (AT+CIPRECVMODE=1) ──────────────────────────────────────
// In passive mode the ESP buffers inbound TCP internally (TCP window closes when
// full → end-to-end backpressure to the server) and we PULL with AT+CIPRECVDATA
// when ready. This removes the active-mode +IPD firehose entirely: no bytes can
// be lost during SD writes / TLS work / OSD redraws (the USB-CDC transport has no
// IRQ drain — see ZiFi.cpp), and — the tail-loss killer — data still buffered at
// peer-close time REMAINS readable, where active mode discards it and prints
// CLOSED (hw-observed: last ~3-8 frames + the FTP "226" vanished every transfer).
bool     g_passive = false;        // CIPRECVMODE=1 acked (old AT firmware → false)
int      g_recvdata_link = 0;      // link a pending AT+CIPRECVDATA was issued for
bool     g_hdr_recvdata = false;   // parsing a +CIPRECVDATA header (either dialect)
// The two AT firmware families disagree on the +CIPRECVDATA header punctuation:
//   ESP8266 NONOS AT 1.7:  +CIPRECVDATA,<len>:<data>
//   ESP-AT 2.x / 4.x:      +CIPRECVDATA:<len>,<data>
// Both are accepted; this flag remembers which one the current header is, so the
// state machine knows whether ':' or ',' ends the length field. Assumes
// AT+CIPDINFO=0 (the default, never changed here) — with CIPDINFO=1 ESP-AT inserts
// "<ip>",<port>, before the data and the ESP-AT 2.x/4.x form would need more fields.
bool     g_hdr_recvdata_v4 = false;
bool     g_drained[ZiFiSock::N_LINKS] = {false, false}; // post-CLOSED pull came back empty
bool     g_trace_quiet = false;    // suppress ZIFI_TRACE for high-rate pull chatter

void reset_parser() {
    st = ST_SCAN; linelen = 0; ipd_len = 0; ipd_link = 0;
    ipd_field = 0; ipd_nfld = 0; ipd_tmp_id = 0;
    g_hdr_recvdata = false;
    g_hdr_recvdata_v4 = false;
    last_line[0] = '\0';
    flag_prompt = flag_send_ok = flag_error = false;
    flag_send_fail = false;
    pending_close = -1;
    pending_connect = -1;
}
} // namespace

// ── ring helpers ─────────────────────────────────────────────────────────────
int ZiFiSock::ringFill(int id) {
    int n = rx_tail[id] - rx_head[id];
    return n < 0 ? n + RX_SZ : n;
}
int ZiFiSock::ringPop(int id, uint8_t* buf, size_t maxlen) {
    int n = 0;
    while ((size_t)n < maxlen && rx_head[id] != rx_tail[id]) {
        buf[n++] = rx_buf[id][rx_head[id]];
        rx_head[id] = (rx_head[id] + 1) % RX_SZ;
    }
    return n;
}

// Process a completed SCAN-state status line.
static void process_status_line(const char* L) {
    if (!L[0]) return;
    strncpy(last_line, L, sizeof(last_line) - 1);
    last_line[sizeof(last_line) - 1] = '\0';
    if (strstr(L, "SEND OK"))      flag_send_ok = true;
    if (strstr(L, "ERROR"))        flag_error   = true;
    // "SEND FAIL" = the ESP's TCP send buffer was full and it dropped this CIPSEND
    // payload (it was NOT queued). Kept distinct from flag_error so sock_send can
    // safely retry the same chunk under backpressure instead of aborting the whole
    // upload — large STOR/put transfers over the slow ESP link hit this routinely.
    if (strstr(L, "SEND FAIL"))    flag_send_fail = true;
    // "<id>,CLOSED" (mux) or "CLOSED" (single). pump() applies it to closed[].
    if (strstr(L, "CLOSED")) {
        int id = 0;
        if (L[0] >= '0' && L[0] <= '9' && L[1] == ',') id = L[0] - '0';
        if (id >= 0 && id < ZiFiSock::N_LINKS) pending_close = id;
    }
    // "<id>,CONNECT" — a client linked to our AT+CIPSERVER. Exclude "WIFI
    // CONNECTED" (no "<digit>," prefix), "CONNECT FAIL" and "ALREADY CONNECTED".
    if (L[0] >= '0' && L[0] <= '9' && L[1] == ',' && strstr(L, "CONNECT") &&
        !strstr(L, "FAIL") && !strstr(L, "ALREADY")) {
        int id = L[0] - '0';
        if (id >= 0 && id < ZiFiSock::N_LINKS) pending_connect = id;
    }
}

void ZiFiSock::pump(uint32_t budget_ms) {
    if (!rx_buf) return;   // not begun (or buffers freed) — nothing to demux into
    NetCancel::poll();     // every blocking wait passes here: Esc + confirm (no-op unarmed)
    absolute_time_t deadline = make_timeout_time_ms(budget_ms);
    do {
        uint8_t b;
        bool got = false;
        // Drain whatever the ZiFi RX pipe has buffered, one byte at a time.
        for (;;) {
            // Backpressure: if we're mid-payload and this link's ring is full, stop
            // pulling from the ZiFi RX ring — leave the bytes there (it's larger and
            // SD-spillable) instead of dropping them. recvRaw is destructive, so we
            // must check BEFORE reading. The consumer drains rx_buf via sock_recv,
            // then the next pump resumes this payload. Without this, a burst bigger
            // than RX_SZ corrupts the TLS stream (MAC failure) on large transfers.
            if (st == ST_IPD_PAYLOAD) {
                int nt = (rx_tail[ipd_link] + 1) % RX_SZ;
                if (nt == rx_head[ipd_link]) return; // ring full → let the consumer drain
            }
            if (ZiFi::recvRaw(&b, 1) != 1) break;
            got = true;
            switch (st) {
            case ST_SCAN:
                if (b == '>') { flag_prompt = true; break; }
                if (b == '\n') {
                    if (linelen && linebuf[linelen - 1] == '\r') linelen--;
                    linebuf[linelen] = '\0';
                    process_status_line(linebuf);
                    if (pending_close >= 0) { closed[pending_close] = true; pending_close = -1; }
                    // Hand a fresh inbound link to server_accept(); don't touch the
                    // ring here so any command bytes trailing CONNECT survive.
                    if (pending_connect >= 0) { accepted_link = pending_connect; pending_connect = -1; }
                    linelen = 0;
                    break;
                }
                if (linelen < (int)sizeof(linebuf) - 1) linebuf[linelen++] = (char)b;
                else { memmove(linebuf, linebuf + 1, sizeof(linebuf) - 2); linebuf[sizeof(linebuf)-2] = (char)b; }
                linebuf[linelen] = '\0';
                // Detect the "+IPD," prefix anywhere it appears.
                if (linelen >= 5 && memcmp(linebuf + linelen - 5, "+IPD,", 5) == 0) {
                    st = ST_IPD_HDR; ipd_field = 0; ipd_nfld = 0; ipd_link = 0; ipd_tmp_id = 0;
                    g_hdr_recvdata = false;
                    linelen = 0; linebuf[0] = '\0';
                }
                // Passive-mode pull response: "+CIPRECVDATA,<actual_len>:<data>"
                // (NONOS AT 1.7) or "+CIPRECVDATA:<actual_len>,<data>" (ESP-AT 2.x/4.x).
                // No link id in the response — it belongs to whichever link the
                // AT+CIPRECVDATA we just issued named (g_recvdata_link).
                else if (linelen >= 13 && memcmp(linebuf + linelen - 13, "+CIPRECVDATA", 12) == 0
                         && (linebuf[linelen - 1] == ',' || linebuf[linelen - 1] == ':')) {
                    st = ST_IPD_HDR; ipd_field = 0; ipd_nfld = 0; ipd_tmp_id = 0;
                    g_hdr_recvdata = true;
                    g_hdr_recvdata_v4 = (linebuf[linelen - 1] == ':');
                    ipd_link = g_recvdata_link;
                    linelen = 0; linebuf[0] = '\0';
                }
                break;

            case ST_IPD_HDR:
                if (b >= '0' && b <= '9') {
                    ipd_field = ipd_field * 10 + (b - '0');
                } else if (b == ',' && !(g_hdr_recvdata && g_hdr_recvdata_v4)) {
                    ipd_tmp_id = ipd_field; ipd_field = 0; ipd_nfld++;
                } else if (b == ':' || b == ',') {
                    // ':' ends the length in +IPD and the NONOS +CIPRECVDATA form;
                    // ',' ends it in the ESP-AT 2.x/4.x +CIPRECVDATA form (the only
                    // way a ',' reaches this branch, see the test above).
                    // Last field is length; if a comma preceded it, ipd_tmp_id is the link.
                    ipd_len  = ipd_field;
                    if (!g_hdr_recvdata) {
                        ipd_link = (ipd_nfld >= 1) ? ipd_tmp_id : 0;
                        if (ipd_link < 0 || ipd_link >= N_LINKS) ipd_link = 0;
                    } // else: +CIPRECVDATA response — ipd_link already = g_recvdata_link
                    g_ipd_frames[ipd_link]++;
                    g_ipd_bytes[ipd_link] += (uint32_t)ipd_len;
#if ZIFI_NET_VERBOSE
                    Debug::log("ZiFiSock +IPD link=%d len=%d", ipd_link, ipd_len);
#endif
                    st = (ipd_len > 0) ? ST_IPD_PAYLOAD : ST_SCAN;
                } else if (b == '\r' || b == '\n') {
                    // Passive mode: "+IPD,<id>,<len>" is a bare data-arrived
                    // notification (no ':payload' follows). Nothing to consume —
                    // the data is pulled via AT+CIPRECVDATA. Not a malformed header.
                    st = ST_SCAN; linelen = 0;
                } else {
                    // Malformed header — bail back to SCAN. The frame's payload will
                    // stream through SCAN as garbage "lines" and is effectively lost;
                    // count it so transfer post-mortems can see the desync.
                    g_ipd_malformed++;
                    st = ST_SCAN; linelen = 0;
                }
                break;

            case ST_IPD_PAYLOAD: {
                // Push the payload byte into this link's ring (drop if full — the
                // OSD-side consumer must drain via sock_recv faster than the wire).
                int nt = (rx_tail[ipd_link] + 1) % RX_SZ;
                if (nt != rx_head[ipd_link]) { rx_buf[ipd_link][rx_tail[ipd_link]] = b; rx_tail[ipd_link] = nt; }
                else g_rx_buf_drops++;   // ring full → byte lost (consumer too slow / SD stall)
                if (--ipd_len <= 0) st = ST_SCAN;
                break;
            }
            }
        }
        // budget 0 = single drain pass; otherwise return as soon as we processed a
        // batch so the caller can re-check flags, else wait out the budget.
        if (budget_ms == 0 || got) return;
    } while (!time_reached(deadline));
}

// ── AT command helper ────────────────────────────────────────────────────────
bool ZiFiSock::atCmd(const char* cmd, const char* expect, uint32_t timeout_ms) {
    // Flush stale status (but keep any buffered payload — it belongs to a socket).
    last_line[0] = '\0'; flag_send_ok = flag_error = flag_prompt = false;

    ZiFi::sendRaw((const uint8_t*)cmd, strlen(cmd));
    const uint8_t crlf[2] = {'\r', '\n'};
    ZiFi::sendRaw(crlf, 2);
#if ZIFI_TRACE
    // Pull-mode CIPRECVDATA fires ~once per 2 KB of payload — tracing it floods
    // the console and stalls the main loop (see the ZIFI_TRACE memory note).
    if (!g_trace_quiet) Debug::log("ZiFiSock tx: %s", cmd);
#endif
    if (!expect) return true;

    absolute_time_t deadline = make_timeout_time_ms(timeout_ms);
    while (!time_reached(deadline)) {
        pump(50);
        if (last_line[0]) {
#if ZIFI_TRACE
            if (!g_trace_quiet) Debug::log("ZiFiSock rx: %s", last_line);
#endif
            if (strstr(last_line, expect)) return true;
            if (flag_error) return false;
            last_line[0] = '\0';
        }
        if (flag_error) return false;
    }
    return false;
}

// Drain the ESP UART until it's been silent for `quiet_ms` (or `max_ms` elapses).
// A transfer aborted mid-stream (e.g. a TLS MAC failure on a half-read body) leaves
// the server still pushing TCP data; the ESP keeps flooding +IPD frames over the
// UART for a while after CIPCLOSE. A single drain-until-empty loop stops the moment
// the FIFO momentarily empties, so the *next* command's "OK" lands in the middle of
// that residual flood and atCmd misses it — which is why a retry's begin() failed
// (the download then "only worked on the 4th try"). Waiting for real silence first
// gives the next command a clean response window.
static void drainQuiet(uint32_t quiet_ms, uint32_t max_ms) {
    absolute_time_t hard  = make_timeout_time_ms(max_ms);
    absolute_time_t quiet = make_timeout_time_ms(quiet_ms);
    uint8_t junk[64];
    while (!time_reached(hard)) {
        if (ZiFi::recvRaw(junk, sizeof(junk)) > 0) {
            quiet = make_timeout_time_ms(quiet_ms);   // saw bytes → restart the silence timer
            ZiFi::rxSpill();                          // keep the IRQ ring from backing up
        } else if (time_reached(quiet)) {
            break;                                    // silent long enough → clean
        }
    }
}

// ── Public API ───────────────────────────────────────────────────────────────
bool ZiFiSock::begin(bool mux) {
#if PICOSPECCY_WIFI
    if (WifiNet::selected()) return WifiSock::begin(mux);
#endif
#if PICOSPECCY_AIRLIFT
    if (AirliftNet::selected()) return AirliftSock::begin(mux);
#endif
    ZiFi::init(); // idempotent — ensure the UART backend is up
    if (!ensureRxBuf()) return false;   // OOM (shouldn't happen — begin runs with heap free)
    reset_parser();
    for (int i = 0; i < N_LINKS; i++) {
        rx_head[i] = rx_tail[i] = 0;
        closed[i] = opened[i] = false;
    }
    mux_mode = mux;
    // Wait out any residual flood from a prior (possibly aborted) session before
    // issuing the mode command, so its "OK" isn't buried in stale +IPD bytes.
    drainQuiet(80, 2000);
    // Host session with the Z80 paused → drive the full configured rate (the NIC's
    // live-emulation baud ceiling doesn't apply here). Restored in end().
    ZiFi::boostBaud();

    const char* cmd = mux ? "AT+CIPMUX=1" : "AT+CIPMUX=0";
    is_ready = atCmd(cmd, "OK", 2000);
    if (!is_ready) {
        // One clean retry: the ESP may still have been settling. Drain again, harder.
        drainQuiet(150, 2500);
        is_ready = atCmd(cmd, "OK", 2000);
    }
    if (is_ready) {
        // Prefer passive (pull) receive — see the g_passive block comment. Old AT
        // firmware without CIPRECVMODE answers ERROR → stay on the active path.
        g_passive = atCmd("AT+CIPRECVMODE=1", "OK", 2000);
        for (int i = 0; i < N_LINKS; i++) g_drained[i] = false;
        Debug::log("ZiFiSock: receive mode = %s", g_passive ? "passive (CIPRECVMODE=1)" : "active (+IPD push)");
    }
    // Failed begin() → callers return without end(); undo the boost so the link
    // doesn't idle above the NIC-safe ceiling.
    if (!is_ready) ZiFi::restoreBaud();
    return is_ready;
}

bool ZiFiSock::ready() {
#if PICOSPECCY_WIFI
    if (WifiNet::selected()) return WifiSock::ready();
#endif
#if PICOSPECCY_AIRLIFT
    if (AirliftNet::selected()) return AirliftSock::ready();
#endif
    return is_ready;
}

bool ZiFiSock::isClosed(int id) {
#if PICOSPECCY_WIFI
    if (WifiNet::selected()) return WifiSock::isClosed(id);
#endif
#if PICOSPECCY_AIRLIFT
    if (AirliftNet::selected()) return AirliftSock::isClosed(id);
#endif
    if (id < 0 || id >= N_LINKS) return true;
    // Passive mode: after CLOSED the ESP can still hold buffered tail data we
    // haven't pulled yet — only a post-CLOSED pull that came back empty
    // (g_drained, set in sock_recv) proves real EOF.
    if (g_passive) return closed[id] && ringFill(id) == 0 && g_drained[id];
    return closed[id] && ringFill(id) == 0;
}

// ── Host-side DNS for names the ESP will not take ───────────────────────────
// ESP-AT caps the remote host of AT+CIPSTART at 64 bytes and answers ERROR past
// it without ever resolving (hw 2026-10-19: itch.io's signed download points at
// itchio-mirror.<32 hex>.r2.cloudflarestorage.com, 71 bytes). TLS runs on the
// RP2350 with SNI from the caller's own host string, so the ESP only needs an
// address: ask a public resolver over a UDP link and connect to the dotted IP.
// UDP data arrives as active "+IPD,<id>,<len>:" frames whatever CIPRECVMODE says
// (passive mode is TCP/SSL only); sock_recv's pull path handles either.
static const unsigned AT_HOST_MAX = 64;

static bool isDottedIp(const char* s) {
    int dots = 0;
    for (; *s; s++) {
        if (*s == '.') dots++;
        else if (*s < '0' || *s > '9') return false;
    }
    return dots == 3;
}

// Skip a (possibly compressed) DNS name; returns the offset after it or -1.
static int dnsSkipName(const uint8_t* m, int n, int p) {
    while (p < n) {
        uint8_t l = m[p];
        if (l == 0) return p + 1;
        if ((l & 0xC0) == 0xC0) return (p + 2 <= n) ? p + 2 : -1;
        p += 1 + l;
    }
    return -1;
}

bool ZiFiSock::resolveHost(const char* host, char* ip, size_t iplen) {
    uint8_t q[300];
    size_t hl = strlen(host);
    if (hl == 0 || hl > 253) return false;
    static uint16_t s_qid = 0x5043;
    uint16_t qid = ++s_qid;
    int n = 0;
    q[n++] = qid >> 8; q[n++] = qid & 0xFF;
    q[n++] = 0x01; q[n++] = 0x00;                       // standard query, RD
    q[n++] = 0; q[n++] = 1; q[n++] = 0; q[n++] = 0;     // QDCOUNT 1, ANCOUNT 0
    q[n++] = 0; q[n++] = 0; q[n++] = 0; q[n++] = 0;     // NSCOUNT, ARCOUNT
    for (const char* s = host; *s; ) {
        const char* dot = strchr(s, '.');
        size_t ll = dot ? (size_t)(dot - s) : strlen(s);
        if (ll == 0 || ll > 63) return false;
        q[n++] = (uint8_t)ll; memcpy(q + n, s, ll); n += (int)ll;
        s += ll; if (*s == '.') s++;
    }
    q[n++] = 0;
    q[n++] = 0; q[n++] = 1; q[n++] = 0; q[n++] = 1;     // QTYPE A, QCLASS IN

    static const char* const kServers[] = { "8.8.8.8", "1.1.1.1" };
    uint8_t r[512];
    for (const char* srv : kServers) {
        int id = openLink(srv, 53, "UDP", 5000);
        if (id < 0) { Debug::log("ZiFiSock: DNS link to %s failed (%s)", srv, last_line); continue; }
        int rn = -1;
        if (sock_send(id, q, (size_t)n, 3000) == n) {
            absolute_time_t dl = make_timeout_time_ms(3000);
            while (!time_reached(dl)) {
                int got = sock_recv(id, r, sizeof(r), 500);
                if (got >= 12 && r[0] == q[0] && r[1] == q[1]) { rn = got; break; }
            }
        }
        sock_close(id);
        if (rn < 12) { Debug::log("ZiFiSock: DNS %s: no answer from %s", host, srv); continue; }
        if ((r[3] & 0x0F) != 0) { Debug::log("ZiFiSock: DNS %s: rcode %u", host, r[3] & 0x0F); return false; }
        int an = (r[6] << 8) | r[7];
        int p = dnsSkipName(r, rn, 12);
        if (p < 0 || p + 4 > rn) continue;
        p += 4;                                          // QTYPE + QCLASS
        for (int i = 0; i < an && p >= 0; i++) {
            p = dnsSkipName(r, rn, p);
            if (p < 0 || p + 10 > rn) break;
            uint16_t type = (r[p] << 8) | r[p + 1], cls = (r[p + 2] << 8) | r[p + 3];
            uint16_t rdl  = (r[p + 8] << 8) | r[p + 9];
            p += 10;
            if (p + rdl > rn) break;
            if (type == 1 && cls == 1 && rdl == 4) {     // CNAMEs before it are skipped
                snprintf(ip, iplen, "%u.%u.%u.%u", r[p], r[p + 1], r[p + 2], r[p + 3]);
                Debug::log("ZiFiSock: DNS %s -> %s (via %s)", host, ip, srv);
                return true;
            }
            p += rdl;
        }
        Debug::log("ZiFiSock: DNS %s: no A record", host);
        return false;
    }
    return false;
}

int ZiFiSock::sock_open(const char* host, uint16_t port, bool tls, uint32_t timeout_ms) {
#if PICOSPECCY_WIFI
    if (WifiNet::selected()) return WifiSock::sock_open(host, port, tls, timeout_ms);
#endif
#if PICOSPECCY_AIRLIFT
    if (AirliftNet::selected()) return AirliftSock::sock_open(host, port, tls, timeout_ms);
#endif
    if (!is_ready) return -1;
    char ip[16];
    if (strlen(host) > AT_HOST_MAX && !isDottedIp(host)) {
        if (!resolveHost(host, ip, sizeof(ip))) {
            Debug::log("ZiFiSock: cannot resolve %u-byte host %s", (unsigned)strlen(host), host);
            return -1;
        }
        host = ip;
    }
    int id = openLink(host, port, tls ? "SSL" : "TCP", timeout_ms);
    if (id < 0) Debug::log("ZiFiSock: CIPSTART %s:%u failed (%s)", host, (unsigned)port, last_line);
    return id;
}

int ZiFiSock::openLink(const char* host, uint16_t port, const char* proto, uint32_t timeout_ms) {
    int id = 0;
    if (mux_mode) {
        for (id = 0; id < N_LINKS; id++) if (!opened[id]) break;
        if (id >= N_LINKS) return -1; // no free link
    }
    // Drain everything a PREVIOUS connection on this id left in flight before
    // resetting the ring. The raw pipe (ZiFi ring + PSRAM spill) can still hold
    // unparsed +IPD frames of the old link — e.g. tail data that arrived during
    // the post-transfer readReply — and the parser may even be PARKED mid-payload
    // by the ring-full backpressure. Without this, those stale bytes get demuxed
    // into the fresh connection's ring during the CIPSTART atCmd below and are
    // handed to the new consumer first: a retried FTP download starts with the
    // old transfer's bytes (seen on hw as done > ipdData by exactly one frame,
    // and a corrupt file). Repeatedly flush THIS link's ring so a parked payload
    // can't stall the drain; other links' payloads are preserved.
    for (int i = 0; i < 64; i++) {                    // bound ≈ 64×RX_SZ of backlog
        rx_head[id] = rx_tail[id] = 0;
        pump(0);
        if (!ZiFi::rxAvailable() && (st != ST_IPD_PAYLOAD || ipd_link != id)) break;
    }
    rx_head[id] = rx_tail[id] = 0;
    closed[id] = false;
    g_drained[id] = false;

    char cmd[160];
    if (mux_mode)
        snprintf(cmd, sizeof(cmd), "AT+CIPSTART=%d,\"%s\",\"%s\",%u", id, proto, host, (unsigned)port);
    else
        snprintf(cmd, sizeof(cmd), "AT+CIPSTART=\"%s\",\"%s\",%u", proto, host, (unsigned)port);

    // Success returns "CONNECT" then "OK"; "ALREADY CONNECTED" counts as open too.
    if (!atCmd(cmd, "OK", timeout_ms)) {
        if (!strstr(last_line, "ALREADY CONNECT")) return -1;
    }
    opened[id] = true;
    return id;
}

int ZiFiSock::sock_send(int id, const uint8_t* buf, size_t len, uint32_t timeout_ms) {
#if PICOSPECCY_WIFI
    if (WifiNet::selected()) return WifiSock::sock_send(id, buf, len, timeout_ms);
#endif
#if PICOSPECCY_AIRLIFT
    if (AirliftNet::selected()) return AirliftSock::sock_send(id, buf, len, timeout_ms);
#endif
    if (id < 0 || id >= N_LINKS || !opened[id]) return -1;
    size_t sent = 0;
    while (sent < len) {
        size_t chunk = len - sent;
        if (chunk > 2048) chunk = 2048; // ESP-AT default CIPSEND cap

        // Retry the SAME chunk while the ESP reports it could not queue the bytes
        // (no '>' prompt → busy; "SEND FAIL" → TCP buffer full). Both mean nothing
        // was transmitted, so resending is safe and never duplicates data. Without
        // this, a single backpressure stall mid-stream aborted the whole transfer —
        // why large uploads (2.5 MB firmware over the slow ESP link) "failed" and
        // left a short file on the server. A real ERROR or an ambiguous missing
        // SEND OK (bytes maybe queued) still aborts: retrying those could duplicate.
        const int MAX_RETRY = 8;
        int attempt = 0;
        for (;;) {
            char cmd[32];
            if (mux_mode) snprintf(cmd, sizeof(cmd), "AT+CIPSEND=%d,%u", id, (unsigned)chunk);
            else          snprintf(cmd, sizeof(cmd), "AT+CIPSEND=%u", (unsigned)chunk);

            flag_prompt = flag_send_ok = flag_error = flag_send_fail = false; last_line[0] = '\0';
            ZiFi::sendRaw((const uint8_t*)cmd, strlen(cmd));
            const uint8_t crlf[2] = {'\r', '\n'};
            ZiFi::sendRaw(crlf, 2);

            // Wait for the '>' prompt.
            absolute_time_t pdl = make_timeout_time_ms(timeout_ms);
            while (!flag_prompt && !flag_error && !time_reached(pdl)) pump(20);
            if (!flag_prompt) {
                if (!flag_error && ++attempt < MAX_RETRY) { // busy → let it drain, retry chunk
                    absolute_time_t bk = make_timeout_time_ms(200);
                    while (!time_reached(bk)) pump(20);
                    continue;
                }
#if ZIFI_TRACE
                Debug::log("sock_send: NO '>' prompt (id=%d chunk=%u err=%d try=%d last=%s)",
                           id, (unsigned)chunk, flag_error, attempt, last_line);
#endif
                return sent ? (int)sent : -1;
            }

            // Send the payload bytes verbatim, then wait for SEND OK / SEND FAIL.
            ZiFi::sendRaw(buf + sent, chunk);
            flag_send_ok = flag_error = flag_send_fail = false;
            absolute_time_t sdl = make_timeout_time_ms(timeout_ms);
            while (!flag_send_ok && !flag_error && !flag_send_fail && !time_reached(sdl)) pump(20);
            if (flag_send_ok) break;                 // chunk accepted
            if (flag_send_fail && ++attempt < MAX_RETRY) { // TCP buffer full → retry whole chunk
                absolute_time_t bk = make_timeout_time_ms(200);
                while (!time_reached(bk)) pump(20);
                continue;
            }
#if ZIFI_TRACE
            Debug::log("sock_send: NO 'SEND OK' (id=%d chunk=%u err=%d fail=%d try=%d last=%s)",
                       id, (unsigned)chunk, flag_error, flag_send_fail, attempt, last_line);
#endif
            return sent ? (int)sent : -1;
        }

        sent += chunk;
    }
    return (int)sent;
}

int ZiFiSock::sock_recv(int id, uint8_t* buf, size_t maxlen, uint32_t timeout_ms) {
#if PICOSPECCY_WIFI
    if (WifiNet::selected()) return WifiSock::sock_recv(id, buf, maxlen, timeout_ms);
#endif
#if PICOSPECCY_AIRLIFT
    if (AirliftNet::selected()) return AirliftSock::sock_recv(id, buf, maxlen, timeout_ms);
#endif
    if (id < 0 || id >= N_LINKS) return -1;
    // Spill the IRQ ring to the SD swap so it can't overflow. Normally driven
    // per-frame by ZiFi::tick(), but a blocking transfer (catalog over TLS, OSD
    // alt-stack, Z80 paused) freezes the main loop — without this, large reads
    // overrun zifi_in and lose raw TLS bytes (→ MAC failure / stalled records).
    ZiFi::rxSpill();
    // Fast path: already-buffered payload.
    if (ringFill(id) > 0) return ringPop(id, buf, maxlen);

    absolute_time_t deadline = make_timeout_time_ms(timeout_ms);

    if (g_passive) {
        // Pull model: ask the ESP for a ring-sized chunk; the "+CIPRECVDATA,<n>:" (or ESP-AT 4.x "+CIPRECVDATA:<n>,")
        // response payload is demuxed into our ring by pump() inside atCmd. An
        // empty answer / ERROR just means no data buffered yet. After a peer
        // close the ESP's buffer stays readable — keep pulling until it comes
        // back empty, and only THEN report EOF (g_drained gates isClosed too).
        char cmd[40];
        const unsigned want = RX_SZ - 64;   // fits the just-emptied ring
        if (mux_mode) snprintf(cmd, sizeof(cmd), "AT+CIPRECVDATA=%d,%u", id, want);
        else          snprintf(cmd, sizeof(cmd), "AT+CIPRECVDATA=%u", want);
        for (;;) {
            bool was_closed = closed[id];
            g_recvdata_link = id;
            g_trace_quiet = true;           // ~1 pull per 2 KB — don't flood the log
            atCmd(cmd, "OK", 2000);
            g_trace_quiet = false;
            ZiFi::rxSpill();
            pump(0);
            if (ringFill(id) > 0) return ringPop(id, buf, maxlen);
            if (was_closed) { g_drained[id] = true; return 0; }  // buffer drained → EOF
            if (time_reached(deadline) || NetCancel::abortIo()) return 0; // transient empty read / user cancel
            pump(50);                        // wait for an +IPD notification / more data
        }
    }

    while (!time_reached(deadline)) {
        ZiFi::rxSpill();
        pump(50);
        if (ringFill(id) > 0) return ringPop(id, buf, maxlen);
        if (closed[id]) return 0; // peer closed and nothing left buffered → EOF
        if (NetCancel::abortIo()) return 0;   // user cancel: give up the wait (hard scope)
    }
    if (closed[id] && ringFill(id) == 0) return 0;
    return 0; // timeout with no data — treat as transient empty read
}

bool ZiFiSock::sock_recv_line(int id, char* buf, size_t maxlen, uint32_t timeout_ms) {
#if PICOSPECCY_WIFI
    if (WifiNet::selected()) return WifiSock::sock_recv_line(id, buf, maxlen, timeout_ms);
#endif
#if PICOSPECCY_AIRLIFT
    if (AirliftNet::selected()) return AirliftSock::sock_recv_line(id, buf, maxlen, timeout_ms);
#endif
    size_t pos = 0;
    absolute_time_t deadline = make_timeout_time_ms(timeout_ms);
    while (!time_reached(deadline) && !NetCancel::abortIo()) {
        uint8_t b;
        if (sock_recv(id, &b, 1, 100) == 1) {
            if (b == '\n') {
                if (pos && buf[pos - 1] == '\r') pos--;
                buf[pos] = '\0';
                return true;
            }
            if (pos + 1 < maxlen) buf[pos++] = (char)b;
        } else if (closed[id] && ringFill(id) == 0) {
            buf[pos] = '\0';
            return pos > 0;
        }
    }
    buf[pos] = '\0';
    return false;
}

void ZiFiSock::sock_close(int id) {
#if PICOSPECCY_WIFI
    if (WifiNet::selected()) { WifiSock::sock_close(id); return; }
#endif
#if PICOSPECCY_AIRLIFT
    if (AirliftNet::selected()) { AirliftSock::sock_close(id); return; }
#endif
    if (id < 0 || id >= N_LINKS || !opened[id]) return;
    // If the peer already closed (e.g. an FTP server drops the PASV data link at
    // end of transfer), AT+CIPCLOSE would just return ERROR on an already-closed
    // link — skip it to avoid the spurious error/log noise.
    if (!closed[id]) {
        char cmd[24];
        if (mux_mode) snprintf(cmd, sizeof(cmd), "AT+CIPCLOSE=%d", id);
        else          snprintf(cmd, sizeof(cmd), "AT+CIPCLOSE");
        atCmd(cmd, "OK", 2000);
    }
    opened[id] = false;
    closed[id] = true;
    rx_head[id] = rx_tail[id] = 0;
}

bool ZiFiSock::sock_closed(int id) {
#if PICOSPECCY_WIFI
    if (WifiNet::selected()) return WifiSock::sock_closed(id);
#endif
#if PICOSPECCY_AIRLIFT
    if (AirliftNet::selected()) return AirliftSock::sock_closed(id);
#endif
    if (id < 0 || id >= N_LINKS) return true;
    // Drain anything pending so a CLOSED line that's already on the wire is seen.
    pump(0);
    return closed[id];
}

// ── Server side ──────────────────────────────────────────────────────────────
bool ZiFiSock::server_listen(uint16_t port) {
#if PICOSPECCY_WIFI
    if (WifiNet::selected()) return WifiSock::server_listen(port);
#endif
#if PICOSPECCY_AIRLIFT
    if (AirliftNet::selected()) return AirliftSock::server_listen(port);
#endif
    ZiFi::init(); // idempotent — bring the UART backend up
    // The 4 KB demux ring is lazy-alloc'd (Profi OOM fix) and freed by server_stop().
    // begin() allocates it for the client path; the FTP-server path comes through
    // here, so it must allocate it too — otherwise pump() early-returns on a null
    // rx_buf, atCmd() never sees the AT+CIPMUX=1 "OK", and the server "fails to start".
    if (!ensureRxBuf()) return false; // OOM
    reset_parser();
    for (int i = 0; i < N_LINKS; i++) {
        rx_head[i] = rx_tail[i] = 0;
        closed[i] = opened[i] = false;
    }
    mux_mode = true;
    accepted_link = -1;
    uint8_t junk[64];
    while (ZiFi::recvRaw(junk, sizeof(junk)) > 0) {}
    // FTP server runs with the Z80 paused → drive the full configured rate. Restored
    // in server_stop().
    ZiFi::boostBaud();

    if (!atCmd("AT+CIPMUX=1", "OK", 2000)) { is_ready = false; ZiFi::restoreBaud(); return false; }
    // Passive receive (CIPRECVMODE=1) for STOR: a client upload is bulk data flowing
    // client→server, and while a blocking f_write stalls the core the active-mode
    // +IPD firehose overflows the rings → dropped bytes → the transfer fails (large
    // uploads died where small ones squeaked through). In passive mode the ESP holds
    // the data and its TCP window closes → end-to-end backpressure, we pull at our
    // own pace with CIPRECVDATA. Old AT firmware without CIPRECVMODE answers ERROR →
    // transparently stay on the active path. RETR (send) is unaffected either way.
    g_passive = atCmd("AT+CIPRECVMODE=1", "OK", 2000);
    for (int i = 0; i < N_LINKS; i++) g_drained[i] = false;
    Debug::log("ZiFiSock: FTP server receive mode = %s",
               g_passive ? "passive (CIPRECVMODE=1)" : "active (+IPD push)");
    char cmd[40];
    snprintf(cmd, sizeof(cmd), "AT+CIPSERVER=1,%u", (unsigned)port);
    is_ready = atCmd(cmd, "OK", 3000);
    if (!is_ready) ZiFi::restoreBaud();   // failed listen → callers skip server_stop()
    return is_ready;
}

int ZiFiSock::server_accept(uint32_t timeout_ms) {
#if PICOSPECCY_WIFI
    if (WifiNet::selected()) return WifiSock::server_accept(timeout_ms);
#endif
#if PICOSPECCY_AIRLIFT
    if (AirliftNet::selected()) return AirliftSock::server_accept(timeout_ms);
#endif
    if (!is_ready) return -1;
    accepted_link = -1;
    absolute_time_t deadline = make_timeout_time_ms(timeout_ms);
    do {
        pump(50);
        if (accepted_link >= 0) {
            int id = accepted_link;
            accepted_link = -1;
            if (id < 0 || id >= N_LINKS) return -1;
            closed[id] = false;
            opened[id] = true; // ring left intact: early command bytes are preserved
            return id;
        }
    } while (!time_reached(deadline));
    return -1;
}

void ZiFiSock::server_stop() {
#if PICOSPECCY_WIFI
    if (WifiNet::selected()) { WifiSock::server_stop(); return; }
#endif
#if PICOSPECCY_AIRLIFT
    if (AirliftNet::selected()) { AirliftSock::server_stop(); return; }
#endif
    for (int i = 0; i < N_LINKS; i++)
        if (opened[i]) sock_close(i);
    atCmd("AT+CIPSERVER=0", "OK", 2000);          // these still pump() → need rx_buf
    if (g_passive) { atCmd("AT+CIPRECVMODE=0", "OK", 1000); g_passive = false; }
    if (mux_mode) atCmd("AT+CIPMUX=0", "OK", 1000);
    reset_parser();
    accepted_link = -1;
    is_ready = false;
    ZiFi::restoreBaud();                          // back to the NIC-safe idle rate
    // Symmetric with server_listen()'s alloc (and end() on the client paths): return
    // the 4 KB demux ring to its tier so it isn't leaked after the FTP server closes.
    // The emulated ZiFi NIC uses its own buffers, so this is safe; ZiFi UART stays up.
    freeRxBuf();
}

void ZiFiSock::end() {
#if PICOSPECCY_WIFI
    if (WifiNet::selected()) { WifiSock::end(); return; }
#endif
#if PICOSPECCY_AIRLIFT
    if (AirliftNet::selected()) { AirliftSock::end(); return; }
#endif
    for (int i = 0; i < N_LINKS; i++)
        if (opened[i]) sock_close(i);
    if (g_passive) { atCmd("AT+CIPRECVMODE=0", "OK", 1000); g_passive = false; }
    if (mux_mode) atCmd("AT+CIPMUX=0", "OK", 1000);
    reset_parser();
    is_ready = false;
    freeRxBuf();                      // return the 4 KB to its tier
    ZiFi::restoreBaud();              // back to the NIC-safe idle rate
}

#endif // ZIFI_NET_CLIENT
