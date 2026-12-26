#include "BoardPins.h"
#include "BoardDesc.h"

#include <stdio.h>
#include <string.h>

#include "app/Config.h"
#include "ui/OSDMain.h"        // OSD::bootNotice
#include "speccy/devices/zifi/ZiFi.h"          // ZiFi::linkUp() — UART link owns its pins even with the NIC off
#include "app/Debug.h"         // Debug::uartActive/uartBootWanted — the console's live state
#include "ChipPackage.h"   // IS_RP2350B — RUNTIME package detect (NOT usable in #if)

#if defined(VGA_HDMI)
extern bool SELECT_VGA;
#endif

extern uint8_t psram_pin;   // main.cpp

namespace BoardPins {

PIO auxPio() {
#if defined(VGA_HDMI) && NUM_PIOS > 2
    return SELECT_VGA ? pio2 : pio0;
#else
    return pio0;
#endif
}

// ── Authoritative RP2350 UART pinmux (from rp2350[ab]_interface_pins.json) ────
// TX pins are even; RX is the odd partner on the same instance. The simplified
// (pin/4)%2 heuristic used previously is WRONG for GPIO 8/10/24/26 — use this.
int uartInstanceForTx(uint8_t tx) {
    static const uint8_t u0[] = {0, 2, 12, 14, 16, 18, 28, 30, 32, 34, 44, 46};
    static const uint8_t u1[] = {4, 6, 8, 10, 20, 22, 24, 26, 36, 38, 40, 42};
    for (unsigned i = 0; i < sizeof(u0); i++) if (u0[i] == tx) return 0;
    for (unsigned i = 0; i < sizeof(u1); i++) if (u1[i] == tx) return 1;
    return -1;
}

// ── Per-board ZiFi UART TX/RX candidate pairs (index 0 = default) ─────────────
// Hard conflicts (display, SD, QSPI/SPI-PSRAM, LED, KBD, core audio) are excluded;
// reassignable peripherals are offered with a note describing what they displace.
#if BOARD_UNIVERSAL
// The universal image: the plain-carrier tables below (no W module), one per board,
// picked by g_board.id. Keep them equal to their per-board twins further down.
static const UartPair ZIFI_PAIRS_MURM1[] = {
    {16, 17, "off: NESPAD"},    // UART0
    {14, 15, "off: NESPAD"},    // UART0
    {26, 27, "off: audio"},     // UART1
};
static const UartPair ZIFI_PAIRS_MURM2[] = {
    {20, 21, "off: NESPAD"},    // UART1
    {0, 1, ""},                 // UART0
#if !(defined(BOARD_UNIVERSAL_W) && BOARD_UNIVERSAL_W)   // UVp2w: GP23 = WL_REG_ON (as MURM2_W)
    {22, 23, "off: MIDI/WAV"},  // UART1
#endif
    {26, 27, "off: NESPAD"},    // UART1
    {38, 39, ""},               // UART1 (RP2350B only)
};
static const UartPair ZIFI_PAIRS_PICO_PC[] = {
    {20, 21, "off: NESPAD"},    // UART1
    {2, 3, "QWST1"},            // UART0 (free)
    {10, 11, ""},               // UART1 (free)
};
static const UartPair ZIFI_PAIRS_PICO_DV[] = {
    {0, 1, ""},                 // UART0, dedicated ZiFi header
    {20, 21, "off: WAV+MIDI"},  // UART1
};
static const UartPair ZIFI_PAIRS_ZERO2[] = {
    {24, 25, ""},               // UART1 (free)
    {28, 29, ""},               // UART0 (free)
    {8, 9, ""},                 // UART1 (free)
    {0, 1, ""},                 // UART0 (free)
    {20, 21, "off: PCM DAC"},   // UART1
    {22, 23, "off: MIDI"},      // UART1
};
static const UartPair ZIFI_PAIRS_PICO_PC2[] = {
    {0, 1, ""},                 // UART0 (UEXT1)
    {38, 39, ""},               // UART1 (UEXT2)
};
static const UartPair ZIFI_PAIRS_FRUIT_JAM[] = {
    {44, 45, ""},               // UART0 (header A4/A5)
};
#if defined(BOARD_UNIVERSAL_W) && BOARD_UNIVERSAL_W
// UVp2w on the Waveshare module: as MURM1_WS / MURM2_WS below (GPIO38/39 = the radio,
// the GP26/27 header positions = GPIO40/41). PICO_PC and PICO_DV keep their lists.
static const UartPair ZIFI_PAIRS_MURM1_WS[] = {
    {16, 17, "off: NESPAD"},    // UART0
    {14, 15, "off: NESPAD"},    // UART0
    {40, 41, "off: audio"},     // UART1
};
static const UartPair ZIFI_PAIRS_MURM2_WS[] = {
    {0, 1, ""},                 // UART0 (free)
    {20, 21, "off: NESPAD"},    // UART1
    {22, 23, "off: MIDI/WAV"},  // UART1
};
#endif
#define ZP_PICK(b) case BOARD_ID_##b: if (n) *n = (int)(sizeof(ZIFI_PAIRS_##b) / sizeof(UartPair)); return ZIFI_PAIRS_##b;
static const UartPair* zifi_pairs(int* n) {
#if defined(BOARD_UNIVERSAL_W) && BOARD_UNIVERSAL_W
    if (BOARD_IS_WS()) {
        switch (g_board.id) {
        case BOARD_ID_MURM1:
            if (n) *n = (int)(sizeof(ZIFI_PAIRS_MURM1_WS) / sizeof(UartPair));
            return ZIFI_PAIRS_MURM1_WS;
        case BOARD_ID_MURM2:
            if (n) *n = (int)(sizeof(ZIFI_PAIRS_MURM2_WS) / sizeof(UartPair));
            return ZIFI_PAIRS_MURM2_WS;
        default: break;
        }
    }
#endif
    switch (g_board.id) {
    ZP_PICK(MURM1) ZP_PICK(PICO_PC) ZP_PICK(PICO_DV)
#if !(defined(BOARD_UNIVERSAL_W) && BOARD_UNIVERSAL_W)
    ZP_PICK(ZERO2) ZP_PICK(PICO_PC2) ZP_PICK(FRUIT_JAM)
#endif
    default: ZP_PICK(MURM2)
    }
}
#undef ZP_PICK
#define ZIFI_PAIRS (zifi_pairs(nullptr))
#elif defined(MURM2_WS)
// Murmulator 2.0 + Waveshare RP2350B-Plus-W. Same carrier as MURM2, but two of its pairs
// are gone: {20,21} is NESPAD CLK/LAT as before, and {26,27} / {38,39} must NOT
// be offered — the header positions of GP26/27 carry GPIO40/41 (the pad's data
// pair on this module) and GPIO38/39 ARE the radio's WL_CS/WL_CLK (Waveshare
// schematic), so offering them from the Network menu would take WiFi down. GP0/GP1 are free
// on this carrier and are a UART0 pair, so they lead.
static const UartPair ZIFI_PAIRS[] = {
    {0, 1, ""},                 // UART0 (free)
    {20, 21, "off: NESPAD"},    // UART1
    {22, 23, "off: MIDI/WAV"},  // UART1
};
#elif defined(MURM2_W)
// Murmulator 2.0 + Pico 2 W / Pimoroni Pico Plus 2 W: the plain MURM2 list minus
// {22,23} — GP23 is the radio's WL_REG_ON on the stock W layout.
static const UartPair ZIFI_PAIRS[] = {
    {20, 21, "off: NESPAD"},    // UART1
    {0, 1, ""},                 // UART0
    {26, 27, "off: NESPAD"},    // UART1
    {38, 39, ""},               // UART1 (RP2350B only, filtered at runtime)
};
#elif defined(MURM_WS)
// Murmulator 1.x + Waveshare RP2350B-Plus-W. MURM1's {26,27} "off: audio" pair becomes
// {40,41} here (same header positions, and still the audio pins). GP18-21 are
// free on this board — the carrier's PIO SPI PSRAM is not built on MURM_WS — but
// they stay off the list: the APS6404 is still soldered to them and would drive
// MISO whenever its CS floats low.
static const UartPair ZIFI_PAIRS[] = {
    {16, 17, "off: NESPAD"},    // UART0
    {14, 15, "off: NESPAD"},    // UART0
    {40, 41, "off: audio"},     // UART1 — the only non-UART0 pair here, as on MURM1
};
#elif defined(PICO_DV)
// Pimoroni Pico DV Demo Base — and PICO_DV_W / PICO_DV_WS (DVp2w / DVp2ws), the
// same base with a W module: neither module moves anything this list touches
// (GP0/1 and GP20/21 are Pico-compatible header positions, and neither radio's
// pins — GP23-25/29 stock, GPIO36-39 Waveshare — are offered here), so they share one table. The pair
// list is a carrier property, the pin moves are the module's.
static const UartPair ZIFI_PAIRS[] = {
    {0, 1, ""},                 // UART0, dedicated ZiFi header
    {20, 21, "off: WAV+MIDI"},  // UART1
};
#elif defined(MURM2)
static const UartPair ZIFI_PAIRS[] = {
    {20, 21, "off: NESPAD"},    // UART1
    {0, 1, ""},                 // UART0
    {22, 23, "off: MIDI/WAV"},  // UART1
    {26, 27, "off: NESPAD"},    // UART1
    {38, 39, ""},               // UART1 (free, RP2350B-only — filtered out at runtime
                                // on QFN-60/A silicon by pinOnPackage(); see below)
};
#elif defined(PICO_PC)
// Olimex PICO-PC — and PICO_PC_W / PICO_PC_WS (PCp2w / PCp2ws) with a W module:
// every pair here is a Pico-compatible header position below GP23, so neither
// module moves any of them and the boards share the table.
static const UartPair ZIFI_PAIRS[] = {
    {20, 21, "off: NESPAD"},    // UART1
    {2, 3, "QWST1"},            // UART0 (free)
    {10, 11, ""},               // UART1 (free)
};
#elif defined(FRUIT_JAM)
// Adafruit Fruit Jam — A4/A5 on the 2x16 header (UART0), clear of USB/SD/HSTX/DAC.
static const UartPair ZIFI_PAIRS[] = {
    {44, 45, ""},               // UART0 (header A4/A5)
};
#elif defined(PICO_PC2)
// Olimex RP2350pc — the two UEXT connectors are the only places an ESP-01S goes:
// UEXT1 = GPIO0/1 (UART0) + GPIO2-7 (I2C1/SPI0), UEXT2 = GPIO36-45 (I2C0/UART1/
// SPI1 pads). GP0 is also the UART-console TX (DBG_UART_TX_PIN=0) — a ZiFi on
// 0/1 owns the same UART instance, and the console yields to it (both directions
// handled: zifiOwnsPin makes the peripherals yield, dbgUartBlockedByZifi makes
// the console yield back).
static const UartPair ZIFI_PAIRS[] = {
    {0, 1, ""},                 // UART0 (UEXT1)
    {38, 39, ""},               // UART1 (UEXT2)
};
#elif defined(ZERO2)
static const UartPair ZIFI_PAIRS[] = {
    {24, 25, ""},               // UART1 (free)
    {28, 29, ""},               // UART0 (free)
    {8, 9, ""},                 // UART1 (free)
    {0, 1, ""},                 // UART0 (free)
    {20, 21, "off: PCM DAC"},   // UART1
    {22, 23, "off: MIDI"},      // UART1
};
#else // MURM1_P2 (RP2350 Murmulator-1) and any other RP2350 fallback
static const UartPair ZIFI_PAIRS[] = {
    {16, 17, "off: NESPAD"},    // UART0
    {14, 15, "off: NESPAD"},    // UART0
    {26, 27, "off: audio"},     // UART1 — the ONLY non-UART0 pair on this board, so
                                // the only one that can coexist with the GP0/1 debug
                                // console (Debug > UART console). Every other UART1 pin pair is
                                // taken by SD/display/PSRAM and GP23 isn't broken out.
                                // Displaces the I2S/PWM audio output on GP26/27 — see
                                // init_sound() which yields these pins to ZiFi.
};
#endif

#if BOARD_UNIVERSAL
static int zifi_pairs_n(void) { int n = 0; zifi_pairs(&n); return n; }
#define ZIFI_PAIRS_N (zifi_pairs_n())
#else
static const int ZIFI_PAIRS_N = sizeof(ZIFI_PAIRS) / sizeof(ZIFI_PAIRS[0]);
#endif

// Is this GPIO present on the silicon we're actually running on? QFN-60 (RP2350A)
// exposes GPIO 0..29; QFN-80 (RP2350B) exposes 0..47. Must be runtime, not #if —
// the same B build runs on both packages (see ChipPackage.h).
// The butter PSRAM's CS1 pin, once main() found a chip there (psram_pin, 0xFF until
// then and on boards without one). Owned for good: even the Debug-menu PSRAM switch
// leaves the chip initialised on its pin.
bool butterOwnsPin(uint8_t pin) { return psram_pin != 0xFF && pin == psram_pin; }

static inline bool pinOnPackage(uint8_t pin) { return pin <= (IS_RP2350B ? 47 : 29); }
static inline bool pairOnPackage(const UartPair& p) {
    return pinOnPackage(p.tx) && pinOnPackage(p.rx) && !butterOwnsPin(p.tx) && !butterOwnsPin(p.rx);
}

// zifiPairCount()/zifiPair() expose a CONTIGUOUS, package-filtered view of
// ZIFI_PAIRS so the picker's index math (menu_curopt = i+2) stays dense even when
// a board lists pairs that only exist on the larger package (e.g. MURM2 38/39).
int zifiPairCount() {
    int n = 0;
    for (int i = 0; i < ZIFI_PAIRS_N; i++) if (pairOnPackage(ZIFI_PAIRS[i])) n++;
    return n;
}
const UartPair* zifiPair(int index) {
    if (index < 0) return nullptr;
    for (int i = 0; i < ZIFI_PAIRS_N; i++) {
        if (!pairOnPackage(ZIFI_PAIRS[i])) continue;
        if (index-- == 0) return &ZIFI_PAIRS[i];
    }
    return nullptr;
}
// The first pair left after the package / butter-PSRAM filter: a PSRAM found on GP0
// takes the {0,1} default away (DV, MURM2_WS), the next pair becomes the default.
uint8_t zifiDefaultTx() { const UartPair* p = zifiPair(0); return p ? p->tx : PIN_OFF; }
uint8_t zifiDefaultRx() { const UartPair* p = zifiPair(0); return p ? p->rx : PIN_OFF; }

bool resolveZifiPins(uint8_t cfg_tx, uint8_t cfg_rx, uint8_t& out_tx, uint8_t& out_rx) {
    if (cfg_tx == PIN_OFF) { out_tx = out_rx = PIN_OFF; return false; }
    if (cfg_tx == PIN_DEFAULT) {
        out_tx = zifiDefaultTx(); out_rx = zifiDefaultRx();
        return out_tx != PIN_OFF;
    }
    // A stored pair the butter PSRAM's CS1 now sits on: ZiFi stays off, the chip wins.
    if (butterOwnsPin(cfg_tx) || butterOwnsPin(cfg_rx)) { out_tx = out_rx = PIN_OFF; return false; }
    out_tx = cfg_tx; out_rx = cfg_rx;
    return true;
}

bool zifiOwnsPin(uint8_t pin) {
    // The pins belong to ZiFi whenever it's — or WiFi is — using (or about to use)
    // them: the NIC is enabled, WiFi is enabled (the boot auto-connect runs ~4 s in
    // and will grab the UART, so conflicting peripherals must yield at boot BEFORE
    // that), OR the ESP UART link is already up. Gating only on zifi_enabled meant a
    // soft reset's init_sound() re-claimed the shared audio pins (GP26/27 on
    // MURM1_P2) and silently killed a live WiFi link until a full reboot; gating
    // without wifi_enabled meant a WiFi-only setup (NIC off) lost the boot pin race
    // to NESPAD on boards whose default UART pair overlaps it (MURM2/PICO_PC 20/21).
#if PICOSPECCY_WIFI
    if (Config::zifi_transport == 2) return false;   // on-chip radio: no UART pins at all
#elif PICOSPECCY_AIRLIFT
    if (BOARD_IS(FRUIT_JAM) && Config::zifi_transport == 2) return false;
#endif
    // USB-CDC transport: the ESP hangs off a USB serial dongle, no GPIO UART is
    // claimed (ZiFi::init returns before any pin setup) — so NESPAD / MIDI / WAV /
    // audio must NOT yield to it. On MURM2/PICO_PC the default pair 20/21 is the
    // NESPAD's CLK/LAT, which is how "USB ESP-01 still kills the gamepad" showed up.
    if (Config::zifi_transport == 1) return false;
    if (!Config::zifi_enabled && !Config::wifi_enabled && !ZiFi::linkUp()) return false;
    uint8_t tx, rx;
    if (!resolveZifiPins(Config::zifi_tx_pin, Config::zifi_rx_pin, tx, rx)) return false;
    return pin == tx || pin == rx;
}

const char* zifiActiveNote() {
#if PICOSPECCY_WIFI
    if (Config::zifi_transport == 2) return "";
#elif PICOSPECCY_AIRLIFT
    if (BOARD_IS(FRUIT_JAM) && Config::zifi_transport == 2) return "";
#endif
    if (Config::zifi_transport == 1) return "";      // USB-CDC: no GPIO pins, nothing displaced
    uint8_t tx, rx;
    if (!resolveZifiPins(Config::zifi_tx_pin, Config::zifi_rx_pin, tx, rx)) return "";
    for (int i = 0; i < ZIFI_PAIRS_N; i++)
        if (ZIFI_PAIRS[i].tx == tx) return ZIFI_PAIRS[i].note;
    return "";
}

bool zifiLinkSet() {
#if PICOSPECCY_WIFI
    if (Config::zifi_transport == 2) return true;   // on-chip CYW43, no external link
#elif PICOSPECCY_AIRLIFT
    if (BOARD_IS(FRUIT_JAM) && Config::zifi_transport == 2) return true; // on-chip ESP32-C6
#endif
#if defined(KBDUSB)
    if (Config::zifi_transport == 1) return true;
#endif
    uint8_t tx, rx;
    return resolveZifiPins(Config::zifi_tx_pin, Config::zifi_rx_pin, tx, rx);
}

void migrateDefaultPins() {
    if (Config::zifi_tx_pin != PIN_DEFAULT) return;
    uint8_t tx = PIN_OFF, rx = PIN_OFF;
    if (Config::zifi_transport == 0 && (Config::wifi_enabled || Config::zifi_enabled))
        resolveZifiPins(PIN_DEFAULT, PIN_DEFAULT, tx, rx);
    Config::zifi_tx_pin = tx;
    Config::zifi_rx_pin = rx;
}

void bootNoticeConflict() {
    const char* note = zifiActiveNote();
    if (strncmp(note, "off: ", 5)) return;           // free, or only a connector's name
    uint8_t tx, rx;
    if (!resolveZifiPins(Config::zifi_tx_pin, Config::zifi_rx_pin, tx, rx)) return;
    char msg[64];
    if (zifiOwnsPin(tx)) snprintf(msg, sizeof(msg), "ESP on GPIO %u/%u: %s off", tx, rx, note + 5);
    else                 snprintf(msg, sizeof(msg), "ESP GPIO %u/%u conflicts with %s", tx, rx, note + 5);
    OSD::bootNotice(msg);
}

// ── Debug > UART console ──────────────────────────────────────────────────────
// Pins from g_board (BoardDesc.h): dbg_uart_tx / dbg_uart_kbd_clock, 0xFF where the
// board has none. The console is TX-only; a board may still reserve the RX pad of the
// pair (dbg_uart_rx) so a peripheral sharing it yields (ZERO2: GP21 = PCM5122 I2S data).

uint8_t dbgUartTxPin()       { return g_board.dbg_uart_tx; }
int     dbgUartInstance()    { return g_board.dbg_uart_tx == 0xFF ? -1 : uartInstanceForTx(g_board.dbg_uart_tx); }
uint8_t dbgUartKbdClockPin() { return g_board.dbg_uart_kbd_clock; }

// "Live or about to be": before Config::load only the scratch tag knows (the
// console may already be running from main() entry); board_dbg_uart_apply()
// then reconciles it with Config AND rewrites the tag, and it runs before any
// of the yielding peripherals initialise — so after it both tests agree with
// the console's real state. Deliberately NOT Config::dbg_uart: a console the
// user asked for but ZiFi blocked must not make NESPAD/WAV/KBD yield to nothing.
static bool dbgUartWanted() {
    if (g_board.dbg_uart_tx == 0xFF) return false;
    if (dbgUartBlockedByPsram()) return false;
    return Debug::uartActive() || Debug::uartBootWanted();
}

bool dbgUartBlockedByPsram() { return butterOwnsPin(g_board.dbg_uart_tx); }

bool dbgUartOwnsPin(uint8_t pin) {
    if (!dbgUartWanted()) return false;
    if (pin == g_board.dbg_uart_tx) return true;
    if (g_board.dbg_uart_rx != 0xFF && pin == g_board.dbg_uart_rx) return true;
    if (g_board.dbg_uart_kbd_clock != 0xFF &&
        (pin == g_board.dbg_uart_kbd_clock || pin == g_board.dbg_uart_kbd_clock + 1)) return true;
    return false;
}

bool dbgUartOwnsUart(int inst) {
    return dbgUartWanted() && inst >= 0 && inst == dbgUartInstance();
}

bool dbgUartBlockedByZifi() {
    if (g_board.dbg_uart_tx == 0xFF) return true;
    // Same "who may use the ESP UART" rule as zifiOwnsPin; a USB-CDC transport
    // uses no GPIO UART at all.
    if (!Config::zifi_enabled && !Config::wifi_enabled && !ZiFi::linkUp()) return false;
    if (Config::zifi_transport == 1) return false;
    uint8_t tx, rx;
    if (!resolveZifiPins(Config::zifi_tx_pin, Config::zifi_rx_pin, tx, rx)) return false;
    if (uartInstanceForTx(tx) == dbgUartInstance()) return true;        // one peripheral, two owners
    if (tx == g_board.dbg_uart_tx || rx == g_board.dbg_uart_tx) return true;
    if (g_board.dbg_uart_rx != 0xFF && (tx == g_board.dbg_uart_rx || rx == g_board.dbg_uart_rx)) return true;
    if (g_board.dbg_uart_kbd_clock != 0xFF) {
        const uint8_t k0 = g_board.dbg_uart_kbd_clock, k1 = g_board.dbg_uart_kbd_clock + 1;
        if (tx == k0 || tx == k1 || rx == k0 || rx == k1) return true;
    }
    return false;
}

const char* dbgUartNote() {
#if BOARD_UNIVERSAL
    switch (g_board.id) {
    case BOARD_ID_PICO_DV: return "off: WAV input";
    case BOARD_ID_PICO_PC: return "KBD -> GP10/11";
    case BOARD_ID_ZERO2:   return "off: PCM DAC";
    case BOARD_ID_PICO_PC2: return "off: ZiFi (UEXT1)";
    case BOARD_ID_FRUIT_JAM: return "";
    case BOARD_ID_MURM2:   return "";
    default:               return "KBD -> GP16/17, NESPAD off";
    }
#elif defined(PICO_DV)
    return "off: WAV input";
#elif defined(PICO_PC)
    return "KBD -> GP10/11";
#elif defined(FRUIT_JAM)
    return "";
#elif defined(PICO_PC2)
    return "off: ZiFi (UEXT1)";   // GP0 is UEXT1's TX too
#elif defined(ZERO2)
    return "off: PCM DAC";
#elif defined(MURM2)
    return "";
#else
    return "KBD -> GP16/17, NESPAD off";
#endif
}

} // namespace BoardPins

// C-callable shim (PinSerialData_595.c is plain C and can't use the namespace).
extern "C" int board_zifi_owns_pin(unsigned pin) {
    return BoardPins::zifiOwnsPin((uint8_t)pin) ? 1 : 0;
}

extern "C" int board_dbg_uart_owns_pin(unsigned pin) {
    return BoardPins::dbgUartOwnsPin((uint8_t)pin) ? 1 : 0;
}
