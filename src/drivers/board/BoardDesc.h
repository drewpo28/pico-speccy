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

// Board identity. Plain macros, not an enum: the per-board build tests them in #if.
#define BOARD_ID_NONE     0
#define BOARD_ID_MURM1    1
#define BOARD_ID_MURM2    2
#define BOARD_ID_PICO_PC  3
#define BOARD_ID_PICO_DV  4
#define BOARD_ID_ZERO2    5
#define BOARD_ID_PICO_PC2  6
#define BOARD_ID_FRUIT_JAM 7
#define BOARD_ID_COUNT     8

// The board this image was BUILT for. A W/WS target defines its carrier too, so it
// gets the carrier's id. BOARD_UNIVERSAL (cmake/board-pins.cmake) has none: its
// board is g_board.id, chosen at boot (BoardSelect.cpp).
#if defined(BOARD_UNIVERSAL) && BOARD_UNIVERSAL
#define BOARD_ID_BUILD BOARD_ID_NONE
#elif defined(FRUIT_JAM)
#define BOARD_ID_BUILD BOARD_ID_FRUIT_JAM
#elif defined(PICO_PC2)
#define BOARD_ID_BUILD BOARD_ID_PICO_PC2
#elif defined(ZERO2)
#define BOARD_ID_BUILD BOARD_ID_ZERO2
#elif defined(PICO_DV)
#define BOARD_ID_BUILD BOARD_ID_PICO_DV
#elif defined(PICO_PC)
#define BOARD_ID_BUILD BOARD_ID_PICO_PC
#elif defined(MURM2)
#define BOARD_ID_BUILD BOARD_ID_MURM2
#else
#define BOARD_ID_BUILD BOARD_ID_MURM1
#endif

// BOARD_IS(ZERO2): is this the board? A compile-time constant in a per-board image
// (the dead branch folds away, the code is what the old `#if defined(ZERO2)` gave),
// a load of g_board.id in the universal one.
// BOARD_MAY(ZERO2): may this IMAGE run on the board? For #if around code that only
// some boards need: true in the universal image, BOARD_IS in a per-board one.
#if defined(BOARD_UNIVERSAL) && BOARD_UNIVERSAL
#define BOARD_ID()      ((unsigned)g_board.id)
#define BOARD_MAY(x)    1
#else
#define BOARD_ID()      ((unsigned)BOARD_ID_BUILD)
#define BOARD_MAY(x)    (BOARD_ID_BUILD == BOARD_ID_##x)
#endif
#define BOARD_IS(x)     (BOARD_ID() == BOARD_ID_##x)

// g_board.flags
#define BOARD_F_SD_SPI1  0x01u    // SD on the SPI1 block (else SPI0)
#define BOARD_F_SD_PIO   0x02u    // SD through the PIO SPI driver (SDCARD_PIO, PICO_DV)
#define BOARD_F_NESPAD   0x04u    // NES pad connector (USE_NESPAD)
#define BOARD_F_WS       0x08u    // UVp2w: Waveshare RP2350B-Plus-W module (radio GPIO36-39)

// UVp2w: the W module (BoardSelect.cpp probes the radio): stock Pico 2 W / Pimoroni
// Pico Plus 2 W (radio GP23/24/25/29) or Waveshare RP2350B-Plus-W (GPIO36-39).
#define BOARD_MODULE_W   0
#define BOARD_MODULE_WS  1
#if defined(BOARD_UNIVERSAL_W) && BOARD_UNIVERSAL_W
#define BOARD_IS_WS()   ((g_board.flags & BOARD_F_WS) != 0)
#elif defined(PICOSPECCY_WIFI_WS) && PICOSPECCY_WIFI_WS
#define BOARD_IS_WS()   1
#else
#define BOARD_IS_WS()   0
#endif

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

    // which board this is (BOARD_ID_*) and what it has (BOARD_F_*)
    uint8_t id, flags;
} board_desc_t;

extern board_desc_t g_board;

// The SD card's SPI block, for SDCARD_SPI_BUS in the universal image. A macro so this
// header needs no hardware/spi.h (spi0/spi1 are macros of their own there).
#define board_sd_spi() ((g_board.flags & BOARD_F_SD_SPI1) ? spi1 : spi0)

// The LED, when the board has one (ZERO2 has not: g_board.led = 255). A per-board
// image that has none never compiles the LED code (PICO_DEFAULT_LED_PIN != 255
// guards), so the test is a constant there; board_led_put() needs hardware/gpio.h.
#if defined(BOARD_UNIVERSAL) && BOARD_UNIVERSAL
#define BOARD_LED_OK()     (g_board.led != BOARD_PIN_NONE)
#else
#define BOARD_LED_OK()     1
#endif
#define board_led_put(v)   do { if (BOARD_LED_OK()) gpio_put(g_board.led, (v)); } while (0)

// Board names, for logs and the menu: "MURM1", "m1p2" (the per-board config dir
// tag). board_config_tag() is CONFIG_BOARD_TAG in a per-board image.
const char* board_name(unsigned id);
const char* board_tag(unsigned id);
const char* board_config_tag(void);

#if defined(BOARD_UNIVERSAL) && BOARD_UNIVERSAL
// BoardSelect.cpp. board_select() runs first thing in main(): the board block in
// flash, else autodetection, else MURM2. board_choose() stores a menu choice in the
// board block (the caller reboots); board_source() says where the choice came from.
#define BOARD_SRC_NONE     0       // fallback, nothing found (no SD card)
#define BOARD_SRC_STAMP    1       // stamped into the image (tools/board_stamp.py)
#define BOARD_SRC_MENU     2       // picked in the menu
#define BOARD_SRC_DETECT   3       // autodetected, re-checked on each cold boot
void board_select(int warm);
int  board_choose(unsigned id);
unsigned board_source(void);
void board_apply(unsigned id);
const board_desc_t* board_table_row(unsigned id);   // NULL: not in this image
#if defined(BOARD_UNIVERSAL_W) && BOARD_UNIVERSAL_W
void board_set_module(unsigned m);     // BOARD_MODULE_*: picks the row table and tags
unsigned board_module(void);
int  board_choose_module(unsigned m);  // menu: W / WS / 0xFF (probe again), next boot
unsigned board_module_source(void);
void board_module_info(char* buf, unsigned size);   // Hardware Info: module + raw probe
#endif
// The config dirs (FileUtils.h) with the board's own tag, built at board_select().
const char* board_cfg_dir_board(void);
const char* board_cfg_storage_nvs(void);
const char* board_cfg_dir_board_anyver(void);
const char* board_cfg_dir_profiles(void);
#endif

// The HDMI back-end this boot runs, as the HDMI_HSTX values: 0 PIO, 2 the HSTX TMDS
// command expander (1, HSTX raw, is never picked at runtime). A per-board image has
// it fixed (-DHDMI_HSTX); the universal one picks per board at boot and runs that
// copy of hdmi.c (src/drivers/hdmi/hdmi_uni.c). For cold code: the universal getter
// loads the copy on first use. Code outside hdmi.c that lays out palette slots keeps
// the PIO layout in the universal image (it is valid on both back-ends).
#if defined(BOARD_UNIVERSAL) && BOARD_UNIVERSAL
uint8_t hdmi_backend_get(void);
#define HDMI_HSTX_RT ((int)hdmi_backend_get())
#elif defined(HDMI_HSTX)
#define HDMI_HSTX_RT (HDMI_HSTX)
#else
#define HDMI_HSTX_RT 0
#endif
// ...and the VGA one: 1 = the HSTX serializer drives VGA (GPIO 12-19, MURM2 and
// PICO_PC, the boards the universal image also runs HDMI on HSTX for), 0 = the PIO.
#if defined(BOARD_UNIVERSAL) && BOARD_UNIVERSAL
#define VGA_HSTX_RT (BOARD_IS(MURM2) || BOARD_IS(PICO_PC))
#elif defined(VGA_HSTX)
#define VGA_HSTX_RT (VGA_HSTX)
#else
#define VGA_HSTX_RT 0
#endif

#ifdef __cplusplus
}
#endif
