#include "AtEmu.h"

#if PICOSPECCY_WIFI || PICOSPECCY_AIRLIFT

#include "AtEmuCore.h"
#if PICOSPECCY_WIFI
#include "WifiNet.h"
#else
#include "AirliftSpi.h"
#include "AirliftNet.h"
#endif
#include "speccy/devices/zifi/ZiFi.h"
#include "speccy/devices/storage/RTC.h"
#include "speccy/z80/CPU.h"
#include "app/ESPectrum.h"
#include "app/Debug.h"
#include "app/TryAlloc.h"
#include "ui/LEDIndicators.h"

#if PICOSPECCY_WIFI
#include "pico/cyw43_arch.h"
#include "lwip/tcp.h"
#include "lwip/dns.h"
#include "lwip/pbuf.h"
#include "lwip/ip_addr.h"
#else
#include <pico/time.h>
#endif
#include <new>
#include <string.h>
#include <stdio.h>

// All lwIP callbacks run inside cyw43_arch_poll() on core0 (poll-mode NO_SYS), the
// same core and context as tick() — so nothing here needs a lock. Same model as
// WifiSock, with its own links: the guest's sockets never share a slot with the
// host's FTP/HTTPS/SSH sessions.

namespace {

// The pace never banks more than this — after an idle stretch the guest gets a
// normal burst, not seconds of backlog at once.
constexpr uint32_t CREDIT_CAP = 2048;

#if PICOSPECCY_WIFI
// Receive window of a guest link: 2 x MSS, half of the host sessions' TCP_WND.
// The guest is fed at the NIC baud (~23 KB/s at 230400), so a bigger window only
// parks more pbufs in RAM. tcp_connect() sets TCP_WND itself, so this is applied
// right after it: the SYN has already gone out with TCP_WND, but the server only
// sends after the handshake, and our ACK to its SYN-ACK carries this value.
constexpr u16_t GUEST_WND = 2 * TCP_MSS;
// All guest links together may hold this much received-but-unread data; above it
// a link's window is left closed (tcp_recved deferred) until the guest catches up.
constexpr int   GUEST_RX_BUDGET = 6144;

enum : uint8_t { S_FREE, S_DNS, S_CONNECTING, S_OPEN, S_FAILED };

struct Link {
    tcp_pcb*  pcb = nullptr;
    pbuf*     rxq = nullptr;
    uint16_t  rx_off = 0;
    uint16_t  port = 0;
    uint16_t  ackDue = 0;      // consumed by the guest, tcp_recved not yet sent
    uint8_t   st = S_FREE;
    bool      fin = false;     // peer FIN or error
    uint8_t   dnsGen = 0;
    ip_addr_t addr;
};

struct LwipTransport : AtTransport {
    Link L[AtEmuCore::MAX_LINKS];

    bool linkUp() override { return WifiNet::isConnected(); }
    bool ip(char* out, size_t cap) override { return WifiNet::ipString(out, cap); }
    bool mac(char* out, size_t cap) override {
        uint8_t m[6] = {};
        cyw43_wifi_get_mac(&cyw43_state, CYW43_ITF_STA, m);
        snprintf(out, cap, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
        return true;
    }
    const char* ssid() override { return WifiNet::ssid(); }
    bool now(int& y, int& mo, int& d, int& h, int& mi, int& s) override {
        return RTC::now(y, mo, d, h, mi, s);
    }
    uint32_t ms() override { return to_ms_since_boot(get_absolute_time()); }

    bool open(int id, const char* host, uint16_t port) override;
    int  openState(int id) override {
        switch (L[id].st) {
            case S_OPEN:   return 1;
            case S_FAILED: return -1;
            case S_FREE:   return -1;
            default:       return 0;
        }
    }
    int  send(int id, const uint8_t* p, int n) override;
    int  avail(int id) override {
        const Link& l = L[id];
        return l.rxq ? (int)(l.rxq->tot_len - l.rx_off) : 0;
    }
    int  recv(int id, uint8_t* p, int n) override;
    bool closed(int id) override { return L[id].fin || !L[id].pcb; }
    void close(int id) override;
    bool remote(int id, char* ip, size_t cap, uint16_t& port) override {
        if (!ipaddr_ntoa_r(&L[id].addr, ip, (int)cap)) ip[0] = 0;
        port = L[id].port;
        return true;
    }
#if ZIFI_TRACE
    void log(const char* line) override { Debug::log("ZiFi %s", line); }
#endif

    void connectNow(int id);
    void flushAcks();
};

struct Ctx {
    LwipTransport T;
    AtEmuCore     E;
    uint64_t      lastT = 0;      // CPU::global_tstates at the previous tick
    uint64_t      acc = 0;        // pace remainder (byte-T-states)
    uint32_t      credit = 0;     // bytes the guest may receive now
    Ctx() : E(T) {}
};

Ctx* s = nullptr;
uint8_t s_dnsGen = 0;

// ── lwIP callbacks ───────────────────────────────────────────────────────────

err_t cbRecv(void* arg, tcp_pcb*, pbuf* p, err_t err) {
    Link* l = (Link*)arg;
    if (!p) { l->fin = true; return ERR_OK; }
    if (err != ERR_OK) { pbuf_free(p); return err; }
    if (l->rxq) pbuf_cat(l->rxq, p); else l->rxq = p;
    return ERR_OK;                  // tcp_recved() only as the guest takes bytes
}

void cbErr(void* arg, err_t) {
    Link* l = (Link*)arg;
    l->pcb = nullptr;               // lwIP has freed it
    l->fin = true;
    if (l->st != S_OPEN) l->st = S_FAILED;
}

err_t cbConnected(void* arg, tcp_pcb*, err_t err) {
    Link* l = (Link*)arg;
    l->st = err == ERR_OK ? S_OPEN : S_FAILED;
    return ERR_OK;
}

void detach(Link& l) {
    if (!l.pcb) return;
    tcp_arg(l.pcb, nullptr);
    tcp_recv(l.pcb, nullptr);
    tcp_err(l.pcb, nullptr);
}

void dnsCb(const char*, const ip_addr_t* ip, void* arg) {
    if (!s) return;
    uintptr_t v = (uintptr_t)arg;
    int id = (int)(v & 0x0F);
    uint8_t gen = (uint8_t)(v >> 4);
    if (id >= AtEmuCore::MAX_LINKS) return;
    Link& l = s->T.L[id];
    if (l.st != S_DNS || l.dnsGen != gen) return;   // the guest gave up on it
    if (!ip) { l.st = S_FAILED; return; }
    l.addr = *ip;
    s->T.connectNow(id);
}

// ── transport ────────────────────────────────────────────────────────────────

void LwipTransport::connectNow(int id) {
    Link& l = L[id];
    tcp_pcb* pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (!pcb) { l.st = S_FAILED; return; }
    l.pcb = pcb;
    tcp_arg(pcb, &l);
    tcp_recv(pcb, cbRecv);
    tcp_err(pcb, cbErr);
    tcp_nagle_disable(pcb);
    l.st = S_CONNECTING;
    if (tcp_connect(pcb, &l.addr, l.port, cbConnected) != ERR_OK) {
        detach(l); tcp_abort(pcb); l.pcb = nullptr;
        l.st = S_FAILED;
        return;
    }
    pcb->rcv_wnd = pcb->rcv_ann_wnd = GUEST_WND;
}

bool LwipTransport::open(int id, const char* host, uint16_t port) {
    close(id);
    Link& l = L[id];
    l.port = port;
    if (ipaddr_aton(host, &l.addr)) { connectNow(id); return l.st != S_FAILED; }
    l.st = S_DNS;
    l.dnsGen = ++s_dnsGen & 0x0F;
    err_t e = dns_gethostbyname(host, &l.addr, dnsCb,
                                (void*)(uintptr_t)((l.dnsGen << 4) | id));
    if (e == ERR_OK) { connectNow(id); return l.st != S_FAILED; }
    if (e != ERR_INPROGRESS) { l.st = S_FREE; return false; }
    return true;
}

int LwipTransport::send(int id, const uint8_t* p, int n) {
    Link& l = L[id];
    if (!l.pcb || l.st != S_OPEN) return -1;
    u16_t room = tcp_sndbuf(l.pcb);
    if (room == 0 || tcp_sndqueuelen(l.pcb) >= TCP_SND_QUEUELEN - 1) return 0;
    if (n > room) n = room;
    err_t e = tcp_write(l.pcb, p, (u16_t)n, TCP_WRITE_FLAG_COPY);
    if (e == ERR_MEM) return 0;
    if (e != ERR_OK) return -1;
    tcp_output(l.pcb);
    LED::touchW(LED::NET);
    return n;
}

int LwipTransport::recv(int id, uint8_t* p, int n) {
    Link& l = L[id];
    if (!l.rxq) return 0;
    int avail = (int)(l.rxq->tot_len - l.rx_off);
    if (n > avail) n = avail;
    pbuf_copy_partial(l.rxq, p, (u16_t)n, l.rx_off);
    l.rx_off += (uint16_t)n;
    while (l.rxq && l.rx_off >= l.rxq->len) {
        l.rx_off -= l.rxq->len;
        pbuf* next = l.rxq->next;
        if (next) pbuf_ref(next);
        pbuf_free(l.rxq);
        l.rxq = next;
    }
    l.ackDue += (uint16_t)n;
    return n;
}

// Reopen windows for what the guest has taken — while everything the guest
// links hold together stays under the budget. With one link (mux 0) the
// window alone keeps it at ~2.9 KB, so this only ever bites in mux 1.
void LwipTransport::flushAcks() {
    int held = 0;
    for (int i = 0; i < AtEmuCore::MAX_LINKS; i++) held += avail(i);
    for (int i = 0; i < AtEmuCore::MAX_LINKS && held < GUEST_RX_BUDGET; i++) {
        Link& l = L[i];
        if (!l.ackDue) continue;
        if (l.pcb) tcp_recved(l.pcb, l.ackDue);
        held += l.ackDue;               // what this window may now bring in
        l.ackDue = 0;
    }
}

void LwipTransport::close(int id) {
    Link& l = L[id];
    if (l.pcb) {
        detach(l);
        if (tcp_close(l.pcb) != ERR_OK) tcp_abort(l.pcb);
    }
    if (l.rxq) pbuf_free(l.rxq);
    l = Link{};
}

#else  // PICOSPECCY_AIRLIFT

// S_QUEUED: the ESP is busy with another link's lookup or connect (it takes one
// command at a time). S_DNS / S_START: that command is this link's, its answer
// is collected in openState(). S_CONNECTING: connect accepted, waiting for the
// socket to report ESTABLISHED.
enum : uint8_t { S_FREE, S_QUEUED, S_DNS, S_START, S_CONNECTING, S_OPEN, S_FAILED };

struct Link {
    uint8_t  esp_sock     = AirliftSpi::NO_SOCKET;
    uint8_t  ip[4]        = {0, 0, 0, 0};
    uint16_t port         = 0;
    uint16_t avail_cached = 0;
    uint32_t last_poll_ms = 0;
    uint8_t  st           = S_FREE;
    bool     fin          = false;
};

struct AirliftTransport : AtTransport {
    Link    L[AtEmuCore::MAX_LINKS];
    uint8_t mac_cache[6] = {0};
    bool    have_mac     = false;

    // Pure RAM check — zero SPI traffic during idle Z80 frames.
    bool linkUp() override { return AirliftNet::isConnected(); }
    bool ip(char* out, size_t cap) override { return AirliftNet::ipString(out, cap); }
    bool mac(char* out, size_t cap) override {
        if (!have_mac) have_mac = AirliftSpi::getMacAddr(mac_cache);
        if (!have_mac) return false;
        snprintf(out, cap, "%02x:%02x:%02x:%02x:%02x:%02x",
                 mac_cache[0], mac_cache[1], mac_cache[2],
                 mac_cache[3], mac_cache[4], mac_cache[5]);
        return true;
    }
    const char* ssid() override { return AirliftNet::ssid(); }
    bool now(int& y, int& mo, int& d, int& h, int& mi, int& s) override {
        return RTC::now(y, mo, d, h, mi, s);
    }
    uint32_t ms() override { return to_ms_since_boot(get_absolute_time()); }

    // Nothing here waits for the ESP: nina-fw answers a lookup or a connect only
    // when it is done (seconds), and the Z80 and the sound run in this thread.
    bool open(int id, const char* host, uint16_t port) override {
        close(id);
        if (!AirliftNet::isConnected()) {
            char tmp[20];
            if (!AirliftNet::ipString(tmp, sizeof(tmp), true)) return false;
        }
        Link& l = L[id];
        l.port         = port;
        l.avail_cached = 0;
        l.last_poll_ms = ms();
        l.fin          = false;
        if (AirliftSpi::parseIp(host, l.ip)) {
            l.st = S_QUEUED;
            step(id);
            return l.st != S_FAILED && l.st != S_FREE;
        }
        // The name goes out now (it is the caller's buffer), so a lookup or
        // connect of another link still in flight is seen through first: a rare
        // case (two AT+CIPSTART at once), bounded by that command's own timeout.
        while (espTaken(id)) {
            for (int i = 0; i < AtEmuCore::MAX_LINKS; i++)
                if (i != id && (L[i].st == S_DNS || L[i].st == S_START)) step(i);
            sleep_ms(1);
        }
        if (!AirliftSpi::resolveHostBegin(host)) { l = Link{}; return false; }
        l.st = S_DNS;
        return true;
    }

    bool espTaken(int id) const {
        for (int i = 0; i < AtEmuCore::MAX_LINKS; i++)
            if (i != id && (L[i].st == S_DNS || L[i].st == S_START)) return true;
        return false;
    }

    void fail(Link& l) {
        if (l.esp_sock != AirliftSpi::NO_SOCKET) AirliftSpi::stopClientTcp(l.esp_sock);
        l.esp_sock = AirliftSpi::NO_SOCKET;
        l.st = S_FAILED;
    }

    void step(int id) {
        Link& l = L[id];
        if (l.st == S_DNS) {
            const int r = AirliftSpi::resolveHostPoll(l.ip);
            if (r == 0) return;
            if (r < 0) { fail(l); return; }
            l.st = S_QUEUED;
        }
        if (l.st == S_QUEUED) {
            if (espTaken(id)) return;
            l.esp_sock = AirliftSpi::getSocket();
            if (l.esp_sock == AirliftSpi::NO_SOCKET ||
                !AirliftSpi::startClientTcpBegin(l.ip, l.port, l.esp_sock)) { fail(l); return; }
            l.st = S_START;
            return;
        }
        if (l.st == S_START) {
            const int r = AirliftSpi::startClientTcpPoll();
            if (r == 0) return;
            if (r < 0) { fail(l); return; }
            l.st = S_CONNECTING;
            l.last_poll_ms = ms() - 20;
        }
        if (l.st == S_CONNECTING) {
            const uint32_t t = ms();
            if ((int32_t)(t - l.last_poll_ms) < 20) return;
            l.last_poll_ms = t;
            const uint8_t st = AirliftSpi::getClientState(l.esp_sock);
            if (st == AirliftSpi::SOCK_ESTABLISHED) l.st = S_OPEN;
            else if (st == AirliftSpi::SOCK_CLOSED) fail(l);
        }
    }

    int openState(int id) override {
        step(id);
        switch (L[id].st) {
            case S_OPEN:   return 1;
            case S_FAILED: return -1;
            case S_FREE:   return -1;
            default:       return 0;
        }
    }

    int send(int id, const uint8_t* p, int n) override {
        Link& l = L[id];
        if (l.st != S_OPEN || l.fin || l.esp_sock == AirliftSpi::NO_SOCKET) return -1;
        if (n <= 0) return 0;
        if (espTaken(-1)) return 0;        // the ESP is on a lookup / connect: later
        uint16_t chunk = (n > (int)AirliftSpi::MAX_TCP_CHUNK) ? AirliftSpi::MAX_TCP_CHUNK : (uint16_t)n;
        const uint16_t w = AirliftSpi::sendDataTcp(l.esp_sock, p, chunk);
        if (w > 0) {
            LED::touchW(LED::NET);
            return (int)w;
        }
        const uint8_t st = AirliftSpi::getClientState(l.esp_sock);
        if (st == AirliftSpi::SOCK_CLOSED || st >= AirliftSpi::SOCK_CLOSE_WAIT) {
            l.fin = true;
            return -1;
        }
        return 0;
    }

    int avail(int id) override {
        Link& l = L[id];
        if (l.st != S_OPEN || l.esp_sock == AirliftSpi::NO_SOCKET) return 0;
        if (l.avail_cached > 0) return (int)l.avail_cached;
        if (l.fin) return 0;
        if (espTaken(-1)) return 0;
        const uint32_t t = ms();
        if ((int32_t)(t - l.last_poll_ms) < 20) return 0;
        l.last_poll_ms = t;
        uint16_t a = AirliftSpi::availDataTcp(l.esp_sock);
        if (a > 0) {
            l.avail_cached = a;
            return (int)a;
        }
        const uint8_t st = AirliftSpi::getClientState(l.esp_sock);
        if (st == AirliftSpi::SOCK_CLOSED || st >= AirliftSpi::SOCK_CLOSE_WAIT) {
            a = AirliftSpi::availDataTcp(l.esp_sock);
            if (a > 0) {
                l.avail_cached = a;
                return (int)a;
            }
            l.fin = true;
        }
        return 0;
    }

    int recv(int id, uint8_t* p, int n) override {
        Link& l = L[id];
        if (l.st != S_OPEN || l.esp_sock == AirliftSpi::NO_SOCKET || n <= 0) return 0;
        // No espTaken() shortcut here: the +IPD header already promised these
        // bytes, and a 0 would be padded with zeros. With another link's connect
        // in flight this read waits for that answer inside AirliftSpi.
        uint16_t want = (n > (int)AirliftSpi::MAX_TCP_CHUNK) ? AirliftSpi::MAX_TCP_CHUNK : (uint16_t)n;
        if (l.avail_cached > 0 && want > l.avail_cached) want = l.avail_cached;
        const uint16_t got = AirliftSpi::getDataBufTcp(l.esp_sock, p, want);
        if (got >= l.avail_cached) l.avail_cached = 0;
        else l.avail_cached -= got;
        return (int)got;
    }

    bool closed(int id) override {
        const Link& l = L[id];
        if (l.st != S_OPEN || l.esp_sock == AirliftSpi::NO_SOCKET) return true;
        if (l.avail_cached > 0) return false;
        return l.fin;
    }

    void close(int id) override {
        Link& l = L[id];
        if (l.esp_sock != AirliftSpi::NO_SOCKET) {
            AirliftSpi::stopClientTcp(l.esp_sock);
        }
        l = Link{};
    }

    bool remote(int id, char* ip, size_t cap, uint16_t& port) override {
        const Link& l = L[id];
        snprintf(ip, cap, "%u.%u.%u.%u",
                 (unsigned)l.ip[0], (unsigned)l.ip[1], (unsigned)l.ip[2], (unsigned)l.ip[3]);
        port = l.port;
        return true;
    }

#if ZIFI_TRACE
    void log(const char* line) override { Debug::log("ZiFi %s", line); }
#endif

    void flushAcks() {}
};

struct Ctx {
    AirliftTransport T;
    AtEmuCore        E;
    uint64_t         lastT = 0;
    uint64_t         acc = 0;
    uint32_t         credit = 0;
    Ctx() : E(T) {}
};

Ctx* s = nullptr;

#endif  // PICOSPECCY_WIFI / PICOSPECCY_AIRLIFT

uint32_t paceBaud() {
    uint32_t b = ZiFi::nicBaud();
    return b ? b : 115200;
}

}  // namespace

namespace AtEmu {

bool start() {
    if (s) return true;
    void* mem = tryMalloc(sizeof(Ctx));
    if (!mem) { Debug::log("ZiFi: AT emulator: no heap (%u B)", (unsigned)sizeof(Ctx)); return false; }
    s = new (mem) Ctx();
    s->lastT = CPU::global_tstates;
    Debug::log("ZiFi: AT emulator up (%u B, pace %u baud, radio %s)",
               (unsigned)sizeof(Ctx), (unsigned)paceBaud(),
#if PICOSPECCY_WIFI
               WifiNet::isConnected()
#else
               AirliftNet::isConnected()
#endif
               ? "connected" : "not connected");
    return true;
}

void stop() {
    if (!s) return;
    s->E.reset(false);                 // closes every link
    s->~Ctx();
    free(s);
    s = nullptr;
#if PICOSPECCY_WIFI
    cyw43_arch_poll();                 // push the FINs out
#endif
    Debug::log("ZiFi: AT emulator stopped");
}

bool active() { return s != nullptr; }

void drainTx() {
    if (!s) return;
    int b;
    while (s->E.canAccept() && (b = ZiFi::txPopByte()) >= 0) s->E.feed((uint8_t)b);
}

void tick() {
    if (!s) return;
    drainTx();
    s->E.tick();

    // Pace: bytes = guest time x baud / 10, in the CPU's own clock (turbo frames
    // carry more T-states for the same wall time).
    const uint64_t now = CPU::global_tstates;
    const uint64_t dt = now - s->lastT;
    s->lastT = now;
    const uint64_t clock = 3500000ull << ESPectrum::multiplicator;
    s->acc += dt * (paceBaud() / 10);
    s->credit += (uint32_t)(s->acc / clock);
    s->acc %= clock;
    if (s->credit > CREDIT_CAP) s->credit = CREDIT_CAP;

    uint32_t want = s->credit;
    uint16_t room = ZiFi::rxRoom();
    if (want > room) want = room;
    uint8_t buf[128];
    bool got = false;
    while (want) {
        int n = s->E.produce(buf, want > sizeof buf ? (int)sizeof buf : (int)want);
        if (n <= 0) break;
        ZiFi::rxPushBytes(buf, (uint16_t)n);
        want -= (uint32_t)n;
        s->credit -= (uint32_t)n;
        got = true;
    }
    if (got) LED::touchR(LED::NET);
    s->T.flushAcks();
}

void status(char* out, int cap) {
    if (!s) { if (cap) out[0] = 0; return; }
    snprintf(out, cap, "AT emu, mux %d, %d link%s", s->E.mux() ? 1 : 0,
             s->E.openLinks(), s->E.openLinks() == 1 ? "" : "s");
}

}  // namespace AtEmu

#endif  // PICOSPECCY_WIFI || PICOSPECCY_AIRLIFT
