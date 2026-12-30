#include <hardware/pwm.h>
#include "drivers/board/BoardDesc.h"
#include <pico/multicore.h>
#include <pico/stdlib.h>
#include <pico/time.h>
#include <hardware/timer.h>
#include <hardware/irq.h>

#include "drivers/audio/audio.h"
#include "pwm_audio.h"
#include "app/Config.h"
#include "drivers/board/BoardPins.h"
#include "app/Debug.h"
#include "app/Subsystem.h"
#include "speccy/devices/gs/GS.h"
#include "speccy/devices/tape/LoadWavStream.h"
#include "PinSerialData_595.h"
#if defined(VGA_HDMI)
#include "drivers/hdmi/hdmi.h"
#endif
#ifdef PCM5122_I2S_DATA
#include "drivers/audio/pcm5122_init.h"
#endif
#if BOARD_MAY(PICO_PC2)
#include "drivers/audio/es8311_init.h"
#endif
#if BOARD_MAY(FRUIT_JAM)
#include "drivers/audio/tlv320dac3100_init.h"
#endif

// connection is possible 00->00 (external pull down)
static int test_0000_case(uint32_t pin0, uint32_t pin1, int res) {
    gpio_init(pin0);
    gpio_set_dir(pin0, GPIO_OUT);
    sleep_ms(33);
    gpio_put(pin0, 1);

    gpio_init(pin1);
    gpio_set_dir(pin1, GPIO_IN);
    gpio_pull_down(pin1); /// external pulled down (so, just to ensure)
    sleep_ms(33);
    if ( gpio_get(pin1) ) { // 1 -> 1, looks really connected
        res |= (1 << 5) | 1;
    }
    gpio_deinit(pin0);
    gpio_deinit(pin1);
    return res;
}

// connection is possible 01->01 (no external pull up/down)
static int test_0101_case(uint32_t pin0, uint32_t pin1, int res) {
    gpio_init(pin0);
    gpio_set_dir(pin0, GPIO_OUT);
    sleep_ms(33);
    gpio_put(pin0, 1);

    gpio_init(pin1);
    gpio_set_dir(pin1, GPIO_IN);
    gpio_pull_down(pin1);
    sleep_ms(33);
    if ( gpio_get(pin1) ) { // 1 -> 1, looks really connected
        res |= (1 << 5) | 1;
    }
    gpio_deinit(pin0);
    gpio_deinit(pin1);
    return res;
}

// connection is possible 11->11 (externally pulled up)
static int test_1111_case(uint32_t pin0, uint32_t pin1, int res) {
    gpio_init(pin0);
    gpio_set_dir(pin0, GPIO_OUT);
    sleep_ms(33);
    gpio_put(pin0, 0);

    gpio_init(pin1);
    gpio_set_dir(pin1, GPIO_IN);
    gpio_pull_up(pin1); /// external pulled up (so, just to ensure)
    sleep_ms(33);
    if ( !gpio_get(pin1) ) { // 0 -> 0, looks really connected
        res |= 1;
    }
    gpio_deinit(pin0);
    gpio_deinit(pin1);
    return res;
}

extern "C" int testPins(uint32_t pin0, uint32_t pin1) {
    int res = 0b000000;
    /// do not try to test butter psram this way
    if (BoardPins::butterOwnsPin(pin0) || BoardPins::butterOwnsPin(pin1)) return res;
    #if defined(PICO_DEFAULT_LED_PIN) && PICO_DEFAULT_LED_PIN != 255
    if (pin0 == g_board.led || pin1 == g_board.led) return res; // LED
    #endif
    if (pin0 == 23 || pin1 == 23) return res; // SMPS Power
    if (pin0 == 24 || pin1 == 24) return res; // VBus sense
    // try pull down case (passive)
    gpio_init(pin0);
    gpio_set_dir(pin0, GPIO_IN);
    gpio_pull_down(pin0);
    gpio_init(pin1);
    gpio_set_dir(pin1, GPIO_IN);
    gpio_pull_down(pin1);
    sleep_ms(33);
    int pin0vPD = gpio_get(pin0);
    int pin1vPD = gpio_get(pin1);
    gpio_deinit(pin0);
    gpio_deinit(pin1);
    /// try pull up case (passive)
    gpio_init(pin0);
    gpio_set_dir(pin0, GPIO_IN);
    gpio_pull_up(pin0);
    gpio_init(pin1);
    gpio_set_dir(pin1, GPIO_IN);
    gpio_pull_up(pin1);
    sleep_ms(33);
    int pin0vPU = gpio_get(pin0);
    int pin1vPU = gpio_get(pin1);
    gpio_deinit(pin0);
    gpio_deinit(pin1);

    res = (pin0vPD << 4) | (pin0vPU << 3) | (pin1vPD << 2) | (pin1vPU << 1);

    if (pin0vPD == 1) {
        if (pin0vPU == 1) { // pin0vPD == 1 && pin0vPU == 1
            if (pin1vPD == 1) { // pin0vPD == 1 && pin0vPU == 1 && pin1vPD == 1
                if (pin1vPU == 1) { // pin0vPD == 1 && pin0vPU == 1 && pin1vPD == 1 && pin1vPU == 1
                    // connection is possible 11->11 (externally pulled up)
                    return test_1111_case(pin0, pin1, res);
                } else { // pin0vPD == 1 && pin0vPU == 1 && pin1vPD == 1 && pin1vPU == 0
                    // connection is impossible
                    return res;
                }
            } else { // pin0vPD == 1 && pin0vPU == 1 && pin1vPD == 0
                if (pin1vPU == 1) { // pin0vPD == 1 && pin0vPU == 1 && pin1vPD == 0 && pin1vPU == 1
                    // connection is impossible
                    return res;
                } else { // pin0vPD == 1 && pin0vPU == 1 && pin1vPD == 0 && pin1vPU == 0
                    // connection is impossible
                    return res;
                }
            }
        } else {  // pin0vPD == 1 && pin0vPU == 0
            if (pin1vPD == 1) { // pin0vPD == 1 && pin0vPU == 0 && pin1vPD == 1
                if (pin1vPU == 1) { // pin0vPD == 1 && pin0vPU == 0 && pin1vPD == 1 && pin1vPU == 1
                    // connection is impossible
                    return res;
                } else { // pin0vPD == 1 && pin0vPU == 0 && pin1vPD == 1 && pin1vPU == 0
                    // connection is possible 10->10 (pulled up on down, and pulled down on up?)
                    return res |= (1 << 5) | 1; /// NOT SURE IT IS POSSIBLE TO TEST SUCH CASE (TODO: think about real cases)
                }
            } else { // pin0vPD == 1 && pin0vPU == 0 && pin1vPD == 0
                if (pin1vPU == 1) { // pin0vPD == 1 && pin0vPU == 0 && pin1vPD == 0 && pin1vPU == 1
                    // connection is impossible
                    return res;
                } else { // pin0vPD == 1 && pin0vPU == 0 && pin1vPD == 0 && pin1vPU == 0
                    // connection is impossible
                    return res;
                }
            }
        }
    } else { // pin0vPD == 0
        if (pin0vPU == 1) { // pin0vPD == 0 && pin0vPU == 1
            if (pin1vPD == 1) { // pin0vPD == 0 && pin0vPU == 1 && pin1vPD == 1
                if (pin1vPU == 1) { // pin0vPD == 0 && pin0vPU == 1 && pin1vPD == 1 && pin1vPU == 1
                    // connection is impossible
                    return res;
                } else { // pin0vPD == 0 && pin0vPU == 1 && pin1vPD == 1 && pin1vPU == 0
                    // connection is impossible
                    return res;
                }
            } else { // pin0vPD == 0 && pin0vPU == 1 && pin1vPD == 0
                if (pin1vPU == 1) { // pin0vPD == 0 && pin0vPU == 1 && pin1vPD == 0 && pin1vPU == 1
                    // connection is possible 01->01 (no external pull up/down)
                    return test_0101_case(pin0, pin1, res);
                } else { // pin0vPD == 0 && pin0vPU == 1 && pin1vPD == 0 && pin1vPU == 0
                    // connection is impossible
                    return res;
                }
            }
        } else {  // pin0vPD == 0 && pin0vPU == 0
            if (pin1vPD == 1) { // pin0vPD == 0 && pin0vPU == 0 && pin1vPD == 1
                if (pin1vPU == 1) { // pin0vPD == 0 && pin0vPU == 0 && pin1vPD == 1 && pin1vPU == 1
                    // connection is impossible
                    return res;
                } else { // pin0vPD == 0 && pin0vPU == 0 && pin1vPD == 1 && pin1vPU == 0
                    // connection is impossible
                    return res;
                }
            } else { // pin0vPD == 0 && pin0vPU == 0 && pin1vPD == 0
                if (pin1vPU == 1) { // pin0vPD == 0 && pin0vPU == 0 && pin1vPD == 0 && pin1vPU == 1
                    // connection is impossible
                    return res;
                } else { // pin0vPD == 0 && pin0vPU == 0 && pin1vPD == 0 && pin1vPU == 0
                    // connection is possible 00->00 (externally pulled down)
                    return test_0000_case(pin0, pin1, res);
                }
            }
        }
    }
    return res;
}

#define VOLUME_0DB          (16)

#if BOARD_MAY(PICO_PC2)
// PICO_PC2 (Olimex RP2350pc) I2S: the loudest slider step maps to codec arg 4
// (REG32 191, ~-32 dB) — 0 dB and -16 dB were both reported far too loud on
// headphones by the port's author (hw 2026-11-22). Slider min still mutes.
#define I2S_CODEC_VOL_MIN_ARG 4
#endif
#if BOARD_MAY(FRUIT_JAM)
// Fruit Jam TLV320DAC3100 headphone output: hold a fixed -16 dB headroom ceiling
// (arg 4) when unmuted and hardware-mute at vol == 0 so the software vol/16
// taper matches HDMI smoothly across all 16 bars without double attenuation.
#define I2S_FJ_VOL_MIN_ARG 4
#endif

static volatile uint8_t vol = VOLUME_0DB;
uint8_t link_i2s_code = 0xFF;
bool is_i2s_enabled = false;

esp_err_t pwm_audio_set_volume(int8_t volume) {
    if (volume < -VOLUME_0DB) {
        vol = 0;
        return ESP_OK;
    }
    if (volume > VOLUME_0DB) {
        volume = VOLUME_0DB;
    }
    vol = volume + VOLUME_0DB;
#if BOARD_MAY(PICO_PC2)
    // The menu volume must reach the ES8311 too. Scales are inverted: firmware
    // vol 0 (silent)..16 (loudest), codec arg 16 (mute)..0 (0 dB).
    if (BOARD_IS(PICO_PC2) && is_i2s_enabled) {
        int cv = 16 - vol;
        if (cv < I2S_CODEC_VOL_MIN_ARG) cv = I2S_CODEC_VOL_MIN_ARG;
        es8311_set_dac_volume((uint8_t)cv);
    }
#endif
#if BOARD_MAY(FRUIT_JAM)
    if (BOARD_IS(FRUIT_JAM) && is_i2s_enabled) {
        tlv320_set_dac_volume((uint8_t)(vol == 0 ? 16 : I2S_FJ_VOL_MIN_ARG));
    }
#endif
    return ESP_OK;
}

// return next buffer
volatile int16_t* pcm_end_callback(volatile size_t* size) {
    *size = 0;
    return NULL;
}

// The ZX samples: a ring two frames deep (2026-11-18, owner's choice). It used to be ONE
// frame, rewritten from the top by every frame: a frame that ended late left the timer
// nothing to play for its whole overrun and the ZX sample froze ("hold") - WOWDEMO at full
// average speed still froze 1 600-1 900 samples every 60 frames (24 late frames of 5-7 ms),
// heard as a trembling SAA. Now every write appends one frame and the timer plays one frame
// behind: a frame up to a frame late costs nothing. +20 ms of latency.
// Counters run free (index = counter % AU_RING); both sides are core0 (the alarm IRQ and
// the main loop), so the writer's index updates are taken with the IRQ off.
// The samples stay as the mixer made them (unipolar 0..255) and the ISR scales them by
// s_zvol8, latched at the write: int16 copies cost 2 x 2560 B for one multiply a sample
// (ccr-1d34403f; a volume change lands up to a frame early on the queued samples).
enum { AU_RING = 1280 };                 // two frames of the longest machine (640)
static uint8_t buff_L[AU_RING] = { 0 };
static uint8_t buff_R[AU_RING] = { 0 };
static volatile uint32_t s_zvol8 = 0;
static volatile uint32_t m_wr = 0;       // samples written
static volatile uint32_t m_rd = 0;       // samples played
static volatile bool m_have = false;     // something was written since the reset: hold, not silence
static uint8_t m_lastL = 0, m_lastR = 0; // the last sample played (the hold level)
static bool m_prime = true;              // the next write puts one frame of lead in front of it

static inline int32_t zscale(uint8_t v, uint32_t vol8) {
    const int32_t x = (int32_t)v * (int32_t)vol8;
    return x > 32767 ? 32767 : x;
}

// -O3 turns a plain copy loop into a memcpy call, i.e. into flash.
#if defined(__GNUC__) && !defined(__clang__)
#define PWM_NO_LIBCALL __attribute__((optimize("no-tree-loop-distribute-patterns")))
#else
#define PWM_NO_LIBCALL
#endif
PWM_NO_LIBCALL esp_err_t __not_in_flash_func(pwm_audio_write)(
    uint8_t *bufL,
    uint8_t *bufR,
    size_t len,
    size_t* bytes_written,
    uint32_t wait_ms
) {
    if (len > AU_RING / 2) len = AU_RING / 2;
    s_zvol8 = (uint32_t)(vol + Config::audio_boost) << 3;
    uint32_t w = m_wr;
    // The lead: after a reset, or when the timer ran dry (a frame more than a frame late, a
    // pause), one frame at the current level goes in first, so the timer is a frame behind.
    const bool prime = m_prime || w == m_rd;
    m_prime = false;
    const uint32_t pad = prime && len > 1 ? (uint32_t)len : 0;
    {   // room for pad + len: the oldest unplayed samples go if the writer ran ahead
        const uint32_t st = save_and_disable_interrupts();
        const uint32_t fill = w - m_rd, need = fill + pad + (uint32_t)len;
        if (need > AU_RING) m_rd = m_rd + (need - AU_RING);
        restore_interrupts(st);
    }
    for (uint32_t i = 0; i < pad; ++i, ++w) { buff_L[w % AU_RING] = m_lastL; buff_R[w % AU_RING] = m_lastR; }
    for (size_t i = 0; i < len; ++i, ++w) {
        buff_L[w % AU_RING] = bufL[i];
        buff_R[w % AU_RING] = bufR[i];
    }
    __dmb();
    m_wr = w;
    m_have = true;
    if (bytes_written) *bytes_written = len;
    return ESP_OK;
}

//------------------------------------------------------------
// Which PIO block I2S runs on. pio1 everywhere by default (beside the PS/2
// keyboard and NESPAD); MURM_WS moves it to pio0 because that board's audio lands
// on GPIO40/41/42 and pio1 is pinned to gpio_base 0 by the keyboard on GP0/1 and
// NESPAD on GP14-16. audio.c sets the base from the pins.
#ifndef I2S_PIO
#define I2S_PIO pio1
#endif

// The pins stay the build's defines here, not g_board: a non-constant initializer
// would turn this into a C++ dynamic initialiser and move the struct from .data to
// .bss, shifting .bss across the SRAM bank groups (CLAUDE.md). Equal to g_board.i2s_*
// by construction (BoardDesc.c); a runtime board pick has to assign them before i2s_init.
static i2s_config_t i2s_config = {
		.sample_freq = 31250, 
		.channel_count = 2,
        .data_pin = I2S_DATA_PIO,
        .bck_pin = I2S_BCK_PIO,
        .lck_pin = I2S_LCK_PIO,
		.pio = I2S_PIO,
		.sm = 0,
        .dma_channel = 0,
        .dma_trans_count = 0,
        .dma_buf = NULL,
        .volume = 0,
        .program_offset = 0
	};

#ifdef PCM5122_I2S_DATA
static bool pcm5122_detected = false;
#endif

static void PWM_init_pin(uint8_t pinN, uint16_t max_lvl) {
    pwm_config config = pwm_get_default_config();
    gpio_set_function(pinN, GPIO_FUNC_PWM);
    pwm_config_set_clkdiv(&config, 1.0);
    pwm_config_set_wrap(&config, max_lvl); // MAX PWM value
    pwm_init(pwm_gpio_to_slice_num(pinN), &config, true);
}

#ifdef LOAD_WAV_PIO
void inInit(uint gpio) {
    if (gpio >= 48) return;    // the universal image on a board without the pin (PICO_PC2)
    gpio_init(gpio);
    gpio_set_dir(gpio, GPIO_IN);
    gpio_pull_up(gpio);
}
#endif

extern uint8_t audio_driver_running;
#if defined(VGA_HDMI)
// The tick's own copy of Config::hdmiAudio(), latched by init_sound: the menu stages
// a new driver into Config::audio_driver before the reboot that applies it.
static bool s_hdmi_au = false;
#endif
void init_sound() {
    // Fruit Jam keeps HDMI Data Island audio as the default; treat Auto as HDMI.
    // The onboard TLV320DAC3100 3.5 mm headphone jack is selected via Audio > Driver = I2S.
    if (BOARD_IS(FRUIT_JAM) && Config::audio_driver == 0) Config::audio_driver = 4;
    audio_driver_running = Config::audio_driver;
#if BOARD_UNIVERSAL
    // i2s_config's initializer ran before main() picked the board (BoardSelect).
    i2s_config.data_pin = g_board.i2s_data;
    i2s_config.bck_pin = g_board.i2s_bck;
    i2s_config.lck_pin = g_board.i2s_lck;
#endif
#ifdef LOAD_WAV_PIO
    // Audio (tape) input pin — independent of the audio OUTPUT path, so init it
    // first. Must run for every output mode, including HDMI: the HDMI branch
    // below returns early, and leaving this at the end meant the input GPIO was
    // never configured in HDMI mode, breaking tape-in.
    //пин ввода звука (не инициализировать если MIDI использует тот же пин)
#if BOARD_UNIVERSAL
    if (g_board.load_wav != g_board.midi_tx || (Config::midi != 1 && Config::midi != 2))
#elif defined(MIDI_TX_PIN) && (LOAD_WAV_PIO == MIDI_TX_PIN)
    if (Config::midi != 1 && Config::midi != 2)
#endif
    {
        if (!BoardPins::zifiOwnsPin(g_board.load_wav) &&      // yield WAV input pin to ZiFi
            !BoardPins::dbgUartOwnsPin(g_board.load_wav))     // … and to the UART console (PICO_DV GP20)
            inInit(g_board.load_wav);
    }
#endif
#if defined(VGA_HDMI)
    // Buffers (3 KB) are allocated/freed by HdmiAudioSubsys::apply() at
    // the next Subsystems::applyPending() — both init_sound() call sites are
    // followed by one. With the VGA output active, Data Islands can't be
    // emitted at all — don't waste the SRAM on a stale audio_driver=4 config.
    extern bool SELECT_VGA;
    // HDMI audio only with the HDMI driver (Config::hdmiAudio); Auto stays analog.
    s_hdmi_au = Config::hdmiAudio();
    HdmiAudioSubsys::request(s_hdmi_au && !SELECT_VGA);
    if (Config::audio_driver == 4) {
        Debug::log("init_sound: HDMI audio mode");
        return;
    }
#endif
#ifdef PCM5122_I2S_DATA
    if (BOARD_IS(ZERO2)) {   // a constant in the per-board image (only ZERO2 has the DAC)
        // Yield I2S DATA pin to ZiFi or the UART console if either owns it
        // (skip PCM5122 → standard audio).
        const bool pcm_pins_free = !BoardPins::zifiOwnsPin(g_board.pcm5122_i2s_data) &&
                                   !BoardPins::dbgUartOwnsPin(g_board.pcm5122_i2s_data);
        if (!pcm_pins_free && BoardPins::dbgUartOwnsPin(g_board.pcm5122_i2s_data))
            Debug::log("init_sound: PCM5122 off - GP%u belongs to the UART console", (unsigned)g_board.pcm5122_i2s_data);
        // Explicit pick always wins; Auto uses the boot-time probe (cached — it
        // must not run again now that the keyboard may be sitting on those pins).
        const bool use_pcm = pcm_pins_free &&
            (Config::audio_driver == 5 ||
             (Config::audio_driver == 0 &&
              pcm5122_present(g_board.pcm5122_i2c_sda, g_board.pcm5122_i2c_scl)));
    #if defined(KBD_ALT_CLOCK_PIN)
        // The control I2C shares its pins with the PS/2 port. The keyboard moves
        // off them whenever the DAC board is THERE (probed at boot) or has been
        // picked in Audio > Driver — a board plugged into GP2/3 is wired for the
        // alternate PS/2 pair either way, whatever the audio path ends up being.
        // Release the bus BEFORE the keyboard reclaims the pins (the teardown
        // deinits them, pull-ups included; no-op if the bus was never brought up).
        const bool kbd_alt = pcm5122_present(g_board.pcm5122_i2c_sda, g_board.pcm5122_i2c_scl) ||
                             Config::audio_driver == 5;
        if (!use_pcm) pcm5122_release(g_board.pcm5122_i2c_sda, g_board.pcm5122_i2c_scl);
        board_kbd_set_alt_pins(kbd_alt);
    #endif
        if (use_pcm) {
            Debug::log("init_sound: PCM5122 mode (%s)",
                       Config::audio_driver == 5 ? "explicit" : "auto");
            pcm5122_detected = pcm5122_init(g_board.pcm5122_i2c_sda, g_board.pcm5122_i2c_scl);
            Debug::log("init_sound: PCM5122 detected=%d", (int)pcm5122_detected);
            i2s_config.data_pin = g_board.pcm5122_i2s_data;
            i2s_config.bck_pin = g_board.pcm5122_i2s_bck;
            i2s_config.lck_pin = g_board.pcm5122_i2s_lck;
            is_i2s_enabled = true;
            i2s_volume(&i2s_config, 0);
            return;
        }
    }
#endif
    // On boards that allow ZiFi's UART on the core audio output pins (MURM1_P2 can
    // put UART1 on GP26/27), yield them: skip I2S/PWM init so the UART owns the
    // pins. Audio output is sacrificed for WiFi — only when the user picked that
    // pair. The GP29 PWM path (audio_driver==3) is unaffected (different pin).
    bool zifi_owns_audio = BoardPins::zifiOwnsPin(g_board.pwm0) ||
                           BoardPins::zifiOwnsPin(g_board.i2s_data);
#if BOARD_MAY(PICO_PC2) || BOARD_MAY(FRUIT_JAM)
    // PICO_PC2 (GP29/30/31 -> ES8311) and FRUIT_JAM (GP24/26/27 -> TLV320DAC3100)
    // are hard-wired to onboard codecs, not a DAC-detect header: never run testPins.
    if ((BOARD_IS(PICO_PC2) || BOARD_IS(FRUIT_JAM)) && link_i2s_code == 0xFF) link_i2s_code = 0;
#endif
    if (Config::audio_driver == 3) {
        Init_PWM_175(TSPIN_MODE_GP29);
    } else if (zifi_owns_audio) {
        is_i2s_enabled = false; // GP26/27 belong to the ZiFi UART; no audio output
        Debug::log("init_sound: audio output pins GP%d/%d yielded to ZiFi UART",
                   g_board.pwm0, g_board.pwm1);
    } else {
#if PICOSPECCY_WIFI
        // Only where the I2S pins sit above GPIO31 (MURM_WS and PICO_DV_WS:
        // 40/41/42) does I2S need the radio's base-16 block (BoardPins::auxPio,
        // decided by the live video output). MURM2_WS keeps I2S on GP9/10/11,
        // which a base-16 block cannot reach: putting it there anyway loaded a
        // base-0 program into the radio's block, and the NES pad (data on 40/41)
        // could then never move that block to base 16 (hw report 2026-09-26).
        // Low pins stay on I2S_PIO (pio1).
        if (g_board.i2s_data >= 32 || g_board.i2s_bck >= 32 || g_board.i2s_lck >= 32)
            i2s_config.pio = BoardPins::auxPio();
#endif
        if (link_i2s_code == 0xFF) {
            if (g_board.i2s_bck != g_board.i2s_lck && g_board.i2s_lck != g_board.i2s_data && g_board.i2s_bck != g_board.i2s_data) {
                // Drain residual charge before probing: after a warm restart the
                // PWM board's RC filter caps can hold GP26/27 high, so testPins
                // reads 1 even under pull-down (code 0x1F) and falsely selects
                // I2S — PIO bitstream into the analog amp, loud distorted boot.
                gpio_init(g_board.i2s_data);
                gpio_set_dir(g_board.i2s_data, GPIO_OUT);
                gpio_put(g_board.i2s_data, 0);
                gpio_init(g_board.i2s_bck);
                gpio_set_dir(g_board.i2s_bck, GPIO_OUT);
                gpio_put(g_board.i2s_bck, 0);
                sleep_ms(50);
                gpio_deinit(g_board.i2s_data);
                gpio_deinit(g_board.i2s_bck);
                link_i2s_code = testPins(g_board.i2s_data, g_board.i2s_bck);
                // A pin reading HIGH under pull-down (bits 4/2) is back-fed by
                // external circuitry, not a floating I2S input — never I2S.
                if (link_i2s_code & 0b10100) link_i2s_code = 0;
                is_i2s_enabled = link_i2s_code; // TODO: ensure
            }
        }
        if (Config::audio_driver != 0) {
            is_i2s_enabled = (Config::audio_driver == 2);
        }
        Debug::log("init_sound: audio_driver=%d, link_i2s=%02X, i2s_en=%d", Config::audio_driver, link_i2s_code, (int)is_i2s_enabled);
        if (is_i2s_enabled) {
            Debug::log("init_sound: I2S mode");
#if BOARD_MAY(PICO_PC2)
          if (BOARD_IS(PICO_PC2)) {
            // Power the ES8311 tree and configure the codec over I2C BEFORE
            // i2s_init() (pcm_setup) starts the bit clocks.
            gpio_init(g_board.codec_pwr);
            gpio_set_dir(g_board.codec_pwr, GPIO_OUT);
            gpio_put(g_board.codec_pwr, 1);   // codec LDO ON
            gpio_init(g_board.amp_shdn);
            gpio_set_dir(g_board.amp_shdn, GPIO_OUT);
            gpio_put(g_board.amp_shdn, 0);    // PAM8003 ON (active low)
            gpio_init(g_board.amp_vol);
            gpio_set_dir(g_board.amp_vol, GPIO_OUT);
            gpio_put(g_board.amp_vol, 1);     // analog volume max
            sleep_ms(10);                 // LDO + analog rails settle
            const int es = es8311_init(CODEC_I2C_SDA, CODEC_I2C_SCL);
            if (es != 0) {
                Debug::log("init_sound: ES8311 %s (err=%d, rb reg %02X=%02X)",
                           es == -1 ? "not detected (no 2x ACK)" : "init readback FAIL",
                           es, (unsigned)es8311_last_rb_reg, (unsigned)es8311_last_rb_val);
            } else {
                Debug::log("init_sound: ES8311 ready (I2C 0x18, slave, clocked from SCLK)");
            }
            {
                int cv = 16 - vol;
                if (cv < I2S_CODEC_VOL_MIN_ARG) cv = I2S_CODEC_VOL_MIN_ARG;
                i2s_volume(&i2s_config, (uint8_t)cv);
            }
          } else
#endif
#if BOARD_MAY(FRUIT_JAM)
          if (BOARD_IS(FRUIT_JAM)) {
            // Configure the TLV320DAC3100 over I2C0 BEFORE i2s_init() (pcm_setup)
            // starts BCLK; the codec's PLL locks once BCLK begins toggling.
            const int tlv = tlv320_init(TLV320_I2C_SDA, TLV320_I2C_SCL, TLV320_RST_PIN);
            if (tlv != 0) {
                Debug::log("init_sound: TLV320DAC3100 %s (err=%d, rb reg %02X=%02X)",
                           tlv == -1 ? "not detected / I2C fail" : "init readback FAIL",
                           tlv, (unsigned)tlv320_last_rb_reg, (unsigned)tlv320_last_rb_val);
            } else {
                Debug::log("init_sound: TLV320DAC3100 ready (I2C 0x18, slave, PLL from BCLK, HP out)");
            }
            i2s_volume(&i2s_config, (uint8_t)(vol == 0 ? 16 : I2S_FJ_VOL_MIN_ARG));
          } else
#endif
            i2s_volume(&i2s_config, 0);
        } else {
            Debug::log("init_sound: PWM mode, pins %d/%d", g_board.pwm0, g_board.pwm1);
            PWM_init_pin(g_board.pwm0, (1 << 8) - 1);
            PWM_init_pin(g_board.pwm1, (1 << 8) - 1);
            /// PWM_init_pin(BEEPER_PIN, (1 << 8) - 1);
        }
    }
}

#ifdef LOAD_WAV_PIO
static LoadWavStream* lws = 0;
static repeating_timer_t m_lws_timer;
static bool lws_timer_active = false;
// Use 125000 Hz — must not match HDMI DMA rates (50Hz: 31250, 60Hz: 31500)
// to avoid phase-lock where DMA (priority 0) systematically delays every tick
#define LWS_SAMPLE_FREQ 125000

static bool __not_in_flash_func(lws_timer_callback)(repeating_timer_t *rt) {
    if (lws && Config::real_player) {
        lws->tick();
    }
    return true;
}

bool pcm_data_in(void) {
    return lws ? lws->get_in_sample() : false;
}
// reset input buffer to start on each frame started
void pwm_audio_in_frame_started(void) {
    if (!lws) {
        lws = new LoadWavStream();
        if (!lws_timer_active) {
            add_repeating_timer_us(-1000000 / LWS_SAMPLE_FREQ, lws_timer_callback, NULL, &m_lws_timer);
            lws_timer_active = true;
        }
    }
    lws->open_frame();
}
void pcm_audio_in_stop(void) {
    if (lws_timer_active) {
        cancel_repeating_timer(&m_lws_timer);
        lws_timer_active = false;
    }
    if (lws) delete lws;
    lws = 0;
}
#endif

// Audio-path health counters, read-and-reset by the [PERF] aud: line (Video.cpp).
// ticks = timer callbacks (31250/s expected: fewer means the core0 alarm IRQ is
// being starved), hold = ticks that found the frame buffer exhausted (the ZX
// sample is then frozen: a late frame, or a frame that never arrived).
volatile uint32_t g_pcm_tick_ct = 0;
volatile uint32_t g_pcm_hold_ct = 0;

// Running DC estimate of the mixed output, Q16 (see the blocker in
// pcm_call_inner). Reset by pcm_setup so a machine switch does not subtract
// the previous machine's pedestal for the first few ms.
static int32_t s_dc_L = 0, s_dc_R = 0;

volatile int16_t* volatile pcm_player_ring = nullptr;
volatile uint32_t pcm_player_mask = 0;
volatile uint32_t pcm_player_r = 0;
volatile uint32_t pcm_player_w = 0;

void pcm_player_attach(int16_t* ring, uint32_t frames) {
    pcm_player_ring = nullptr;
    __dmb();
    pcm_player_mask = frames - 1;
    pcm_player_r = pcm_player_w = 0;
    __dmb();
    pcm_player_ring = ring;
}

void pcm_player_detach() {
    pcm_player_ring = nullptr;
    __dmb();
    // The emulator's frame buffer is stale by now; hold nothing from it.
    m_rd = m_wr;
}

volatile int16_t* volatile pcm_card_ring = nullptr;
volatile uint32_t pcm_card_mask = 0;
volatile uint32_t pcm_card_r = 0;
volatile uint32_t pcm_card_w = 0;

void pcm_card_attach(int16_t* ring, uint32_t frames) {
    pcm_card_ring = nullptr;
    __dmb();
    pcm_card_mask = frames - 1;
    pcm_card_r = pcm_card_w = 0;
    __dmb();
    pcm_card_ring = ring;
}

void pcm_card_detach() {
    pcm_card_ring = nullptr;
    __dmb();
}

// Bluetooth audio tap (PICOSPECCY_WIFI, src/net/BtHost.cpp): the final mix of
// every tick, copied into a ring core0 encodes to SBC. Single producer (this
// tick), single consumer (core0); a full ring drops the sample and counts it.
volatile int16_t* pcm_bt_ring = nullptr;
// The wired driver init_sound() actually set up (Config::audio_driver may be staged
// to something else that only takes hold after a reboot): the menu's reboot rule.
uint8_t audio_driver_running = 0;
volatile uint32_t pcm_bt_w = 0, pcm_bt_r = 0;
uint32_t pcm_bt_mask = 0;
uint32_t pcm_bt_drops = 0;

static void __not_in_flash_func(pcm_call_inner)() {
    g_pcm_tick_ct++;
    int32_t sL, sR;
    volatile int16_t* pring = pcm_player_ring;
    if (pring) {
        // Pico-Zx-Player owns the output: its ring is final, bipolar, already
        // volume-scaled. Underrun = silence (a held sample would be DC).
        const uint32_t r = pcm_player_r;
        if (r != pcm_player_w) {
            const uint32_t i = (r & pcm_player_mask) << 1;
            sL = pring[i];
            sR = pring[i + 1];
            pcm_player_r = r + 1;
        } else {
            sL = sR = 0;
        }
        goto mixed;
    }
    {
    // Live GS contribution (signed offset around silence=128 × vol8).
    // Sampled here at the audio output rate (31.25 kHz) so playback tracks
    // the GS-Z80 DAC state in real time, not a pre-rendered frame buffer.
    int32_t gs_offL = 0, gs_offR = 0;
    if (GS::enabled) {
#ifdef SOFTTV
        // Under SOFTTV, core1 is fully occupied by composite video rendering
        // (video_timer_callbackTV at 30 kHz), so GS::pump() runs here on core0.
        GS::pump();
#endif
        uint8_t gL, gR;
        GS::getLiveLR(gL, gR);
        uint32_t vol8 = (uint32_t)(vol + Config::audio_boost) << 3;
        gs_offL = ((int32_t)gL - 128) * (int32_t)vol8;
        gs_offR = ((int32_t)gR - 128) * (int32_t)vol8;
    }

    // The ZX half of the sample: the next frame-buffer entry while there is
    // one, else HOLD the last one. The frame buffer is exactly one frame of
    // samples (632 @ 31250 Hz on the 316-line machines), so a frame that ends
    // late leaves the timer with nothing to play for the whole overrun. The
    // hold used to be applied to the MIXED output (or the PWM level simply
    // left alone), which froze the GS contribution along with the ZX one:
    // getLiveLR() kept draining the ring (so the GS perf counters stayed
    // clean — und=0, int=37533) while its samples were thrown away. GMX at
    // 7 MHz overruns 20-33 frames of every 50 by 3-5 ms and that came out as
    // 25 GS dropouts a second (hw 2026-09-03). Only the ZX sample is frozen
    // now; the live GS path stays continuous through a late frame
    // (hw-confirmed same day: GMX + GS at 7 MHz plays clean, neg frames and all).
    int32_t zL, zR;
    const uint32_t rd = m_rd;
    const uint32_t zv = s_zvol8;
    if (rd != m_wr) {
        m_lastL = buff_L[rd % AU_RING];
        m_lastR = buff_R[rd % AU_RING];
        m_rd = rd + 1;
        zL = zscale(m_lastL, zv);
        zR = zscale(m_lastR, zv);
    } else if (m_have) {
        g_pcm_hold_ct++;
        zL = zscale(m_lastL, zv);
        zR = zscale(m_lastR, zv);
    } else {
        zL = 0;
        zR = 0;
    }
    sL = zL + gs_offL;
    sR = zR + gs_offR;
    // The PI-CARD MUSICA ring: int16 full scale lands at the level of a full-swing
    // GS DAC (±127 × vol8 == ±32767 × vol8 >> 8).
    volatile int16_t* cring = pcm_card_ring;
    if (cring) {
        const uint32_t r = pcm_card_r;
        if (r != pcm_card_w) {
            const uint32_t i = (r & pcm_card_mask) << 1;
            const int32_t vol8 = (int32_t)((uint32_t)(vol + Config::audio_boost) << 3);
            sL += ((int32_t)cring[i] * vol8) >> 8;
            sR += ((int32_t)cring[i + 1] * vol8) >> 8;
            pcm_card_r = r + 1;
        }
    }
    }
mixed:
    if (sL < -32768) sL = -32768; else if (sL > 32767) sL = 32767;
    if (sR < -32768) sR = -32768; else if (sR > 32767) sR = 32767;

    // The output coupling cap, modelled on the whole mix — the same one-pole
    // Q16 DC blocker the FM chips already get per buffer (dcblock_run,
    // ESPectrum.cpp), but applied HERE because the DC this removes is created
    // in this function: the ZX half of the mix is UNIPOLAR 0..255 scaled by
    // vol8, so every non-silent frame rides on a pedestal, and the hold branch
    // above freezes that pedestal as pure DC for as long as the frame buffer
    // stays empty — which is the whole time the menu or a pause owns core0.
    // A DC pedestal is inaudible by itself and then turns every hole in the
    // audio stream into a CLICK, because the step is DC->0->DC instead of
    // signal->0->signal. That is what the capture-card reports are: open the
    // menu with music playing and the OBS meter pins at the last sample's
    // level (~-10 dBFS) while the known host-side xruns (~every 2-4 s, see the
    // OBS/PipeWire note) chop it into random clicks; moving the cursor
    // "fixed" it only because OSD::click()'s waveform ends at 0, so the held
    // sample became silence. k = 255/256, ~19 Hz at 31250 — inaudible against
    // anything a Spectrum emits, and it costs the ZX path nothing a real
    // machine's output capacitor does not already cost it.
    // Clamped first: at Q16 an int16 input is exactly int32-wide (32767<<16
    // and -32768<<16 both fit), the unclamped sum is not.
    s_dc_L += (int32_t)((((int64_t)sL << 16) - s_dc_L) >> 8);
    s_dc_R += (int32_t)((((int64_t)sR << 16) - s_dc_R) >> 8);
    sL -= s_dc_L >> 16;
    sR -= s_dc_R >> 16;
    if (sL < -32768) sL = -32768; else if (sL > 32767) sL = 32767;
    if (sR < -32768) sR = -32768; else if (sR > 32767) sR = 32767;

#if PICOSPECCY_WIFI
    {
        volatile int16_t* bring = pcm_bt_ring;
        if (bring) {
            const uint32_t w = pcm_bt_w;
            if (w - pcm_bt_r <= pcm_bt_mask) {
                const uint32_t i = (w & pcm_bt_mask) << 1;
                bring[i] = (int16_t)sL;
                bring[i + 1] = (int16_t)sR;
                __dmb();
                pcm_bt_w = w + 1;
            } else {
                pcm_bt_drops++;
            }
            // The sound went to Bluetooth: the wired output goes quiet (a held 0,
            // i.e. mid-scale on PWM, silence on HDMI/I2S).
            sL = sR = 0;
        }
    }
#endif
#if defined(VGA_HDMI)
    if (s_hdmi_au) {
        hdmi_audio_write_sample((int16_t)sL, (int16_t)sR);
        if (Config::audio_driver == 4) return;   // HDMI only
    }
#endif
    if (Config::audio_driver == 3) {
/// TODO:
    }
    else if (is_i2s_enabled) {
        if (!pio_sm_is_tx_fifo_full(i2s_config.pio, i2s_config.sm)) {
#if BOARD_MAY(PICO_PC2)
            // The ES8311 is mono and plays one side only. HDMI got its stereo above.
            if (BOARD_IS(PICO_PC2)) sL = sR = (sL + sR) >> 1;
#endif
            uint32_t w = ((uint32_t)(uint16_t)(int16_t)sR << 16) | (uint16_t)(int16_t)sL;
            pio_sm_put(i2s_config.pio, i2s_config.sm, w);
        }
    } else {
        // 8-bit PWM with first-order error feedback (dither) on each channel.
        static int16_t err_L = 0, err_R = 0;
        int32_t xL = sL + 0x8000 + err_L;
        if (xL < 0) xL = 0; else if (xL > 0xFFFF) xL = 0xFFFF;
        uint16_t outL = (uint16_t)xL >> 8;
        err_L = (int16_t)(xL - ((int32_t)outL << 8));
        int32_t xR = sR + 0x8000 + err_R;
        if (xR < 0) xR = 0; else if (xR > 0xFFFF) xR = 0xFFFF;
        uint16_t outR = (uint16_t)xR >> 8;
        err_R = (int16_t)(xR - ((int32_t)outR << 8));
        pwm_set_gpio_level(g_board.pwm0, outR);
        pwm_set_gpio_level(g_board.pwm1, outL);
    }
    return;
}

// The sample clock: a hardware alarm of its own with a RAM-resident ISR. It
// used to be an SDK repeating_timer, whose alarm_pool_irq_handler (and the
// pairing-heap walk behind it) runs from FLASH on every one of the 31250
// ticks a second — ~3% of core0 in the Spectrum Next PC profile (2026-09-26).
// Same semantics as the negative-delay repeating timer it replaces: the next
// target is the previous one plus the period, so the rate does not drift with
// ISR latency; a target already in the past is caught up at once.
static int s_au_alarm = -1;
static uint32_t s_au_period = 0;
static uint32_t s_au_target = 0;
static bool s_au_on = false;

static void __not_in_flash_func(au_alarm_isr)(void) {
    const uint32_t bit = 1u << s_au_alarm;
    timer_hw->intr = bit;
    hw_clear_bits(&timer_hw->intf, bit);
    s_au_target += s_au_period;
    timer_hw->alarm[s_au_alarm] = s_au_target;
    pcm_call_inner();
    // An alarm fires only on an exact match, so a target already behind the
    // counter (a long IRQ-off stretch) would wait for the 32-bit wrap: force
    // the interrupt instead, and the ticks catch up back to back.
    if ((int32_t)(s_au_target - timer_hw->timerawl) <= 0) hw_set_bits(&timer_hw->intf, bit);
}

static void au_timer_stop(void) {
    if (!s_au_on) return;
    s_au_on = false;
    const uint32_t bit = 1u << s_au_alarm;
    hw_clear_bits(&timer_hw->inte, bit);
    hw_clear_bits(&timer_hw->intf, bit);
    timer_hw->armed = bit;          // write 1 to disarm
    timer_hw->intr = bit;
}

static void au_timer_start(int hz) {
    au_timer_stop();
    if (s_au_alarm < 0) {
        s_au_alarm = hardware_alarm_claim_unused(true);
        const uint irq = hardware_alarm_get_irq_num(s_au_alarm);
        irq_set_exclusive_handler(irq, au_alarm_isr);
        irq_set_enabled(irq, true);
    }
    s_au_period = 1000000u / (uint32_t)hz;
    s_au_target = timer_hw->timerawl + s_au_period;
    const uint32_t bit = 1u << s_au_alarm;
    timer_hw->intr = bit;
    hw_set_bits(&timer_hw->inte, bit);
    timer_hw->alarm[s_au_alarm] = s_au_target;
    s_au_on = true;
}

void pcm_cleanup(void) {
    au_timer_stop();
    if (Config::audio_driver == 4) {
        return;  // HDMI audio — no hardware to clean up
    }
    if (Config::audio_driver == 3) {
        // TODO:
    }
    else if (is_i2s_enabled) {
        // Not on PICO_PC2 / FRUIT_JAM: there i2s_volume() writes the codec DAC
        // register, which survives i2s_deinit/i2s_init and pcm_setup never restores
        // it, so every pause would mute the codec for good.
        if (!BOARD_IS(PICO_PC2) && !BOARD_IS(FRUIT_JAM)) i2s_volume(&i2s_config, 16);
        i2s_deinit(&i2s_config);
    } else {
        uint16_t o = 0;
        pwm_set_gpio_level(g_board.pwm0, o); // Право
        pwm_set_gpio_level(g_board.pwm1, o); // Лево
    ///    pwm_set_gpio_level(BEEPER_PIN, o); // Beeper
    }
}

/// size - bytes
void pcm_setup(int hz) {
    // Flush output buffer so the audio timer outputs silence until new data arrives
    m_wr = m_rd = 0;
    m_have = false;
    m_lastL = m_lastR = 0;
    m_prime = true;
    s_dc_L = 0;
    s_dc_R = 0;
    if (Config::audio_driver == 4) {
        // HDMI audio — timer only, no I2S/PWM hardware
        au_timer_start(hz);
        return;
    }
    if (Config::audio_driver == 3) {
        // TODO:
    }
    else if (is_i2s_enabled) {
        if (i2s_config.dma_buf) {
            pcm_cleanup();
        }
        i2s_config.sample_freq = hz;
        i2s_config.channel_count = 2;
        i2s_config.dma_trans_count = 1; // TODO: ensure
        i2s_init(&i2s_config);
    } else {
        if (s_au_on) {
            pcm_cleanup();
        }
    }
    //hz; // 44100;	//44000 //44100 //96000 //22050
    // negative timeout means exact delay (rather than delay between callbacks)
    au_timer_start(hz);
}
