#pragma once
// Universal image (BOARD_UNIVERSAL, docs/one-firmware-plan.md): hdmi.c is compiled
// TWICE, as the PIO back-end (hdmi.c itself) and as the HSTX command-expander one
// (hdmi_hx.c: `#define HDMI_HSTX 2` + `#include "hdmi.c"`). This header, included first
// by hdmi.c, gives every external name of a copy a suffix of its own, P or X, so the
// two link side by side. hdmi_uni.c defines the plain names: wrappers that call the copy
// this board runs (hdmi_backend, 0 PIO / 2 HSTX), and the variables both copies share.
//
// Both copies' RAM (time_critical code, .data, .bss, the line ISR in SCRATCH_X, the
// .hdmi_lut buffer) sit at ONE address range each, filled at boot for the copy chosen
// (rp2350-memmap.ld, @DISPOVL_SECTION@): the image pays max(PIO, HSTX), not the sum.
//
// A new external symbol in hdmi.c needs a line here (or the link fails with a duplicate
// definition: that is the tripwire) and a wrapper in hdmi_uni.c. A variable that code
// outside hdmi.c reads goes to the shared list instead: a copy's own variables live in
// the overlay window and are overwritten by the other copy's.
//
// Per-board images do not see any of this: HDMI_UNI_COPY is 0 there.

#if defined(BOARD_UNIVERSAL) && BOARD_UNIVERSAL

#define HDMI_UNI_COPY 1
#if defined(HDMI_HSTX) && HDMI_HSTX
#define HDMI_UNI_N(n) n##_X
#else
#define HDMI_UNI_N(n) n##_P
#endif

// --- functions -------------------------------------------------------------
#define graphics_init_hdmi          HDMI_UNI_N(graphics_init_hdmi)
#define graphics_set_bgcolor_hdmi   HDMI_UNI_N(graphics_set_bgcolor_hdmi)
#define graphics_set_palette        HDMI_UNI_N(graphics_set_palette)
#define hdmi_audio_clock_stats      HDMI_UNI_N(hdmi_audio_clock_stats)
#define hdmi_audio_dbg_stage        HDMI_UNI_N(hdmi_audio_dbg_stage)
#define hdmi_audio_dbg_stats        HDMI_UNI_N(hdmi_audio_dbg_stats)
#define hdmi_audio_deinit           HDMI_UNI_N(hdmi_audio_deinit)
#define hdmi_audio_health_dump      HDMI_UNI_N(hdmi_audio_health_dump)
#define hdmi_audio_health_snapshot  HDMI_UNI_N(hdmi_audio_health_snapshot)
#define hdmi_audio_init             HDMI_UNI_N(hdmi_audio_init)
#define hdmi_audio_meter            HDMI_UNI_N(hdmi_audio_meter)
#define hdmi_audio_session_stats    HDMI_UNI_N(hdmi_audio_session_stats)
#define hdmi_audio_session_tick     HDMI_UNI_N(hdmi_audio_session_tick)
#define hdmi_audio_write_sample     HDMI_UNI_N(hdmi_audio_write_sample)
#define hdmi_beam_row               HDMI_UNI_N(hdmi_beam_row)
#define hdmi_blank_lines_left       HDMI_UNI_N(hdmi_blank_lines_left)
#define hdmi_blank_lines_total      HDMI_UNI_N(hdmi_blank_lines_total)
#define hdmi_frame_count            HDMI_UNI_N(hdmi_frame_count)
#define hdmi_frames                 HDMI_UNI_N(hdmi_frames)
#define hdmi_live_mode              HDMI_UNI_N(hdmi_live_mode)
#define hdmi_lpal_base              HDMI_UNI_N(hdmi_lpal_base)
#define hdmi_lpal_enable            HDMI_UNI_N(hdmi_lpal_enable)
#define hdmi_lut_clear              HDMI_UNI_N(hdmi_lut_clear)
#define hdmi_mode_uses_x3           HDMI_UNI_N(hdmi_mode_uses_x3)
#define hdmi_set_clock_drive        HDMI_UNI_N(hdmi_set_clock_drive)
#define hdmi_set_crt                HDMI_UNI_N(hdmi_set_crt)
#define hdmi_set_profi_ds80_mode    HDMI_UNI_N(hdmi_set_profi_ds80_mode)
#define hdmi_set_scanlines          HDMI_UNI_N(hdmi_set_scanlines)
#define hdmi_set_vmap               HDMI_UNI_N(hdmi_set_vmap)
#define hdmi_set_vsync_line         HDMI_UNI_N(hdmi_set_vsync_line)
#define hdmi_set_wide169            HDMI_UNI_N(hdmi_set_wide169)
#define hdmi_tmds_stall_log         HDMI_UNI_N(hdmi_tmds_stall_log)
#define hdmi_update_mode_timing     HDMI_UNI_N(hdmi_update_mode_timing)
#define hdmi_video_stats            HDMI_UNI_N(hdmi_video_stats)
#define hdmi_vmap_latched           HDMI_UNI_N(hdmi_vmap_latched)

// --- per-copy globals nobody outside hdmi.c reads ----------------------------
#define hdmi_lpal_on                            HDMI_UNI_N(hdmi_lpal_on)
#define hdmi_lp_late_ct                         HDMI_UNI_N(hdmi_lp_late_ct)
#define hdmi_au_late_write_ct                   HDMI_UNI_N(hdmi_au_late_write_ct)
#define pio_program_conv_addr_HDMI              HDMI_UNI_N(pio_program_conv_addr_HDMI)
#define pio_program_conv_addr_HDMI_3px          HDMI_UNI_N(pio_program_conv_addr_HDMI_3px)
#define pio_program_instructions_conv_HDMI      HDMI_UNI_N(pio_program_instructions_conv_HDMI)
#define pio_program_instructions_conv_HDMI_3px  HDMI_UNI_N(pio_program_instructions_conv_HDMI_3px)

// --- shared: defined in hdmi_uni.c, outside the window -----------------------
// hdmi_current_line, hdmi_vsync_line, hdmi_irq_max_gap_us, hdmi_irq_max_dur_us,
// hdmi_irq_dur_blank_us, hdmi_irq_dur_active_us, hdmi_irq_dur_total_us,
// hdmi_au_skip_off_w, hdmi_au_skip_which: hdmi.c declares them extern under
// HDMI_UNI_COPY (its definitions are #if !HDMI_UNI_COPY).
#include <stdint.h>
#include <sys/types.h>
extern volatile uint     hdmi_current_line;
extern volatile uint     hdmi_vsync_line;
extern volatile uint32_t hdmi_irq_max_gap_us;
extern volatile uint32_t hdmi_irq_max_dur_us;
extern volatile uint32_t hdmi_irq_dur_blank_us;
extern volatile uint32_t hdmi_irq_dur_active_us;
extern volatile uint32_t hdmi_irq_dur_total_us;
extern volatile int32_t  hdmi_au_skip_off_w;
extern volatile uint32_t hdmi_au_skip_which;

#else
#define HDMI_UNI_COPY 0
#endif
