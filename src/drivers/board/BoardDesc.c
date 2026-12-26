// g_board, filled from this build's cmake/board-pins.cmake defines (BoardDesc.h).
// A field whose define this board does not have is BOARD_PIN_NONE, except where the
// code that read the define used to supply its own fallback (kept here, noted).

#include "BoardDesc.h"
#include "pico.h"           // __scratch_x (host: host/include/pico_host.h)
#include <string.h>

static const char* const s_board_names[BOARD_ID_COUNT] = {
    "?", "MURM1", "MURM2", "PICO_PC", "PICO_DV", "ZERO2", "PICO_PC2", "FRUIT_JAM"
};
// The per-board config dir tag (CONFIG_BOARD_TAG of the per-board image).
#if defined(BOARD_UNIVERSAL_W) && BOARD_UNIVERSAL_W
// UVp2w: the module's own dirs, as its per-board images (*p2w / *p2ws) use them.
static const char* const s_board_tags[BOARD_ID_COUNT] = {
    "m2p2w", "m1p2w", "m2p2w", "PCp2w", "DVp2w", "z0p2", "PC2p2", "FJp2"
};
static const char* const s_board_tags_ws[BOARD_ID_COUNT] = {
    "m2p2ws", "m1p2ws", "m2p2ws", "PCp2ws", "DVp2ws", "z0p2", "PC2p2", "FJp2"
};
// The W module this boot runs on (BOARD_MODULE_*, BoardSelect.cpp picks it before the
// board): which table board_table_row() reads and which tags board_tag() gives.
static uint8_t s_module = BOARD_MODULE_W;
void board_set_module(unsigned m) { s_module = (m == BOARD_MODULE_WS) ? BOARD_MODULE_WS : BOARD_MODULE_W; }
unsigned board_module(void) { return s_module; }
#define TAGS (s_module == BOARD_MODULE_WS ? s_board_tags_ws : s_board_tags)
#else
static const char* const s_board_tags[BOARD_ID_COUNT] = {
    "m2p2", "m1p2", "m2p2", "PCp2", "DVp2", "z0p2", "PC2p2", "FJp2"
};
#define TAGS s_board_tags
#endif

const char* board_name(unsigned id) { return id < BOARD_ID_COUNT ? s_board_names[id] : "?"; }
const char* board_tag(unsigned id)  { return id < BOARD_ID_COUNT ? TAGS[id] : TAGS[0]; }
#undef TAGS

#if defined(BOARD_UNIVERSAL) && BOARD_UNIVERSAL
const char* board_config_tag(void) { return board_tag(g_board.id); }
#else
const char* board_config_tag(void) { return CONFIG_BOARD_TAG; }
#endif

#if !(defined(BOARD_UNIVERSAL) && BOARD_UNIVERSAL)

board_desc_t __scratch_x("board_desc") g_board = {
#ifdef PICO_DEFAULT_LED_PIN
    .led = PICO_DEFAULT_LED_PIN,
#else
    .led = BOARD_PIN_NONE,
#endif
#ifdef KBD_CLOCK_PIN
    .kbd_clock = KBD_CLOCK_PIN,
#else
    .kbd_clock = 0,   /* ps2.h's fallback */
#endif
#ifdef KBD_DATA_PIN
    .kbd_data = KBD_DATA_PIN,
#else
    .kbd_data = 1,   /* ps2.h's fallback (PICO_PC2 defines no KBD_DATA_PIN) */
#endif
#ifdef KBD_ALT_CLOCK_PIN
    .kbd_alt_clock = KBD_ALT_CLOCK_PIN,
#else
    .kbd_alt_clock = BOARD_PIN_NONE,
#endif
#ifdef KBD_ALT_DATA_PIN
    .kbd_alt_data = KBD_ALT_DATA_PIN,
#else
    .kbd_alt_data = BOARD_PIN_NONE,
#endif
#ifdef DBG_UART_TX_PIN
    .dbg_uart_tx = DBG_UART_TX_PIN,
#else
    .dbg_uart_tx = BOARD_PIN_NONE,
#endif
#ifdef DBG_UART_RX_PIN
    .dbg_uart_rx = DBG_UART_RX_PIN,
#else
    .dbg_uart_rx = BOARD_PIN_NONE,
#endif
#ifdef DBG_UART_KBD_CLOCK_PIN
    .dbg_uart_kbd_clock = DBG_UART_KBD_CLOCK_PIN,
#else
    .dbg_uart_kbd_clock = BOARD_PIN_NONE,
#endif
#ifdef SDCARD_PIN_SPI0_MISO
    .sd_miso = SDCARD_PIN_SPI0_MISO,
#else
    .sd_miso = BOARD_PIN_NONE,
#endif
#ifdef SDCARD_PIN_SPI0_SCK
    .sd_sck = SDCARD_PIN_SPI0_SCK,
#else
    .sd_sck = BOARD_PIN_NONE,
#endif
#ifdef SDCARD_PIN_SPI0_MOSI
    .sd_mosi = SDCARD_PIN_SPI0_MOSI,
#else
    .sd_mosi = BOARD_PIN_NONE,
#endif
#ifdef SDCARD_PIN_SPI0_CS
    .sd_cs = SDCARD_PIN_SPI0_CS,
#else
    .sd_cs = BOARD_PIN_NONE,
#endif
#ifdef PSRAM_PIN_CS
    .psram_cs = PSRAM_PIN_CS,
#else
    .psram_cs = BOARD_PIN_NONE,
#endif
#ifdef PSRAM_PIN_SCK
    .psram_sck = PSRAM_PIN_SCK,
#else
    .psram_sck = BOARD_PIN_NONE,
#endif
#ifdef PSRAM_PIN_MOSI
    .psram_mosi = PSRAM_PIN_MOSI,
#else
    .psram_mosi = BOARD_PIN_NONE,
#endif
#ifdef PSRAM_PIN_MISO
    .psram_miso = PSRAM_PIN_MISO,
#else
    .psram_miso = BOARD_PIN_NONE,
#endif
#ifdef BUTTER_PSRAM_PINS
    .butter_psram_pins = { BUTTER_PSRAM_PINS, BOARD_PIN_NONE },
#else
    .butter_psram_pins = { BOARD_PIN_NONE },
#endif
#ifdef VGA_BASE_PIN
    .vga_base = VGA_BASE_PIN,
#else
    .vga_base = BOARD_PIN_NONE,
#endif
#ifdef HDMI_BASE_PIN
    .hdmi_base = HDMI_BASE_PIN,
#else
    .hdmi_base = BOARD_PIN_NONE,
#endif
#ifdef NES_GPIO_CLK
    .nes_clk = NES_GPIO_CLK,
#else
    .nes_clk = BOARD_PIN_NONE,
#endif
#ifdef NES_GPIO_LAT
    .nes_lat = NES_GPIO_LAT,
#else
    .nes_lat = BOARD_PIN_NONE,
#endif
#ifdef NES_GPIO_DATA
    .nes_data = NES_GPIO_DATA,
#else
    .nes_data = BOARD_PIN_NONE,
#endif
#ifdef NES_GPIO_DATA2
    .nes_data2 = NES_GPIO_DATA2,
#else
    .nes_data2 = BOARD_PIN_NONE,
#endif
#ifdef PWM_PIN0
    .pwm0 = PWM_PIN0,
#else
    .pwm0 = BOARD_PIN_NONE,
#endif
#ifdef PWM_PIN1
    .pwm1 = PWM_PIN1,
#else
    .pwm1 = BOARD_PIN_NONE,
#endif
#ifdef BEEPER_PIN
    .beeper = BEEPER_PIN,
#else
    .beeper = BOARD_PIN_NONE,
#endif
#ifdef I2S_DATA_PIO
    .i2s_data = I2S_DATA_PIO,
#else
    .i2s_data = BOARD_PIN_NONE,
#endif
#ifdef I2S_BCK_PIO
    .i2s_bck = I2S_BCK_PIO,
#else
    .i2s_bck = BOARD_PIN_NONE,
#endif
#ifdef I2S_LCK_PIO
    .i2s_lck = I2S_LCK_PIO,
#else
    .i2s_lck = BOARD_PIN_NONE,
#endif
#ifdef LATCH_595_PIN
    .latch_595 = LATCH_595_PIN,
#else
    .latch_595 = BOARD_PIN_NONE,
#endif
#ifdef CLK_595_PIN
    .clk_595 = CLK_595_PIN,
#else
    .clk_595 = BOARD_PIN_NONE,
#endif
#ifdef DATA_595_PIN
    .data_595 = DATA_595_PIN,
#else
    .data_595 = BOARD_PIN_NONE,
#endif
#ifdef CLK_AY_PIN1
    .clk_ay1 = CLK_AY_PIN1,
#else
    .clk_ay1 = BOARD_PIN_NONE,
#endif
#ifdef CLK_AY_PIN2
    .clk_ay2 = CLK_AY_PIN2,
#else
    .clk_ay2 = BOARD_PIN_NONE,
#endif
#ifdef PCM5122_I2S_DATA
    .pcm5122_i2s_data = PCM5122_I2S_DATA,
#else
    .pcm5122_i2s_data = BOARD_PIN_NONE,
#endif
#ifdef PCM5122_I2S_BCK
    .pcm5122_i2s_bck = PCM5122_I2S_BCK,
#else
    .pcm5122_i2s_bck = BOARD_PIN_NONE,
#endif
#ifdef PCM5122_I2S_LCK
    .pcm5122_i2s_lck = PCM5122_I2S_LCK,
#else
    .pcm5122_i2s_lck = BOARD_PIN_NONE,
#endif
#ifdef PCM5122_I2C_SDA
    .pcm5122_i2c_sda = PCM5122_I2C_SDA,
#else
    .pcm5122_i2c_sda = BOARD_PIN_NONE,
#endif
#ifdef PCM5122_I2C_SCL
    .pcm5122_i2c_scl = PCM5122_I2C_SCL,
#else
    .pcm5122_i2c_scl = BOARD_PIN_NONE,
#endif
#ifdef CODEC_PWR_PIN
    .codec_pwr = CODEC_PWR_PIN,
#else
    .codec_pwr = BOARD_PIN_NONE,
#endif
#ifdef AMP_SHDN_PIN
    .amp_shdn = AMP_SHDN_PIN,
#else
    .amp_shdn = BOARD_PIN_NONE,
#endif
#ifdef AMP_VOL_PIN
    .amp_vol = AMP_VOL_PIN,
#else
    .amp_vol = BOARD_PIN_NONE,
#endif
#ifdef MIDI_TX_PIN
    .midi_tx = MIDI_TX_PIN,
#else
    .midi_tx = 4,   /* Midi.cpp's old fallback: PICO_PC2 defines no MIDI_TX_PIN */
#endif
#ifdef LOAD_WAV_PIO
    .load_wav = LOAD_WAV_PIO,
#else
    .load_wav = BOARD_PIN_NONE,
#endif
#ifdef TFT_CS_PIN
    .tft_cs = TFT_CS_PIN,
#else
    .tft_cs = BOARD_PIN_NONE,
#endif
#ifdef TFT_RST_PIN
    .tft_rst = TFT_RST_PIN,
#else
    .tft_rst = BOARD_PIN_NONE,
#endif
#ifdef TFT_LED_PIN
    .tft_led = TFT_LED_PIN,
#else
    .tft_led = BOARD_PIN_NONE,
#endif
#ifdef TFT_DC_PIN
    .tft_dc = TFT_DC_PIN,
#else
    .tft_dc = BOARD_PIN_NONE,
#endif
#ifdef TFT_DATA_PIN
    .tft_data = TFT_DATA_PIN,
#else
    .tft_data = BOARD_PIN_NONE,
#endif
#ifdef TFT_CLK_PIN
    .tft_clk = TFT_CLK_PIN,
#else
    .tft_clk = BOARD_PIN_NONE,
#endif
    .id = BOARD_ID_BUILD,
    .flags = 0
#if defined(PICO_DV) || defined(ZERO2) || defined(PICO_PC2)
           | BOARD_F_SD_SPI1        /* SDCARD_SPI_BUS=spi1 */
#endif
#ifdef SDCARD_PIO
           | BOARD_F_SD_PIO
#endif
#ifdef USE_NESPAD
           | BOARD_F_NESPAD
#endif
#if defined(PICOSPECCY_WIFI_WS) && PICOSPECCY_WIFI_WS
           | BOARD_F_WS             /* the Waveshare module (UVp2w's table carries it too) */
#endif
           ,
};


#else  // BOARD_UNIVERSAL

// The universal image: every board it can run on, as the per-board images fill
// g_board from cmake/board-pins.cmake (the plain carrier arms, no W module).
// tools/board_table_check.py compares each row with a per-board ELF's g_board.
// UVp2w (BOARD_UNIVERSAL_W): the same carriers with the stock W module, whose radio
// owns GP23/24/25/29: the LED (GP25, now the radio's WL_GPIO0) and the AY clock on
// GP29 become "none" (W_LED_PIN / W_AY_CLK2 in cmake/board-pins.cmake), and ZERO2,
// which takes no module, is left out.
#define N BOARD_PIN_NONE
#if defined(BOARD_UNIVERSAL_W) && BOARD_UNIVERSAL_W
#define W_LED(p)  N
#define W_AY2(p)  N
#else
#define W_LED(p)  (p)
#define W_AY2(p)  (p)
#endif
static const board_desc_t s_boards[] = {
    {   // MURM1: Murmulator 1.x + Pi Pico 2
        .led = W_LED(25), .kbd_clock = 0, .kbd_data = 1, .kbd_alt_clock = N, .kbd_alt_data = N,
        .dbg_uart_tx = 0, .dbg_uart_rx = N, .dbg_uart_kbd_clock = 16,
        .sd_miso = 4, .sd_sck = 2, .sd_mosi = 3, .sd_cs = 5,
        .psram_cs = 18, .psram_sck = 19, .psram_mosi = 20, .psram_miso = 21,
        .butter_psram_pins = { 47, 19, N },
        .vga_base = 6, .hdmi_base = 6,
        .nes_clk = 14, .nes_lat = 15, .nes_data = 16, .nes_data2 = N,
        .pwm0 = 26, .pwm1 = 27, .beeper = 28,
        .i2s_data = 26, .i2s_bck = 27, .i2s_lck = 28,
        .latch_595 = 26, .clk_595 = 27, .data_595 = 28, .clk_ay1 = 21, .clk_ay2 = W_AY2(29),
        .pcm5122_i2s_data = N, .pcm5122_i2s_bck = N, .pcm5122_i2s_lck = N,
        .pcm5122_i2c_sda = N, .pcm5122_i2c_scl = N,
        .codec_pwr = N, .amp_shdn = N, .amp_vol = N,
        .midi_tx = 22, .load_wav = 22,
        .tft_cs = 6, .tft_rst = 8, .tft_led = 9, .tft_dc = 10, .tft_data = 12, .tft_clk = 13,
        .id = BOARD_ID_MURM1, .flags = BOARD_F_NESPAD,
    },
    {   // MURM2: Murmulator 2.0 + Pi Pico 2
        .led = W_LED(25), .kbd_clock = 2, .kbd_data = 3, .kbd_alt_clock = N, .kbd_alt_data = N,
        .dbg_uart_tx = 0, .dbg_uart_rx = N, .dbg_uart_kbd_clock = N,
        .sd_miso = 4, .sd_sck = 6, .sd_mosi = 7, .sd_cs = 5,
        .psram_cs = N, .psram_sck = N, .psram_mosi = N, .psram_miso = N,
        .butter_psram_pins = { 47, 8, 0, N },
        .vga_base = 12, .hdmi_base = 12,
        .nes_clk = 20, .nes_lat = 21, .nes_data = 26, .nes_data2 = N,
        .pwm0 = 10, .pwm1 = 11, .beeper = 9,
        .i2s_data = 9, .i2s_bck = 10, .i2s_lck = 11,
        .latch_595 = 9, .clk_595 = 10, .data_595 = 11, .clk_ay1 = 21, .clk_ay2 = W_AY2(29),
        .pcm5122_i2s_data = N, .pcm5122_i2s_bck = N, .pcm5122_i2s_lck = N,
        .pcm5122_i2c_sda = N, .pcm5122_i2c_scl = N,
        .codec_pwr = N, .amp_shdn = N, .amp_vol = N,
        .midi_tx = 22, .load_wav = 22,
        .tft_cs = 12, .tft_rst = 14, .tft_led = 15, .tft_dc = 16, .tft_data = 18, .tft_clk = 19,
        .id = BOARD_ID_MURM2, .flags = BOARD_F_NESPAD,
    },
    {   // PICO_PC: Olimex RP2040-PICO-PC + Pi Pico 2
        .led = W_LED(25), .kbd_clock = 0, .kbd_data = 1, .kbd_alt_clock = N, .kbd_alt_data = N,
        .dbg_uart_tx = 0, .dbg_uart_rx = N, .dbg_uart_kbd_clock = 10,
        .sd_miso = 4, .sd_sck = 6, .sd_mosi = 7, .sd_cs = 22,
        .psram_cs = N, .psram_sck = N, .psram_mosi = N, .psram_miso = N,
        .butter_psram_pins = { 47, 8, 0, N },
        .vga_base = 12, .hdmi_base = 12,
        .nes_clk = 5, .nes_lat = 9, .nes_data = 20, .nes_data2 = 21,
        .pwm0 = 27, .pwm1 = 28, .beeper = 26,
        .i2s_data = 26, .i2s_bck = 26, .i2s_lck = 26,
        .latch_595 = 26, .clk_595 = 27, .data_595 = 28, .clk_ay1 = 21, .clk_ay2 = W_AY2(29),
        .pcm5122_i2s_data = N, .pcm5122_i2s_bck = N, .pcm5122_i2s_lck = N,
        .pcm5122_i2c_sda = N, .pcm5122_i2c_scl = N,
        .codec_pwr = N, .amp_shdn = N, .amp_vol = N,
        .midi_tx = 26, .load_wav = 5,
        .tft_cs = N, .tft_rst = N, .tft_led = N, .tft_dc = N, .tft_data = N, .tft_clk = N,
        .id = BOARD_ID_PICO_PC, .flags = BOARD_F_NESPAD,
    },
    {   // PICO_DV: Pimoroni Pico DV Demo Base + Pi Pico 2
        .led = W_LED(25), .kbd_clock = 14, .kbd_data = 15, .kbd_alt_clock = N, .kbd_alt_data = N,
        .dbg_uart_tx = 20, .dbg_uart_rx = N, .dbg_uart_kbd_clock = N,
        .sd_miso = 19, .sd_sck = 5, .sd_mosi = 18, .sd_cs = 22,
        .psram_cs = N, .psram_sck = N, .psram_mosi = N, .psram_miso = N,
        .butter_psram_pins = { 47, 0, N },
        .vga_base = 6, .hdmi_base = 6,
        .nes_clk = 8, .nes_lat = 9, .nes_data = 20, .nes_data2 = 21,
        .pwm0 = 26, .pwm1 = 27, .beeper = 28,
        .i2s_data = 26, .i2s_bck = 27, .i2s_lck = 28,
        .latch_595 = 26, .clk_595 = 27, .data_595 = 28, .clk_ay1 = 21, .clk_ay2 = W_AY2(29),
        .pcm5122_i2s_data = N, .pcm5122_i2s_bck = N, .pcm5122_i2s_lck = N,
        .pcm5122_i2c_sda = N, .pcm5122_i2c_scl = N,
        .codec_pwr = N, .amp_shdn = N, .amp_vol = N,
        .midi_tx = 20, .load_wav = 20,
        .tft_cs = N, .tft_rst = N, .tft_led = N, .tft_dc = N, .tft_data = N, .tft_clk = N,
        .id = BOARD_ID_PICO_DV, .flags = BOARD_F_SD_SPI1 | BOARD_F_SD_PIO,
    },
#if !(defined(BOARD_UNIVERSAL_W) && BOARD_UNIVERSAL_W)
    {   // ZERO2: Waveshare RP2350-PiZero
        .led = N, .kbd_clock = 2, .kbd_data = 3, .kbd_alt_clock = 14, .kbd_alt_data = 15,
        .dbg_uart_tx = 20, .dbg_uart_rx = 21, .dbg_uart_kbd_clock = N,
        .sd_miso = 40, .sd_sck = 30, .sd_mosi = 31, .sd_cs = 43,
        .psram_cs = N, .psram_sck = N, .psram_mosi = N, .psram_miso = N,
        .butter_psram_pins = { 47, 0, N },
        .vga_base = 32, .hdmi_base = 32,
        .nes_clk = 4, .nes_lat = 5, .nes_data = 7, .nes_data2 = 8,
        .pwm0 = 10, .pwm1 = 11, .beeper = 12,
        .i2s_data = 10, .i2s_bck = 11, .i2s_lck = 12,
        .latch_595 = 10, .clk_595 = 11, .data_595 = 12, .clk_ay1 = 8, .clk_ay2 = 7,
        .pcm5122_i2s_data = 21, .pcm5122_i2s_bck = 18, .pcm5122_i2s_lck = 19,
        .pcm5122_i2c_sda = 2, .pcm5122_i2c_scl = 3,
        .codec_pwr = N, .amp_shdn = N, .amp_vol = N,
        .midi_tx = 22, .load_wav = 17,
        .tft_cs = N, .tft_rst = N, .tft_led = N, .tft_dc = N, .tft_data = N, .tft_clk = N,
        .id = BOARD_ID_ZERO2, .flags = BOARD_F_SD_SPI1 | BOARD_F_NESPAD,
    },
    {   // PICO_PC2: Olimex RP2350pc (RP2350B on the board). HDMI on HSTX only (clock pair
        // at base+2), ES8311 I2S codec + PWM on the jack, no PS/2 (USB hub), no NES pad,
        // no WAV input, no 595 chain. kbd_data 1 / midi_tx 4 = the per-board fallbacks.
        .led = 25, .kbd_clock = 40, .kbd_data = 1, .kbd_alt_clock = N, .kbd_alt_data = N,
        .dbg_uart_tx = 0, .dbg_uart_rx = N, .dbg_uart_kbd_clock = N,
        .sd_miso = 24, .sd_sck = 10, .sd_mosi = 11, .sd_cs = 9,
        .psram_cs = N, .psram_sck = N, .psram_mosi = N, .psram_miso = N,
        .butter_psram_pins = { 8, N },
        .vga_base = 12, .hdmi_base = 12,
        .nes_clk = N, .nes_lat = N, .nes_data = N, .nes_data2 = N,
        .pwm0 = 27, .pwm1 = 26, .beeper = 26,
        .i2s_data = 31, .i2s_bck = 30, .i2s_lck = 29,
        .latch_595 = N, .clk_595 = N, .data_595 = N, .clk_ay1 = N, .clk_ay2 = N,
        .pcm5122_i2s_data = N, .pcm5122_i2s_bck = N, .pcm5122_i2s_lck = N,
        .pcm5122_i2c_sda = N, .pcm5122_i2c_scl = N,
        .codec_pwr = 22, .amp_shdn = 35, .amp_vol = 34,
        .midi_tx = 4, .load_wav = N,
        .tft_cs = N, .tft_rst = N, .tft_led = N, .tft_dc = N, .tft_data = N, .tft_clk = N,
        .id = BOARD_ID_PICO_PC2, .flags = BOARD_F_SD_SPI1,
    },
    {   // FRUIT_JAM: Adafruit Fruit Jam (RP2350B, 16 MB flash, 8 MB PSRAM on GP47).
        // HDMI-only on HSTX (GP12-19, default MURM2 lane order), HDMI Data Island audio
        // by default + TLV320DAC3100 I2S codec on 3.5 mm jack (Audio > Driver = I2S),
        // dual USB-A hub via PIO-USB (GP1/2, 5V en GP11, UVp2 16 MB .usbovl), microSD on
        // SPI0 (GP34-36/39), no PS/2, no NES pad, no WAV-in.
        .led = N, .kbd_clock = 6, .kbd_data = 7, .kbd_alt_clock = N, .kbd_alt_data = N,
        .dbg_uart_tx = 44, .dbg_uart_rx = N, .dbg_uart_kbd_clock = N,
        .sd_miso = 36, .sd_sck = 34, .sd_mosi = 35, .sd_cs = 39,
        .psram_cs = N, .psram_sck = N, .psram_mosi = N, .psram_miso = N,
        .butter_psram_pins = { 47, N },
        .vga_base = 12, .hdmi_base = 12,
        .nes_clk = N, .nes_lat = N, .nes_data = N, .nes_data2 = N,
        .pwm0 = 42, .pwm1 = 43, .beeper = 42,
        .i2s_data = 24, .i2s_bck = 26, .i2s_lck = 27,
        .latch_595 = N, .clk_595 = N, .data_595 = N, .clk_ay1 = N, .clk_ay2 = N,
        .pcm5122_i2s_data = N, .pcm5122_i2s_bck = N, .pcm5122_i2s_lck = N,
        .pcm5122_i2c_sda = N, .pcm5122_i2c_scl = N,
        .codec_pwr = N, .amp_shdn = N, .amp_vol = N,
        .midi_tx = 8, .load_wav = N,
        .tft_cs = N, .tft_rst = N, .tft_led = N, .tft_dc = N, .tft_data = N, .tft_clk = N,
        .id = BOARD_ID_FRUIT_JAM, .flags = 0,
    },
#endif
};

#if defined(BOARD_UNIVERSAL_W) && BOARD_UNIVERSAL_W
// The Waveshare RP2350B-Plus-W module (*p2ws): radio on GPIO36-39, LED on GPIO23, and
// the header positions a Pico calls GP26/27/28 carry GPIO40/41/42 (W_HDR26..28 in
// cmake/board-pins.cmake). MURM1's carrier PIO SPI PSRAM is not used (M1_PSRAM_DEFS,
// MURM_WS). Checked field by field against the *p2ws images (board_table_check.py).
static const board_desc_t s_boards_ws[] = {
    {   // MURM1 + Waveshare RP2350B-Plus-W
        .led = 23, .kbd_clock = 0, .kbd_data = 1, .kbd_alt_clock = N, .kbd_alt_data = N,
        .dbg_uart_tx = 0, .dbg_uart_rx = N, .dbg_uart_kbd_clock = 16,
        .sd_miso = 4, .sd_sck = 2, .sd_mosi = 3, .sd_cs = 5,
        .psram_cs = N, .psram_sck = N, .psram_mosi = N, .psram_miso = N,
        .butter_psram_pins = { 47, 19, N },
        .vga_base = 6, .hdmi_base = 6,
        .nes_clk = 14, .nes_lat = 15, .nes_data = 16, .nes_data2 = N,
        .pwm0 = 40, .pwm1 = 41, .beeper = 42,
        .i2s_data = 40, .i2s_bck = 41, .i2s_lck = 42,
        .latch_595 = 40, .clk_595 = 41, .data_595 = 42, .clk_ay1 = 21, .clk_ay2 = N,
        .pcm5122_i2s_data = N, .pcm5122_i2s_bck = N, .pcm5122_i2s_lck = N,
        .pcm5122_i2c_sda = N, .pcm5122_i2c_scl = N,
        .codec_pwr = N, .amp_shdn = N, .amp_vol = N,
        .midi_tx = 22, .load_wav = 22,
        .tft_cs = 6, .tft_rst = 8, .tft_led = 9, .tft_dc = 10, .tft_data = 12, .tft_clk = 13,
        .id = BOARD_ID_MURM1, .flags = BOARD_F_NESPAD | BOARD_F_WS,
    },
    {   // MURM2 + Waveshare RP2350B-Plus-W
        .led = 23, .kbd_clock = 2, .kbd_data = 3, .kbd_alt_clock = N, .kbd_alt_data = N,
        .dbg_uart_tx = 0, .dbg_uart_rx = N, .dbg_uart_kbd_clock = N,
        .sd_miso = 4, .sd_sck = 6, .sd_mosi = 7, .sd_cs = 5,
        .psram_cs = N, .psram_sck = N, .psram_mosi = N, .psram_miso = N,
        .butter_psram_pins = { 47, 8, 0, N },
        .vga_base = 12, .hdmi_base = 12,
        .nes_clk = 20, .nes_lat = 21, .nes_data = 40, .nes_data2 = N,
        .pwm0 = 10, .pwm1 = 11, .beeper = 9,
        .i2s_data = 9, .i2s_bck = 10, .i2s_lck = 11,
        .latch_595 = 9, .clk_595 = 10, .data_595 = 11, .clk_ay1 = 21, .clk_ay2 = N,
        .pcm5122_i2s_data = N, .pcm5122_i2s_bck = N, .pcm5122_i2s_lck = N,
        .pcm5122_i2c_sda = N, .pcm5122_i2c_scl = N,
        .codec_pwr = N, .amp_shdn = N, .amp_vol = N,
        .midi_tx = 22, .load_wav = 22,
        .tft_cs = 12, .tft_rst = 14, .tft_led = 15, .tft_dc = 16, .tft_data = 18, .tft_clk = 19,
        .id = BOARD_ID_MURM2, .flags = BOARD_F_NESPAD | BOARD_F_WS,
    },
    {   // PICO_PC + Waveshare RP2350B-Plus-W
        .led = 23, .kbd_clock = 0, .kbd_data = 1, .kbd_alt_clock = N, .kbd_alt_data = N,
        .dbg_uart_tx = 0, .dbg_uart_rx = N, .dbg_uart_kbd_clock = 10,
        .sd_miso = 4, .sd_sck = 6, .sd_mosi = 7, .sd_cs = 22,
        .psram_cs = N, .psram_sck = N, .psram_mosi = N, .psram_miso = N,
        .butter_psram_pins = { 47, 8, 0, N },
        .vga_base = 12, .hdmi_base = 12,
        .nes_clk = 5, .nes_lat = 9, .nes_data = 20, .nes_data2 = 21,
        .pwm0 = 41, .pwm1 = 42, .beeper = 40,
        .i2s_data = 40, .i2s_bck = 40, .i2s_lck = 40,
        .latch_595 = 40, .clk_595 = 41, .data_595 = 42, .clk_ay1 = 21, .clk_ay2 = N,
        .pcm5122_i2s_data = N, .pcm5122_i2s_bck = N, .pcm5122_i2s_lck = N,
        .pcm5122_i2c_sda = N, .pcm5122_i2c_scl = N,
        .codec_pwr = N, .amp_shdn = N, .amp_vol = N,
        .midi_tx = 40, .load_wav = 5,
        .tft_cs = N, .tft_rst = N, .tft_led = N, .tft_dc = N, .tft_data = N, .tft_clk = N,
        .id = BOARD_ID_PICO_PC, .flags = BOARD_F_NESPAD | BOARD_F_WS,
    },
    {   // PICO_DV + Waveshare RP2350B-Plus-W
        .led = 23, .kbd_clock = 14, .kbd_data = 15, .kbd_alt_clock = N, .kbd_alt_data = N,
        .dbg_uart_tx = 20, .dbg_uart_rx = N, .dbg_uart_kbd_clock = N,
        .sd_miso = 19, .sd_sck = 5, .sd_mosi = 18, .sd_cs = 22,
        .psram_cs = N, .psram_sck = N, .psram_mosi = N, .psram_miso = N,
        .butter_psram_pins = { 47, 0, N },
        .vga_base = 6, .hdmi_base = 6,
        .nes_clk = 8, .nes_lat = 9, .nes_data = 20, .nes_data2 = 21,
        .pwm0 = 40, .pwm1 = 41, .beeper = 42,
        .i2s_data = 40, .i2s_bck = 41, .i2s_lck = 42,
        .latch_595 = 40, .clk_595 = 41, .data_595 = 42, .clk_ay1 = 21, .clk_ay2 = N,
        .pcm5122_i2s_data = N, .pcm5122_i2s_bck = N, .pcm5122_i2s_lck = N,
        .pcm5122_i2c_sda = N, .pcm5122_i2c_scl = N,
        .codec_pwr = N, .amp_shdn = N, .amp_vol = N,
        .midi_tx = 20, .load_wav = 20,
        .tft_cs = N, .tft_rst = N, .tft_led = N, .tft_dc = N, .tft_data = N, .tft_clk = N,
        .id = BOARD_ID_PICO_DV, .flags = BOARD_F_SD_SPI1 | BOARD_F_SD_PIO | BOARD_F_WS,
    },
};
#endif
#undef N
#undef W_LED
#undef W_AY2

// Until board_select(): the MURM2 row is copied in at the top of main() anyway, this
// only keeps a pre-main reader off GPIO 0 (every pin "none", like a board without).
board_desc_t __scratch_x("board_desc") g_board = {
    .led = BOARD_PIN_NONE, .kbd_clock = BOARD_PIN_NONE, .kbd_data = BOARD_PIN_NONE,
    .id = BOARD_ID_NONE,
};

const board_desc_t* board_table_row(unsigned id) {
#if defined(BOARD_UNIVERSAL_W) && BOARD_UNIVERSAL_W
    if (s_module == BOARD_MODULE_WS) {
        for (unsigned i = 0; i < sizeof(s_boards_ws) / sizeof(s_boards_ws[0]); i++)
            if (s_boards_ws[i].id == id) return &s_boards_ws[i];
        return 0;
    }
#endif
    for (unsigned i = 0; i < sizeof(s_boards) / sizeof(s_boards[0]); i++)
        if (s_boards[i].id == id) return &s_boards[i];
    return 0;
}

void board_apply(unsigned id) {
    const board_desc_t* row = board_table_row(id);
    if (!row) row = board_table_row(BOARD_ID_MURM2);
    memcpy(&g_board, row, sizeof g_board);
}

#endif // BOARD_UNIVERSAL

// Every value must fit the uint8_t field; the defines are small integers or 255.
#ifdef BUTTER_PSRAM_PINS
_Static_assert(sizeof((uint8_t[]){ BUTTER_PSRAM_PINS }) < sizeof(g_board.butter_psram_pins),
               "BUTTER_PSRAM_PINS: more candidates than board_desc_t.butter_psram_pins holds");
#endif
