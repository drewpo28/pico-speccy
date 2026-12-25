#pragma once

// Board-specific GPIO assignment helpers, RP2350 only.
//
// Centralises (a) the authoritative RP2350 UART pinmux (which GPIO can be TX/RX
// of which UART instance) and (b) the per-board lists of *usable* UART TX/RX
// pairs offered to the user (e.g. the ZiFi pin picker). Kept separate from any
// one feature so it can be reused (MIDI TX, debug UART, …).
//
// Pin-selection convention shared by callers/Config:
//   0xFE = "use board default"   0xFF = OFF (no pins)   else = explicit TX pin.


#include <inttypes.h>
#include <hardware/pio.h>

namespace BoardPins {

// W boards: the PIO block that is NOT driving the display, i.e. the radio's block
// (stock *_W layout: at gpio_base 0, radio on GP23-25/29). On the Waveshare *_WS boards it is
// the one free to sit at gpio_base 16 for everything that lives above GPIO31 —
// the CYW43 radio (36-39), MURM_WS's and PICO_DV_WS's I2S audio (40/41/42),
// MURM2_WS's NESPAD data pair (40/41). pio0 while HDMI is the output (HDMI owns
// pio2 at base 0), pio2 while VGA is (VGA owns pio0 at base 0); pio1 is the
// keyboard either way. Valid only after resolveVideoOutput() has decided
// SELECT_VGA (ESPectrum::setup, right after Config::load); on non-W boards it
// answers pio0 and nothing consults it.
PIO auxPio();

// A selectable UART pair. note = what gets displaced if chosen ("" = free).
struct UartPair { uint8_t tx; uint8_t rx; const char* note; };

constexpr uint8_t PIN_DEFAULT = 0xFE; // sentinel of old cards: the board's first pair
constexpr uint8_t PIN_OFF     = 0xFF; // sentinel: disabled / no pins

// Upper bound on zifiPairCount() across all boards — lets callers size static
// tables (the transport radio's runtime option list).
constexpr int ZIFI_MAX_PAIRS = 12;

// Authoritative RP2350 pinmux. Returns the UART instance (0 or 1) that the
// given *even* TX pin belongs to, or -1 if the pin can't be a UART TX.
int uartInstanceForTx(uint8_t tx);

// True when the butter PSRAM's QMI CS1 sits on `pin` (main.cpp butter_psram_autodetect,
// GPIO0 on DV / MURM2 / ZERO2 boards). ZiFi pairs and the UART console on it are gone.
bool butterOwnsPin(uint8_t pin);

// Candidate ZiFi UART TX/RX pairs for the board this firmware is built for.
// Index 0 is the board default. count==0 means the board has no ZiFi support.
int             zifiPairCount();
const UartPair* zifiPair(int index);     // nullptr if out of range
uint8_t         zifiDefaultTx();
uint8_t         zifiDefaultRx();

// Resolve a stored Config value (PIN_DEFAULT/PIN_OFF/explicit) to the actual
// pins to program. Returns false when OFF (out_tx/out_rx left = PIN_OFF).
bool resolveZifiPins(uint8_t cfg_tx, uint8_t cfg_rx, uint8_t& out_tx, uint8_t& out_rx);
// There is a path to the radio at all (on-chip, USB-CDC or a GPIO pair). False with
// Transport = Off: an AT command would only wait out its timeout.
bool zifiLinkSet();

// True when the ZiFi NIC is enabled AND its active UART claims `pin`. Conflicting
// peripherals (NESPAD/MIDI/WAV/PCM/AY) call this at boot to yield the pin to ZiFi
// (skip their own init). A pin change to a conflicting pair triggers a reboot so
// this re-evaluates cleanly. Reads Config — safe to call after Config::load().
bool zifiOwnsPin(uint8_t pin);

// Note string of the currently-selected pair ("" if free/OFF/unknown). Non-empty
// means the active pins displace another peripheral — callers prompt a reboot so
// the yield-at-boot guards take effect.
const char* zifiActiveNote();

// The Transport default is Off since 1.1.8. A card with the old PIN_DEFAULT keeps the
// board's first pair only if its GPIO link is in use (WiFi or the NIC on), else Off.
// Config::load() calls it once the WiFi settings are in.
void migrateDefaultPins();

// Every boot with a GPIO pair that shares pins with another device: say so.
void bootNoticeConflict();

// ── Debug > UART console (Config::dbg_uart) ──────────────────────────────────
// TX-only console on the board's DBG_UART_TX_PIN (CMake). Where that pin is the
// PS/2 clock (MURM1 GP0, PICO_PC GP0) the keyboard moves to DBG_UART_KBD_CLOCK_PIN
// while the console is on. Runtime since 2026-09-06 (the <BOARD>_DBG_UART build
// options are gone); see Debug::uart* for the transport itself.
uint8_t dbgUartTxPin();                 // PIN_OFF when the board defines none
int     dbgUartInstance();              // 0/1, -1 when none
uint8_t dbgUartKbdClockPin();           // relocated PS/2 clock, PIN_OFF if the console
                                        // does not touch the keyboard on this board
// True when the console is live or about to be (scratch tag at main() entry, Config
// after load) AND it displaces `pin`: the TX pin itself, or the pair the keyboard
// was moved onto. Same contract as zifiOwnsPin — conflicting peripherals (NESPAD,
// WAV loader, MIDI) call it at boot and skip their own init.
bool    dbgUartOwnsPin(uint8_t pin);
// The console's TX pin is the butter PSRAM's CS1: no console this boot.
bool    dbgUartBlockedByPsram();
// Same, for a whole UART peripheral (0/1): a UART user on another pin of the
// console's instance must yield too (ZERO2: UART MIDI on GP22 shares UART1).
bool    dbgUartOwnsUart(int inst);
// Whether the console can run at all beside the configured ZiFi UART: ZiFi has
// priority (its pins were chosen by the user and the NIC/WiFi need them), so the
// console yields when ZiFi's GPIO UART uses the same instance, the console TX pin,
// or the relocated keyboard pair. Reads Config — call after Config::load().
bool    dbgUartBlockedByZifi();
// The ZiFi pin picker's twin for the note strings: what the console displaces on
// this board ("" if nothing).
const char* dbgUartNote();

} // namespace BoardPins

// PS/2 keyboard pin pair, implemented in main.cpp next to the driver instance.
// Boards that share the default pair with another peripheral define
// KBD_ALT_CLOCK_PIN/KBD_ALT_DATA_PIN (ZERO2: GP2/3 doubles as the PCM5122 DAC's
// control I2C, alt pair GP14/15). Everywhere else the setter is a no-op.
extern "C" void     board_kbd_set_alt_pins(bool alt);
extern "C" unsigned board_kbd_clock_pin(void);   // live CLOCK pin (DATA = +1)
// Debug > UART console: apply Config::dbg_uart (start/stop, ZiFi yield, scratch
// tag, PS/2 re-pin). main.cpp; called from ESPectrum::setup right after the
// framebuffer reservation, before any pin-yielding peripheral initialises.
extern "C" void     board_dbg_uart_apply(void);

