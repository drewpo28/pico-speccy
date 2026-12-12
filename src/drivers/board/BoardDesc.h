#pragma once

// The board's GPIO map as DATA (docs/one-firmware-plan.md, step 1).
//
// Every pin the firmware drives used to be a compile-time define from
// cmake/board-pins.cmake, read directly at each use. Code now reads the pin from
// `g_board` instead; the defines still exist and still fill this struct
// (BoardDesc.c), so every per-board image behaves exactly as before. What it buys:
// a later step can fill g_board at boot (a board block stamped into the image, a
// saved choice, autodetection) without touching the drivers again.
//
// What is NOT here yet (still compile-time, see the plan): `#if` / `#ifdef` on a pin
// macro (feature presence, PSRAM_SPINLOCK, ...), the pins stringified into menu
// labels (_PIN_XSTR), the ZiFi pair tables (BoardPins.cpp), the HDMI lane-offset
// table (hdmi_word.h) and the board-name conditionals (#if MURM2 ...).
//
// Plain C: the driver libraries (src/drivers/<lib>) are C and include this bare
// ("BoardDesc.h": src/drivers/board is on the include path of every target).
//
// g_board lives in SCRATCH_X, not .data, on purpose: growing .data shifts .bss across
// the SRAM bank groups (0x20040000) and costs FPS (CLAUDE.md). It is read from RAM
// hot paths (send_to_595, the PWM sample ISR, Midi::send, the PS/2 ISR), so it must
// stay in SRAM in any case; never make it `const` (that is flash).

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BOARD_PIN_NONE 0xFFu      // the 255 sentinel the defines already use

typedef struct board_desc {
    // status LED (PICO_DEFAULT_LED_PIN; 255 on boards whose LED is the radio's)
    uint8_t led;

    // PS/2 keyboard; alt pair = ZERO2's move when the PCM5122 holds GP2/3
    uint8_t kbd_clock, kbd_data;
    uint8_t kbd_alt_clock, kbd_alt_data;

    // Debug > UART console (TX-only), and where the keyboard goes while it runs
    uint8_t dbg_uart_tx, dbg_uart_rx, dbg_uart_kbd_clock;

    // SD card (SPI)
    uint8_t sd_miso, sd_sck, sd_mosi, sd_cs;

    // PIO SPI PSRAM on the carrier (MURM1); 255 elsewhere
    uint8_t psram_cs, psram_sck, psram_mosi, psram_miso;

    // butter PSRAM QMI CS1 candidates, probe order, 255-terminated (BUTTER_PSRAM_PINS)
    uint8_t butter_psram_pins[4];

    // display: first of the 8 VGA / HDMI pins
    uint8_t vga_base, hdmi_base;

    // NES gamepad (joy2 data = nes_data + 1)
    uint8_t nes_clk, nes_lat, nes_data, nes_data2;

    // audio: PWM L/R, beeper, I2S, TS/AY via 74HC595, AY clock outputs
    uint8_t pwm0, pwm1, beeper;
    uint8_t i2s_data, i2s_bck, i2s_lck;
    uint8_t latch_595, clk_595, data_595;
    uint8_t clk_ay1, clk_ay2;

    // PCM5122 DAC board (ZERO2)
    uint8_t pcm5122_i2s_data, pcm5122_i2s_bck, pcm5122_i2s_lck;
    uint8_t pcm5122_i2c_sda, pcm5122_i2c_scl;

    // ES8311 codec + PAM8003 amp (PICO_PC2)
    uint8_t codec_pwr, amp_shdn, amp_vol;

    // MIDI out (UART TX), tape sound-in
    uint8_t midi_tx, load_wav;

    // SPI TFT (ST7789 / ILI9341 builds)
    uint8_t tft_cs, tft_rst, tft_led, tft_dc, tft_data, tft_clk;
} board_desc_t;

extern board_desc_t g_board;

#ifdef __cplusplus
}
#endif
