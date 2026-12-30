// TLV320DAC3100 codec init for Adafruit Fruit Jam — see tlv320dac3100_init.h
// for wiring and clocking details (slave 16-bit I2S Philips, PLL from BCLK,
// 3.5 mm stereo headphone output HPL/HPR only, Class-D speaker off).

#include <hardware/i2c.h>
#include <hardware/gpio.h>
#include <pico/time.h>
#include "tlv320dac3100_init.h"

#define TLV320_I2C_ADDR         0x18

// Page select register (present on every page)
#define TLV320_REG_PAGE_CTRL    0x00

// Page 0 registers (clocking, serial interface, DAC path & digital volume)
#define TLV320_P0_SW_RESET      0x01
#define TLV320_P0_CLK_MUX       0x04
#define TLV320_P0_PLL_PR        0x05
#define TLV320_P0_PLL_J         0x06
#define TLV320_P0_PLL_D_MSB     0x07
#define TLV320_P0_PLL_D_LSB     0x08
#define TLV320_P0_NDAC          0x0B
#define TLV320_P0_MDAC          0x0C
#define TLV320_P0_DOSR_MSB      0x0D
#define TLV320_P0_DOSR_LSB      0x0E
#define TLV320_P0_IFACE_CTRL1   0x1B
#define TLV320_P0_DAC_PRB       0x3C
#define TLV320_P0_DAC_SETUP     0x3F
#define TLV320_P0_DAC_VOL_CTRL  0x40
#define TLV320_P0_DAC_LVOL      0x41
#define TLV320_P0_DAC_RVOL      0x42

// Page 1 registers (analog output drivers, depop, routing & gains)
#define TLV320_P1_HP_DRIVERS    0x1F
#define TLV320_P1_SPK_AMP       0x20
#define TLV320_P1_HP_POP        0x21
#define TLV320_P1_DAC_MIX_ROUTE 0x23
#define TLV320_P1_HPL_AVOL      0x24
#define TLV320_P1_HPR_AVOL      0x25
#define TLV320_P1_HPL_DRV       0x28
#define TLV320_P1_HPR_DRV       0x29

static i2c_inst_t *tlv320_i2c = NULL;
static bool tlv320_is_ready = false;
static uint8_t tlv320_cur_page = 0xFF;
static uint8_t tlv320_last_vol = 0xFF;

uint8_t tlv320_last_rb_reg = 0, tlv320_last_rb_val = 0;

static i2c_inst_t *get_i2c_inst(uint sda_pin) {
    // Even GPIO pairs (0/1, 4/5, ..., 20/21) -> i2c0.
    return ((sda_pin >> 1) & 1) ? i2c1 : i2c0;
}

static bool tlv320_write_raw(uint8_t reg, uint8_t val) {
    const uint8_t buf[2] = { reg, val };
    return i2c_write_blocking(tlv320_i2c, TLV320_I2C_ADDR, buf, 2, false) == 2;
}

static bool tlv320_read_raw(uint8_t reg, uint8_t *val) {
    if (i2c_write_blocking(tlv320_i2c, TLV320_I2C_ADDR, &reg, 1, true) != 1)
        return false;
    return i2c_read_blocking(tlv320_i2c, TLV320_I2C_ADDR, val, 1, false) == 1;
}

static bool tlv320_select_page(uint8_t page) {
    if (tlv320_cur_page == page) return true;
    if (!tlv320_write_raw(TLV320_REG_PAGE_CTRL, page)) return false;
    tlv320_cur_page = page;
    return true;
}

static bool tlv320_write_reg(uint8_t page, uint8_t reg, uint8_t val) {
    if (!tlv320_select_page(page)) return false;
    return tlv320_write_raw(reg, val);
}

static bool tlv320_read_reg(uint8_t page, uint8_t reg, uint8_t *val) {
    if (!tlv320_select_page(page)) return false;
    return tlv320_read_raw(reg, val);
}

// Two clean ACKs before touching registers (matches es8311_init.c / pcm5122_init.c).
static bool tlv320_probe(void) {
    uint8_t rxdata;
    for (int i = 0; i < 2; ++i) {
        if (i2c_read_timeout_us(tlv320_i2c, TLV320_I2C_ADDR, &rxdata, 1, false, 5000) < 0)
            return false;
    }
    return true;
}

static void tlv320_i2c_setup(uint sda_pin, uint scl_pin) {
    tlv320_i2c = get_i2c_inst(sda_pin);
    i2c_init(tlv320_i2c, 100000);
    gpio_set_function(sda_pin, GPIO_FUNC_I2C);
    gpio_set_function(scl_pin, GPIO_FUNC_I2C);
    gpio_pull_up(sda_pin);
    gpio_pull_up(scl_pin);
}

int tlv320_init(uint sda_pin, uint scl_pin, uint rst_pin) {
    // init_sound() re-runs on every machine reset / arch switch. Once the codec
    // is configured, keep it running — avoids a depop cycle and never pulses
    // shared PERIPH_RESET (GP22, also wired to the ESP32-C6) mid-session.
    if (tlv320_is_ready) return 0;

    tlv320_cur_page = 0xFF;
    tlv320_last_vol = 0xFF;
    tlv320_last_rb_reg = 0;
    tlv320_last_rb_val = 0;

    if (!tlv320_i2c) {
        tlv320_i2c_setup(sda_pin, scl_pin);
    }

    // Probe before touching PERIPH_RESET (GP22): if the DAC already ACKs (board
    // pull-up or ESP32-C6 init already released GP22), rely on the codec's own
    // I2C soft reset so the ESP32-C6 is not disturbed. Only pulse GP22 if the
    // codec is unresponsive (held in reset).
    if (!tlv320_probe()) {
        if (rst_pin < 48) {
            gpio_init(rst_pin);
            gpio_set_dir(rst_pin, GPIO_OUT);
            gpio_put(rst_pin, 0);
            sleep_ms(10);
            gpio_put(rst_pin, 1);
            sleep_ms(20);
        }
        if (!tlv320_probe()) {
            return -1;
        }
    }

    // ---- Page 0: software reset ----
    if (!tlv320_write_reg(0, TLV320_P0_SW_RESET, 0x01)) return -1;
    sleep_ms(10);
    tlv320_cur_page = 0;

    // ---- Page 0: clock tree (PLL clocked directly from BCLK, no MCLK pin) ----
    // These dividers are for 31250 / 31500 Hz only (every machine's rate today):
    // PLL_CLK = 3072 * fs must stay inside 80..110 MHz, so 44100 or 48000 Hz
    // would put the PLL out of range and the codec would go silent.
    // Standard 32-BCLK I2S frame -> BCLK = 32 * fs (1.000 MHz @ 31250 Hz,
    // 1.008 MHz @ 31500 Hz). Both sit cleanly inside the D=0 PLL input window
    // (512 kHz .. 20 MHz) with P=1:
    //   PLL_CLK     = BCLK * R * J / P = BCLK * 2 * 48 / 1 = 96.000 / 96.768 MHz (80..110 MHz)
    //   DAC_CLK     = PLL_CLK / NDAC   = 96.000 / 4        = 24.000 / 24.192 MHz (<= 49 MHz)
    //   DAC_MOD_CLK = DAC_CLK / MDAC   = 24.000 / 6        =  4.000 /  4.032 MHz (<= 6.758 MHz)
    //   DAC_fs      = DAC_MOD_CLK / DOSR = 4.000 MHz / 128 = 31250 / 31500 Hz exact.
    if (!tlv320_write_reg(0, TLV320_P0_CLK_MUX,   0x07)) return -1; // PLL_CLKIN=BCLK, CODEC_CLKIN=PLL
    if (!tlv320_write_reg(0, TLV320_P0_PLL_PR,    0x92)) return -1; // PLL on, P=1, R=2
    if (!tlv320_write_reg(0, TLV320_P0_PLL_J,     0x30)) return -1; // J=48
    if (!tlv320_write_reg(0, TLV320_P0_PLL_D_MSB, 0x00)) return -1; // D=0
    if (!tlv320_write_reg(0, TLV320_P0_PLL_D_LSB, 0x00)) return -1;
    if (!tlv320_write_reg(0, TLV320_P0_NDAC,      0x84)) return -1; // NDAC=4, powered up
    if (!tlv320_write_reg(0, TLV320_P0_MDAC,      0x86)) return -1; // MDAC=6, powered up
    if (!tlv320_write_reg(0, TLV320_P0_DOSR_MSB,  0x00)) return -1;
    if (!tlv320_write_reg(0, TLV320_P0_DOSR_LSB,  0x80)) return -1; // DOSR=128

    // ---- Page 0: serial port & processing block ----
    // I2S Philips, 16-bit word length, BCLK & WCLK inputs (slave mode).
    if (!tlv320_write_reg(0, TLV320_P0_IFACE_CTRL1, 0x00)) return -1;
    // PRB_P1: standard stereo playback with Filter A (RC=8, MDAC*DOSR=768 >= 256).
    if (!tlv320_write_reg(0, TLV320_P0_DAC_PRB,     0x01)) return -1;

    // ---- Page 1: headphone (3.5 mm jack) analog path, Class-D speaker OFF ----
    if (!tlv320_write_reg(1, TLV320_P1_SPK_AMP,       0x06)) return -1; // Class-D speaker powered down
    if (!tlv320_write_reg(1, TLV320_P1_HP_DRIVERS,    0x02)) return -1; // CM=1.35V, short-circuit shutdown, HP off
    if (!tlv320_write_reg(1, TLV320_P1_HP_POP,        0x3E)) return -1; // depop: 304 ms power-on, 3.9 ms ramp
    if (!tlv320_write_reg(1, TLV320_P1_DAC_MIX_ROUTE, 0x44)) return -1; // DAC_L->left mixer, DAC_R->right mixer
    if (!tlv320_write_reg(1, TLV320_P1_HPL_AVOL,      0x80)) return -1; // route left analog vol to HPL, 0 dB
    if (!tlv320_write_reg(1, TLV320_P1_HPR_AVOL,      0x80)) return -1; // route right analog vol to HPR, 0 dB
    if (!tlv320_write_reg(1, TLV320_P1_HPL_DRV,       0x06)) return -1; // HPL 0 dB, unmuted
    if (!tlv320_write_reg(1, TLV320_P1_HPR_DRV,       0x06)) return -1; // HPR 0 dB, unmuted
    if (!tlv320_write_reg(1, TLV320_P1_HP_DRIVERS,    0xC2)) return -1; // power up HPL & HPR drivers

    // ---- Page 0: power up DACs, moderate initial volume, unmute ----
    // DAC_L & DAC_R on, L->L, R->R, soft-stepping 1 step per sample.
    if (!tlv320_write_reg(0, TLV320_P0_DAC_SETUP,    0xD4)) return -1;
    // -20 dB (0xD8 = -40 * 0.5 dB) until the host volume lands via i2s_volume().
    if (!tlv320_write_reg(0, TLV320_P0_DAC_LVOL,     0xD8)) return -1;
    if (!tlv320_write_reg(0, TLV320_P0_DAC_RVOL,     0xD8)) return -1;
    if (!tlv320_write_reg(0, TLV320_P0_DAC_VOL_CTRL, 0x00)) return -1; // unmute L & R, independent

    // ---- Readback check: Page 0 clocking, I2S interface, DAC path ----
    static const struct { uint8_t reg; uint8_t want; } check_regs[] = {
        { TLV320_P0_CLK_MUX,      0x07 },
        { TLV320_P0_PLL_PR,       0x92 },
        { TLV320_P0_PLL_J,        0x30 },
        { TLV320_P0_NDAC,         0x84 },
        { TLV320_P0_MDAC,         0x86 },
        { TLV320_P0_DOSR_LSB,     0x80 },
        { TLV320_P0_IFACE_CTRL1,  0x00 },
        { TLV320_P0_DAC_SETUP,    0xD4 },
        { TLV320_P0_DAC_LVOL,     0xD8 },
    };
    for (unsigned i = 0; i < sizeof(check_regs) / sizeof(check_regs[0]); ++i) {
        uint8_t rb;
        if (!tlv320_read_reg(0, check_regs[i].reg, &rb)) return -1;
        if (rb != check_regs[i].want) {
            tlv320_last_rb_reg = check_regs[i].reg;
            tlv320_last_rb_val = rb;
            return -2;
        }
    }

    tlv320_is_ready = true;
    return 0;
}

void tlv320_set_dac_volume(uint8_t volume) {
    if (!tlv320_is_ready) return;
    if (volume > 16) volume = 16;
    if (volume == tlv320_last_vol) return;
    tlv320_last_vol = volume;
    if (volume == 16) {
        tlv320_write_reg(0, TLV320_P0_DAC_VOL_CTRL, 0x0C); // mute L & R DAC
        tlv320_write_reg(0, TLV320_P0_DAC_LVOL,     0x81); // -63.5 dB
        tlv320_write_reg(0, TLV320_P0_DAC_RVOL,     0x81);
        return;
    }
    // 0.5 dB/step signed 2's complement: 0 -> 0 dB, 15 -> -60 dB (4 dB/step).
    // Never hits reserved 0x80 (-128).
    const int steps = -(int)volume * 8;
    const uint8_t reg = (uint8_t)(int8_t)(steps < -127 ? -127 : steps);
    tlv320_write_reg(0, TLV320_P0_DAC_LVOL,     reg);
    tlv320_write_reg(0, TLV320_P0_DAC_RVOL,     reg);
    tlv320_write_reg(0, TLV320_P0_DAC_VOL_CTRL, 0x00); // unmute L & R
}

bool tlv320_ready(void) {
    return tlv320_is_ready;
}
