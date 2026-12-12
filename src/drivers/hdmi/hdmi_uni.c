// Universal image: the HDMI back-end dispatch (see hdmi_uni.h for the scheme).
//
// hdmi.c is linked twice, the PIO copy (names _P) and the HSTX command-expander copy
// (names _X). This file owns what both share — the variables code outside hdmi.c
// reads, and hdmi_backend — and the plain public names, which call the copy loaded.
//
// Loading: the two copies' RAM parts share addresses (cmake/memory-layout.cmake,
// UNIVERSAL), so before the first call the chosen copy's code + .data and its SCRATCH_X
// ISR are copied from flash and its .bss zeroed. hdmi_lut_clear() does it — main()
// calls it before VIDEO::Init's first palette write — and every cold wrapper makes
// sure of it as well (hdmi_uni_ready), so a caller that comes first cannot run code
// that is not there. The hot one (hdmi_audio_write_sample, the PCM alarm ISR) runs
// only after Subsystem has started HDMI audio, long after.
//
// Which copy: HSTX on the boards whose HDMI sits on GPIO 12-19 with the contiguous
// lane order (MURM2, PICO_PC) — what their own images ship by default — PIO
// elsewhere. NOT hw-tested (2026-12-12).
#include "BoardDesc.h"
#if defined(BOARD_UNIVERSAL) && BOARD_UNIVERSAL

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <sys/types.h>
#include "pico.h"

struct video_mode_t;

// --- shared state (hdmi_uni.h) ---------------------------------------------
volatile uint     hdmi_current_line = 0;
volatile uint     hdmi_vsync_line = 0;
volatile uint32_t hdmi_irq_max_gap_us = 0;
volatile uint32_t hdmi_irq_max_dur_us = 0;
volatile uint32_t hdmi_irq_dur_blank_us = 0;
volatile uint32_t hdmi_irq_dur_active_us = 0;
volatile uint32_t hdmi_irq_dur_total_us = 0;
volatile int32_t  hdmi_au_skip_off_w = 0;
volatile uint32_t hdmi_au_skip_which = 0;

uint8_t hdmi_backend = 0;      // HDMI_HSTX of the copy loaded: 0 PIO, 2 HSTX TMDS
static bool s_loaded = false;

// --- the overlay -------------------------------------------------------------
extern uint8_t __dispovl_slot[], __dispovl_p_lma[], __dispovl_x_lma[];
extern uint8_t __dispovl_p_len[], __dispovl_x_len[];
extern uint8_t __dispbss_slot[], __dispbss_p_len[], __dispbss_x_len[];
extern uint8_t __sxovl_slot[], __sxovl_p_lma[], __sxovl_x_lma[];
extern uint8_t __sxovl_p_len[], __sxovl_x_len[];

static void hdmi_uni_load(void) {
    // the GPIO 12-19 boards: MURM2, PICO_PC (VGA on HSTX too) and PICO_PC2 (HDMI only,
    // its lane order has no PIO form)
    const bool hx = VGA_HSTX_RT || BOARD_IS(PICO_PC2);
    hdmi_backend = hx ? 2 : 0;
    memcpy(__dispovl_slot, hx ? __dispovl_x_lma : __dispovl_p_lma,
           (size_t)(hx ? __dispovl_x_len : __dispovl_p_len));
    memset(__dispbss_slot, 0, (size_t)(hx ? __dispbss_x_len : __dispbss_p_len));
    memcpy(__sxovl_slot, hx ? __sxovl_x_lma : __sxovl_p_lma,
           (size_t)(hx ? __sxovl_x_len : __sxovl_p_len));
    // The window is code: nothing may be fetched from it before the copy lands.
    __asm volatile ("dsb; isb" ::: "memory");
    s_loaded = true;
}

static inline void hdmi_uni_ready(void) {
    if (__builtin_expect(!s_loaded, 0)) hdmi_uni_load();
}

uint8_t hdmi_backend_get(void) {
    hdmi_uni_ready();
    return hdmi_backend;
}

// --- the two copies' entry points ---------------------------------------------
#define HDMI_UNI_DECL(ret, name, args) ret name##_P args; ret name##_X args;
HDMI_UNI_DECL(void, graphics_init_hdmi, (void))
HDMI_UNI_DECL(void, graphics_set_bgcolor_hdmi, (uint32_t color888))
HDMI_UNI_DECL(void, graphics_set_palette, (uint8_t i, uint32_t color888))
HDMI_UNI_DECL(void, hdmi_audio_clock_stats, (uint32_t *pixel_hz, uint32_t *n, uint32_t *cts))
HDMI_UNI_DECL(int,  hdmi_audio_dbg_stage, (void))
HDMI_UNI_DECL(void, hdmi_audio_dbg_stats, (uint32_t *q_prod, uint32_t *q_cons, uint32_t *s_prod, uint32_t *s_cons))
HDMI_UNI_DECL(void, hdmi_audio_deinit, (void))
HDMI_UNI_DECL(void, hdmi_audio_health_dump, (void))
HDMI_UNI_DECL(void, hdmi_audio_health_snapshot, (uint32_t *und, uint32_t *skip, uint32_t *dup, uint32_t *qmin, uint32_t *qmax))
HDMI_UNI_DECL(bool, hdmi_audio_init, (void))
HDMI_UNI_DECL(bool, hdmi_audio_meter, (uint32_t *pops, uint32_t *credit_spl, uint32_t *cap_spl))
HDMI_UNI_DECL(void, hdmi_audio_session_stats, (uint32_t out[10]))
HDMI_UNI_DECL(void, hdmi_audio_session_tick, (uint32_t hold_ct))
HDMI_UNI_DECL(void, hdmi_audio_write_sample, (int16_t left, int16_t right))
HDMI_UNI_DECL(int,  hdmi_beam_row, (void))
HDMI_UNI_DECL(int,  hdmi_blank_lines_left, (void))
HDMI_UNI_DECL(int,  hdmi_blank_lines_total, (void))
HDMI_UNI_DECL(uint32_t, hdmi_frame_count, (void))
HDMI_UNI_DECL(uint32_t, hdmi_frames, (void))
HDMI_UNI_DECL(void, hdmi_live_mode, (struct video_mode_t *out))
HDMI_UNI_DECL(void, hdmi_lpal_base, (const uint32_t *pal))
HDMI_UNI_DECL(bool, hdmi_lpal_enable, (bool on, const uint16_t *rows, const uint8_t *cnt, int nrows))
HDMI_UNI_DECL(void, hdmi_lut_clear, (void))
HDMI_UNI_DECL(bool, hdmi_mode_uses_x3, (int mode))
HDMI_UNI_DECL(void, hdmi_set_clock_drive, (bool soft))
HDMI_UNI_DECL(void, hdmi_set_crt, (uint8_t level))
HDMI_UNI_DECL(void, hdmi_set_profi_ds80_mode, (bool active, const uint32_t *palette16_rgb888, const uint8_t *pair_lut))
HDMI_UNI_DECL(void, hdmi_set_scanlines, (uint8_t level))
HDMI_UNI_DECL(void, hdmi_set_vmap, (const uint16_t *map, int n))
HDMI_UNI_DECL(void, hdmi_set_vsync_line, (uint line))
HDMI_UNI_DECL(void, hdmi_set_wide169, (bool on))
HDMI_UNI_DECL(void, hdmi_tmds_stall_log, (void))
HDMI_UNI_DECL(void, hdmi_update_mode_timing, (void))
HDMI_UNI_DECL(void, hdmi_video_stats, (const char **backend, unsigned *dma_bytes_per_line))
HDMI_UNI_DECL(const uint16_t *, hdmi_vmap_latched, (void))

// --- the public names ----------------------------------------------------------
// Cold (flash) wrappers: make sure the copy is there, then call it.
#define HDMI_UNI_CALL(name, ...) \
    (hdmi_uni_ready(), hdmi_backend ? name##_X(__VA_ARGS__) : name##_P(__VA_ARGS__))
#define HDMI_UNI_CALL0(name) \
    (hdmi_uni_ready(), hdmi_backend ? name##_X() : name##_P())

void hdmi_lut_clear(void) {
    hdmi_uni_load();             // main(): the one place that (re)loads the window
    if (hdmi_backend) hdmi_lut_clear_X(); else hdmi_lut_clear_P();
}

void graphics_init_hdmi(void)                          { HDMI_UNI_CALL0(graphics_init_hdmi); }
void graphics_set_bgcolor_hdmi(uint32_t c)             { HDMI_UNI_CALL(graphics_set_bgcolor_hdmi, c); }
void graphics_set_palette(uint8_t i, uint32_t c)       { HDMI_UNI_CALL(graphics_set_palette, i, c); }
void hdmi_audio_clock_stats(uint32_t *p, uint32_t *n, uint32_t *c) { HDMI_UNI_CALL(hdmi_audio_clock_stats, p, n, c); }
int  hdmi_audio_dbg_stage(void)                        { return HDMI_UNI_CALL0(hdmi_audio_dbg_stage); }
void hdmi_audio_dbg_stats(uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) { HDMI_UNI_CALL(hdmi_audio_dbg_stats, a, b, c, d); }
void hdmi_audio_deinit(void)                           { HDMI_UNI_CALL0(hdmi_audio_deinit); }
void hdmi_audio_health_dump(void)                      { HDMI_UNI_CALL0(hdmi_audio_health_dump); }
void hdmi_audio_health_snapshot(uint32_t *u, uint32_t *s, uint32_t *d, uint32_t *lo, uint32_t *hi) {
    HDMI_UNI_CALL(hdmi_audio_health_snapshot, u, s, d, lo, hi);
}
bool hdmi_audio_init(void)                             { return HDMI_UNI_CALL0(hdmi_audio_init); }
bool hdmi_audio_meter(uint32_t *p, uint32_t *c, uint32_t *k) { return HDMI_UNI_CALL(hdmi_audio_meter, p, c, k); }
void hdmi_audio_session_stats(uint32_t out[10])        { HDMI_UNI_CALL(hdmi_audio_session_stats, out); }
void hdmi_audio_session_tick(uint32_t hold_ct)         { HDMI_UNI_CALL(hdmi_audio_session_tick, hold_ct); }
int  hdmi_beam_row(void)                               { return HDMI_UNI_CALL0(hdmi_beam_row); }
int  hdmi_blank_lines_left(void)                       { return HDMI_UNI_CALL0(hdmi_blank_lines_left); }
int  hdmi_blank_lines_total(void)                      { return HDMI_UNI_CALL0(hdmi_blank_lines_total); }
uint32_t hdmi_frame_count(void)                        { return HDMI_UNI_CALL0(hdmi_frame_count); }
uint32_t hdmi_frames(void)                             { return HDMI_UNI_CALL0(hdmi_frames); }
void hdmi_live_mode(struct video_mode_t *out)          { HDMI_UNI_CALL(hdmi_live_mode, out); }
void hdmi_lpal_base(const uint32_t *pal)               { HDMI_UNI_CALL(hdmi_lpal_base, pal); }
bool hdmi_lpal_enable(bool on, const uint16_t *rows, const uint8_t *cnt, int nrows) {
    return HDMI_UNI_CALL(hdmi_lpal_enable, on, rows, cnt, nrows);
}
bool hdmi_mode_uses_x3(int mode)                       { return HDMI_UNI_CALL(hdmi_mode_uses_x3, mode); }
void hdmi_set_clock_drive(bool soft)                   { HDMI_UNI_CALL(hdmi_set_clock_drive, soft); }
void hdmi_set_crt(uint8_t level)                       { HDMI_UNI_CALL(hdmi_set_crt, level); }
void hdmi_set_profi_ds80_mode(bool a, const uint32_t *p, const uint8_t *l) { HDMI_UNI_CALL(hdmi_set_profi_ds80_mode, a, p, l); }
void hdmi_set_scanlines(uint8_t level)                 { HDMI_UNI_CALL(hdmi_set_scanlines, level); }
void hdmi_set_vmap(const uint16_t *map, int n)         { HDMI_UNI_CALL(hdmi_set_vmap, map, n); }
void hdmi_set_vsync_line(uint line)                    { HDMI_UNI_CALL(hdmi_set_vsync_line, line); }
void hdmi_set_wide169(bool on)                         { HDMI_UNI_CALL(hdmi_set_wide169, on); }
void hdmi_tmds_stall_log(void)                         { HDMI_UNI_CALL0(hdmi_tmds_stall_log); }
void hdmi_update_mode_timing(void)                     { HDMI_UNI_CALL0(hdmi_update_mode_timing); }
void hdmi_video_stats(const char **b, unsigned *d)     { HDMI_UNI_CALL(hdmi_video_stats, b, d); }
const uint16_t *hdmi_vmap_latched(void)                { return HDMI_UNI_CALL0(hdmi_vmap_latched); }

// Hot: the PCM alarm ISR (pwm_audio.cpp au_alarm_isr, RAM) calls it per sample, so
// the dispatch is RAM too and does not re-check the load (HDMI audio starts long
// after hdmi_lut_clear).
void __not_in_flash_func(hdmi_audio_write_sample)(int16_t left, int16_t right) {
    if (hdmi_backend) hdmi_audio_write_sample_X(left, right);
    else              hdmi_audio_write_sample_P(left, right);
}

#endif // BOARD_UNIVERSAL
