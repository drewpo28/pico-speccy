#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include "inttypes.h"
#include "stdbool.h"

#include "hardware/pio.h"

// HDMI lives on pio2 — deliberately, and it must not move back to pio0.
//
// A PIO holds 32 instructions. HDMI needs 18 of them (address converter 8 +
// TMDS output 10), and on MURM1 pio0 is already half full when video comes up:
// it is the only board whose SPI PSRAM runs through PIO (init_psram(), called
// well before graphics_init()), and that costs 18-20 instructions (spi_psram 9
// or its fudge variant 10, plus spi_psram_32 9/10). 18 + 18 > 32, so
// pio_add_program() hard_asserts — on core1, inside graphics_init(), which core0
// does not wait for outside SOFTTV builds. The firmware then runs perfectly with
// no video at all, which is exactly what m1 showed from v1.0.1 on (the converter
// grew 4 -> 8 instructions with the two-page CRT palette).
//
// pio2 exists on every RP2350 (this firmware is RP2350-only) and is unused by
// everything else here: pio0 = PSRAM / VGA / SOFTTV / ST7789, pio1 = PS/2
// keyboard, NESPAD, I2S audio, PICO_DV's SD. That leaves 14 free instructions on
// both pio0 and pio2 instead of a -4 overflow.
//
// ONE exception, and it is the WHOLE BOARD, not just the build that needs it:
// the ZERO2's PIO-USB host (second Type-C, GP28/GP29, the -PIOUSB firmware) needs
// a WHOLE PIO — 3 SMs and all 32 instructions — and it took pio2 back when video
// still lived on pio0 (see zero2_pio_usb_host_init() in main.cpp, which runs long
// before graphics_init()). Two SMs were left, HDMI wants two plus the converter's,
// so pio_claim_unused_sm() panicked on core1 with "No PIO state machines are
// available" and the board rebooted forever (z0p2, hw 2026-08-13).
//
// ZERO2 has no PIO PSRAM — its 8 MB is butter QSPI through the QMI, and
// init_psram() is compiled out (`#ifdef PSRAM`) — so pio0 is free there and the
// pio0-vs-PSRAM collision that forced this move on MURM1 cannot happen. Keying on
// the BOARD rather than on ZERO2_PIO_USB_HOST keeps both z0p2 images on the same,
// hw-tested video path: pio0 is where ZERO2's HDMI ran before the MURM1 move, and
// z0p2-on-pio2 has never been on hardware at all.
#if BOARD_UNIVERSAL
// the per-board rule, per boot (MURM1's PIO PSRAM is on pio0 there, ZERO2 has none)
#define PIO_VIDEO      (BOARD_IS(ZERO2) ? pio0 : pio2)
#define PIO_VIDEO_ADDR PIO_VIDEO
#elif defined(ZERO2)
#define PIO_VIDEO pio0
#define PIO_VIDEO_ADDR pio0
#else
#define PIO_VIDEO pio2
#define PIO_VIDEO_ADDR pio2
#endif
#define VIDEO_DMA_IRQ (DMA_IRQ_0)

#ifndef HDMI_BASE_PIN
#define HDMI_BASE_PIN (6)
#endif

#if BOARD_UNIVERSAL
	// ZERO2's connector, PICO_PC2's (HSTX only, see its own arm below), or the
	// Murmulator / PICO_PC / PICO_DV one (the #else below)
	#define HDMI_PIN_RGB_notBGR (BOARD_IS(ZERO2) ? 0 : 1)
	#define HDMI_PIN_invert_diffpairs ((BOARD_IS(ZERO2) || BOARD_IS(PICO_PC2)) ? 0 : 1)
	#define beginHDMI_PIN_data (HDMI_BASE_PIN + ((BOARD_IS(ZERO2) || BOARD_IS(PICO_PC2)) ? 0 : 2))
	#define beginHDMI_PIN_clk (HDMI_BASE_PIN + (BOARD_IS(ZERO2) ? 6 : BOARD_IS(PICO_PC2) ? 2 : 0))
#elif defined(ZERO2)
	#define HDMI_PIN_RGB_notBGR (0)
	#define HDMI_PIN_invert_diffpairs (0)
	#define beginHDMI_PIN_data (HDMI_BASE_PIN)
	#define beginHDMI_PIN_clk (HDMI_BASE_PIN + 6)
#elif defined(PICO_PC2)
	// Olimex RP2350pc (Rev.A1 netlist): an IRREGULAR lane order — D0 on base+0,
	// the CLOCK pair on base+2 (in the MIDDLE of the data lanes), D2 on base+4,
	// D1 on base+6. The 6 data pins are NOT consecutive (base+2/3 are the clock),
	// so no PIO TMDS word can express this map: HSTX is the ONLY back-end here,
	// and the per-lane offsets live in hdmi_word.h's hdmi_pinmap_t::lane_off.
	// No differential-pair inversion and no R/G swap unless the schematic says
	// otherwise — starting clean.
	#define HDMI_PIN_RGB_notBGR (1)
	#define HDMI_PIN_invert_diffpairs (0)
	#define beginHDMI_PIN_data (HDMI_BASE_PIN)
	#define beginHDMI_PIN_clk (HDMI_BASE_PIN + 2)
#else
	#define HDMI_PIN_RGB_notBGR (1)
	#define HDMI_PIN_invert_diffpairs (1)
	#define beginHDMI_PIN_clk (HDMI_BASE_PIN)
	#define beginHDMI_PIN_data (HDMI_BASE_PIN+2)
#endif

#define TEXTMODE_COLS 53
#define TEXTMODE_ROWS 30

// HDMI audio support (RP2350 only)
// Allocates the packet queue + sample rings (3 KB) on first call and
// brings the audio hardware tables up. Returns false on OOM or if the video
// mode can't carry Data Islands. Managed by HdmiAudioSubsys — prefer
// HdmiAudioSubsys::request() over calling this directly.
bool hdmi_audio_init(void);
// Stops island emission (waits out the in-flight core1 ISR) and frees the
// buffers allocated by hdmi_audio_init().
// Zero the .hdmi_lut section (conv_color): crt0 does not, see rp2350-memmap.ld.
void hdmi_lut_clear(void);
void hdmi_audio_deinit(void);
void hdmi_audio_write_sample(int16_t left, int16_t right);
// Diagnostic stage of the staged-injection debug build:
// -1 = audio disabled or staging compiled out, 0..3 = active stage
int hdmi_audio_dbg_stage(void);
// Producer/consumer counters: packet queue (wr/rd) and sample ring (wr/rd)
void hdmi_audio_dbg_stats(uint32_t *q_prod, uint32_t *q_cons, uint32_t *s_prod, uint32_t *s_cons);
// 1 Hz "HDMIAU:" health line (queue watermarks, skips/duplicates/underruns,
// worst ISR gap+duration). No-op unless HDMI audio is live. Call from the
// core0 main loop about once a second.
void hdmi_audio_health_dump(void);
// Read-and-reset of the same counters for another log line (see hdmi.c).
void hdmi_audio_health_snapshot(uint32_t *und, uint32_t *skip, uint32_t *dup, uint32_t *qmin, uint32_t *qmax);
// Session totals for the Speed Test: call hdmi_audio_session_tick from the core0 main
// loop every frame (it acts once a second) with the PCM timer's cumulative hold count.
// Stats: secs, und, skip, dup, hold, bad seconds, seconds since the last bad one,
// lowest queue depth, worst ISR gap (us), seconds with a gap > 100 us.
void hdmi_audio_session_tick(uint32_t hold_ct);
void hdmi_audio_session_stats(uint32_t out[10]);
extern volatile uint32_t hdmi_irq_dur_blank_us;
extern volatile uint32_t hdmi_irq_dur_active_us;
extern volatile uint32_t hdmi_irq_dur_total_us;   // cumulative ISR time (us), wraps
extern volatile int32_t  hdmi_au_skip_off_w;
extern volatile uint32_t hdmi_au_skip_which;

// Re-publish the vertical timing of the CURRENT video mode (get_video_mode()) to
// the line ISR. The 50 Hz modes differ ONLY in v_total — it is tuned per machine
// so that one display frame is exactly one emulated frame (644 Pentagon 48.83 Hz,
// 629 128K 50.02 Hz, 628 48K/Profi/Scorpion 50.08 Hz) — and VIDEO::Reset() picks
// the variant on every machine reset. The ISR reads a snapshot taken in
// hdmi_init(), so without this call a machine switch left the display (and, with
// v_sync pacing, the emulated frame rate) on the OLD machine's timing until a
// reboot. Call from core0 after changing the mode index; ignores a mode that
// would need the PIO/DMA reprogrammed (that is reboot-class).
void hdmi_update_mode_timing(void);

// Vertical scaler in scanout (see the definition in hdmi.c): display line ->
// framebuffer row for each of the v_active lines, latched once per frame.
void hdmi_set_vmap(const uint16_t *map, int n);
const uint16_t *hdmi_vmap_latched(void);
uint32_t hdmi_frame_count(void);

// For the Speed Test's SRAM row: which back-end drives the pins ("HDMI PIO", "HDMI
// HSTX (raw words)", "HDMI HSTX (TMDS encoder)") and how many bytes the video DMA
// moves per scanline, every channel together — the number that competes with the
// cores for SRAM while that row measures them.
void hdmi_video_stats(const char **backend, unsigned *dma_bytes_per_line);
// Audio delivery meter for the same row: audio packets popped so far (a monotonic
// count — 12000/s at 48 kHz is the whole question), plus the live credit and its cap
// in samples (Q24 >> 24). Zero/false when HDMI audio is off.
struct video_mode_t;
void hdmi_live_mode(struct video_mode_t *out);
uint32_t hdmi_frames(void);
void hdmi_audio_clock_stats(uint32_t *pixel_hz, uint32_t *n, uint32_t *cts);
bool hdmi_audio_meter(uint32_t *pops, uint32_t *credit_spl, uint32_t *cap_spl);

// TODO: Сделать настраиваемо
static const uint8_t textmode_palette[16] = {
    200, 201, 202, 203, 204, 205, 206, 207, 208, 209, 210, 211, 212, 213, 214, 215
};

#ifdef __cplusplus
}
#endif
