#include "AirliftSock.h"

#if PICOSPECCY_AIRLIFT

#include "AirliftSpi.h"
#include "AirliftNet.h"
#include "NetCancel.h"
#include "app/Debug.h"
#include "app/TryAlloc.h"

#include <pico/time.h>
#include <string.h>
#include <stdlib.h>

namespace {

constexpr int    N_LINKS  = 2;     // == ZiFiSock::N_LINKS
constexpr size_t CACHE_SZ = 256;   // small read-ahead so sock_recv_line() avoids 1-byte SPI calls

struct Link {
    uint8_t  esp_sock  = AirliftSpi::NO_SOCKET;
    bool     open      = false;
    bool     closed    = false;
    uint16_t cache_pos = 0;
    uint16_t cache_len = 0;
    uint8_t* cache     = nullptr;   // CACHE_SZ on the heap while the link is open: the
                                    // UVp2 image runs on boards with no ESP32 at all
};

Link    L[N_LINKS];
bool    s_ready      = false;
bool    s_mux        = false;
uint8_t s_listenSock = AirliftSpi::NO_SOCKET;

inline bool validId(int id) { return id >= 0 && id < N_LINKS; }

int freeSlot() {
    for (int i = 0; i < N_LINKS; i++) if (!L[i].open) return i;
    return -1;
}

void closeLink(int id) {
    Link& l = L[id];
    if (l.esp_sock != AirliftSpi::NO_SOCKET) {
        AirliftSpi::stopClientTcp(l.esp_sock);
        l.esp_sock = AirliftSpi::NO_SOCKET;
    }
    l.open = false;
    l.closed = true;
    l.cache_pos = l.cache_len = 0;
    free(l.cache);
    l.cache = nullptr;
}

// Refresh l.closed from the ESP32-C6 only when there is no buffered data left.
bool peerGone(Link& l) {
    if (l.closed) return true;
    if (l.esp_sock == AirliftSpi::NO_SOCKET) { l.closed = true; return true; }
    const uint8_t st = AirliftSpi::getClientState(l.esp_sock);
    if (st == AirliftSpi::SOCK_CLOSED || st >= AirliftSpi::SOCK_CLOSE_WAIT) {
        // Double-check avail: a peer can close right after sending its last packet.
        if (AirliftSpi::availDataTcp(l.esp_sock) == 0) {
            l.closed = true;
            return true;
        }
    }
    return false;
}

}  // namespace

namespace AirliftSock {

bool begin(bool mux) {
    if (!AirliftSpi::init()) return false;
    s_mux   = mux;
    s_ready = true;
    return true;
}

bool ready() { return s_ready; }

int sock_open(const char* host, uint16_t port, bool tls, uint32_t timeout_ms) {
    (void)tls;  // TLS runs on RP2350 (TlsSock / mbedTLS) over plain TCP
    if (!s_ready && !begin(false)) return -1;
    if (!AirliftNet::isConnected()) {
        // Re-check live link state once in case auto-join completed
        char ip[20];
        if (!AirliftNet::ipString(ip, sizeof(ip), true)) {
            Debug::log("AirliftSock: open %s: no link", host ? host : "");
            return -1;
        }
    }

    int id;
    if (s_mux) {
        id = freeSlot();
    } else {
        if (L[0].open) closeLink(0);
        id = 0;
    }
    if (id < 0) { Debug::log("AirliftSock: open %s: no free slot", host); return -1; }

    uint8_t ip[4] = {0};
    if (!AirliftSpi::resolveHost(host, ip)) {
        Debug::log("AirliftSock: DNS failed for %s", host);
        return -1;
    }

    const uint8_t sock = AirliftSpi::getSocket();
    if (sock == AirliftSpi::NO_SOCKET) {
        Debug::log("AirliftSock: no free ESP32 socket");
        return -1;
    }

    if (!AirliftSpi::startClientTcp(ip, port, sock)) {
        AirliftSpi::stopClientTcp(sock);
        Debug::log("AirliftSock: connect %s:%u failed", host, (unsigned)port);
        return -1;
    }

    // Wait for TCP handshake to reach ESTABLISHED (nina-fw may already be established)
    absolute_time_t dl = make_timeout_time_ms(timeout_ms);
    uint8_t st = AirliftSpi::SOCK_CLOSED;
    while (!time_reached(dl)) {
        NetCancel::poll();
        if (NetCancel::abortIo()) break;
        st = AirliftSpi::getClientState(sock);
        if (st == AirliftSpi::SOCK_ESTABLISHED) break;
        if (st == AirliftSpi::SOCK_CLOSED) break;
        sleep_ms(10);
    }

    if (st != AirliftSpi::SOCK_ESTABLISHED) {
        AirliftSpi::stopClientTcp(sock);
        Debug::log("AirliftSock: connect %s:%u ended state=%u", host, (unsigned)port, (unsigned)st);
        return -1;
    }

    Link& l = L[id];
    l.esp_sock  = sock;
    l.open      = true;
    l.closed    = false;
    l.cache_pos = 0;
    l.cache_len = 0;
    return id;
}

int sock_send(int id, const uint8_t* buf, size_t len, uint32_t timeout_ms) {
    if (!validId(id) || !buf) return -1;
    Link& l = L[id];
    if (!l.open || l.closed || l.esp_sock == AirliftSpi::NO_SOCKET) return -1;

    size_t sent = 0;
    absolute_time_t dl = make_timeout_time_ms(timeout_ms);
    while (sent < len) {
        NetCancel::poll();
        if (NetCancel::abortIo()) return sent ? (int)sent : -1;

        size_t chunk = len - sent;
        if (chunk > AirliftSpi::MAX_TCP_CHUNK) chunk = AirliftSpi::MAX_TCP_CHUNK;

        const uint16_t w = AirliftSpi::sendDataTcp(l.esp_sock, buf + sent, (uint16_t)chunk);
        if (w > 0) {
            sent += w;
            continue;
        }
        if (peerGone(l) || time_reached(dl)) {
            return sent ? (int)sent : -1;
        }
        sleep_ms(5);
    }
    return (int)sent;
}

int sock_recv(int id, uint8_t* buf, size_t maxlen, uint32_t timeout_ms) {
    if (!validId(id) || !buf || maxlen == 0) return -1;
    Link& l = L[id];

    // 1) Serve from local read-ahead cache first
    if (l.cache_pos < l.cache_len) {
        const size_t avail = l.cache_len - l.cache_pos;
        const size_t n = avail < maxlen ? avail : maxlen;
        memcpy(buf, l.cache + l.cache_pos, n);
        l.cache_pos += (uint16_t)n;
        if (l.cache_pos == l.cache_len) l.cache_pos = l.cache_len = 0;
        return (int)n;
    }

    if (!l.open) return l.closed ? 0 : -1;

    // 2) Wait until the ESP32 has unread bytes, peer closes, or timeout expires
    absolute_time_t dl = make_timeout_time_ms(timeout_ms);
    uint16_t avail = 0;
    for (;;) {
        avail = AirliftSpi::availDataTcp(l.esp_sock);
        if (avail > 0) break;
        if (peerGone(l)) return 0;
        if (time_reached(dl)) return 0;
        NetCancel::poll();
        if (NetCancel::abortIo()) return 0;
        sleep_ms(5);
    }

    // 3) Small reads (e.g. 1-byte reads) refill the local 256-byte cache.
    //    No heap for it: the read goes straight through, slower but correct.
    if (maxlen < CACHE_SZ && !l.cache) l.cache = (uint8_t*)tryMalloc(CACHE_SZ);
    if (maxlen < CACHE_SZ && l.cache) {
        uint16_t want = avail < CACHE_SZ ? avail : (uint16_t)CACHE_SZ;
        const uint16_t got = AirliftSpi::getDataBufTcp(l.esp_sock, l.cache, want);
        if (got == 0) { peerGone(l); return 0; }
        l.cache_pos = 0;
        l.cache_len = got;
        const size_t n = got < maxlen ? got : maxlen;
        memcpy(buf, l.cache, n);
        l.cache_pos = (uint16_t)n;
        if (l.cache_pos == l.cache_len) l.cache_pos = l.cache_len = 0;
        return (int)n;
    }

    // 4) Bulk reads go straight into caller's buffer (zero extra copy)
    uint16_t want = (maxlen > AirliftSpi::MAX_TCP_CHUNK) ? AirliftSpi::MAX_TCP_CHUNK : (uint16_t)maxlen;
    if (avail < want) want = avail;
    const uint16_t got = AirliftSpi::getDataBufTcp(l.esp_sock, buf, want);
    if (got == 0) peerGone(l);
    return (int)got;
}

bool sock_recv_line(int id, char* buf, size_t maxlen, uint32_t timeout_ms) {
    if (!validId(id) || !buf || maxlen < 2) return false;
    Link& l = L[id];
    size_t n = 0;
    bool extended = false;
    absolute_time_t dl = make_timeout_time_ms(timeout_ms);
    for (;;) {
        // Always drain already-cached bytes without letting a short poll deadline
        // (e.g. Ftpd's 150 ms idle poll) expire mid-line and drop the first byte(s).
        while (l.cache_pos < l.cache_len) {
            const uint8_t c = l.cache[l.cache_pos++];
            if (l.cache_pos == l.cache_len) l.cache_pos = l.cache_len = 0;
            if (c == '\n') {
                while (n && buf[n - 1] == '\r') n--;
                buf[n] = '\0';
                return true;
            }
            if (n + 1 < maxlen) buf[n++] = (char)c;
            if (!extended) {
                // Once a line has started, give the rest of it at least 1 s to arrive
                // so a TCP segment split across a short poll boundary is never truncated.
                absolute_time_t grace = make_timeout_time_ms(1000);
                if (absolute_time_diff_us(dl, grace) > 0) dl = grace;
                extended = true;
            }
        }
        const int64_t remain_us = absolute_time_diff_us(get_absolute_time(), dl);
        if (remain_us <= 0) return false;
        uint8_t c;
        const int r = sock_recv(id, &c, 1, (uint32_t)(remain_us / 1000) + 1);
        if (r < 0) return false;
        if (r == 0) {
            if (isClosed(id) || NetCancel::abortIo()) return false;
            continue;
        }
        if (c == '\n') break;
        if (n + 1 < maxlen) buf[n++] = (char)c;
        if (!extended) {
            absolute_time_t grace = make_timeout_time_ms(1000);
            if (absolute_time_diff_us(dl, grace) > 0) dl = grace;
            extended = true;
        }
    }
    while (n && buf[n - 1] == '\r') n--;
    buf[n] = '\0';
    return true;
}

void sock_close(int id) {
    if (validId(id)) closeLink(id);
}

bool sock_closed(int id) {
    if (!validId(id)) return true;
    Link& l = L[id];
    if (l.cache_pos < l.cache_len) return false;
    return peerGone(l);
}

bool isClosed(int id) {
    if (!validId(id)) return true;
    Link& l = L[id];
    if (l.cache_pos < l.cache_len) return false;
    if (l.esp_sock != AirliftSpi::NO_SOCKET && AirliftSpi::availDataTcp(l.esp_sock) > 0)
        return false;
    return peerGone(l);
}

void end() {
    for (int i = 0; i < N_LINKS; i++) closeLink(i);
    if (s_listenSock != AirliftSpi::NO_SOCKET) {
        AirliftSpi::stopClientTcp(s_listenSock);
        s_listenSock = AirliftSpi::NO_SOCKET;
    }
    s_ready = false;
}

// ── TCP server (Ftpd) ────────────────────────────────────────────────────────
bool server_listen(uint16_t port) {
    if (!AirliftNet::isConnected()) {
        char ip[20];
        if (!AirliftNet::ipString(ip, sizeof(ip), true)) return false;
    }
    if (!s_ready && !begin(true)) return false;
    s_mux = true;
    if (s_listenSock != AirliftSpi::NO_SOCKET) {
        AirliftSpi::stopClientTcp(s_listenSock);
        s_listenSock = AirliftSpi::NO_SOCKET;
    }
    const uint8_t sock = AirliftSpi::getSocket();
    if (sock == AirliftSpi::NO_SOCKET) {
        Debug::log("AirliftSock: server_listen(%u): no free socket", (unsigned)port);
        return false;
    }
    if (!AirliftSpi::startServerTcp(port, sock)) {
        AirliftSpi::stopClientTcp(sock);
        Debug::log("AirliftSock: startServerTcp(%u, sock=%u) failed", (unsigned)port, (unsigned)sock);
        return false;
    }
    s_listenSock = sock;
    Debug::log("AirliftSock: listening on port %u (sock=%u)", (unsigned)port, (unsigned)sock);
    return true;
}

int server_accept(uint32_t timeout_ms) {
    if (s_listenSock == AirliftSpi::NO_SOCKET) return -1;
    absolute_time_t dl = make_timeout_time_ms(timeout_ms);
    for (;;) {
        const uint8_t csock = AirliftSpi::availServerTcp(s_listenSock);
        if (csock != AirliftSpi::NO_SOCKET && csock != s_listenSock) {
            bool dup = false;
            for (int i = 0; i < N_LINKS; i++) {
                if (L[i].open && L[i].esp_sock == csock) { dup = true; break; }
            }
            if (!dup) {
                const int id = freeSlot();
                if (id < 0) {
                    AirliftSpi::stopClientTcp(csock);
                    return -1;
                }
                Link& l = L[id];
                l.esp_sock  = csock;
                l.open      = true;
                l.closed    = false;
                l.cache_pos = 0;
                l.cache_len = 0;
                Debug::log("AirliftSock: accepted client (sock=%u -> slot %d)", (unsigned)csock, id);
                return id;
            }
        }
        if (time_reached(dl)) return -1;
        NetCancel::poll();
        if (NetCancel::abortIo()) return -1;
        sleep_ms(10);
    }
}

void server_stop() { end(); }

}  // namespace AirliftSock

#endif  // PICOSPECCY_AIRLIFT
