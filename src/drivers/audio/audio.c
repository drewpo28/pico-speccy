/**
 * MIT License
 *
 * Copyright (c) 2022 Vincent Mistler
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to
 * deal in the Software without restriction, including without limitation the
 * rights to use, copy, modify, merge, publish, distribute, sublicense, and/or
 * sell copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */

#ifndef PWM_PIN0
#define PWM_PIN0 (AUDIO_PWM_PIN&0xfe)
#endif
#ifndef PWM_PIN1
#define PWM_PIN1 (PWM_PIN0+1)
#endif

#include <hardware/pwm.h>
#include "BoardDesc.h"
#include <hardware/clocks.h>

#include "audio.h"
#if BOARD_MAY(PICO_PC2)
#include "es8311_init.h"
#endif
#if BOARD_MAY(FRUIT_JAM)
#include "tlv320dac3100_init.h"
#endif

// PICO_PC2's I2S: LRCK below BCLK (the swapped side-set program) and the 64-BCLK
// frame. Compile-time in a per-board image, the board's in the universal one.
#if BOARD_UNIVERSAL
#define I2S_LRCK_LOW_RT  BOARD_IS(PICO_PC2)
#define I2S_64FS_RT      BOARD_IS(PICO_PC2)
#else
#ifdef I2S_LRCK_BELOW_BCK
#define I2S_LRCK_LOW_RT  1
#else
#define I2S_LRCK_LOW_RT  0
#endif
#ifdef PICO_PC2_I2S_64FS
#define I2S_64FS_RT      1
#else
#define I2S_64FS_RT      0
#endif
#endif

/**
 * Initialize the I2S driver. Must be called before calling i2s_write or i2s_dma_write
 * i2s_config: I2S context obtained by i2s_get_default_config()
 */
void i2s_init(i2s_config_t *i2s_config) {
    if (is_i2s_enabled) {
        // Derive the pad function from the block we were actually given — this
        // used to be a hardcoded GPIO_FUNC_PIO1 with a TODO beside it, which
        // silently routed the pads to pio1 no matter what .pio said. MURM_WS and
        // PICO_DV_WS run I2S on pio0 (their audio sits on GPIO40/41/42, above
        // pio1's gpio_base 0 window), so the wrong constant there would be three
        // dead pins.
        uint8_t func = GPIO_FUNC_PIO1;
        if (i2s_config->pio == pio0) func = GPIO_FUNC_PIO0;
#if NUM_PIOS > 2
        else if (i2s_config->pio == pio2) func = GPIO_FUNC_PIO2;
#endif
        // An RP2350 PIO block reaches 32 consecutive GPIOs from its gpio_base
        // (0 or 16); audio above GPIO31 needs the window moved up. Pin numbers
        // stay absolute: with PICO_RP2350A 0 the SDK defaults
        // PICO_PIO_USE_GPIO_BASE to 1, and sm_config_/pio_gpio_init then take
        // real 0-47 pin numbers. Same shape as hdmi_init() on ZERO2.
        uint8_t max_pin = i2s_config->data_pin;
        if (i2s_config->bck_pin > max_pin) max_pin = i2s_config->bck_pin;
        if (i2s_config->lck_pin > max_pin) max_pin = i2s_config->lck_pin;
        if (max_pin >= 32) pio_set_gpio_base(i2s_config->pio, 16);

        gpio_set_function(i2s_config->data_pin, func);
        gpio_set_function(i2s_config->bck_pin, func);
        gpio_set_function(i2s_config->lck_pin, func);
        
        i2s_config->sm = pio_claim_unused_sm(i2s_config->pio, true);

        /* Set PIO clock */
        // clkdiv in 1/256: a 32-BCLK frame is 64 PIO cycles. PICO_PC2 (I2S_64FS_RT)
        // has a 64-BCLK frame = 128 cycles, so half of it: 63.0 at 252 MHz, 94.5 at
        // 378, 126.0 at 504 (PIO 4 MHz, BCLK 2 MHz = 64 x fs, LRCK 31250 Hz).
        uint32_t system_clock_frequency = clock_get_hz(clk_sys);
        uint32_t divider = system_clock_frequency * 4 / i2s_config->sample_freq; // avoid arithmetic overflow

        #ifdef I2S_CS4334
        i2s_config->program_offset = pio_add_program(i2s_config->pio, &audio_i2s_cs4334_program);
        audio_i2s_cs4334_program_init(i2s_config->pio, i2s_config->sm , offset, i2s_config->data_pin , i2s_config->bck_pin);
        divider >>= 3;
        #else
        if (I2S_LRCK_LOW_RT) {
            // PICO_PC2: LRCK(GP29) sits BELOW BCLK(GP30), so the standard
            // audio_i2s program (side-set base = BCK) would put LRCK on GP31 —
            // the codec's DATA pin. Load the swapped-side-set program instead and
            // base the side-set on the LRCK pin: bit0=LRCK(29), bit1=BCLK(30).
            if (I2S_64FS_RT) {
                // standard 64-BCLK frame (16 data + 16 idle BCLK per half-frame),
                // BCLK 2 MHz = 64 x fs. Same pin mapping and side-set swap, only
                // the program body and the clock divider differ.
                i2s_config->program_offset = pio_add_program(i2s_config->pio, &audio_i2s_lrck_low_64fs_program);
                audio_i2s_lrck_low_64fs_program_init(i2s_config->pio, i2s_config->sm, i2s_config->program_offset,
                                                     i2s_config->data_pin, i2s_config->lck_pin);
            } else {
                i2s_config->program_offset = pio_add_program(i2s_config->pio, &audio_i2s_lrck_low_program);
                audio_i2s_lrck_low_program_init(i2s_config->pio, i2s_config->sm, i2s_config->program_offset,
                                                i2s_config->data_pin, i2s_config->lck_pin);
            }
        } else {
            i2s_config->program_offset = pio_add_program(i2s_config->pio, &audio_i2s_program);
            audio_i2s_program_init(i2s_config->pio, i2s_config->sm , i2s_config->program_offset, i2s_config->data_pin , i2s_config->bck_pin);
        }
        #endif

        if (I2S_64FS_RT) divider >>= 1;
        pio_sm_set_clkdiv_int_frac(i2s_config->pio, i2s_config->sm , divider >> 8u, divider & 0xffu);

        pio_sm_set_enabled(i2s_config->pio, i2s_config->sm, false);
    }
    /* Allocate memory for the DMA buffer */
    i2s_config->dma_buf = malloc(i2s_config->dma_trans_count * sizeof(uint32_t));

    /* Direct Memory Access setup */
    i2s_config->dma_channel = dma_claim_unused_channel(true);
    
    dma_channel_config dma_config = dma_channel_get_default_config(i2s_config->dma_channel);
    channel_config_set_read_increment(&dma_config, true);
    channel_config_set_write_increment(&dma_config, false);

    channel_config_set_transfer_data_size(&dma_config, DMA_SIZE_32);

    volatile uint32_t* addr_write_DMA = &(i2s_config->pio->txf[i2s_config->sm]);
    if (is_i2s_enabled) {
        channel_config_set_dreq(&dma_config, pio_get_dreq(i2s_config->pio, i2s_config->sm, true));
    } else {
        gpio_set_function(g_board.pwm0, GPIO_FUNC_PWM);
        gpio_set_function(g_board.pwm1, GPIO_FUNC_PWM);
        uint slice_num = pwm_gpio_to_slice_num(g_board.pwm0);
    
        pwm_config c_pwm=pwm_get_default_config();
        pwm_config_set_clkdiv(&c_pwm,1.0);
        //pwm_config_set_wrap(&c_pwm,(1<<12)-1);//MAX PWM value
        pwm_config_set_wrap(&c_pwm,clock_get_hz(clk_sys)/(i2s_config->sample_freq));//MAX PWM value
        pwm_init(slice_num,&c_pwm,true);

        //Для синхронизации используем другой произвольный канал ШИМ
        channel_config_set_dreq(&dma_config, pwm_get_dreq(slice_num));     
        addr_write_DMA=(uint32_t*)&pwm_hw->slice[slice_num].cc;
    }
    
    dma_channel_configure(i2s_config->dma_channel,
                          &dma_config,
                          addr_write_DMA,    // Destination pointer
                          i2s_config->dma_buf,                        // Source pointer
                          i2s_config->dma_trans_count,                // Number of 32 bits words to transfer
                          false                                       // Start immediately
    );

    pio_sm_set_enabled(i2s_config->pio, i2s_config->sm , true);
}

void i2s_deinit(i2s_config_t *i2s_config) {
    dma_channel_abort(i2s_config->dma_channel);
    dma_channel_unclaim(i2s_config->dma_channel);
    pio_sm_set_enabled(i2s_config->pio, i2s_config->sm, false);
    // Must match the program added in i2s_init: the 64-BCLK frame (PICO_PC2) loads
    // audio_i2s_lrck_low_64fs, not audio_i2s_lrck_low.
    if (I2S_LRCK_LOW_RT && I2S_64FS_RT)
        pio_remove_program(i2s_config->pio, &audio_i2s_lrck_low_64fs_program, i2s_config->program_offset);
    else if (I2S_LRCK_LOW_RT)
        pio_remove_program(i2s_config->pio, &audio_i2s_lrck_low_program, i2s_config->program_offset);
    else
        pio_remove_program(i2s_config->pio, &audio_i2s_program, i2s_config->program_offset);
    pio_sm_unclaim(i2s_config->pio, i2s_config->sm);
    free(i2s_config->dma_buf);
    i2s_config->dma_buf = 0;
}

/**
 * Write samples to I2S directly and wait for completion (blocking)
 * i2s_config: I2S context obtained by i2s_get_default_config()
 *     sample: pointer to an array of len x 32 bits samples
 *             Each 32 bits sample contains 2x16 bits samples, 
 *             one for the left channel and one for the right channel
 *        len: length of sample in 32 bits words
 */
void i2s_write(const i2s_config_t *i2s_config, const int16_t *samples, const size_t len) {
    for (register size_t i = 0; i < len; ++i) {
        register uint32_t t = *samples++; // (uint32_t)(samples[i]);
        register uint32_t v = (t << 16) | *samples++; // v
        pio_sm_put_blocking(i2s_config->pio, i2s_config->sm, v);
    }
}

/**
 * Write samples to DMA buffer and initiate DMA transfer (non blocking)
 * i2s_config: I2S context obtained by i2s_get_default_config()
 *     sample: pointer to an array of dma_trans_count x 32 bits samples
 */
void i2s_dma_write(i2s_config_t *i2s_config,const int16_t *samples) {
    if (!i2s_config->dma_buf) {
        return;
    }
    /* Wait the completion of the previous DMA transfer */
    dma_channel_wait_for_finish_blocking(i2s_config->dma_channel);
    /* Copy samples into the DMA buffer */
    if (is_i2s_enabled) {
        for (register size_t i = 0; i < (i2s_config->dma_trans_count); ++i) {
            register uint32_t t = (uint32_t)(samples[i]);
            i2s_config->dma_buf[i] = t << 16 | t;
        }
    } else {
        for(uint16_t i=0;i<i2s_config->dma_trans_count*2;i++) {
            i2s_config->dma_buf[i] = (65536/2+(samples[i]))>>(4+i2s_config->volume);
        }
    }
    /* Initiate the DMA transfer */
    dma_channel_transfer_from_buffer_now(i2s_config->dma_channel,
                                         i2s_config->dma_buf,
                                         i2s_config->dma_trans_count);
}

/**
 * Adjust the output volume
 * i2s_config: I2S context obtained by i2s_get_default_config()
 *     volume: desired volume between 0 (highest. volume) and 16 (lowest volume)
 */
void i2s_volume(i2s_config_t *i2s_config,uint8_t volume) {
    if(volume>16) volume=16;
    i2s_config->volume=volume;
#if BOARD_MAY(PICO_PC2)
    // Samples reaching the PIO are already scaled by vol8 in pwm_audio_write;
    // es8311_set_dac_volume only adds the codec's own DAC attenuation
    // (REG32 = 255-16v, 0 dB at max, mute at 0).
    if (BOARD_IS(PICO_PC2)) es8311_set_dac_volume(volume);
#endif
#if BOARD_MAY(FRUIT_JAM)
    if (BOARD_IS(FRUIT_JAM)) tlv320_set_dac_volume(volume);
#endif
}

/**
 * Increases the output volume
 */
void i2s_increase_volume(i2s_config_t *i2s_config) {
    if(i2s_config->volume>0) {
        i2s_config->volume--;
    }
}

/**
 * Decreases the output volume
 */
void i2s_decrease_volume(i2s_config_t *i2s_config) {
    if(i2s_config->volume<16) {
        i2s_config->volume++;
    }
}
