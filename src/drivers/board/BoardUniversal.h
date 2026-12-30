#pragma once

// The universal image's board "defines" (cmake/board-pins.cmake, UNIVERSAL arm):
// force-included into every C/C++ file of that image only (CMakeLists.txt).
//
// Every pin macro a per-board image gets from CMake reads g_board here, so a use the
// conversion to g_board missed still compiles to the runtime value. A macro used in
// an `#if` expression fails to compile instead ('.' is not valid there), which is
// how the remaining compile-time pin comparisons are found.
//
// Presence switches are ON (USE_NESPAD, PSRAM, SDCARD_PIO, PCM5122_*, KBD_ALT_*):
// the code is in, and each site asks g_board (pin 255, BOARD_F_*) or BOARD_IS()
// whether this carrier has the part.

#include "BoardDesc.h"

#define KBD_CLOCK_PIN           (g_board.kbd_clock)
#define KBD_DATA_PIN            (g_board.kbd_data)
#define KBD_ALT_CLOCK_PIN       (g_board.kbd_alt_clock)
#define KBD_ALT_DATA_PIN        (g_board.kbd_alt_data)
#define DBG_UART_TX_PIN         (g_board.dbg_uart_tx)
#define DBG_UART_RX_PIN         (g_board.dbg_uart_rx)
#define DBG_UART_KBD_CLOCK_PIN  (g_board.dbg_uart_kbd_clock)
#define LOAD_WAV_PIO            (g_board.load_wav)

#define PCM5122_I2S_DATA        (g_board.pcm5122_i2s_data)
#define PCM5122_I2S_BCK         (g_board.pcm5122_i2s_bck)
#define PCM5122_I2S_LCK         (g_board.pcm5122_i2s_lck)
#define PCM5122_I2C_SDA         (g_board.pcm5122_i2c_sda)
#define PCM5122_I2C_SCL         (g_board.pcm5122_i2c_scl)

#define CLK_AY_PIN1             (g_board.clk_ay1)
#define CLK_AY_PIN2             (g_board.clk_ay2)
#define LATCH_595_PIN           (g_board.latch_595)
#define CLK_595_PIN             (g_board.clk_595)
#define DATA_595_PIN            (g_board.data_595)
#define I2S_DATA_PIO            (g_board.i2s_data)
#define I2S_BCK_PIO             (g_board.i2s_bck)
#define I2S_LCK_PIO             (g_board.i2s_lck)
#define BEEPER_PIN              (g_board.beeper)
#define PWM_PIN0                (g_board.pwm0)
#define PWM_PIN1                (g_board.pwm1)
#define MIDI_TX_PIN             (g_board.midi_tx)

// SD: SPI0 / SPI1 hardware, or the PIO SPI driver (PICO_DV), by g_board.flags
#define SDCARD_SPI_BUS          (board_sd_spi())
#define SDCARD_PIN_SPI0_CS      (g_board.sd_cs)
#define SDCARD_PIN_SPI0_SCK     (g_board.sd_sck)
#define SDCARD_PIN_SPI0_MOSI    (g_board.sd_mosi)
#define SDCARD_PIN_SPI0_MISO    (g_board.sd_miso)
#define SDCARD_PIO              pio1
#define SDCARD_PIO_SM           0

// MURM1's PIO SPI PSRAM: compiled in, init_psram() skips it where psram_cs is 255
#define PSRAM 1
#define PSRAM_SPINLOCK          1
#define PSRAM_ASYNC             1
#define PSRAM_MAX_SCK_MHZ       63
#define PSRAM_PIN_CS            (g_board.psram_cs)
#define PSRAM_PIN_SCK           (g_board.psram_sck)
#define PSRAM_PIN_MOSI          (g_board.psram_mosi)
#define PSRAM_PIN_MISO          (g_board.psram_miso)

#define USE_NESPAD 1
#define NES_GPIO_CLK            (g_board.nes_clk)
#define NES_GPIO_LAT            (g_board.nes_lat)
#define NES_GPIO_DATA           (g_board.nes_data)
#define NES_GPIO_DATA2          (g_board.nes_data2)

#define VGA_BASE_PIN            (g_board.vga_base)
#define HDMI_BASE_PIN           (g_board.hdmi_base)

// PICO_PC2's ES8311 control bus (I2C0) and its 64-BCLK I2S frame. Only read on that
// board: every use sits behind BOARD_IS(PICO_PC2) (pwm_audio.cpp, audio.c), and
// es8311_init.c only runs there.
#define CODEC_I2C_SDA           32
#define CODEC_I2C_SCL           33
#define PICO_PC2_I2S_64FS       1

// FRUIT_JAM's TLV320DAC3100 control bus (I2C0) and shared PERIPH_RESET pin.
// Only read behind BOARD_IS(FRUIT_JAM) (pwm_audio.cpp).
#define TLV320_I2C_SDA          20
#define TLV320_I2C_SCL          21
#define TLV320_RST_PIN          22

// FRUIT_JAM's onboard ESP32-C6 (nina-fw / AirLift) on SPI1. Only read behind
// BOARD_IS(FRUIT_JAM) (AirliftSpi.cpp / AirliftNet.cpp).
#define AIRLIFT_SPI_PORT        spi1
#define AIRLIFT_MISO_PIN        28
#define AIRLIFT_SCK_PIN         30
#define AIRLIFT_MOSI_PIN        31
#define AIRLIFT_CS_PIN          46
#define AIRLIFT_BUSY_PIN        3
#define AIRLIFT_RST_PIN         22
