// g_board, filled from this build's cmake/board-pins.cmake defines (BoardDesc.h).
// A field whose define this board does not have is BOARD_PIN_NONE, except where the
// code that read the define used to supply its own fallback (kept here, noted).

#include "BoardDesc.h"
#include "pico.h"           // __scratch_x (host: host/include/pico_host.h)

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
};

// Every value must fit the uint8_t field; the defines are small integers or 255.
#ifdef BUTTER_PSRAM_PINS
_Static_assert(sizeof((uint8_t[]){ BUTTER_PSRAM_PINS }) < sizeof(g_board.butter_psram_pins),
               "BUTTER_PSRAM_PINS: more candidates than board_desc_t.butter_psram_pins holds");
#endif
