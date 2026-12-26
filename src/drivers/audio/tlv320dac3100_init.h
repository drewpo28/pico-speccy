// TLV320DAC3100 low-power stereo audio DAC — bare-metal init for Adafruit Fruit Jam.
//
// Register map and init sequence follow the TI TLV320DAC3100 datasheet (SLAS667):
//   - I2C control at 7-bit address 0x18 (GP20 SDA / GP21 SCL, I2C0)
//   - Hardware active-low reset on PERIPH_RESET (GP22, shared with ESP32-C6)
//   - Host is I2S MASTER (PIO1, standard audio_i2s 32-BCLK frame: DIN=GP24,
//     BCLK=GP26, LRCK=GP27); codec runs in SLAVE mode, 16-bit I2S Philips
//   - NO MCLK pin driven: internal PLL clocks directly from BCLK (1.000 MHz @
//     31250 Hz / 50 Hz, 1.008 MHz @ 31500 Hz / 60 Hz) -> 96 MHz PLL ->
//     NDAC=4, MDAC=6, DOSR=128 -> exact fs for both 50 Hz and 60 Hz modes
//   - v1 output: 3.5 mm stereo headphone jack (HPL/HPR) only; onboard mono
//     Class-D speaker amplifier stays powered down
#pragma once
#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stdint.h>
#include <hardware/gpio.h>

// Full TLV320DAC3100 initialization via I2C (addr 0x18): idempotent once ready
// (safe across machine-reset init_sound() calls); probes first and only pulses
// shared active-low rst_pin (if < 48) when the codec does not ACK yet, then
// runs I2C soft reset, BCLK-fed PLL, 16-bit I2S Philips slave, DAC + HPL/HPR
// headphone drivers powered up with depop, Class-D speaker off, moderate
// initial volume.
// Returns 0 on success, -1 if the codec does not ACK / I2C fails, -2 if the
// post-init register readback mismatches (logged by the caller).
int tlv320_init(uint sda_pin, uint scl_pin, uint rst_pin);

// DAC digital volume (Page 0 regs 0x41/0x42 + mute in 0x40). volume follows the
// firmware scale used by i2s_volume(): 0 = loudest (0 dB), 16 = muted. No-op
// until tlv320_init() has succeeded.
void tlv320_set_dac_volume(uint8_t volume);

// True once tlv320_init() completed the register readback successfully.
bool tlv320_ready(void);

// First failing readback after a non-zero tlv320_init() return: register
// address (Page 0) and the value read. Zero/zero on the happy path.
extern uint8_t tlv320_last_rb_reg, tlv320_last_rb_val;

#ifdef __cplusplus
}
#endif
