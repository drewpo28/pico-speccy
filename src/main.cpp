#pragma GCC optimize("Ofast")

#include "speccy/machines/Element/ElmHgfx.h"
#include "drivers/board/BoardDesc.h"
#include "app/NxFrameProf.h"
#include "sdcard.h"   // sdcard_reclock()
#include "drivers/sound/PinSerialData_595.h"   // ay595_reclock()
#include "speccy/devices/sound/OplFm.h"
#include "speccy/devices/sound/OpllFm.h"
#include "speccy/devices/sound/MoonSplit.h"
#include "speccy/devices/sound/PiMusica.h"
#include <cstdio>
#include <cstring>
#include <cstdarg>

#include <pico/multicore.h>
#include <pico/stdlib.h>
#include <hardware/pio.h>
#include <hardware/i2c.h>
#include <hardware/vreg.h>
#include <hardware/sync.h>
#include <hardware/xip_cache.h>   // xip_cache_invalidate_all (clock/flash-timing fix-up)
#include <hardware/flash.h>
#include <hardware/clocks.h>
#include <hardware/uart.h>
#include <hardware/watchdog.h>    // watchdog_caused_reboot (boot breadcrumb)
#include <hardware/resets.h>      // warm restart (board_warm_restart)
#include <hardware/structs/io_bank0.h>
#include <hardware/structs/pads_bank0.h>
#include <hardware/structs/sio.h>
#include <hardware/structs/nvic.h>
#include <hardware/structs/systick.h>
#include <hardware/structs/scb.h>
#include <pico/runtime.h>
#include <pico/runtime_init.h>
#include <cstddef>
#include "app/WarmBoot.h"
extern "C" size_t getLargestAllocatable(void);   // OSDMain.cpp
extern "C" void pcprof_core1_poll(void);         // PcProf.cpp (a no-op without PERF_HIST)
#include <hardware/structs/powman.h>  // chip_reset reason decode (boot breadcrumb)

#include <hardware/pll.h>

#include <hardware/regs/qmi.h>
#include <hardware/structs/qmi.h>
#include <pico/bootrom.h>              // rom_func_lookup_inline (flash QE fix window)
#include <hardware/regs/pads_qspi.h>   // SD2/SD3 pull-ups (flash QE fix window)
#include <hardware/structs/pads_qspi.h>

#include "app/ESPectrum.h"
#include "speccy/devices/sound/MidiSynth.h"
#include "app/Config.h"
#include "app/QmiSck.h"
#include "drivers/board/BoardPins.h"
#include "net/WifiNet.h"
#include "net/AirliftSpi.h"
#include "net/AirliftNet.h"
#include "fs/FileUtils.h"
#include "speccy/devices/gs/GS.h"
#include "speccy/core/MemESP.h"
#include "speccy/machines/TsConf/ZxEvoAvr.h"
#include "drivers/board/ChipPackage.h"
#include "drivers/sound/pwm_audio.h"
#include "app/messages.h"

#include "drivers/graphics/graphics.h"

#include "drivers/audio/audio.h"
#include "fatfs/ff.h"
#include "drivers/psram/psram_spi.h"
#include "app/Debug.h"
#include "app/Buffer.h"
#include "app/TryAlloc.h"
#if defined(KBD_ALT_CLOCK_PIN) && defined(PCM5122_I2C_SDA)
    #include "drivers/audio/pcm5122_init.h"
#endif
#ifdef KBDUSB
    #include "drivers/ps2kbd/ps2kbd_mrmltr.h"
    #if defined(ZERO2_PIO_USB_HOST)
        // PICOSPECCY_ZERO2_PIO_USB_HOST_V1: host on the second Type-C (J2), D+=GP28 / D-=GP29.
        #include "hardware/dma.h"
        #include "pio_usb.h"
        #include "drivers/usbhost/usb_hcd_router.h"   // rhport constants + the two drivers' entry points
        // Both PICO-SPEC PATCH additions in external/Pico-PIO-USB (pio_usb_host.c /
        // pio_usb.c). Declared here rather than via pio_usb_ll.h, which is not C++-clean.
        extern "C" void pio_usb_host_reclock(void);
        extern "C" void usb_pio_frame_start(void);   // src/drivers/usbhost/usb_pio_frame.c
        extern "C" volatile uint32_t pio_usb_tx_timeouts;
        // PICO-SPEC PATCH counter in external/Pico-PIO-USB/src/pio_usb_host.c: extra
        // bulk transactions squeezed into the 1 ms frames (the ~64 KB/s lift).
        extern "C" uint32_t pio_usb_bulk_extra_xacts;
        // The PIO port is up. In the universal image everything of Pico-PIO-USB that
        // lives in SRAM is a window only a ZERO2 loads (pio_usb_window below): its
        // variables and pio_usb_host_*() may be touched only while this is set.
        extern "C" { bool g_pio_usb_live = false; }
    #endif
#else
    #include "drivers/ps2/ps2.h"
#endif

#if USE_NESPAD
#include "drivers/nespad/nespad.h"
#endif

#define HOME_DIR (char*)"\\SPEC"

bool cursor_blink_state = false;
uint8_t CURSOR_X, CURSOR_Y = 0;
uint8_t rx[4] = { 0 };

struct semaphore vga_start_semaphore;
#if SOFTTV || PICOSPECCY_WIFI
struct semaphore graphics_init_done_semaphore;
#endif
#include "speccy/video/Video.h"

#include "app/input/PadBits.h"
#include "app/input/NesPadSrc.h"
#if USE_NESPAD && PICOSPECCY_WIFI
// C-callable shim for src/drivers/nespad (see BoardPins::auxPio): the pad's PIO block
// follows the live video output on the W boards.
extern "C" PIO board_aux_pio(void) { return BoardPins::auxPio(); }
#endif

input_bits_t gamepad1_bits = { false, false, false, false, false, false, false, false };
input_bits_t gamepad2_bits = { false, false, false, false, false, false, false, false };

uint8_t nes_pad2_for_alf(void) {
    input_bits_t& bits = Config::secondJoy != 1 ? gamepad2_bits : gamepad1_bits;
    uint8_t data = 0xA0;
    data |= bits.b ? 0 : 1;
    data |= bits.down ? 0 : 0b10;
    data |= bits.right ? 0 : 0b100;
    data |= bits.up ? 0 : 0b1000;
    data |= bits.left ? 0 : 0b10000;
    data |= bits.a ? 0 : 0b1000000;
    return data;
}

/* Renderer loop on Pico's second core */
#define DISP_WIDTH 320
#define DISP_HEIGHT 240

#include "drivers/input/fabutils.h"
void repeat_handler(void);
#ifdef KBDUSB
// hid_app.cpp: re-arms HID IN endpoints that lost their arm (a refused
// tuh_hid_receive_report() otherwise kills the device until re-plug).
extern "C" void hid_app_rearm_tick(void);
#endif
extern "C" int get_framebuffer_width();
extern "C" int get_framebuffer_height();




#ifdef KBDUSB
// The HID report diff (process_kbd_report) is src/app/input/KbdHid.cpp.
void process_kbd_report(hid_keyboard_report_t const *report, hid_keyboard_report_t const *prev_report);

Ps2Kbd_Mrmltr ps2kbd(
        pio1,
        g_board.kbd_clock,
        process_kbd_report
);
#endif

// ── PS/2 keyboard pins shared with another peripheral ────────────────────────
// ZERO2 wires the PS/2 port to GP2/3, which is also the PCM5122 DAC board's
// control I2C. Whoever is actually there decides: no DAC (or an audio driver
// that isn't the DAC) → keyboard on GP2/3; DAC detected at boot or picked in
// Audio > Driver → keyboard moves to GP14/15 and the I2C takes GP2/3.
// Called from init_sound() (pwm_audio.cpp) once Config::audio_driver is known;
// the boot-time choice is made in main() below, before the PIO SM starts.
// Two things can move the PS/2 pair off KBD_CLOCK_PIN: the ZERO2 DAC decision
// (s_kbd_alt, above) and the Debug > UART console taking the clock pin as its TX
// (MURM1/PICO_PC GP0 → DBG_UART_KBD_CLOCK_PIN). One resolver, so every caller —
// main()'s first init, init_sound(), board_dbg_uart_apply() — lands on the same pin.
static bool s_kbd_alt = false;
static uint kbd_want_pin(void) {
#if defined(KBD_ALT_CLOCK_PIN)
    if (s_kbd_alt) return g_board.kbd_alt_clock;
#endif
#if defined(DBG_UART_KBD_CLOCK_PIN)
    // The butter PSRAM's CS1 on the clock pin (PICO_PC GP0, butter_psram_autodetect)
    // sends the pair to the same spare as the console does.
    if (
#if BOARD_UNIVERSAL
        g_board.dbg_uart_kbd_clock != BOARD_PIN_NONE &&
#endif
        (BoardPins::dbgUartOwnsPin(g_board.kbd_clock) || BoardPins::butterOwnsPin(g_board.kbd_clock)))
        return g_board.dbg_uart_kbd_clock;
#endif
    return g_board.kbd_clock;
}
static void kbd_apply_pins(void) {
#ifdef KBDUSB
    const uint want = kbd_want_pin();
    if (ps2kbd.clock_gpio() == want) return;
    Debug::log("kbd: moving PS/2 to GP%u/%u", want, want + 1);
    ps2kbd.init_gpio(want);
#endif
}
extern "C" void board_kbd_set_alt_pins(bool alt) {
    s_kbd_alt = alt;
    kbd_apply_pins();
}

// Debug > UART console — the Config-time decision (ESPectrum::setup, right after
// the framebuffer reservation). A warm reboot may already have the console running
// from main() entry (scratch tag); here it is reconciled with Config::dbg_uart and
// with ZiFi, which keeps priority over its UART. The tag is rewritten to match, so
// the next warm reboot starts (or does not start) the early console accordingly.
extern "C" void osd_boot_notice(const char* msg);
extern "C" void board_dbg_uart_apply(void) {
    const bool psram   = Config::dbg_uart && BoardPins::dbgUartBlockedByPsram();
    const bool blocked = Config::dbg_uart && !psram && BoardPins::dbgUartBlockedByZifi();
    const bool want    = Config::dbg_uart && !blocked && !psram;
    const int  inst    = BoardPins::dbgUartInstance();
    if (want && !Debug::uartActive()) {
        if (inst < 0 || !Debug::uartStart((unsigned)inst, BoardPins::dbgUartTxPin())) {
            Debug::log2SD("dbg uart: console NOT started (no pin or no heap for the ring)");
        } else {
            Debug::log("dbg uart: console on GP%u (UART%d) from Config; %s",
                       (unsigned)BoardPins::dbgUartTxPin(), inst, BoardPins::dbgUartNote());
        }
    } else if (!want && Debug::uartActive()) {
        Debug::log("dbg uart: console off (%s)", blocked ? "ZiFi owns this UART"
                   : psram ? "butter PSRAM on its pin" : "disabled in Config");
        Debug::uartStop();
    }
    Debug::uartSetWanted(want && Debug::uartActive());
    if (psram) {
        Debug::log2SD("dbg uart: GP%u is the butter PSRAM's CS1, console off",
                      (unsigned)BoardPins::dbgUartTxPin());
        osd_boot_notice("UART console off: PSRAM uses its pin");
    }
    if (blocked) {
        Debug::log2SD("dbg uart: yielded to ZiFi (same UART instance or pins)");
        osd_boot_notice("UART console off: ZiFi uses the same UART");
    }
    kbd_apply_pins();   // the pair follows the console (MURM1/PICO_PC), no-op elsewhere
}

extern "C" unsigned board_kbd_clock_pin(void) {
#ifdef KBDUSB
    return ps2kbd.clock_gpio();
#else
    return g_board.kbd_clock;
#endif
}

// ── Uptime across soft reboots ───────────────────────────────────────────────
// HWInfo's Uptime used raw time_us_64() (µs since the last chip reset), so an
// F12 reboot / video-mode switch / crash watchdog restarted it from zero.
// Accumulate the pre-reboot seconds in a watchdog scratch register instead:
// scratch survives a watchdog reboot but is cleared by a power-on / RUN-pin
// reset — exactly the boundary a "since power-on" uptime wants.
// scratch[3] = 0x55 tag (top byte) | uptime seconds (24 bits ≈ 194 days).
// scratch[2] = CodeOverlay's "load .zxovl on the next boot" tag (2026-12-01; it was
// MidiSynth's reflash request until 2026-11-27); 4..7
// belong to the SDK/bootrom watchdog_reboot vector.
#define UPTIME_SCRATCH  3
#define UPTIME_TAG      0x55000000u
#define UPTIME_TAG_MASK 0xFF000000u
static uint32_t s_uptime_offset_s = 0; // seconds accumulated before the last watchdog reboot

extern "C" uint32_t uptime_seconds(void) {
    return s_uptime_offset_s + (uint32_t)(time_us_64() / 1000000ULL);
}

// Called once at main() entry, before anything can arm the watchdog.
static void uptime_init(void) {
    uint32_t v = watchdog_hw->scratch[UPTIME_SCRATCH];
    if (board_soft_boot() && (v & UPTIME_TAG_MASK) == UPTIME_TAG)
        s_uptime_offset_s = v & ~UPTIME_TAG_MASK;
    watchdog_hw->scratch[UPTIME_SCRATCH] = UPTIME_TAG | (s_uptime_offset_s & ~UPTIME_TAG_MASK);
}

// Refreshed from the 150 ms input tick below so even a crash-path watchdog
// reboot (which never goes through esp_hard_reset) keeps the running total.
static inline void uptime_refresh(void) {
    watchdog_hw->scratch[UPTIME_SCRATCH] = UPTIME_TAG | (uptime_seconds() & ~UPTIME_TAG_MASK);
}

void repeat_me_for_input() {
    static uint32_t tickKbdRep1 = time_us_32();
    // 60 FPS loop
#define frame_tick (16666)
    static uint64_t tick = time_us_64();
#ifdef USE_NESPAD
    static bool tick1 = true;
#endif
    static uint64_t last_input_tick = tick;
#ifdef KBDUSB
        // PS/2 on every pump, not behind the 60 Hz gate: the joined RX FIFO holds
        // 8 codes, ~10 ms of rollover typing (release = F0 xx), and a 20 ms frame
        // between drains overflowed it (stuck key, hw m2p2 1.1.5). An empty FIFO
        // costs one register read.
        ps2kbd.tick();
#endif
        if (tick >= last_input_tick + frame_tick) {
#ifdef USE_NESPAD
            (tick1 ? NesPadSrc::tick1 : NesPadSrc::tick2)(); // split call for joy1 and 2
            tick1 = !tick1;
#endif
            last_input_tick = tick;
        }
        tick = time_us_64();
        repeat_handler();   // own deadline: 500 ms delay, ~30/s (ESPectrum.cpp)
        uint32_t tickKbdRep2 = time_us_32();
        if (tickKbdRep2 - tickKbdRep1 > 150000) { // housekeeping each 150 ms
            uptime_refresh();
#ifdef KBDUSB
            // PS/2 frames rejected by the driver's stop/parity check (each one
            // also resynced the SM). A burst right after boot = the keyboard's
            // own traffic raced the SM start; steady growth = a noisy line.
            {
                static uint32_t prev_bad_frames = 0;
                const uint32_t now_bad = ps2kbd.bad_frames();
                if (now_bad != prev_bad_frames) {
                    Debug::log("PS/2: bad frames=%u (+%u), SM resynced",
                               (unsigned)now_bad, (unsigned)(now_bad - prev_bad_frames));
                    prev_bad_frames = now_bad;
                }
                static uint32_t prev_ovf = 0;
                const uint32_t now_ovf = ps2kbd.overflows();
                if (now_ovf != prev_ovf) {
                    Debug::log("PS/2: FIFO overflow=%u (+%u), SM resynced, keys released",
                               (unsigned)now_ovf, (unsigned)(now_ovf - prev_ovf));
                    prev_ovf = now_ovf;
                }
            }
#endif
#ifdef KBDUSB
            // Recover HID interfaces whose IN endpoint lost its arm (see hid_app.cpp):
            // without this a single refused tuh_hid_receive_report() kills the keyboard
            // until re-plug — reproducible by loading a file from a USB stick.
            hid_app_rearm_tick();
#endif
#if defined(KBDUSB) && defined(ZERO2_PIO_USB_HOST)
            // PICOSPECCY_ZERO2_PIO_USB_HOST_V1: a PIO-USB TX state machine that never completes used to spin
            // inside the 1 ms SOF IRQ forever (whole-firmware freeze); the patched
            // library bails out after 500 us and counts it here. Non-zero = the bus
            // is glitching (bit-rate/jitter, cabling, hub) even though it recovers.
            if (g_pio_usb_live) {
                static uint32_t prev_tx_timeouts = 0;
                const uint32_t now_to = pio_usb_tx_timeouts;
                if (now_to != prev_tx_timeouts) {
                    Debug::log("PIO-USB: tx timeouts=%u (+%u)",
                               (unsigned)now_to, (unsigned)(now_to - prev_tx_timeouts));
                    prev_tx_timeouts = now_to;
                }
                // Bulk rate, at most once a second: packets/s x 64 B ~= the transfer
                // rate the PIO port is actually achieving.
                static uint32_t prev_bulk = 0, prev_bulk_us = 0;
                const uint32_t now_us = time_us_32();
                if (pio_usb_bulk_extra_xacts != prev_bulk && now_us - prev_bulk_us > 1000000) {
                    Debug::log("PIO-USB: bulk +%u xacts/s (~%u KB/s)",
                               (unsigned)(pio_usb_bulk_extra_xacts - prev_bulk),
                               (unsigned)((pio_usb_bulk_extra_xacts - prev_bulk) * 64u / 1024u));
                    prev_bulk = pio_usb_bulk_extra_xacts;
                    prev_bulk_us = now_us;
                }
            }
#endif
            tickKbdRep1 = tickKbdRep2;
        }

#ifdef KBDUSB
        tuh_task();
#endif
}

extern "C" void ts_render_core1_pump(void);
extern "C" bool ts_render_core1_prio(void);   // render queue pre-empts GS::pump (Video.cpp)
extern "C" bool ts_render_core1_busy(void);   // ...and ANY queued line does while the GS is idle-throttled
extern "C" volatile bool g_ts_c1_live;       // TS-Conf lines on core1 right now (Video.cpp)
extern "C" volatile bool g_ft_c1_live;       // TS-Conf VDAC2: the FT812 frame renderer is live (Video.cpp)
extern "C" void ft812_render_core1_pump(void);
extern "C" void next_render_core1_pump(void);
extern "C" volatile uint8_t g_sd_as_state;     // sdcard.c: a background SD read posted by DivMMC
extern "C" volatile uint8_t g_sd_c1_live;
extern "C" void sd_async_pump(void);
extern "C" volatile bool g_next_c1_live;     // Spectrum Next lines on core1 (NextVideo.cpp)
extern volatile uint32_t nx_w, nx_c;         // its row ring: posted / next to claim (NextVideo.cpp)
extern volatile uint8_t g_nx_c0wait;         // core0 is spinning in c1Drain
#ifdef VGA_HDMI
extern "C" void hdmi_lut_clear(void);       // zero the .hdmi_lut section (hdmi.c)
extern "C" void vga_reinit(void);
#endif
#ifdef TFT
extern "C" void refresh_lcd(void);
#endif

// Main RAM, not SCRATCH_X: that bank holds the HDMI line ISR and core1's stack and
// was 20 bytes short of the odd-line-count frame fix (2026-10-09). This loop only
// dispatches; its speed does not depend on the bank.
#if PERF_TRACE
volatile uint32_t g_c1_loop_us[3];   // core1 us a window in the loop's sd_async_pump / GS::pump / Hgfx::core1Pump (read by ElmHgfx)
#define C1LOOP(i, stmt) do { const uint32_t t_ = time_us_32(); stmt; g_c1_loop_us[i] = g_c1_loop_us[i] + (time_us_32() - t_); } while (0)
#else
#define C1LOOP(i, stmt) stmt
#endif
void __not_in_flash_func(render_core)() {
    multicore_lockout_victim_init();
    { extern size_t getFreeHeap(void); Debug::log("render: graphics_init begin, freeHeap=%u", (unsigned)getFreeHeap()); }
    graphics_init();
    { extern size_t getFreeHeap(void); Debug::log("render: graphics_init done, freeHeap=%u", (unsigned)getFreeHeap()); }
#if SOFTTV || PICOSPECCY_WIFI
    sem_release(&graphics_init_done_semaphore);
#endif
#ifdef VGA_HDMI
    // graphics_init() hardcodes line_VS_begin/end for 640x480 (490/491).
    // For 720x modes video_mode is already set by VIDEO::Reset() on core0,
    // so update vsync line numbers from the mode table now.
    extern bool SELECT_VGA;
    if (SELECT_VGA) vga_reinit();
#endif
    graphics_set_buffer(NULL, get_framebuffer_width(), get_framebuffer_height());
    graphics_set_bgcolor(0x000000);
    graphics_set_flashmode(true, false);
    sem_acquire_blocking(&vga_start_semaphore);
    g_sd_c1_live = 1;
    while (true) {
#ifdef TFT
        refresh_lcd();
#endif
        // A sector read DivMMC posted for the Z-Controller / DivSD (sdcard.c): it
        // runs here so core0 keeps emulating while the card works; the guest polls
        // for the data token meanwhile, as it would on a real card. One byte test
        // when nothing is posted. (NEXTVID::c1Pump pumps it too, between line batches.)
        if (__builtin_expect(g_sd_as_state == 1, 0)) C1LOOP(0, sd_async_pump());
        // (pcm_call() used to be called here. It has been an empty no-op since
        // audio moved into timer_callback, it lived in FLASH, and core1 spins
        // this loop thousands of times a frame right beside the TS-Conf
        // renderer — so every iteration paid an XIP fetch, through the cache
        // that renderer's own PSRAM reads are thrashing, for nothing.)
        // g_ts_c1_live (Video.cpp, .data) is what makes the two calls below safe:
        // their bodies live in the TS-Conf code overlay, whose SRAM belongs to the
        // heap on every other machine, so calling them there would be a jump into
        // heap data. The flag is only ever true while TS-Conf has the queue up.
        if (g_ts_c1_live) ts_render_core1_pump();   // TS-Conf whole-line renderer jobs posted by core0 (Video.cpp)
#if MOONSOUND
        // ZXM-MoonSound wave half: one bounded chunk (~32 samples) up to the
        // position core0 has published (MoonSplit.h). Never blocks on core0.
        if (g_moon_c1_live) MoonSplit::core1Pump();
#endif
        // PI-CARD MUSICA: one render chunk of a tracker module into the card ring
        // (flash body, the flag is the fast exit; the lock is taken only with room).
        if (g_pimus_c1_live) PiMusica::core1Pump();
        // TS-Conf VDAC2: one band of the FT812 display list per call (Video.cpp).
        // The body lives in flash, not the TS overlay, so the gate is only a
        // fast exit — no jump-into-heap hazard here.
        if (g_ft_c1_live) ft812_render_core1_pump();
#if PERF_TRACE && PERF_HIST
        pcprof_core1_poll();          // PCPROF_CORE=1: core1 arms its own SysTick (PcProf.cpp)
#endif
#if NXNEG_PROF && !NEXT_TRACE
        if (g_elm_c1_live) {                          // the core1 PC sampler for [NEG2] pf1 (eLeMeNt)
            static bool s_prof1e = false;
            if (!s_prof1e) { s_prof1e = true; NxFrameProf::initCore1(); }
        }
#endif
        if (g_elm_c1_live) C1LOOP(2, Hgfx::core1Pump());         // eLeMeNt ZX: HGFX engine + picture (flash body)
        if (g_next_c1_live) {                         // Spectrum Next scanlines (NextVideo.cpp)
#if NEXT_TRACE
            static bool s_prof1 = false;              // the core1 PC sampler (NEXT hostpc1)
            if (!s_prof1) { s_prof1 = true; NxFrameProf::initCore1(); }
#endif
            next_render_core1_pump();
        }
#ifndef SOFTTV
        // Wall-clock-locked: runs GS-Z80 at exactly 12 MHz off core0.
        // Under SOFTTV, GS::pump() runs in pcm_call_inner (core0) instead,
        // because video_timer_callbackTV at 30 kHz would starve it here.
        // Skipped while core0 is blocked on the TS render queue — but ONLY for a
        // card nobody is using (booting, or enabled and idle): those lines are
        // the frame's critical path and the GS runs on the slack (hw 2026-09-07:
        // a booting NeoGS cost 5 FPS on demo 0x7e1 otherwise). A card that is
        // playing keeps the plain alternation: Lode Runner (TS-Conf, GS music,
        // HALT-synced so a whole frame of lines is queued at once) had pump()
        // skipped ~12 ms per frame under the unconditional rule, one dt clamp
        // per frame, GS at 9.6 of 20 MHz — music at half tempo — while core0
        // idled 7.5 ms (hw 2026-09-07).
        // GS::enabled leads, and not only as an optimisation: GS::pump() and
        // GS::hostActive() both live in the GS code overlay (src/app/CodeOverlay.h),
        // whose SRAM belongs to the heap on a session that came up with General
        // Sound = Off, so calling either there would be a jump into heap data.
        // This is the ONLY GS entry point outside src/speccy/devices/gs/ that was not already
        // behind GS::enabled / GS::neogs / g_ngs_zxdma.
        // Idle-throttled card (GS::idleThrottled, set by pump() itself): nobody can
        // observe it, so ANY queued line goes first — the >32 rule let it take a
        // slice between every batch of a HALT-synced title's lines (fishbone,
        // 289 windows a frame): core0 `wait` 0.6 -> 1.7 ms, 48.8 -> 46 FPS at 576p
        // (hw 2026-10-13). hostActive() is false by construction while throttled.
        if (GS::enabled) {
            bool run = true;
            if (g_ts_c1_live) {
                if (GS::idleThrottled)            run = !ts_render_core1_busy();
                else if (ts_render_core1_prio())  run = GS::hostActive();
            } else if (g_next_c1_live) {
                // Spectrum Next: the same two rules (it had none — an enabled NeoGS
                // took a slice between every batch of 8 rows; Fluid, Layer 2 320 +
                // tilemap + sprites, core1 alone on the rows: 38 FPS, hw 2026-11-15).
                const uint32_t q = nx_w - nx_c;
                if (GS::idleThrottled)                 run = q == 0;
                else if (q > 32 || g_nx_c0wait)        run = GS::hostActive();
            } else if (g_elm_c1_live) {
                // eLeMeNt: the same rule for an idle-throttled card. NETHER (no GS use) had
                // the card take ~3.4 ms a frame of core1 between HGFX batches, core1 busy
                // 18.5 of 20.5 ms, frameEnd waiting up to 7.8 ms for it (hw 2026-11-28).
                if (GS::idleThrottled)                 run = Hgfx::c1QueueEmpty();
            }
            if (run) C1LOOP(1, GS::pump());
        }
#endif
        tight_loop_contents();
    }
    __unreachable();
}

#if SOFTTV
typedef struct tv_out_mode_t {
    // double color_freq;
    float color_index;
    COLOR_FREQ_t c_freq;
    enum graphics_mode_t mode_bpp;
    g_out_TV_t tv_system;
    NUM_TV_LINES_t N_lines;
    bool cb_sync_PI_shift_lines;
    bool cb_sync_PI_shift_half_frame;
} tv_out_mode_t;
extern tv_out_mode_t tv_out_mode;

bool color_mode=true;
bool toggle_color() {
    color_mode=!color_mode;
    if(color_mode) {
        tv_out_mode.color_index= 1.0f;
    } else {
        tv_out_mode.color_index= 0.0f;
    }

    return true;
}
#endif

// Butter PSRAM CS1 pin, 0xFF = none. .bss on purpose (a .data byte moves .bss across
// the SRAM bank groups): main() sets it before anything reads it (butter_psram_autodetect).
uint8_t psram_pin;
#include <hardware/exception.h>
#include <hardware/structs/qmi.h>
#include <hardware/structs/xip.h>
#include <hardware/regs/sysinfo.h>

// Runtime PSRAM kill-switch — the new UI's Debug > PSRAM row (Config::psram_enabled),
// applied once from ESPectrum::setup() right after Config::load() via
// board_psram_disable(). It is the runtime twin of the CMake `set(PSRAM OFF)`
// kill-switch: butter_psram_size() and psram_size() answer 0 for the whole session, so
// every consumer (Buffer pools, MemESP page placement, GS, DivMMC, the Profi layout)
// takes its no-PSRAM path exactly as it would in a PSRAM-less build.
//
// The one difference from the CMake switch is deliberate: the chip is still probed and
// initialized at boot. That is what lets the menu offer the row only on boards that
// really have PSRAM — and lets it be switched back on without a reflash. Nothing ever
// touches the chip afterwards, because every size query returns 0.
static bool psram_disabled_runtime = false;

#ifdef BUTTER_PSRAM
#define MB16 (16ul << 20)
#define MB8 (8ul << 20)
#define MB4 (4ul << 20)
#define MB1 (1ul << 20)
uint8_t* PSRAM_DATA = (uint8_t*)0x11000000;
static int BUTTER_PSRAM_SIZE = -1;

// The divider (and the 135 MHz ceiling, PSRAM_QMI_SCK_HW_MAX_MHZ) is app/QmiSck.h's:
// the Overclock menu labels its rows with the same rule.
static void __not_in_flash_func(psram_retiming)() {
    const int clock_hz = clock_get_hz(clk_sys);
    int divisor = (int)qmi_psram_clkdiv((uint32_t)clock_hz, Config::max_psram_freq);
    int rxdelay = divisor;
    if (clock_hz / divisor > 100000000) rxdelay += 1;
    const int clock_period_fs = 1000000000000000ll / clock_hz;
    // MAX_SELECT is a 6-bit field (units of 64 sys clocks, 8 us tCEM): 504 MHz gives
    // exactly 63, anything faster overflowed into SELECT_HOLD and left a CS window
    // of a few hundred ns — PSRAM corruption on both cores (found at 540 MHz).
    int max_select = (125 * 1000000) / clock_period_fs;
    if (max_select > 63) max_select = 63;
    const int min_deselect = (18 * 1000000 + (clock_period_fs - 1)) / clock_period_fs - (divisor + 1) / 2;
    qmi_hw->m[1].timing = 1 << QMI_M1_TIMING_COOLDOWN_LSB |
                          QMI_M1_TIMING_PAGEBREAK_VALUE_1024 << QMI_M1_TIMING_PAGEBREAK_LSB |
                          max_select << QMI_M1_TIMING_MAX_SELECT_LSB |
                          min_deselect << QMI_M1_TIMING_MIN_DESELECT_LSB |
                          rxdelay << QMI_M1_TIMING_RXDELAY_LSB |
                          divisor << QMI_M1_TIMING_CLKDIV_LSB;
}
static uint32_t __not_in_flash_func(butter_psram_probe)() {
    if (BUTTER_PSRAM_SIZE != -1) return BUTTER_PSRAM_SIZE;
    for(register int i = MB8; i < MB16; i += 4096)
        PSRAM_DATA[i] = 16;
    for(register int i = MB4; i < MB8; i += 4096)
        PSRAM_DATA[i] = 8;
    for(register int i = MB1; i < MB4; i += 4096)
        PSRAM_DATA[i] = 4;
    for(register int i = 0; i < MB1; i += 4096)
        PSRAM_DATA[i] = 1;
    register uint32_t res = PSRAM_DATA[MB16 - 4096];
    for (register int i = MB16 - MB1; i < MB16; i += 4096) {
        if (res != PSRAM_DATA[i]) {
            BUTTER_PSRAM_SIZE = 0;
            return 0;
        }
    }
    // A floating bus (no chip) can read back a consistent garbage value (e.g.
    // 0xFF); only the markers actually planted by the probe are trustworthy.
    if (res != 1 && res != 4 && res != 8 && res != 16)
        res = 0;
    BUTTER_PSRAM_SIZE = res << 20;
    return BUTTER_PSRAM_SIZE;
}

// What every consumer asks: usable butter PSRAM. 0 while the runtime kill-switch is on.
uint32_t __not_in_flash_func(butter_psram_size)() {
    if (psram_disabled_runtime) return 0;
    return butter_psram_probe();
}

// The probe result regardless of the switch — "is there a chip on this board at all",
// which is what decides whether the Debug > PSRAM row is offered.
uint32_t __not_in_flash_func(butter_psram_probed)() { return butter_psram_probe(); }

// Probe for a PSRAM chip on XIP CS1 via QMI direct mode: exit QPI (0xF5) in
// case the chip is still in QPI after a warm reboot, then Read ID (0x9F).
// APS6404-compatible chips answer MF ID 0x0D, KGD 0x5D; with no chip the SD
// lines float and read 0x00/0xFF. Must run entirely from RAM: while direct
// mode is enabled any flash (CS0) access would deadlock the QMI.
static bool __no_inline_not_in_flash_func(psram_detect)() {
    for (int attempt = 0; attempt < 3; ++attempt) {
        // Exit QPI mode (quad-width single byte, output enabled)
        qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
        qmi_hw->direct_tx = QMI_DIRECT_TX_OE_BITS |
                            (QMI_DIRECT_TX_IWIDTH_VALUE_Q << QMI_DIRECT_TX_IWIDTH_LSB) |
                            0xF5;
        while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS)
            ;
        (void)qmi_hw->direct_rx;
        qmi_hw->direct_csr &= ~QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
        for (volatile int d = 0; d < 64; ++d)   // respect min CS deselect time
            ;

        // Read ID: 0x9F + 3 address bytes, then MF ID and KGD
        qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
        uint8_t mfid = 0, kgd = 0;
        for (int i = 0; i < 6; ++i) {
            qmi_hw->direct_tx = (i == 0) ? 0x9F : 0xFF;
            while (!(qmi_hw->direct_csr & QMI_DIRECT_CSR_TXEMPTY_BITS))
                ;
            while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS)
                ;
            uint8_t b = (uint8_t)qmi_hw->direct_rx;
            if (i == 4) mfid = b;
            else if (i == 5) kgd = b;
        }
        qmi_hw->direct_csr &= ~QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
        for (volatile int d = 0; d < 64; ++d)
            ;

        if (kgd == 0x5D || mfid == 0x5D)
            return true;
        // The first transaction after a chip reset is known to come back
        // garbage on some chips (see init_psram in psram_spi.c) — retry.
    }
    return false;
}
void __no_inline_not_in_flash_func(psram_init)(uint cs_pin) {
    gpio_set_function(cs_pin, GPIO_FUNC_XIP_CS1);

    // DIRECT-MODE WINDOW — strict discipline (root cause of the intermittent
    // post-reset boot hang, hw-traced 2026-07-07): while DIRECT_CSR.EN is set,
    // ANY flash (CS0) fetch stalls the core forever. That includes (a) calls
    // into flash-resident code — psram_retiming() used to run inside this
    // window and its clock_get_hz() is flash code, so the boot hung whenever
    // that line wasn't already XIP-cache-resident — and (b) any IRQ whose
    // handler lives in flash (USB is live here: tuh_init ran before us). So:
    // IRQs off for the whole window, nothing but RAM code inside, and the
    // window ends BEFORE psram_retiming/format setup (plain register writes
    // that don't need direct mode).
    const uint32_t ints = save_and_disable_interrupts();

    // Enable direct mode (manual CS for the ID probe), clkdiv of 30.
    qmi_hw->direct_csr = 30 << QMI_DIRECT_CSR_CLKDIV_LSB | QMI_DIRECT_CSR_EN_BITS;
    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS)
        ;

    // No chip on CS1 (board assembled without PSRAM): leave XIP CS1 unconfigured.
    // Without this check the size probe below reads a floating bus, which can
    // return a consistent garbage value and report a chip that is not there.
    if (!psram_detect()) {
        qmi_hw->direct_csr = 0;
        restore_interrupts(ints);
        BUTTER_PSRAM_SIZE = 0;
        return;
    }

    // Re-enter direct mode with auto CS, clkdiv of 10.
    qmi_hw->direct_csr = 10 << QMI_DIRECT_CSR_CLKDIV_LSB | \
                               QMI_DIRECT_CSR_EN_BITS | \
                               QMI_DIRECT_CSR_AUTO_CS1N_BITS;
    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS)
        ;

    // Enable QPI mode on the PSRAM
    const uint CMD_QPI_EN = 0x35;
    qmi_hw->direct_tx = QMI_DIRECT_TX_NOPUSH_BITS | CMD_QPI_EN;

    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS)
        ;

    // END of the direct-mode window — flash code is safe again from here on.
    qmi_hw->direct_csr = 0;
    restore_interrupts(ints);

    psram_retiming();

    // Set PSRAM commands and formats
    qmi_hw->m[1].rfmt =
        QMI_M0_RFMT_PREFIX_WIDTH_VALUE_Q << QMI_M0_RFMT_PREFIX_WIDTH_LSB |\
        QMI_M0_RFMT_ADDR_WIDTH_VALUE_Q   << QMI_M0_RFMT_ADDR_WIDTH_LSB |\
        QMI_M0_RFMT_SUFFIX_WIDTH_VALUE_Q << QMI_M0_RFMT_SUFFIX_WIDTH_LSB |\
        QMI_M0_RFMT_DUMMY_WIDTH_VALUE_Q  << QMI_M0_RFMT_DUMMY_WIDTH_LSB |\
        QMI_M0_RFMT_DATA_WIDTH_VALUE_Q   << QMI_M0_RFMT_DATA_WIDTH_LSB |\
        QMI_M0_RFMT_PREFIX_LEN_VALUE_8   << QMI_M0_RFMT_PREFIX_LEN_LSB |\
        6                                << QMI_M0_RFMT_DUMMY_LEN_LSB;

    qmi_hw->m[1].rcmd = 0xEB;

    qmi_hw->m[1].wfmt =
        QMI_M0_WFMT_PREFIX_WIDTH_VALUE_Q << QMI_M0_WFMT_PREFIX_WIDTH_LSB |\
        QMI_M0_WFMT_ADDR_WIDTH_VALUE_Q   << QMI_M0_WFMT_ADDR_WIDTH_LSB |\
        QMI_M0_WFMT_SUFFIX_WIDTH_VALUE_Q << QMI_M0_WFMT_SUFFIX_WIDTH_LSB |\
        QMI_M0_WFMT_DUMMY_WIDTH_VALUE_Q  << QMI_M0_WFMT_DUMMY_WIDTH_LSB |\
        QMI_M0_WFMT_DATA_WIDTH_VALUE_Q   << QMI_M0_WFMT_DATA_WIDTH_LSB |\
        QMI_M0_WFMT_PREFIX_LEN_VALUE_8   << QMI_M0_WFMT_PREFIX_LEN_LSB;

    qmi_hw->m[1].wcmd = 0x38;

    // Enable writes to PSRAM
    hw_set_bits(&xip_ctrl_hw->ctrl, XIP_CTRL_WRITABLE_M1_BITS);

    // init size
    butter_psram_size();
}

// Which QMI CS1 pin the butter PSRAM hangs off: XIP_CS1n exists on GPIO 0, 8, 19 and
// 47 only, and the board's BUTTER_PSRAM_PINS (cmake/board.cmake) lists those that are
// safe to drive at power-up, in probe order. The first one whose chip answers the Read
// ID (psram_detect) wins; a pin that does not answer goes back to its reset function,
// or it would stay a second CS1 output beside the winner. psram_pin = 0xFF: no chip.
static void butter_psram_autodetect() {
    const uint8_t* cand = g_board.butter_psram_pins;     // 0xFF-terminated
    const bool a = chip_is_rp2350a();
    // A console started at main() entry (DBG_UART_DEFAULT image) may sit on a candidate
    // (GP0): it steps aside for the probe and comes back only if the pin stayed free.
    const uint8_t dbg_pin = Debug::uartActive() ? BoardPins::dbgUartTxPin() : 0xFF;
    psram_pin = 0xFF;
    for (unsigned i = 0; i < sizeof(g_board.butter_psram_pins) && cand[i] != 0xFF; i++) {
        const uint8_t p = cand[i];
        if (a && p > 29) continue;                     // GPIO47: QFN-80 only
        if (p == dbg_pin) Debug::uartStop();
        BUTTER_PSRAM_SIZE = -1;
        psram_init(p);
        if (BUTTER_PSRAM_SIZE != 0) { psram_pin = p; break; }
        gpio_deinit(p);
        Debug::log("main: no butter PSRAM on GP%u", (unsigned)p);
    }
    if (dbg_pin != 0xFF && !Debug::uartActive() && psram_pin != dbg_pin)
        Debug::uartStart((unsigned)BoardPins::dbgUartInstance(), dbg_pin);
}
#else
uint8_t* PSRAM_DATA = (uint8_t*)0;
uint32_t __not_in_flash_func(butter_psram_size)()   { return 0; }
uint32_t __not_in_flash_func(butter_psram_probed)() { return 0; }
#endif

// Config::psram_enabled == false: run the rest of the session as if the board had no
// PSRAM at all (see psram_disabled_runtime). One-way and boot-only — pages are placed
// during setup(), so re-enabling needs the reboot the menu asks for.
void board_psram_disable() {
    psram_disabled_runtime = true;
    psram_set_disabled(true);   // the SPI/PIO chip (MURM1) reports absent too
}

// ── warm firmware restart (app/WarmBoot.h) ─────────────────────────────────────
extern uint8_t flash_qe;            // flash_qe_fix() results, defined below
extern uint8_t flash_qe_diag[6];
#ifdef VGA_HDMI
extern "C" uint8_t linkVGA01;       // vga-nextgen only: TFT / TV images have no probe
#endif
// What survives the jump to the reset handler: crt0 neither copies nor zeroes
// .uninitialized_data. Everything the skipped init steps would have produced.
#define WARM_MAGIC 0x5741524Du   // "WARM"
struct WarmState {
    uint32_t magic;
    uint32_t clk_hz[CLK_COUNT];  // clock_get_hz() answers from a .bss table
    int32_t  butter_size;        // BUTTER_PSRAM_SIZE (the probe result)
    uint8_t  psram_pin;
    uint8_t  link_vga;           // linkVGA01 (testPins)
    uint8_t  jedec[4];           // rx[] (flash_info)
    uint8_t  flash_qe;
    uint8_t  qe_diag[6];
    uint32_t check;
};
static WarmState __uninitialized_ram(s_warm_state);
static bool s_warm_boot;         // .bss: decided by warm_early_resets, before anything else

static uint32_t warm_check(const WarmState& w) {
    const uint32_t* p = (const uint32_t*)&w;
    uint32_t h = 0x9E3779B9u;
    for (size_t i = 0; i < offsetof(WarmState, check) / 4; i++) h = (h ^ p[i]) * 0x01000193u;
    return h;
}

extern "C" bool board_warm_boot(void) { return s_warm_boot; }
extern "C" bool board_soft_boot(void) { return s_warm_boot || watchdog_caused_reboot(); }

// The blocks a warm restart puts back into reset: every one a cold boot resets, except
// what keeps the chip running from flash and PSRAM at its clock — the PLLs, the QSPI
// pads and IO (flash + the QMI), IO_BANK0 / PADS_BANK0 (the PSRAM's CS1 is a bank-0
// GPIO; the other pins are put back to their reset state by hand) — and SYSCFG / JTAG,
// which a cold boot's early reset leaves alone too (USB-to-SWD).
static constexpr uint32_t WARM_RESET_MASK = RESETS_RESET_BITS & ~(
    (1u << RESET_IO_QSPI) | (1u << RESET_PADS_QSPI) |
    (1u << RESET_PLL_USB) | (1u << RESET_PLL_SYS) |
    (1u << RESET_IO_BANK0) | (1u << RESET_PADS_BANK0) |
    (1u << RESET_SYSCFG) | (1u << RESET_JTAG));

// Runtime init (registered in place of the SDK's, PICO_RUNTIME_SKIP_INIT_EARLY_RESETS
// / _CLOCKS in CMakeLists.txt): the cold boot runs the SDK's own; a warm boot has its
// peripherals in reset already (warm_tail) and must not touch the PLLs or IO_BANK0.
static void warm_early_resets(void) {
    s_warm_boot = s_warm_state.magic == WARM_MAGIC && s_warm_state.check == warm_check(s_warm_state);
    s_warm_state.magic = 0;      // once: a crash before the next restart boots cold
    if (!s_warm_boot) runtime_init_early_resets();
}
PICO_RUNTIME_INIT_FUNC_HW(warm_early_resets, PICO_RUNTIME_INIT_EARLY_RESETS);

static void warm_clocks(void) {
    if (!s_warm_boot) { runtime_init_clocks(); return; }
    // The clocks run as the last session left them; only the table clock_get_hz()
    // reads came back zeroed. The tick generators (clk_ref, not in RESETS) still run.
    for (uint i = 0; i < CLK_COUNT; i++) clock_set_reported_hz((clock_handle_t)i, s_warm_state.clk_hz[i]);
}
PICO_RUNTIME_INIT_FUNC_HW(warm_clocks, PICO_RUNTIME_INIT_CLOCKS);

extern "C" uint32_t __vectors[];
extern char __StackTop;          // linker symbol (also used by the fault handler below)

extern "C" __attribute__((noreturn, noinline, used)) void warm_tail(void) {
    save_and_disable_interrupts();
    uptime_refresh();            // the timer restarts from 0; the scratch keeps the total
    WarmState& w = s_warm_state;
    for (uint i = 0; i < CLK_COUNT; i++) w.clk_hz[i] = clock_get_hz((clock_handle_t)i);
#ifdef BUTTER_PSRAM
    w.butter_size = BUTTER_PSRAM_SIZE;
#else
    w.butter_size = 0;
#endif
    w.psram_pin = psram_pin;
#ifdef VGA_HDMI
    w.link_vga = linkVGA01;
#else
    w.link_vga = 0;
#endif
    memcpy(w.jedec, rx, sizeof w.jedec);
    w.flash_qe = flash_qe;
    memcpy(w.qe_diag, flash_qe_diag, sizeof w.qe_diag);
    // Core1: parked by the reboot prologue (or never launched) — stop it for good; the
    // next boot's multicore_launch_core1 starts it from the bootrom as after a reset.
    multicore_reset_core1();
    // The butter arena, as close_all() clears it for the hard reboot — the QMI keeps CS1.
#ifdef BUTTER_PSRAM
    if (w.butter_size > 0 && !psram_disabled_runtime) memset((void*)PSRAM_DATA, 0, (size_t)w.butter_size);
#endif
    // Interrupts: nothing may fire between here and the new runtime's vector table.
    for (uint i = 0; i < count_of(nvic_hw->icer); i++) { nvic_hw->icer[i] = ~0u; nvic_hw->icpr[i] = ~0u; }
    systick_hw->csr = 0;
    scb_hw->icsr = M33_ICSR_PENDSVCLR_BITS | M33_ICSR_PENDSTCLR_BITS;
    // DMA, PIO, HSTX, USB, UART, SPI, I2C, PWM, timers, ADC...: back into reset.
    reset_block_mask(WARM_RESET_MASK);
    // Bank-0 pins as an IO_BANK0 reset would leave them, the PSRAM's CS1 excepted;
    // SIO output / output-enable too (the PSM reset of a cold boot clears SIO).
    const bool keepCs1 = w.butter_size > 0;
    for (uint p = 0; p < NUM_BANK0_GPIOS; p++) {
        if (keepCs1 && p == w.psram_pin) continue;
        io_bank0_hw->io[p].ctrl = IO_BANK0_GPIO0_CTRL_RESET;
        pads_bank0_hw->io[p] = PADS_BANK0_GPIO0_RESET;
    }
    for (uint i = 0; i < count_of(io_bank0_hw->intr); i++) {
        io_bank0_hw->proc0_irq_ctrl.inte[i] = 0;
        io_bank0_hw->proc1_irq_ctrl.inte[i] = 0;
        io_bank0_hw->dormant_wake_irq_ctrl.inte[i] = 0;
        io_bank0_hw->intr[i] = ~0u;          // the edge latches
    }
    sio_hw->gpio_oe_clr = ~0u;
    sio_hw->gpio_clr = ~0u;
    sio_hw->gpio_hi_oe_clr = 0xFFFFu;        // GPIO32-47 only: the upper bits are QSPI / USB
    sio_hw->gpio_hi_clr = 0xFFFFu;
    w.magic = WARM_MAGIC;
    w.check = warm_check(w);
    // Into crt0 the way the bootrom enters it: privileged thread mode on MSP, no FP
    // context, the flash vector table, MSP from its first word, the reset handler.
    register uint32_t* vt asm("r2") = __vectors;
    __asm volatile (
        "movs r0, #0          \n"
        "msr  msplim, r0      \n"
        "msr  control, r0     \n"
        "isb                  \n"
        "ldr  r1, =0xE000ED08 \n"   // SCB->VTOR
        "str  r2, [r1]        \n"
        "dsb                  \n"
        "isb                  \n"
        "ldr  r0, [r2]        \n"
        "msr  msp, r0         \n"
        "ldr  r0, [r2, #4]    \n"
        "bx   r0              \n"
        :: "r"(vt) : "r0", "r1", "memory");
    __builtin_unreachable();
}

extern "C" void board_warm_restart(void) {
    // From thread mode only: a reset handler entered from an exception would run the
    // whole boot in handler mode. Nothing calls this from an ISR; if it ever does, the
    // full reboot is the safe answer.
    uint32_t ipsr;
    __asm volatile ("mrs %0, ipsr" : "=r"(ipsr));
    if (ipsr & 0x1FF) { watchdog_enable(1, true); while (true) {} }
    // Finish on the core0 SRAM stack from its top, guard off: the butter arena that
    // warm_tail clears may hold the stack we are on (the net/zip alt-stack, see
    // OSD::esp_hard_reset).
    __asm volatile (
        "movs r1, #0        \n"
        "msr  msplim, r1    \n"
        "msr  msp, %0       \n"
        "bl   warm_tail     \n"
        :: "r"(&__StackTop) : "r1", "memory");
    __builtin_unreachable();
}

// Linker-defined per-core stack bounds: core0 = top of main RAM (__Stack*, 8 KB —
// moved out of SCRATCH_Y 2026-07-26), core1 = SCRATCH_X (__StackOne*). The fault can fire on EITHER core, so pick the
// right bounds by the SIO CPUID — otherwise a normal core1 SP looks like a core0
// "overflow" (it sits in SCRATCH_X, below __StackBottom) and mislabels the fault.
extern char __StackBottom;
extern char __StackTop;
extern char __StackOneBottom;
extern char __StackOneTop;

// ── Crash -> reboot -> a notice after the restart (2026-12-15) ───────────────
// The first fault records what happened here and reboots the chip at once (the
// UART lines go out meanwhile); the next boot queues a boot notice from it. The record
// lives in .uninitialized_data like BoardSelect's s_pending: crt0 leaves it alone and
// a watchdog reset keeps SRAM, so `count` counts the crashes since power-on (POR
// leaves garbage, which the check rejects). Before this the handler returned and the
// core faulted again until it gave up: a hung board until the user pulled the power.
#define CRASH_MAGIC 0x43525348u   // "CRSH"
// kind: 0 = a fault (pc/lr/cfsr), 1 = a panic() (msg). check = hash of every word before it.
struct CrashRec { uint32_t magic, kind, pc, lr, cfsr, core, count, pending; char msg[48]; uint32_t check; };
static CrashRec __uninitialized_ram(s_crash);
static uint32_t crash_check(const CrashRec& c) {
    const uint32_t* p = (const uint32_t*)&c;
    uint32_t h = 0x811C9DC5u;
    for (size_t i = 0; i < offsetof(CrashRec, check) / 4; i++) h = (h ^ p[i]) * 0x01000193u;
    return h;
}
static bool crash_valid() { return s_crash.magic == CRASH_MAGIC && s_crash.check == crash_check(s_crash); }

void __not_in_flash_func(flash_timings_transition)(int from_mhz, int to_mhz);
void flash_timings(int mhz);

static const char* crash_kind(uint32_t cfsr) {
    if (cfsr & (1u << 20)) return "stack overflow";
    if (cfsr & 0xFFFF0000u) return "usage fault";
    if (cfsr & 0x0000FF00u) return "bus fault";
    if (cfsr & 0x000000FFu) return "memory fault";
    return "hard fault";
}

// Boot side: queue the notice once (setup() shows it with the first frame).
static void crash_boot_report() {
    if (!crash_valid() || !s_crash.pending) return;
    s_crash.pending = 0;
    s_crash.check = crash_check(s_crash);
    char msg[112];
    s_crash.msg[sizeof(s_crash.msg) - 1] = 0;
    if (s_crash.kind == 1) {
        Debug::log("crash: previous session died, #%u core%u PANIC: %s",
                   (unsigned)s_crash.count, (unsigned)s_crash.core, s_crash.msg);
        snprintf(msg, sizeof(msg), "Restarted after a crash (#%u):\ncore%u PANIC %s",
                 (unsigned)s_crash.count, (unsigned)s_crash.core, s_crash.msg);
    } else {
        Debug::log("crash: previous session died, #%u core%u %s PC=%08x LR=%08x CFSR=%08x",
                   (unsigned)s_crash.count, (unsigned)s_crash.core, crash_kind(s_crash.cfsr),
                   (unsigned)s_crash.pc, (unsigned)s_crash.lr, (unsigned)s_crash.cfsr);
        snprintf(msg, sizeof(msg), "Restarted after a crash (#%u):\ncore%u %s at %08X",
                 (unsigned)s_crash.count, (unsigned)s_crash.core, crash_kind(s_crash.cfsr),
                 (unsigned)s_crash.pc);
    }
    osd_boot_notice(msg);
}

// Fault side: always reboots. Not gated on DHCSR.C_DEBUGEN: it stays set after any SWD
// session (OpenOCD flashing) until power-off, and with it the first hw test never
// rebooted (2026-12-15: Crash test hung). A real debug session halts the core within the
// 3 s fallback, and a halted core pauses the watchdog (pause_on_debug).

static void crash_record(uint32_t kind, uint32_t pc, uint32_t lr, uint32_t cfsr, uint32_t core,
                         const char* msg) {
    const uint32_t n = crash_valid() ? s_crash.count + 1 : 1;
    s_crash.kind = kind; s_crash.pc = pc; s_crash.lr = lr; s_crash.cfsr = cfsr; s_crash.core = core;
    s_crash.count = n; s_crash.pending = 1;
    memset(s_crash.msg, 0, sizeof(s_crash.msg));
    if (msg) strncpy(s_crash.msg, msg, sizeof(s_crash.msg) - 1);
    s_crash.magic = CRASH_MAGIC;
    s_crash.check = crash_check(s_crash);
}

// The reboot OSD::esp_hard_reset's tail does: clock back to 150 MHz
// and the regulator to 1.10 V first (a watchdog reset keeps the overclock voltage and
// one m1p2 never came back from that), then the watchdog. No wait before it: fault_log
// is synchronous, the dump is out on the UART already (a 10 s wait was dropped on the
// owner's call, 2026-12-15: nothing to wait for). The caller armed a 3 s
// watchdog first: if anything here faults again (lockup) or hangs, the chip still resets.
static void __attribute__((noreturn)) crash_reboot(const char* who) {
    Debug::fault_log("%s: rebooting now", who);
    const uint64_t t1 = time_us_64();
    while (time_us_64() - t1 < 20000ull) { }   // let the UART FIFO drain
    save_and_disable_interrupts();
    const uint32_t cur_mhz = clock_get_hz(clk_sys) / 1000000u;
    flash_timings_transition((int)cur_mhz, 150);
    set_sys_clock_khz(150 * 1000, true);
    flash_timings(150);
    vreg_set_voltage(VREG_VOLTAGE_1_10);
    busy_wait_ms(5);
    watchdog_enable(1, true);
    while (true) { }
}

// panic() (PICO_PANIC_FUNCTION=crash_panic, CMakeLists.txt): pico_malloc's "Out of
// memory", SDK asserts, hard_assert. The SDK's stock panic printed through stdio (the
// print mutex; a panic on the other core could deadlock it) and then stopped on bkpt:
// a hung board. Now: the message through fault_log (static per-core buffer, no heap),
// recorded, reboot, notice after the restart.
extern "C" void __printflike(1, 0) crash_panic(const char* fmt, ...) {
    static volatile int entered = 0;
    if (entered++) { while (true) { } }       // a panic inside the panic path: wait for the watchdog
    watchdog_enable(3000, true);
    const uint32_t core = *(volatile uint32_t*)0xD0000000u;
    static char text[96];
    text[0] = 0;
    if (fmt) {
        va_list a;
        va_start(a, fmt);
        vsnprintf(text, sizeof(text), fmt, a);
        va_end(a);
        for (char* c = text; *c; c++) if (*c == '\n' || *c == '\r') *c = ' ';
    }
    Debug::fault_log("*** PANIC *** core%u: %s", (unsigned)core, text);
    crash_record(1, 0, 0, 0, core, text);
    crash_reboot("PANIC");
}

// C linkage so the naked-asm `b sigbus_handler` resolves without mangling.
extern "C" void sigbus_handler(uint32_t *frame, uint32_t exc_return, const uint32_t *hi) {
    static int count = 0;
    if (++count > 3) return;
    // The first fault owns the reboot. Armed before the logging below: a fault
    // inside it (a lockup) is then still a reset, 3 s later.
    const bool reboot = count == 1;
    if (reboot) watchdog_enable(3000, true);
    // Exception frame: [0]=r0 [1]=r1 [2]=r2 [3]=r3 [4]=r12 [5]=LR [6]=PC [7]=xPSR.
    // LR = the return address of the function that faulted (addr2line that).
    // `frame` ~= the SP at fault time; ovf = SP below this core's stack bottom.
    uint32_t pc   = frame[6];
    uint32_t lr   = frame[5];
    uint32_t sp   = (uint32_t)frame;
    uint32_t core = *(volatile uint32_t*)0xD0000000u;   // SIO CPUID (0 or 1)
    uint32_t bot  = core ? (uint32_t)(uintptr_t)&__StackOneBottom : (uint32_t)(uintptr_t)&__StackBottom;
    uint32_t top  = core ? (uint32_t)(uintptr_t)&__StackOneTop    : (uint32_t)(uintptr_t)&__StackTop;
    int ovf = (sp < bot);
    // CFSR/BFAR only exist on Cortex-M3+ (not M0+)
    uint32_t cfsr = *(volatile uint32_t*)0xE000ED28u;
    uint32_t bfar = *(volatile uint32_t*)0xE000ED38u;
    // PICO_USE_STACK_GUARDS: on an MSPLIM violation (UFSR.STKOF, CFSR bit 20)
    // v8-M clamps SP to the limit and suppresses the frame push — so sp==bot,
    // frame[] contents are garbage, and only the STKOF bit tells the story.
    if (cfsr & (1u << 20)) ovf = 1;
    // NEVER printf here: stdio takes print_mutex and WFEs — blocking inside an
    // exception. If the other core died holding the mutex the handler freezes
    // the whole machine, and a mutex assert on the faulted core escalates to a
    // double fault → LOCKUP (hw-seen: core1 LOCKUP + core0 handler parked on
    // print_mutex = "F11 hangs hard, nothing in the log").
    Debug::fault_log("SIGBUS[%d] core%u: PC=%08x LR=%08x SP=%08x CFSR=%08x BFAR=%08x stackOvf=%d (bot=%08x top=%08x)",
           count, (unsigned)core, (unsigned)pc, (unsigned)lr, (unsigned)sp, (unsigned)cfsr, (unsigned)bfar,
           ovf, (unsigned)bot, (unsigned)top);
    // Second line, only on the first fault: the registers plus the words just above
    // the exception frame — i.e. the top of the faulting function's own frame. PC and
    // LR alone cannot tell a wild indirect branch from an overwritten return address
    // (hw 2026-08-13: PC in .bss with LR still valid, and neither function on the
    // path has an indirect branch — the answer has to come out of the frame). Bounded
    // to what fault_log's 192-byte line holds, and only while SP is sane.
    if (count == 1) {
        // EXC_RETURN bit 4 clear = extended (FP) frame: 26 words, not 8. Whether the
        // faulting chain used the FPU is not a detail here — rvmWD1793Step opens with
        // `vpush {d8}` — and reading the caller's frame at the wrong offset would just
        // print FP registers dressed up as return addresses.
        const unsigned fwords = (exc_return & 0x10u) ? 8u : 26u;
        if (sp >= bot && sp + (fwords + 8) * sizeof(uint32_t) <= top) {
            Debug::fault_log("SIGBUS regs: r0=%08x r1=%08x r2=%08x r3=%08x r12=%08x xpsr=%08x exc=%08x",
                   (unsigned)frame[0], (unsigned)frame[1], (unsigned)frame[2],
                   (unsigned)frame[3], (unsigned)frame[4], (unsigned)frame[7],
                   (unsigned)exc_return);
            // r4-r11 as they were at the fault (the trampoline pushes them): in this
            // RAM-resident code they hold the section anchors and address registers of
            // the function that was running, so a PC that equals one of them names the
            // frame whose saved slot the pop read (hw 2026-10-22: PC = &VIDEO::ts_line_t
            // out of Ports::output's epilogue on the Next, SP 16 bytes low).
            Debug::fault_log("SIGBUS r4-r11: %08x %08x %08x %08x %08x %08x %08x %08x",
                   (unsigned)hi[0], (unsigned)hi[1], (unsigned)hi[2], (unsigned)hi[3],
                   (unsigned)hi[4], (unsigned)hi[5], (unsigned)hi[6], (unsigned)hi[7]);
            const uint32_t* c = frame + fwords;   // top of the faulting function's frame
            // 32 words of the caller's frames (bounded by the stack top): enough to see
            // the return addresses of three or four callers, not just the first.
            for (unsigned i = 0; i < 32 && sp + (fwords + i + 8) * sizeof(uint32_t) <= top; i += 8)
                Debug::fault_log("SIGBUS stk(%u)+%u: %08x %08x %08x %08x %08x %08x %08x %08x",
                       fwords, i, (unsigned)c[i], (unsigned)c[i + 1], (unsigned)c[i + 2], (unsigned)c[i + 3],
                       (unsigned)c[i + 4], (unsigned)c[i + 5], (unsigned)c[i + 6], (unsigned)c[i + 7]);
            // The whole call chain: every word up to the stack top that looks like a
            // Thumb return address (odd, inside flash .text or the RAM code in .data).
            // A stack overflow is decided by frames far above the 32 words above
            // (hw 2026-12-15: Pss::load's 3 KB frame six callers up). Data words
            // that happen to be code pointers show up too; addr2line sorts them out.
            extern char __logical_binary_start, __etext, __data_start__, __data_end__;
            const uint32_t f0 = (uint32_t)(uintptr_t)&__logical_binary_start, f1 = (uint32_t)(uintptr_t)&__etext;
            const uint32_t r0 = (uint32_t)(uintptr_t)&__data_start__,         r1 = (uint32_t)(uintptr_t)&__data_end__;
            uint32_t ra[8];
            unsigned n = 0, total = 0;
            for (const uint32_t* w = c + 32; (uint32_t)(uintptr_t)w < top && total < 48; w++) {
                const uint32_t v = *w;
                if (!(v & 1) || !((v >= f0 && v < f1) || (v >= r0 && v < r1))) continue;
                ra[n++] = v; total++;
                if (n == 8) {
                    Debug::fault_log("SIGBUS ret: %08x %08x %08x %08x %08x %08x %08x %08x",
                           (unsigned)ra[0], (unsigned)ra[1], (unsigned)ra[2], (unsigned)ra[3],
                           (unsigned)ra[4], (unsigned)ra[5], (unsigned)ra[6], (unsigned)ra[7]);
                    n = 0;
                }
            }
            if (n) {
                for (unsigned i = n; i < 8; i++) ra[i] = 0;
                Debug::fault_log("SIGBUS ret: %08x %08x %08x %08x %08x %08x %08x %08x",
                       (unsigned)ra[0], (unsigned)ra[1], (unsigned)ra[2], (unsigned)ra[3],
                       (unsigned)ra[4], (unsigned)ra[5], (unsigned)ra[6], (unsigned)ra[7]);
            }
        } else {
            Debug::fault_log("SIGBUS regs: SP out of range, frame not dumped (exc=%08x)",
                   (unsigned)exc_return);
        }
    }
    if (reboot) {
        crash_record(0, pc, lr, cfsr, core, nullptr);
        crash_reboot("SIGBUS");
    }
}
// Naked trampoline: pass the stacked exception frame to sigbus_handler.
// EXC_RETURN bit 2: 0 = MSP, 1 = PSP was active when the fault fired.
void __attribute__((naked)) sigbus(void) {
    __asm volatile (
        "tst    lr, #4\n"
        "ite    eq\n"
        "mrseq  r0, msp\n"
        "mrsne  r0, psp\n"
        "mov    r1, lr\n"       // EXC_RETURN: bit 2 = MSP/PSP, bit 4 = basic/FP frame
        "push   {r4-r11}\n"     // the callee-saved registers of the faulting code
        "mov    r2, sp\n"
        "b      sigbus_handler\n"
    );
}

// QMI M0 (flash) timing for a given sys_clk: CLKDIV keeps SCK under
// Config::max_flash_freq, RXDELAY (half sys-clock units) places the read sample.
static void __not_in_flash_func(flash_timing_for)(int mhz, int* divisor_out, int* rxdelay_out) {
        const int clock_hz = mhz * MHZ;
        int divisor = (int)qmi_flash_clkdiv((uint32_t)clock_hz, Config::max_flash_freq);   // app/QmiSck.h, as the menu
        int rxdelay = divisor;
        if (clock_hz / divisor > 100000000) {
            rxdelay += 1;
        }
        *divisor_out = divisor;
        *rxdelay_out = rxdelay;
}

static inline void flash_timing_write(int divisor, int rxdelay) {
        qmi_hw->m[0].timing = 0x60007000 |
                            rxdelay << QMI_M0_TIMING_RXDELAY_LSB |
                            divisor << QMI_M0_TIMING_CLKDIV_LSB;
}

void __not_in_flash() flash_timings(int mhz) {
        int divisor, rxdelay;
        flash_timing_for(mhz, &divisor, &rxdelay);
        flash_timing_write(divisor, rxdelay);
}

// Flash timing to hold ACROSS a sys_clk change (from_mhz -> to_mhz).
//
// set_sys_clock_khz()/try_set_sys_clock_khz() live in flash and fetch their own
// instructions through XIP while the PLL is being reprogrammed, so whatever
// M0 timing is in force at that moment has to read correctly at BOTH clocks.
// Neither steady-state value does: the boot2 default (CLKDIV 2, RXDELAY 2) is
// far out of spec at 378 MHz, and our flash_timings(378) (CLKDIV 6, RXDELAY 6
// at max_flash_freq 66) puts the sample point a full half-SCK late at the
// 150 MHz boot clock — RXDELAY is an ABSOLUTE delay in half sys-clock units
// (pad round trip + flash clock-to-Q), and "rxdelay = divisor" scales it with
// the divider instead: 7.9 ns at 378 MHz becomes 20 ns at 150 MHz, i.e. the
// sample lands on the SCK edge where the flash launches the next nibble.
// Whether that fetch returns garbage depends on the chip, its temperature and
// what the XIP cache happens to hold: UNDEFINSTR -> HardFault -> lockup, on
// one board and not another. SpeccyP hit exactly this (SWD-diagnosed inside
// set_sys_clock_pll, commit 8809b41) and fixed it with a fixed CLKDIV 4 /
// RXDELAY 2 for the transition.
//
// Ours is derived instead of hard-coded: take the steady-state numbers for the
// HIGHER of the two clocks (so SCK never exceeds max_flash_freq at either end)
// and DOUBLE the divider while keeping RXDELAY. Halving SCK moves the nominal
// sample point a whole SCK period away from the launching edge at the target
// clock and puts it mid-window at the slower one; RXDELAY stays the same
// absolute delay, which is what it compensates. Worked examples (max 66):
//   150->378: CLKDIV 12 RXDELAY 6 — sample 60 ns into a 80 ns SCK period at 150,
//             23.8 ns into 31.7 ns at 378; data valid ~[10, period+6] at both.
//   378->504: CLKDIV 16 RXDELAY 8; 378->252: CLKDIV 12 RXDELAY 6.
// SCK is slow (12-31 MHz) only for the few hundred us of the switch itself;
// callers restore flash_timings(actual_mhz) right after.
void __not_in_flash_func(flash_timings_transition)(int from_mhz, int to_mhz) {
        int divisor, rxdelay;
        flash_timing_for(from_mhz > to_mhz ? from_mhz : to_mhz, &divisor, &rxdelay);
        divisor *= 2;
        if (divisor > (int)(QMI_M0_TIMING_CLKDIV_BITS >> QMI_M0_TIMING_CLKDIV_LSB))
            divisor = QMI_M0_TIMING_CLKDIV_BITS >> QMI_M0_TIMING_CLKDIV_LSB;
        flash_timing_write(divisor, rxdelay);
}

static void __not_in_flash_func(flash_info)() {
    if (rx[0] == 0) {
        uint8_t tx[4] = {0x9f};
        flash_do_cmd(tx, rx, 4);
    }
}

// Flash QE bit fix for Puya flash on RP2350 boards (see fhoedemakers/flash_config).
// Puya ships with SR2.QE=0 and its 01h command writes SR1 only, so boot2's
// Winbond-style 2-byte 01h status write silently fails — quad XIP keeps sampling
// WP#/HOLD# and locks up under overclock. Must run BEFORE flash_timings()/
// set_sys_clock — the overclock is what triggers the lockup.
//
// The whole command sequence runs inside ONE exit-XIP window. Per the PY25Q128HA
// datasheet, Volatile SR Write Enable (50h) must be IMMEDIATELY followed by the
// Write Status Register command — no other flash commands in between. Chaining
// flash_do_cmd() calls violates that: each call's epilogue re-runs boot2, which
// itself talks to the flash (SR2 check + its own Winbond-style SR write attempt),
// clearing the volatile-WE latch — hw-confirmed as "FIX FAILED" on ZERO2.
// Preferred path is the volatile SR2 write (instant, zero wear, re-applied each
// boot); if the chip ignores it, fall back to a one-time NON-volatile write
// (06h + 31h + WIP poll — the fhoedemakers-proven sequence), then as a last
// resort the Winbond-style 2-byte 01h write (SR1+SR2) some Puya parts need.
// Codes (0 = nothing to report — callers test `if (flash_qe)`; >= 4 = failure,
// Hardware Info appends the flash_qe_diag dump for those):
//   0 = n/a (not Puya)          1 = QE already set        2 = set, volatile 50h+31h
//   3 = set, non-volatile 31h   4 = FIX FAILED (QE still 0 / WEL never latched)
//   5 = set, non-volatile 01h   6 = raw exit-XIP window self-test failed
uint8_t flash_qe = 0;

// Successes print as the raw code ("01h".."05h", legend above); failures as
// words so they stand out in Hardware Info and the boot log.
const char* flash_qe_text() {
    static const char* const kText[] = {
        "00h", "01h", "02h", "03h", "04h", "05h", "06h",
    };
    return flash_qe < count_of(kText) ? kText[flash_qe] : "00h";
}

// One CS-framed command inside an open exit-XIP window (mirror of the QMI half
// of the SDK's flash_do_cmd). Caller guarantees: XIP exited, IRQs off, and no
// flash-resident code touched until the window is closed.
// NOTE: all three must be __no_inline_not_in_flash_func, NOT __not_in_flash_func:
// the latter permits inlining, and MinSizeRel inlined the whole window body into
// flash-resident main() — executing from (dead) XIP inside the window, hardfault
// at the first XIP-cache miss (hw-traced on ZERO2 with the debug probe).
static void __no_inline_not_in_flash_func(qe_cmd_raw)(const uint8_t *tx, uint8_t *rxb, size_t n) {
    hw_set_bits(&qmi_hw->direct_csr, QMI_DIRECT_CSR_ASSERT_CS0N_BITS);   // CS low
    hw_set_bits(&qmi_hw->direct_csr, QMI_DIRECT_CSR_EN_BITS);
    size_t txr = n, rxr = n;
    while (txr || rxr) {
        uint32_t flags = qmi_hw->direct_csr;
        if (txr && !(flags & QMI_DIRECT_CSR_TXFULL_BITS)) {
            qmi_hw->direct_tx = *tx++;
            --txr;
        }
        if (rxr && !(flags & QMI_DIRECT_CSR_RXEMPTY_BITS)) {
            uint8_t b = (uint8_t)qmi_hw->direct_rx;
            if (rxb) *rxb++ = b;
            --rxr;
        }
    }
    hw_clear_bits(&qmi_hw->direct_csr, QMI_DIRECT_CSR_EN_BITS);
    hw_clear_bits(&qmi_hw->direct_csr, QMI_DIRECT_CSR_ASSERT_CS0N_BITS); // CS high
}

static uint8_t __no_inline_not_in_flash_func(qe_read_reg)(uint8_t cmd) {
    uint8_t tx[2] = { cmd, 0 }, rxb[2];
    qe_cmd_raw(tx, rxb, 2);
    return rxb[1];
}

// Diagnostics captured inside the window, logged afterwards:
// [0]=in-window JEDEC MF (self-test vs rx[1]) [1]=SR1 [2]=SR2 initial
// [3]=SR2 after volatile try [4]=SR1 after 06h (WEL check) [5]=SR2 final
uint8_t flash_qe_diag[6];

static void __no_inline_not_in_flash_func(flash_qe_fix)() {
    if (rx[1] != 0x85)                       // Puya only; Winbond is factory-set,
        return;                              // other vendors have different SR layouts
    // boot2 copy to re-enter fast XIP afterwards (on RP2350 crt0 parks boot2 in BOOTRAM).
    // Heap for the duration of this one-shot (claimed here, while XIP is still up;
    // freed after boot2 has brought it back) — it was 256 B of .bss for life.
    uint32_t* boot2_copy = (uint32_t*)tryMalloc(64 * sizeof(uint32_t));
    if (!boot2_copy) return;
    const volatile uint32_t *b2 = (const volatile uint32_t *)BOOTRAM_BASE;
    for (int i = 0; i < 64; ++i)
        boot2_copy[i] = b2[i];
    __compiler_memory_barrier();

    rom_connect_internal_flash_fn connect_flash =
        (rom_connect_internal_flash_fn)rom_func_lookup_inline(ROM_FUNC_CONNECT_INTERNAL_FLASH);
    rom_flash_exit_xip_fn exit_xip =
        (rom_flash_exit_xip_fn)rom_func_lookup_inline(ROM_FUNC_FLASH_EXIT_XIP);
    rom_flash_flush_cache_fn flush_cache =
        (rom_flash_flush_cache_fn)rom_func_lookup_inline(ROM_FUNC_FLASH_FLUSH_CACHE);

    // ROM's exit_xip resets the QMI CS1 window to the clean 03h config — save and
    // restore it like the SDK does (harmless this early: psram_init runs later,
    // but keeps this function safe to call at any point).
    uint32_t m1_timing = qmi_hw->m[1].timing;
    uint32_t m1_rcmd   = qmi_hw->m[1].rcmd;
    uint32_t m1_rfmt   = qmi_hw->m[1].rfmt;
    uint32_t pads_save[count_of(pads_qspi_hw->io)];
    for (size_t i = 0; i < count_of(pads_qspi_hw->io); ++i)
        pads_save[i] = pads_qspi_hw->io[i];

    const uint32_t ints = save_and_disable_interrupts();
    connect_flash();
    exit_xip();
    // Pull SD2 (WP#) and SD3 (HOLD#) high during the window: with QE=0 the chip
    // interprets them as control pins, and in serial direct mode the QMI leaves
    // them undriven. A floating/low WP# + SRP0 hardware-protects the status
    // registers — every SR write is then silently ignored (pads are io[3]/io[4]:
    // SCLK, SD0, SD1, SD2, SD3, SS).
    hw_write_masked(&pads_qspi_hw->io[3], PADS_QSPI_GPIO_QSPI_SD2_PUE_BITS,
                    PADS_QSPI_GPIO_QSPI_SD2_PUE_BITS | PADS_QSPI_GPIO_QSPI_SD2_PDE_BITS);
    hw_write_masked(&pads_qspi_hw->io[4], PADS_QSPI_GPIO_QSPI_SD3_PUE_BITS,
                    PADS_QSPI_GPIO_QSPI_SD3_PUE_BITS | PADS_QSPI_GPIO_QSPI_SD3_PDE_BITS);
    // ---- window open: only qe_* helpers below (all RAM-resident) ----
    // Self-test: re-read JEDEC ID through our raw path; must match flash_info()'s.
    uint8_t jtx[4] = { 0x9f, 0, 0, 0 }, jrx[4];
    qe_cmd_raw(jtx, jrx, 4);
    flash_qe_diag[0] = jrx[1];
    flash_qe_diag[1] = qe_read_reg(0x05);
    uint8_t sr2 = qe_read_reg(0x35);
    flash_qe_diag[2] = sr2;
    if (jrx[1] != rx[1] || jrx[2] != rx[2] || jrx[3] != rx[3]) {
        flash_qe = 6;                                     // raw window broken — don't write anything
    } else if (sr2 & 0x02) {
        flash_qe = 1;                                     // QE already set
    } else {
        uint8_t wr31[2] = { 0x31, (uint8_t)(sr2 | 0x02) };
        const uint8_t c50 = 0x50, c06 = 0x06;
        qe_cmd_raw(&c50, NULL, 1);                        // Volatile SR Write Enable
        qe_cmd_raw(wr31, NULL, 2);                        // Write SR2 (volatile copy)
        for (volatile int i = 0; i < 2000; ++i);          // settle (volatile write is ~instant)
        flash_qe_diag[3] = qe_read_reg(0x35);
        if (flash_qe_diag[3] & 0x02) {
            flash_qe = 2;
        } else {
            // Volatile write ignored — one-time non-volatile write instead.
            qe_cmd_raw(&c06, NULL, 1);                    // Write Enable (WEL)
            flash_qe_diag[4] = qe_read_reg(0x05);
            if (flash_qe_diag[4] & 0x02) {                // WEL latched?
                qe_cmd_raw(wr31, NULL, 2);
                for (int i = 0; i < 20000; ++i)           // WIP poll, tW max ~12 ms
                    if (!(qe_read_reg(0x05) & 0x01))
                        break;
                flash_qe = (qe_read_reg(0x35) & 0x02) ? 3 : 4;
                if (flash_qe == 4) {
                    // Last resort: Winbond-style 2-byte 01h write (SR1+SR2) —
                    // some Puya parts route SR2 only through this form.
                    uint8_t wr01[3] = { 0x01, qe_read_reg(0x05), (uint8_t)(sr2 | 0x02) };
                    wr01[1] &= (uint8_t)~0x03;            // don't write back WIP/WEL
                    qe_cmd_raw(&c06, NULL, 1);
                    qe_cmd_raw(wr01, NULL, 3);
                    for (int i = 0; i < 20000; ++i)
                        if (!(qe_read_reg(0x05) & 0x01))
                            break;
                    flash_qe = (qe_read_reg(0x35) & 0x02) ? 5 : 4;
                }
            } else {
                flash_qe = 4;
            }
        }
    }
    flash_qe_diag[5] = qe_read_reg(0x35);
    // ---- close window: flush cache, re-enter fast XIP via boot2 ----
    flush_cache();
    ((void (*)(void))((intptr_t)boot2_copy + 1))();
    qmi_hw->m[1].timing = m1_timing;
    qmi_hw->m[1].rcmd   = m1_rcmd;
    qmi_hw->m[1].rfmt   = m1_rfmt;
    for (size_t i = 0; i < count_of(pads_qspi_hw->io); ++i)
        pads_qspi_hw->io[i] = pads_save[i];
    restore_interrupts(ints);
    free(boot2_copy);
}

// Try to switch sys clock with PLL lock timeout.
// Returns true if PLL locked and clock switched; false if PLL did not lock
// (system remains on previous clock).
static bool __not_in_flash_func(try_set_sys_clock_khz)(uint32_t freq_khz) {
    uint vco, postdiv1, postdiv2;
    if (!check_sys_clock_khz(freq_khz, &vco, &postdiv1, &postdiv2))
        return false;

    // Switch clk_sys to USB PLL (48 MHz) while we reconfigure sys PLL
    clock_configure_undivided(clk_sys,
        CLOCKS_CLK_SYS_CTRL_SRC_VALUE_CLKSRC_CLK_SYS_AUX,
        CLOCKS_CLK_SYS_CTRL_AUXSRC_VALUE_CLKSRC_PLL_USB,
        USB_CLK_HZ);

    // Reset and configure sys PLL
    uint32_t ref_freq = XOSC_HZ / PLL_SYS_REFDIV;
    uint32_t fbdiv = vco / ref_freq;
    reset_unreset_block_num_wait_blocking(RESET_PLL_SYS);
    pll_sys_hw->cs = PLL_SYS_REFDIV;
    pll_sys_hw->fbdiv_int = fbdiv;
    hw_clear_bits(&pll_sys_hw->pwr, PLL_PWR_PD_BITS | PLL_PWR_VCOPD_BITS);

    // Wait for PLL lock with timeout (~50ms at 48MHz USB clock)
    for (int i = 0; i < 500000; i++) {
        if (pll_sys_hw->cs & PLL_CS_LOCK_BITS) {
            // PLL locked — enable post dividers
            pll_sys_hw->prim = (postdiv1 << PLL_PRIM_POSTDIV1_LSB) |
                               (postdiv2 << PLL_PRIM_POSTDIV2_LSB);
            hw_clear_bits(&pll_sys_hw->pwr, PLL_PWR_POSTDIVPD_BITS);

            uint32_t freq = vco / (postdiv1 * postdiv2);

            // Switch clk_sys back to sys PLL
            clock_configure_undivided(clk_sys,
                CLOCKS_CLK_SYS_CTRL_SRC_VALUE_CLKSRC_CLK_SYS_AUX,
                CLOCKS_CLK_SYS_CTRL_AUXSRC_VALUE_CLKSRC_PLL_SYS,
                freq);
            return true;
        }
        tight_loop_contents();
    }

    // PLL did not lock — restore sys PLL to power-down, switch back to USB PLL
    hw_set_bits(&pll_sys_hw->pwr, PLL_PWR_PD_BITS | PLL_PWR_VCOPD_BITS | PLL_PWR_POSTDIVPD_BITS);
    return false;
}

// Switch clk_sys to `mhz` and re-tune QMI flash (+ PSRAM) timing to match it — IRQs
// off and entirely from RAM — then drop the XIP cache. After a flash erase/program the
// bootrom leaves XIP at a conservative DEFAULT timing; reading flash at the overclock
// with that stale timing faults intermittently (same QMI hazard as the clock-switch
// block in main()). Buffer's flash-write window calls this to drop to 252 MHz for the
// write and to restore the running clock + correct timing afterwards.
void __not_in_flash_func(board_set_clock_and_timing)(uint32_t mhz) {
    const uint32_t cur_mhz = clock_get_hz(clk_sys) / MHZ;
    const uint32_t ints = save_and_disable_interrupts();
    flash_timings_transition((int)cur_mhz, (int)mhz);   // valid at both ends of the switch
    if (!try_set_sys_clock_khz(mhz * KHZ))
        set_sys_clock_khz(mhz * KHZ, true);
    flash_timings((int)mhz);
#ifdef BUTTER_PSRAM
    psram_retiming();
#endif
    xip_cache_invalidate_all();
    restore_interrupts(ints);
}

#ifdef VGA_HDMI
extern "C" uint8_t linkVGA01;
#endif
extern "C" int testPins(uint32_t pin0, uint32_t pin1);

#if defined(KBDUSB) && defined(ZERO2_PIO_USB_HOST)
// ── USB host on the ZERO2's second Type-C (J2, silkscreen "PIO-USB") ─────────
// Pico-PIO-USB bit-bangs a full-speed root port on GP28 (D+) / GP29 (D-) using
// PIO2 (3 SMs + 32 instructions) and one DMA channel; TinyUSB talks to it as root
// hub 1 (BOARD_TUH_RHPORT). The DMA channel is picked here instead of taken from
// PIO_USB_DEFAULT_CONFIG (ch 0) because video/audio/PSRAM all grab channels via
// dma_claim_unused_channel() — pio_usb_bus_init() does a hard dma_claim_mask() and
// would panic on a collision. Scanning top-down keeps us clear of the low channels
// the SDK hands out.
#if defined(PIO_USB_OVERLAY)
#include "app/HeapRegions.h"   // hr_left_chunk
extern "C" { extern char __usbovl_start[], __usbovl_end[], __usbovl_source[], __usbovl_bss_end[]; }
// .usbovl (cmake/memory-layout.cmake): Pico-PIO-USB's RAM code, .data and .bss, right
// under the heap. A ZERO2 loads it; on any other board the range goes to malloc as
// one freed block (the heap has started above it, so it cannot simply grow down).
static void pio_usb_window(bool load) {
    const size_t code = (size_t)(__usbovl_end - __usbovl_start);
    const size_t all  = (size_t)(__usbovl_bss_end - __usbovl_start);
    if (load) {
        memcpy(__usbovl_start, __usbovl_source, code);
        memset(__usbovl_end, 0, all - code);
        __dmb();
        __isb();
        Debug::log("[OVL] PIO-USB code resident: %u B (+%u B data) @%08lX",
                   (unsigned)code, (unsigned)(all - code), (unsigned long)(uintptr_t)__usbovl_start);
    } else if (void* m = hr_left_chunk(__usbovl_start, __usbovl_bss_end)) {
        free(m);
        Debug::log("[OVL] PIO-USB window to the heap: %u B @%08lX",
                   (unsigned)all, (unsigned long)(uintptr_t)__usbovl_start);
    }
}
#endif

static bool zero2_pio_usb_host_init() {
    if (BOARD_IS(FRUIT_JAM)) {
        // Fruit Jam: enable 5V power to the onboard 2-port USB host hub before enumerating.
#if defined(USB_HOST_5V_POWER_PIN)
        const uint pwr_pin = USB_HOST_5V_POWER_PIN;
#else
        const uint pwr_pin = 11u;
#endif
        gpio_init(pwr_pin);
        gpio_set_dir(pwr_pin, GPIO_OUT);
        gpio_put(pwr_pin, 1);
        sleep_ms(20);
    }
    int dma_ch = -1;
    for (int ch = NUM_DMA_CHANNELS - 1; ch >= 0; --ch) {
        if (!dma_channel_is_claimed((uint)ch)) { dma_ch = ch; break; }
    }
    if (dma_ch < 0) {
        Debug::log("PIO-USB: no free DMA channel");
        return false;
    }

    const uint dp_pin = BOARD_IS(FRUIT_JAM) ? 1u : (uint)PICO_DEFAULT_PIO_USB_DP_PIN;
    pio_usb_configuration_t cfg = PIO_USB_DEFAULT_CONFIG;
    cfg.pin_dp     = dp_pin;
    cfg.pinout     = PIO_USB_PINOUT_DPDM;          // D- = D+ + 1
    cfg.pio_tx_num = ZERO2_PIO_USB_PIO_NUM;
    cfg.pio_rx_num = ZERO2_PIO_USB_PIO_NUM;
    cfg.tx_ch      = (uint8_t)dma_ch;              // claimed inside pio_usb_bus_init()
    cfg.skip_alarm_pool = true;                    // the frame comes from usb_pio_frame_start()
    // SM numbers stay at the library defaults (0/1/2 of PIO2, which nothing else uses).

    tuh_configure(PICOSPEC_RHPORT_PIO, TUH_CFGID_RPI_PIO_USB_CONFIGURATION, &cfg);
    const bool ok = tuh_init(PICOSPEC_RHPORT_PIO);
    if (ok) usb_pio_frame_start();
    g_pio_usb_live = ok;
    Debug::log("PIO-USB: rhport=%d pio=%d dp=%u dm=%u dma=%d clk=%u MHz %s",
               PICOSPEC_RHPORT_PIO, ZERO2_PIO_USB_PIO_NUM,
               dp_pin, dp_pin + 1u,
               dma_ch, (unsigned)(clock_get_hz(clk_sys) / 1000000u),
               ok ? "OK" : "FAILED");
    return ok;
}
#endif

// TinyUSB routes failed TU_ASSERTs here instead of a bkpt instruction (see
// CFG_TUSB_DEBUG_BREAKPOINT in tusb_config.h) — a bkpt freezes every debug
// session on recoverable asserts (dongle re-enumeration). Count and move on.
volatile uint32_t g_tusb_assert_count = 0;
// Return address of the last failed TU_ASSERT (HID devices page "last=" field):
// symbolize it against the ELF with addr2line to name the file:line.
volatile uint32_t g_tusb_assert_last_pc = 0;
extern "C" __attribute__((noinline)) void picospeccy_tusb_assert_hook(void) {
    g_tusb_assert_count++;
    g_tusb_assert_last_pc = (uint32_t)(uintptr_t)__builtin_return_address(0);
}

extern "C" size_t getLargestAllocatable(void);   // OSDMain.cpp

// TinyUSB's CDC-host stream FIFOs (PICO-SPECCY PATCH in cdc_host.c). Upstream keeps
// them in .bss, which cost 16 KB permanently on the boards that size them for
// 921600 baud — spent even though most builds reach the ESP over GPIO UART and
// never enumerate a USB-serial dongle. Now allocated when one is plugged in.
// Must go through Buffer::palloc, not malloc: pico_malloc PANICS on OOM instead
// of returning NULL, and a dongle appearing on a full heap has to degrade to
// "not mounted", not to a dead machine. Called from tuh_task context (thread,
// never an IRQ), so the heap allocator is safe to touch here.
extern "C" void* picospeccy_usb_fifo_alloc(unsigned size) {
    void* p = Buffer::palloc(size, Buffer::NEED_POINTER);
    Debug::log("USB: CDC FIFO %u B -> %p (largest=%u)", size, p,
               (unsigned)getLargestAllocatable());
    return p;
}
extern "C" void picospeccy_usb_fifo_free(void* p) { Buffer::pfree(p); }

int main() {
    uptime_init();   // capture pre-reboot uptime from watchdog scratch (see uptime_seconds)
#if BOARD_UNIVERSAL
    // Which carrier this is, before anything reads g_board (the UART console just
    // below already does): the board block, a menu choice, or the SD probe.
    board_select(board_warm_boot());
#endif
    // Early console at the boot clock, on WARM reboots only: the previous session
    // left the "console on" tag in a watchdog scratch register (Debug::uartSetWanted),
    // so an F12 / crash reboot logs from here — reset reason, flash timing, PSRAM,
    // VIDEO::Init — exactly like the old DBG_UART builds did. A cold boot has no
    // tag (and no Config yet); its console starts in ESPectrum::setup. The UART
    // divider goes stale after set_sys_clock; Debug::uartReclock() below fixes it,
    // so no prints in between.
    // A -DDBG_UART_DEFAULT_ON=ON image starts it on a COLD boot too: it exists for
    // boards with no picture (no menu) and possibly no SD card (no Config::load,
    // so board_dbg_uart_apply never runs).
#if defined(DBG_UART_DEFAULT) && DBG_UART_DEFAULT
    if (BoardPins::dbgUartInstance() >= 0)
#else
    if (Debug::uartBootWanted() && BoardPins::dbgUartInstance() >= 0)
#endif
        Debug::uartStart((unsigned)BoardPins::dbgUartInstance(), BoardPins::dbgUartTxPin());
    Debug::log("main: entry, wd_reboot=%d warm=%d", (int)watchdog_caused_reboot(), (int)board_warm_boot());
#if BOARD_UNIVERSAL
    Debug::log("main: board %s (%s)", board_name(g_board.id),
               (const char*[]){ "fallback", "stamped", "menu", "autodetected" }[board_source() & 3]);
#endif
    const bool warm = board_warm_boot();
#ifdef BUTTER_PSRAM
    // The kept CS1 pin, before anything that asks butterOwnsPin(): the PS/2 init below
    // would gpio_init() a GP0 the live chip still uses (PICO_PC). Cold: none yet.
    psram_pin = (warm && s_warm_state.butter_size > 0) ? s_warm_state.psram_pin : 0xFF;
#endif
    // Decode WHY the chip reset (hw-traced 2026-07-21: "wd_reboot=0 mid-ZIP-extract"
    // reboots were undiagnosable — POR/BOR here means the supply sagged, RUN means
    // the reset button / debug probe, WDG means our own esp_hard_reset/crash path).
    {
        uint32_t cr = powman_hw->chip_reset;
        Debug::log("main: chip_reset=%08X%s%s%s%s%s%s", (unsigned)cr,
                   (cr & POWMAN_CHIP_RESET_HAD_POR_BITS)                  ? " POR"    : "",
                   (cr & POWMAN_CHIP_RESET_HAD_BOR_BITS)                  ? " BOR"    : "",
                   (cr & POWMAN_CHIP_RESET_HAD_RUN_LOW_BITS)              ? " RUN"    : "",
                   (cr & (POWMAN_CHIP_RESET_HAD_WATCHDOG_RESET_SWCORE_BITS |
                          POWMAN_CHIP_RESET_HAD_WATCHDOG_RESET_PSM_BITS)) ? " WDG"    : "",
                   (cr & POWMAN_CHIP_RESET_HAD_GLITCH_DETECT_BITS)        ? " GLITCH" : "",
                   (cr & POWMAN_CHIP_RESET_HAD_DP_RESET_REQ_BITS)         ? " DBG"    : "");
    }
    Debug::uartFlushSync();   // drain before the clock switch garbles it
    if (warm) {
        // Warm restart (app/WarmBoot.h): the chip kept its voltage, clk_sys and the QMI
        // timing. The flash commands below would hand XIP back with boot2's 150 MHz
        // timing at the running clock, so their results come from the last session.
        memcpy(rx, s_warm_state.jedec, sizeof rx);
        flash_qe = s_warm_state.flash_qe;
        memcpy(flash_qe_diag, s_warm_state.qe_diag, sizeof flash_qe_diag);
        Debug::log("main: warm restart at %u MHz, flash/VREG/PLL kept", (unsigned)(clock_get_hz(clk_sys) / MHZ));
    } else {
    flash_info();
    flash_qe_fix();
    { extern size_t getFreeHeap(void); Debug::log("main: after flash_qe_fix, freeHeap=%u largest=%u", (unsigned)getFreeHeap(), (unsigned)getLargestAllocatable()); }
    if (flash_qe)
        Debug::log("main: flash QE (Puya) %s | jed=%02X sr1=%02X sr2=%02X vol=%02X wel=%02X fin=%02X",
                   flash_qe_text(), flash_qe_diag[0], flash_qe_diag[1], flash_qe_diag[2],
                   flash_qe_diag[3], flash_qe_diag[4], flash_qe_diag[5]);
    #if 0
        vreg_set_voltage(VREG_VOLTAGE_1_10); // Set voltage  //
        delay(100);
        set_sys_clock_khz(CPU_MHZ * KHZ, true);
    #else
        vreg_disable_voltage_limit();
        vreg_set_voltage(VREG_VOLTAGE_1_60);
        sleep_ms(100);                          // regulator settles before the overclock
        // The clock switch runs under a timing valid at BOTH clocks (see
        // flash_timings_transition); the steady-state timing goes in only once the
        // PLL has settled. Until 2026-09-03 the 378 MHz timing was applied HERE and
        // the 100 ms sleep + set_sys_clock ran from flash at 150 MHz under it — the
        // "board hangs on Hard RP2350 reset, power-cycle needed" class of bug (m1p2,
        // no PSRAM; same fault SpeccyP traced over SWD in set_sys_clock_pll).
        const int boot_mhz = clock_get_hz(clk_sys) / MHZ;
        int applied_boot_mhz = CPU_MHZ;
        flash_timings_transition(boot_mhz, applied_boot_mhz);
        if (!set_sys_clock_khz(CPU_MHZ * KHZ, 0)) {
            applied_boot_mhz = 252;                 // fallback to failsafe clocks
            flash_timings_transition(boot_mhz, applied_boot_mhz);
            set_sys_clock_khz(applied_boot_mhz * KHZ, 1);
        }
        flash_timings(applied_boot_mhz);
    #endif
    }   // !warm

    // clk_sys just changed → clk_peri with it: re-derive the early console's baud.
    // (No stdio_init_all() anywhere: the pico2 board header's PICO_DEFAULT_UART is
    // GP0/1, the ZiFi line on PICO_DV — the console has its own stdio driver.)
    Debug::uartReclock();

#if PICOSPECCY_AIRLIFT
    // Fruit Jam: pulse shared PERIPH_RESET (GP22) once early in main() so the
    // onboard ESP32-C6 boots nina-fw in parallel with ESPectrum::setup() and
    // never needs resetting mid-session (shared with TLV320DAC3100).
    if (BOARD_IS(FRUIT_JAM)) AirliftSpi::periphResetOnce();
#endif

#ifdef KBDUSB
    #if defined(ZERO2_PIO_USB_HOST)
    // Both ports: the native controller (rhport 0, first Type-C) AND the PIO one
    // (rhport 1, J2). src/drivers/usbhost/usb_hcd_router.c dispatches hcd_* between the two drivers.
    tuh_init(PICOSPEC_RHPORT_NATIVE);
    // PICOSPECCY_ZERO2_PIO_USB_HOST_V1: same point in the boot as the native tuh_init(), deliberately — the
    // USB-stick-as-root fallback (FileUtils::initFileSystem) and the CDC/ZiFi
    // bring-up inside ESPectrum::setup() both need the host stack live before
    // setup() runs. clk_sys is already at CPU_MHZ here; a later Config::cpu_mhz
    // switch is handled by pio_usb_host_reclock() below.
    #if defined(PIO_USB_OVERLAY)
    // Universal image: the port, and the SRAM of its driver, on ZERO2 / FRUIT_JAM only.
    if (BOARD_IS(ZERO2) || BOARD_IS(FRUIT_JAM)) { pio_usb_window(true); zero2_pio_usb_host_init(); }
    else pio_usb_window(false);
    #else
    zero2_pio_usb_host_init();
    #endif
    #else
    tuh_init(BOARD_TUH_RHPORT);
    { extern size_t getFreeHeap(void); Debug::log("main: after tuh_init, freeHeap=%u largest=%u", (unsigned)getFreeHeap(), (unsigned)getLargestAllocatable()); }
    #endif
    {
    #if defined(KBD_ALT_CLOCK_PIN) && defined(PCM5122_I2C_SDA)
        // GP2/3 is either the PS/2 port or the PCM5122's control I2C. Probe the
        // DAC *before* the PS/2 SM starts listening: an I2C transfer on a live
        // keyboard's clock/data lines looks like host-to-device signalling and
        // would strand it mid-command (and hand us a bogus scan code). The result
        // is cached, so init_sound()'s Auto branch never re-probes on these pins.
        // Config isn't loaded yet — an explicit Audio > Driver = PCM5122 is
        // honoured later by board_kbd_set_alt_pins() from init_sound().
        if (BOARD_IS(ZERO2))   // the per-board image: a constant (only ZERO2 gets here)
            s_kbd_alt = pcm5122_present(g_board.pcm5122_i2c_sda, g_board.pcm5122_i2c_scl);
        Debug::log("main: pcm5122 %s, kbd CLK=GP%u", s_kbd_alt ? "present" : "absent",
                   kbd_want_pin());
    #endif
        // Before Config: a warm reboot's scratch tag already says whether the UART
        // console owns the PS/2 clock pin (kbd_want_pin → DBG_UART_KBD_CLOCK_PIN).
        ps2kbd.init_gpio(kbd_want_pin());
    }
#else
    keyboard_init();
#endif

    #if defined(PICO_DEFAULT_LED_PIN) && PICO_DEFAULT_LED_PIN != 255
    if (BOARD_LED_OK()) {
        gpio_init(g_board.led);
        gpio_set_dir(g_board.led, GPIO_OUT);
    }
    for (int i = 0; i < (warm ? 0 : 6); i++) {
        sleep_ms(33);
        board_led_put(true);
        sleep_ms(33);
        board_led_put(false);
    }
    #endif

    #ifdef BUTTER_PSRAM
        if (warm && s_warm_state.butter_size > 0) {
            // CS1 stayed XIP's, M1 kept its timing / QPI formats, the chip its QPI mode.
            psram_pin = s_warm_state.psram_pin;
            BUTTER_PSRAM_SIZE = s_warm_state.butter_size;
        } else {
            Debug::log("main: psram autodetect begin");
            butter_psram_autodetect();
            kbd_apply_pins();   // PS/2 SM already on a pin the chip took (PICO_PC GP0)
        }
        butter_psram_size();
        Debug::log("main: butter=%u KB on GP%d", butter_psram_size() >> 10,
                   psram_pin == 0xFF ? -1 : (int)psram_pin);
    #endif
    exception_set_exclusive_handler(HARDFAULT_EXCEPTION, sigbus);


// NESPAD init moved below ESPectrum::setup() so Config (and thus the ZiFi pin
// selection) is loaded first — see the guarded nespad_begin() after setup().

    if (butter_psram_size() == 0 || psram_pin != g_board.psram_sck) {
    #ifndef MURM2
        Debug::log("main: init_psram begin");
        init_psram();
    #endif
    }
    { extern size_t getFreeHeap(void); Debug::log("main: psram init done, freeHeap=%u largest=%u", (unsigned)getFreeHeap(), (unsigned)getLargestAllocatable()); }
    // send kbd reset only after initial process passed
#ifndef KBDUSB
    keyboard_send(0xFF);
#endif

    #ifdef VGA_HDMI
    #if defined(PICO_PC2) || defined(FRUIT_JAM)
    // HDMI-only board: the probe pair (VGA_BASE_PIN, +1) is the LIVE TMDS lane
    // D0+/D0-, and autodetect on it would read the differential pair's bias and
    // could flip the boot into VGA. Skip testPins (linkVGA01 stays 0) —
    // resolveVideoOutput() and graphics_init() force SELECT_VGA=false on this
    // board, so the value is never consulted.
    Debug::log("main: testPins skipped (HDMI-only board, lanes in use by HSTX)");
    #else
    if (BOARD_IS(PICO_PC2) || BOARD_IS(FRUIT_JAM)) {   // the universal image on HDMI-only HSTX boards
        Debug::log("main: testPins skipped (HDMI-only board, lanes in use by HSTX)");
    } else {
    Debug::log("main: testPins begin");
    linkVGA01 = warm ? s_warm_state.link_vga : testPins(g_board.vga_base, g_board.vga_base + 1);
    { extern size_t getFreeHeap(void); Debug::log("main: testPins=%02X, freeHeap=%u largest=%u", linkVGA01, (unsigned)getFreeHeap(), (unsigned)getLargestAllocatable()); }
    }
    #endif
    #endif

    { extern size_t getFreeHeap(void);
      // The heap BEFORE the boot framebuffer: a warm reboot (USB keyboard attached, the
      // stack enumerating at once) has it fragmented here already (hw 2026-11-17).
      Debug::log("main: before ESPectrum::setup(), freeHeap=%u largest=%u", (unsigned)getFreeHeap(), (unsigned)getLargestAllocatable()); }
    // The HDMI palette/TMDS LUT lives in .hdmi_lut (ORIGIN(RAM), 4 KB-aligned for
    // free) instead of .bss, so crt0 does not zero it — do it here, before ANY
    // palette slot is written. VIDEO::Init inside setup() is the first writer, and
    // it runs on core0 well before core1 reaches hdmi_init().
    #ifdef VGA_HDMI
    hdmi_lut_clear();
    #endif
    crash_boot_report();   // queued here, shown by setup() with the first frame
    ESPectrum::setup();
    Debug::log("main: after ESPectrum::setup()");
    Debug::log2SD("main: after ESPectrum::setup()");

    // NOTE: GM.DLS bank + pending ALF cartridge flash provisioning now runs inside
    // ESPectrum::setup(), right after Config::load() and BEFORE VIDEO::Init(). It must
    // precede VIDEO::Init() or the live HDMI engine stalls the QMI bus during the flash
    // erase (XIP-PSRAM goes away with XIP-flash) and hangs the board. See ESPectrum.cpp.

#if USE_NESPAD
    // Bring up the NES gamepad now that Config is loaded — unless ZiFi (RP2350)
    // or the UART console (MURM1: the PS/2 pair moves onto NES_GPIO_DATA 16/17)
    // has claimed any of its pins, in which case yield so the owner keeps them.
    {
        const bool zifi_yield = BoardPins::zifiOwnsPin(g_board.nes_clk) ||
                                BoardPins::zifiOwnsPin(g_board.nes_data) ||
                                BoardPins::zifiOwnsPin(g_board.nes_lat);
        const bool dbg_yield  = BoardPins::dbgUartOwnsPin(g_board.nes_clk) ||
                                BoardPins::dbgUartOwnsPin(g_board.nes_data) ||
                                BoardPins::dbgUartOwnsPin(g_board.nes_lat) ||
                                BoardPins::dbgUartOwnsPin(g_board.nes_data + 1);
#if BOARD_UNIVERSAL
        if (!(g_board.flags & BOARD_F_NESPAD)) {
            // PICO_DV: no pad port (its per-board image builds without USE_NESPAD)
        } else
#endif
        if (!zifi_yield && !dbg_yield) {
            NesPadSrc::active = nespad_begin(clock_get_hz(clk_sys) / 1000, g_board.nes_clk, g_board.nes_data, g_board.nes_lat);
            if (!NesPadSrc::active) Debug::log("NESPAD: init failed, pad disabled for this session");
        } else {
            Debug::log("NESPAD: yielded to %s (pins claimed)", zifi_yield ? "ZiFi" : "the UART console");
        }
    }
#endif
    // NOTE: the on-chip radio (the *_W / *_WS boards) is NOT brought up
    // here — see the WifiNet::init() call after multicore_launch_core1() below,
    // and why.
    #if defined(PICO_DEFAULT_LED_PIN) && PICO_DEFAULT_LED_PIN != 255
    for (int i = 0; i < (warm ? 0 : 6); i++) {
        sleep_ms(33);
        board_led_put(true);
        sleep_ms(33);
        board_led_put(false);
    }
    #endif
    #ifdef VGA_HDMI
    {
        FIL f;
        f_open(&f, CONFIG_DIR "/video_detect.code", FA_WRITE | FA_CREATE_ALWAYS);
        char buf[16] = {0};
        snprintf(buf, 16, "%02Xh\n", linkVGA01);
        UINT bw;
        f_write(&f, buf, strlen(buf), &bw);
        f_close(&f);
    }
    #endif

// #if defined(VGA_HDMI) && !defined(PICO_RP2040)
//     {
//         // 720x576 modes use real PAL pixel clock (27MHz).
//         // 405MHz is NOT achievable (PLL VCO would be 1620MHz, exceeds 1600MHz max).
//         // 270MHz sys_clk + pio_clk_div=1.0 → TMDS=270MHz → pixel=27MHz exactly.
//         // VCO=1080MHz (FBDIV=90, PD1=4): achievable on RP2350 and faster than ZERO2 (252MHz).
//         extern bool SELECT_VGA;
//         if (!SELECT_VGA && Config::hdmi_video_mode >= Config::VM_720x576_50) {
//             // Update QMI flash timing for 270MHz before changing sys_clk
//             const int new_mhz = 270;
//             const int max_flash = 66 * MHZ;
//             int divisor = (new_mhz * MHZ + max_flash - 1) / max_flash; // ceil(270/66) = 5
//             if (divisor == 1 && new_mhz * MHZ > 100000000) divisor = 2;
//             int rxdelay = divisor;
//             if (new_mhz * MHZ / divisor > 100000000) rxdelay += 1;
//             qmi_hw->m[0].timing = 0x60007000 |
//                                   rxdelay << QMI_M0_TIMING_RXDELAY_LSB |
//                                   divisor << QMI_M0_TIMING_CLKDIV_LSB;
//             set_sys_clock_khz(new_mhz * KHZ, true);
//         }
//     }
// #endif

    // Apply saved CPU frequency and flash/PSRAM timing from Config
    {
        // Apply saved vreg voltage (vreg_disable_voltage_limit already called at boot)
        Debug::log2SD("main: vreg_set_voltage %d", (int)Config::vreq_voltage);
        vreg_set_voltage((enum vreg_voltage)Config::vreq_voltage);
        sleep_ms(10);
        uint16_t running_mhz = clock_get_hz(clk_sys) / 1000000;
        Debug::log2SD("main: cpu_mhz cfg=%d running=%d", (int)Config::cpu_mhz, (int)running_mhz);

        // CRITICAL ordering note: ESPectrum::setup() already ran, so GS is live
        // and the audio repeating-timer ISR fires on core0 at ~Audio_freq. That
        // ISR (pcm_call_inner) touches GS state and, with HDMI audio, flash/PSRAM.
        // try_set_sys_clock_khz() briefly drops clk_sys to the USB PLL and brings
        // it back at the new rate, while flash/PSRAM QMI timing still reflects the
        // boot clock until flash_timings()/psram_retiming() run. If that ISR (or
        // any flash/PSRAM access) lands inside this window at the higher clock with
        // stale QMI timing, the QMI hangs — observed as a freeze on the
        // try_set_sys_clock_khz() line at 252/504 MHz with GS + HDMI audio enabled
        // (378 MHz = boot clock, so the whole block is skipped). Run the switch and
        // the timing fix-up as one interrupt-disabled critical section, then bring
        // IRQs back only once flash/PSRAM timing matches the new clock. All four
        // helpers below are __not_in_flash so they execute safely with IRQs off.
        bool clk_changed = (Config::cpu_mhz != running_mhz);
        bool clk_locked  = true;
        {
            const uint32_t ints = save_and_disable_interrupts();
            if (clk_changed) {
                // Timing valid at both clocks while try_set_sys_clock_khz (flash code)
                // reprograms the PLL; flash_timings(applied_mhz) below restores the
                // steady-state value whichever way the switch goes.
                flash_timings_transition(running_mhz, Config::cpu_mhz);
                clk_locked = try_set_sys_clock_khz(Config::cpu_mhz * KHZ);
                if (!clk_locked) {
                    // PLL did not lock — restore original PLL
                    set_sys_clock_khz(running_mhz * KHZ, true);
                }
            }
            const uint16_t applied_mhz = clk_locked ? Config::cpu_mhz : running_mhz;
            // Re-apply flash/PSRAM timing for the now-active clock BEFORE re-enabling
            // interrupts, so the next flash/PSRAM access (incl. the audio ISR) is safe.
            flash_timings(applied_mhz);
#ifdef BUTTER_PSRAM
            psram_retiming();
#endif
            // Recalculate PIO SPI PSRAM clkdiv for the now-active sys_clk.
            // init_psram() ran at boot-time 378 MHz; if applied_mhz differs
            // (e.g. 504 MHz) the frozen clkdiv=1.5 drives SCK at 168 MHz — above
            // the 133 MHz spec.  Always re-apply to get a clean integer divider.
#ifdef PSRAM
            psram_update_clkdiv();
#endif
            restore_interrupts(ints);
            Debug::uartReclock();   // clk_peri moved with clk_sys — the console's baud too
        }

        // A warm restart (app/WarmBoot.h) keeps the PLL, so setup() above already ran at
        // the final clock and clk_changed is false - but everything setup() derived
        // from the BUILD's boot clock (CPU_MHZ: the HDMI PIO divider in the mode table,
        // I2S, SD, AY, PS/2, NESPAD) is still scaled for CPU_MHZ. Re-derive it the same
        // way. hw 2026-11-28 DVp2w (CPU_MHZ 252, running 504): without this the TMDS
        // PIO ran at divider 1 instead of 2, 100 frames/s, and the monitor stayed at
        // "no signal" (a cable replug did not help, F12 did).
        const bool warm_reclock = board_warm_boot() && running_mhz != CPU_MHZ;
        if ((clk_changed && clk_locked) || warm_reclock) {
            Debug::log2SD("main: sys_clk -> %d MHz OK", (int)Config::cpu_mhz);
            if (warm_reclock) Debug::log("main: warm restart at %d MHz: boot-clock (%d MHz) dividers re-derived",
                                         (int)running_mhz, (int)CPU_MHZ);
#ifdef VGA_HDMI
            graphics_set_sys_clk_mhz(Config::cpu_mhz);
#endif
            // Reinit audio: I2S PIO divider was calculated for old sys_clk
            pcm_setup(ESPectrum::Audio_freq);
            // Everything else whose divider was derived from the BOOT clock (CPU_MHZ)
            // in setup(): without these the SD card's PIO SCK, the AY clock pin, the
            // PS/2 and NESPAD state machines all run scaled by new/old clk_sys.
            sdcard_reclock();
            ay595_reclock();
#ifdef KBDUSB
            ps2kbd.reclock();
#endif
#if USE_NESPAD
            if (NesPadSrc::active) nespad_reclock(clock_get_hz(clk_sys) / 1000);
#endif
            // OPL3/OPLL pick half-rate synthesis below 450 MHz, decided in setup().
            {
                const bool half = clock_get_hz(clk_sys) < 450000000u;
                if (oplfm)  { oplfm->setRates(OPL3_YMF262_CLOCK, ESPectrum::Audio_freq, half);  oplfm->reset(); }
                if (opllfm) { opllfm->setRates(OPLL_YM2413_CLOCK, ESPectrum::Audio_freq, half); opllfm->reset(); }
            }
#if defined(KBDUSB) && defined(ZERO2_PIO_USB_HOST)
            // PICOSPECCY_ZERO2_PIO_USB_HOST_V1: same story for the PIO-USB bus dividers — pio_usb_host_init()
            // derived them from the boot clock at tuh_init() time.
            if (g_pio_usb_live) {
                pio_usb_host_reclock();
                Debug::log("PIO-USB: reclocked for %d MHz", (int)Config::cpu_mhz);
            }
#endif
        } else if (clk_changed) {
            Debug::log2SD("main: PLL lock FAILED at %d MHz, restoring %d",
                          (int)Config::cpu_mhz, (int)running_mhz);
        }
    }

    sem_init(&vga_start_semaphore, 0, 1);
#if SOFTTV || PICOSPECCY_WIFI
    sem_init(&graphics_init_done_semaphore, 0, 1);
#endif
    { extern size_t getFreeHeap(void); Debug::log("main: launching core1, freeHeap=%u", (unsigned)getFreeHeap()); }
    Debug::log2SD("main: launching core1");
    multicore_launch_core1(render_core);
#if SOFTTV
    Debug::log2SD("main: waiting for graphics_init_done");
    sem_acquire_blocking(&graphics_init_done_semaphore);
    Debug::log2SD("main: graphics_init done, calling applyPalette");
    VIDEO::applyPalette();
    Debug::log2SD("main: applyPalette done");
#endif
#if PICOSPECCY_WIFI
    // On-chip radio (the *_W / *_WS boards) — brought up HERE and nowhere
    // earlier, for two reasons that both bit on hardware (2026-09-06: LED
    // blinked, no picture):
    //
    //  1. The SDK's pio_claim_free_sm_and_add_program_for_gpio_range() walks the
    //     blocks pio2 -> pio1 -> pio0 and, on its second pass, moves the gpio_base
    //     of ANY block whose four state machines are all still free. Before
    //     graphics_init() that is pio2 — so the radio took pio2 at base 16, and
    //     hdmi_init() (pins 6-13, base 0 on every board but ZERO2) then found a
    //     block it could not drive: radio up, screen dead. core1 has to finish
    //     graphics_init() first, and WifiNet::init() pins pio0 explicitly on top.
    //  2. The radio bus divider is derived from clk_sys once, at init. The
    //     Config::cpu_mhz switch above has already happened here, so the divider
    //     is computed for the clock the machine will actually run at.
    //
    // core1 is parked in sem_acquire_blocking(&vga_start_semaphore) meanwhile, so
    // nothing races the PIO claims. Failure is not fatal: the emulator runs on
    // without a radio and the log says why.
    Debug::log2SD("main: waiting for graphics_init_done (WiFi)");
    sem_acquire_blocking(&graphics_init_done_semaphore);
    {
        extern bool SELECT_VGA;
        const bool wok = WifiNet::init();
        Debug::log2SD("main: WifiNet::init -> %d (SELECT_VGA=%d linkVGA01=%02X)",
                      (int)wok, (int)SELECT_VGA, (unsigned)linkVGA01);
    }
#endif
    Debug::log2SD("main: releasing vga_start_semaphore");
    sem_release(&vga_start_semaphore);
#if PICOSPECCY_AIRLIFT
    // Fruit Jam ESP32-C6 (AirLift over SPI1): initialize after clk_peri is final
    // and HDMI video is live, only when on-chip WiFi is active & enabled at boot
    // (manual scan/connect in the OSD initializes lazily on demand).
    if (AirliftNet::selected() && Config::wifi_enabled) {
        const bool aok = AirliftNet::init();
        Debug::log2SD("main: AirliftNet::init -> %d", (int)aok);
    }
#endif
#if PICOSPECCY_WIFI
    // The radio-LED blink powers the radio up (cyw43 brings its bus up lazily, in
    // the first call that needs it: ~0.35 s of power sequencing plus the firmware
    // download). It used to run BEFORE vga_start_semaphore, i.e. with core1 parked
    // and the screen dark — so a radio that did not answer (a *_WS image on a
    // module whose radio is elsewhere) held the picture back for every one of the
    // twelve retries. Video is running now; WifiNet::busUp() tries the bus once.
    // The radio LED (WL_GPIO0) only blinks once the bus is really up — a
    // one-glance "the radio answered" indicator that needs no console. On the
    // Waveshare (*_WS) it is LED1 and LED2 (GPIO23) blinks alongside; on the
    // Pimoroni Pico Plus 2 W (*_W, PICO_DEFAULT_LED_PIN=255) it is the board's
    // ONLY user LED, so this is the one time that LED ever lights.
    #if defined(PICO_DEFAULT_LED_PIN) && PICO_DEFAULT_LED_PIN != 255
    #define W_BOOT_GPIO_LED(on) board_led_put(on)   // g_board.led; none = skipped (UVp2w stock W)
    #else
    #define W_BOOT_GPIO_LED(on) ((void)0)
    #endif
    for (int i = 0; i < 6; i++) {
        W_BOOT_GPIO_LED(true);
        WifiNet::ledSet(true);
        sleep_ms(33);
        W_BOOT_GPIO_LED(false);
        WifiNet::ledSet(false);
        sleep_ms(33);
    }
    #undef W_BOOT_GPIO_LED
    // The blink left the radio powered. With no boot join coming (the same test
    // ESPectrum::loop uses for autoBegin) switch it off again: scan / connect /
    // ZiFi / Bluetooth bring it up on demand (busUp / cyw43_ensure_up).
    if (!(Config::wifi_enabled && !Config::wifi_ssid.empty())) WifiNet::powerDown();
    // Shown on the first emulator frame (flushBootNotices).
    if (WifiNet::radioDead()) osd_boot_notice("WiFi radio not found: wrong W image?");
#endif
    { extern size_t getFreeHeap(void); Debug::log("main: entering ESPectrum::loop(), freeHeap=%u", (unsigned)getFreeHeap()); }
    Debug::log2SD("main: entering ESPectrum::loop()");
    ESPectrum::loop();
    __unreachable();
}
