#include "Midi.h"
#include "drivers/board/BoardDesc.h"


#include "app/Config.h"
#include "MidiSynth.h"   // mode 4: GM.DLS wavetable synth
#include "ui/LEDIndicators.h"
#include "app/Debug.h"
#include "drivers/board/BoardPins.h"
#include <hardware/uart.h>
#include <hardware/gpio.h>

// The pin is g_board.midi_tx (BoardDesc.h; 4 where the board defines no MIDI_TX_PIN,
// the fallback this file used to carry).

// Auto-select UART instance based on TX pin (funcsel 2, or 11 on the +2 pins)
// UART0 TX: GPIO 0, 2, 12-18, 28-34, 44, 46
// UART1 TX: GPIO 4-10, 20-26, 36-42      (as BoardPins::uartInstanceForTx)
// Pattern: ((pin + 4) / 8) % 2 → 0=UART0, 1=UART1
// Note: only even GPIO can be TX; odd GPIO = RX
// Forced inline: Midi::send/busy are RAM-resident and must not call into flash.
static __force_inline uart_inst_t* midi_uart(void) {
    return (((g_board.midi_tx + 4) / 8) % 2 == 0) ? uart0 : uart1;
}
#define MIDI_UART (midi_uart())

#define MIDI_BAUD 31250

uint8_t Midi::enabled = 0;
bool Midi::hw_initialized = false;

// Mode 3 used to be "Software MIDI" (the procedural SoftSynth). It was removed; the
// value is retired, never reused, and Config::load() demotes a stale 3 to Off.
void Midi::init() {
    if (enabled == 4) { MidiSynth::init(); return; }   // GM.DLS wavetable — no UART

    if (hw_initialized) return;

    // The UART console may hold the same peripheral on another pin (ZERO2: console
    // GP20 and MIDI GP22 are both UART1). send() writes the UART regardless of
    // hw_initialized, so MIDI is switched off for the session, not merely skipped.
    if (BoardPins::dbgUartOwnsUart((int)uart_get_index(MIDI_UART))) {
        Debug::log("Midi: off - UART%u belongs to the UART console", (unsigned)uart_get_index(MIDI_UART));
        enabled = 0;
        return;
    }

    uart_init(MIDI_UART, MIDI_BAUD);
    gpio_set_function(g_board.midi_tx, UART_FUNCSEL_NUM(MIDI_UART, g_board.midi_tx));
    uart_set_format(MIDI_UART, 8, 1, UART_PARITY_NONE);
    uart_set_fifo_enabled(MIDI_UART, true);

    hw_initialized = true;
}

void Midi::deinit() {
    if (enabled == 4) { MidiSynth::deinit(); return; }   // free the PSRAM bank

    if (!hw_initialized) return;
    uart_deinit(MIDI_UART);
    gpio_deinit(g_board.midi_tx);
    hw_initialized = false;
}

// Non-blocking send: write to UART TX FIFO if space available, else drop.
// The ShamaZX driver polls busy() before calling, so drops shouldn't happen.
void __not_in_flash("midi") Midi::send(uint8_t b) {
    LED::touchW(LED::MIDI);
    if (enabled == 4) { MidiSynth::feedByte(b); return; }
    if (uart_is_writable(MIDI_UART))
        uart_get_hw(MIDI_UART)->dr = b;
}

// Check if UART TX FIFO is full (maps to SAM2695 "receiver full" bit 6)
bool __not_in_flash("midi") Midi::busy() {
    if (enabled == 4) return false; // the wavetable synth is never busy
    return !uart_is_writable(MIDI_UART);
}

