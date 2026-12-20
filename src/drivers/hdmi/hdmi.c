// Universal image: this file is built twice, the PIO copy (hdmi.c) and the HSTX one
// (hdmi_hx.c includes it with HDMI_HSTX 2); hdmi_uni.h gives each copy its own names
// and hdmi_uni.c dispatches the public ones to the copy this board runs.
#include "hdmi_uni.h"
#include "graphics.h"
#include "BoardDesc.h"
#include <stdio.h>
#include <string.h>
#include "malloc.h"
#include <stdalign.h>
#include "hardware/dma.h"
#include "hardware/pio.h"
#include "pico/time.h"
#include "pico/multicore.h"
#include "hardware/clocks.h"
#include "hardware/structs/bus_ctrl.h"

// TMDS word packing + this board's pin/lane map. Kept in its own header so
// tools/hdmi_hstx_test.c validates the SHIPPED packers instead of a copy — see
// the header, and re-run that test after touching anything it covers.
#include "hdmi_word.h"
#include "hdmi_hstx.h"
#include "hdmi_tmds_line.h"
#include "hdmi_conv_prog.h"

// Expands hdmi.h's macros; the pinout has exactly one definition and this is it.
#if BOARD_UNIVERSAL
// The board's map, set by hdmi_lut_clear() (main(), before any palette slot is
// written) once board_select() has picked the board.
static hdmi_pinmap_t hdmi_pins;
#else
static const hdmi_pinmap_t hdmi_pins = HDMI_PINMAP_INIT;
#endif

//PIO параметры
static uint offs_prg0 __attribute__((unused)) = 0;
static uint offs_prg1 __attribute__((unused)) = 0;
static bool hdmi_progs_loaded = false;   // offs_prg0/1 are meaningful only then

//SM
static int SM_video __attribute__((unused)) = -1;
static int SM_conv __attribute__((unused)) = -1;

//активный видеорежим
extern enum graphics_mode_t graphics_mode;

// Scanlines mode: when enabled, every other physical line is dark
static bool hdmi_scanlines = false;
// Vertical scaler table (hdmi_set_vmap) — requested and latched-per-frame copies.
static const uint16_t * volatile hdmi_vmap_req = NULL;
static volatile uint16_t hdmi_vmap_req_n = 0;
static const uint16_t * volatile hdmi_vmap_cur = NULL;
// The 1024x768 x4 mode's own map (display line -> fb row = line / 4), built in
// hdmi_init() when that mode is live. A requested map (hdmi_set_vmap) wins.
static uint16_t *hdmi_vmap_x4 = NULL;
static uint32_t  hdmi_vmap_x4_kind = 0;   // which map hdmi_vmap_x4 holds (scale | rows | top)
// Packed-pair modes (DS80/ATM/GMX/TS TEXT/Timex hi-res) in the x4 modes: an fb byte is
// a pair slot (L, R), and x4 repeats the byte, which shows L R L R — every glyph
// interleaved with itself. This maps a pair slot to the two SOLID slots of its halves,
// low byte (L, L), high byte (R, R), so the x4 line is L L R R (each source pixel 2 px
// wide). Built by hdmi_set_profi_ds80_mode; heap, 512 B, taken once and kept (the ISR
// reads it); NULL = no heap, the line falls back to the repeated byte.
static uint16_t *hdmi_pair_solid = NULL;
// Scanline brightness level: 0=off, 1=darkest .. 4=lightest. Level 2 is the
// legacy 0x202020 look and the default. Drives the gray of IDX_SCANLINE.
static uint8_t hdmi_scanline_level = 2;

//буфер  палитры 256 цветов в формате R8G8B8
static uint32_t palette[256];

// SCREEN_WIDTH is now dynamic: mode.screen_width (320 for 640x480, 360 for 720x576)

// #define HDMI_WIDTH 480 //480 Default
// #define HDMI_HEIGHT 644 //524 Default
// #define HDMI_HZ 52 //60 Default

extern int graphics_buffer_width, graphics_buffer_height, graphics_buffer_shift_x, graphics_buffer_shift_y;

//DMA каналы
//каналы работы с первичным графическим буфером
static int dma_chan_ctrl;
static int dma_chan;
//каналы работы с конвертацией палитры
static int dma_chan_pal_conv_ctrl __attribute__((unused));
static int dma_chan_pal_conv __attribute__((unused));
#if !HDMI_EXPANDER
// One word the chain data -> pg -> ctrl writes at the end of EVERY line (dma_chan_pg)
// into the converter's INSTRUCTION MEMORY, over the pixel loop's page instruction
// (HDMI_CV2_PAGE_AT, hdmi_conv_prog.h): the DS80 row palette's page switch for the
// line about to start, at the line boundary itself and not from the ISR (an ISR late
// by more than the sync+porch — SD, USB, a flash stall — switched the page mid-line
// and showed the set being rewritten: hw 2026-11-26, rows torn). The converter is in
// a control record then (front porch and the next line's hsync), so the pixel loop is
// not executing the word being replaced. Otherwise the word is the instruction the
// program has there anyway (hdmi_lp_idle: the grille's `in x, 1`, or the x3
// program's `in null, 1` = set 0).
static int dma_chan_pg;
static uint32_t hdmi_lp_idle = HDMI_CV_IN_X1;
static volatile uint32_t hdmi_lp_instr = HDMI_CV_IN_X1;
#endif

//DMA буферы
//основные строчные данные
static uint32_t* __scratch_x("hdmi_ptr_3") dma_lines[2] = { NULL,NULL };
#if !HDMI_EXPANDER
static uint32_t* __scratch_x("hdmi_ptr_4") DMA_BUF_ADDR[3];
#endif

// Pre-filled scanline buffer (dark line with valid HDMI sync), used as a
// third "virtual" ping-pong slot when scanlines mode is on. DMA reads it
// directly — no per-IRQ rendering. Why: prevents h-sync jitter on strict
// receivers that rejected the v1.2.13/14 dynamic approaches.
#if HDMI_EXPANDER
// The static scanline line as a command list (hdmi_tl_scanline): control words,
// TMDS_REPEAT of one grey pixel, front porch. Rebuilt when the grey level or the
// audio (video guard) state changes.
static uint32_t hdmi_scanline_line[64];
static int      hdmi_scanline_line_n = 0;
#else
// One whole line: 832 px = 416 bytes in the 720-wide modes, 864 px = 432 in their
// 540 MHz twins, 1152 px = 576 in the 1024x768 x4 mode (video_mode_table.h).
#define HDMI_LINE_BYTES_MAX 640   // 1024x768 x4 at 504: a 1280-px line
// A line is a stream of records (hdmi_conv_prog.h): up to HDMI_CV_MAXH header bytes
// on top of the line's own, and it starts 2 bytes into a word so the pixel record
// keeps the alignment it had without headers (word stores in the render loops).
#define HDMI_STREAM_BYTES_MAX (HDMI_LINE_BYTES_MAX + HDMI_CV_MAXH)
#define HDMI_STREAM_WORDS     ((HDMI_STREAM_BYTES_MAX + 2 + 3) / 4)
// The static scanline line (the third "virtual" ping-pong slot): HEAP, taken the
// first time scanlines are on (hdmi_scanline_prepare) and kept. It was 640 B of .bss
// for an option most boots leave off; that room is the second line buffer's now.
static uint8_t *hdmi_scanline_buf = NULL;
// (The x3 mode runs 3 px per byte: its DMA line is 384 bytes, see HDMI_X3_LINE.)
// conv_color is the 128 KB-aligned block the converter addresses by page:
//   page 0, page 1   the two palette pages, 1024 words each, EVERY index a colour
//                    (2026-11-26: page B moved here from SCRATCH_Y so the DS80 row
//                    palette can switch between two whole sets, hdmi_lpal_*);
//   page 2           the control page: HDMI_CV_NCTL2 slots (sync, preambles, guard
//                    bands, the two Data Island sets, the scanline grey). Behind
//                    them, never addressed by the converter: line buffer 0 and
//                    this mode's record layout (hdmi_cv_L).
// The size is FIXED at 0x2600, and that is deliberate. The RAM vector table follows
// at the next 512-byte boundary and .data right behind it: up to 0x2600 the block
// costs nothing (it was 0x2500 + 256 B of alignment padding), one byte more moves
// .data and .bss by 512 B — and .bss has the Z80 registers and flag tables parked at
// the 0x20040000 SRAM bank boundary (CLAUDE.md). Line buffer 1 does not fit: .bss.
#define HDMI_CTL_WORDS  (HDMI_CV_NCTL2 * 4)
#define HDMI_CONV_WORDS (0x2600 / 4)
#define HDMI_LINE0_WORD (2048 + HDMI_CTL_WORDS)
#define HDMI_CVL_WORD   (HDMI_LINE0_WORD + HDMI_STREAM_WORDS)
_Static_assert(HDMI_CVL_WORD * 4 + sizeof(hdmi_cv_layout_t) <= HDMI_CONV_WORDS * 4, "conv_color tail overflow");
static uint32_t hdmi_line1[HDMI_STREAM_WORDS];
#endif

//ДМА палитра для конвертации
//в хвосте этой памяти выделяется dma_data
#if HDMI_EXPANDER
// Command expander: conv_color is no longer a palette LUT but the TWO ping-pong LINE
// buffers (words: commands + XRGB8888 pixels, hdmi_tmds_line.h). It keeps the name
// so rp2350-memmap.ld's .hdmi_lut placement needs no change; the 4 KB alignment is
// then only a leftover. The palette LUT itself moved into conv_color_b (both pages).
static alignas(4096) uint32_t conv_color[2 * HDMI_TL_MAX_WORDS];
#else
static alignas(4096) uint32_t conv_color[HDMI_CONV_WORDS];
#endif

// conv_color lives in its own linker section (.hdmi_lut at ORIGIN(RAM), see
// rp2350-memmap.ld) so its 4 KB alignment costs nothing. That puts it outside the
// range crt0 zeroes, so main() clears it explicitly before anything writes a
// palette slot — same starting state as .bss gave, without .bss's padding.
void hdmi_lut_clear(void) {
#if BOARD_UNIVERSAL
    const hdmi_pinmap_t m = HDMI_PINMAP_INIT;
    hdmi_pins = m;
#endif
    memset(conv_color, 0, sizeof conv_color);
}
// Palette page B — odd source pixels (see pio_program_instructions_conv_HDMI).
// Only 1024 words: the two line buffers live in page A's tail, outside the 4 KB
// window the PIO can address. With the CRT filter off this is an exact copy of
// page A's palette half, so output is bit-identical to the single-page design.
//
// Lives in SCRATCH_Y, and that is worth 7328 bytes of main RAM, not 4096: the
// PIO address converter reconstructs the read address as (reg << 12) | offset
// (see the comment at pio_set_y below), so the table MUST start on a 4 KB
// boundary — in .bss that alignment cost a *fill* of 0xca0 on top of the array
// itself. SCRATCH_Y's ORIGIN (0x20081000) satisfies it for free, the 4 KB bank
// is an exact fit, and it has been dead space since the core0 stack moved to
// the top of main RAM (rp2350-memmap.ld). Bonus: the DMA palette fetches now
// come out of a non-striped bank, off the SRAM0-7 stripe both cores hammer.
// The alignas stays as a tripwire — if this ever moves back to a general
// region, the linker still has to honour the PIO's requirement.
#if HDMI_EXPANDER
static alignas(4096) __scratch_y("hdmi_palette_b") uint32_t conv_color_b[1024];
#else
// Page B right behind page A (see HDMI_CONV_WORDS).
#define conv_color_b (conv_color + 1024)
#endif

#if HDMI_EXPANDER
// Palette pages for the expander build, both in SCRATCH_Y: page A = words 0..511,
// page B = 512..1023, two XRGB8888 pixels (left, right) per slot = 8 bytes — a plain
// array the line ISR indexes with one ldrd, no PIO address arithmetic behind it.
#define HDMI_PAGE_A ((hdmi_word_t *)conv_color_b)
#define HDMI_PAGE_B ((hdmi_word_t *)(conv_color_b + 512))
#define HDMI_PX_IX(slot, px) ((slot) * 2 + (px))
// DS80 snapshot = page A.
#define HDMI_SNAP_WORDS 512
#define HDMI_SNAP_SRC   conv_color_b
// The render's output: one line of palette indices, turned into pixel words in a
// second pass (hdmi_idx_to_px). 360 is the widest mode.
static uint8_t hdmi_idx_line[368];
// This mode's line geometry and control words (hdmi_tl_setup).
static hdmi_tl_geom_t  hdmi_tl_g;
static hdmi_tl_words_t hdmi_tl_w;
static bool hdmi_tl_ready = false;
static void hdmi_tl_setup(void);
static void hdmi_scanline_line_rebuild(bool audio);
// DMA descriptors {transfer_count, read_addr}: the ctrl channel copies one into the
// data channel's al3_transfer_count / al3_read_addr_trig pair. [0..1] the ping-pong
// line buffers (written by the line ISR together with the buffer), [2] the static
// scanline line.
static uint32_t __scratch_x("hdmi_desc") hdmi_desc[3][2];
#define HDMI_DESC_ADDR(k) (&hdmi_desc[(k)][0])
#else
// Page A = the even source pixels' page. The counted converter takes the page from
// its down counter's bit 0 and pixel counts are even, so that is the block's page 1
// (HDMI_CV2_EVEN_PAGE) and page B is page 0. Only the aperture grille tells them apart.
#define HDMI_PAGE_A ((hdmi_word_t *)(conv_color + 1024 * HDMI_CV2_EVEN_PAGE))
#define HDMI_PAGE_B ((hdmi_word_t *)(conv_color + 1024 * HDMI_CV2_ODD_PAGE))
// The control page (page 2): slot n = HDMI_CTL[HDMI_SLOT_IX(n, px)], n one of HDMI_CV_*.
#define HDMI_CTL    ((hdmi_word_t *)(conv_color + 2048))
#define HDMI_SNAP_WORDS 1024   // page A (page B is re-derived on the way out)
#define HDMI_SNAP_SRC   ((uint32_t *)HDMI_PAGE_A)
#define HDMI_DESC_ADDR(k) (&DMA_BUF_ADDR[(k)])
#endif
// Snapshot of the standard palette taken at DS80-enable time. Used to restore
// conv_color back to the doubled-pixel mode when DS80 turns off.
// pico-speccy: lazily heap-allocated (~5 KB) — kept out of .bss while DS80 is off
// (the common case: boot/Service ROM/std screen). Allocated on DS80 enable, freed
// on DS80 disable. Cold path (DS80 toggle only), no alignment requirement.
static uint32_t *conv_color_std_snapshot = (uint32_t *) 0;
static bool conv_color_std_snapshot_valid = false;
// map64colors removed — frame buffer now stores direct 8-bit palette indices

//индекс, проверяющий зависание
static uint32_t irq_inx = 0;

//функции и константы HDMI

// Control slots: sync, Data Island and video preamble / guard words, and the scanline
// grey. They are slots of the CONTROL page (HDMI_CTL, numbers from hdmi_conv_prog.h),
// not palette indices: since the counted converter (2026-12-18) the palette pages
// hold colours only, all 256 of them. A control number is what a line byte of a
// control record holds.
#define BASE_HDMI_CTRL_INX  HDMI_CV_SYNC        // +0 idle, +1 hsync, +2 vsync, +3 both
#if HDMI_EXPANDER
#define IDX_SCANLINE        (244)               // the palette index hdmi_set_scanlines keeps grey
#else
#define IDX_SCANLINE        HDMI_CV_GRAY        // dark gray for scanline effect (a control slot)
#endif
#define IDX_DI_PREAMBLE     HDMI_CV_DI_PRE      // in the hsync pulse, ch0 = {H=1,V=1}
#define IDX_DI_GUARD        HDMI_CV_DI_GUARD    // leading guard band (V=1), at the hsync edge
#define IDX_DI_DATA_BASE    HDMI_CV_DI_DATA0    // set 0: 16 slots = 32 pixel clocks
#define IDX_DI_DATA2_BASE   HDMI_CV_DI_DATA1    // set 1 (second in-flight island)
#define IDX_DI_GUARD_TRAIL  HDMI_CV_DI_TRAIL    // trailing guard band (V=1, hsync level may differ)
#define IDX_VIDEO_PREAMBLE  HDMI_CV_V_PRE       // CTL period announcing video data
#define IDX_VIDEO_GUARD     HDMI_CV_V_GUARD     // video leading guard band
#define IDX_DI_PREAMBLE_VS  HDMI_CV_DI_PRE_VS   // preamble on vsync lines, ch0 = {H=1,V=0}
#define IDX_DI_GUARD_VS     HDMI_CV_DI_GUARD_VS // leading guard band (V=0)
#define IDX_DI_GUARD_TRAIL_VS HDMI_CV_DI_TRAIL_VS // trailing guard band (V=0)

// Clock-pair drive strength / slew. Defined up here because hdmi_init() uses it
// long before the TMDS level machinery it belongs with — see the HDMI_SOFT_CLK
// block in hdmi_init() for the rationale and the hw provenance.
#ifndef HDMI_SOFT_CLK
#define HDMI_SOFT_CLK 0
#endif
// Runtime copy of the build default: Video > HDMI > Clock drive (Config::
// hdmi_clock_drive) flips it live through hdmi_set_clock_drive(); hdmi_init()
// reads it when it programs the clock pads.
static bool hdmi_clk_soft = HDMI_SOFT_CLK != 0;
static bool hdmi_clk_pins_ready = false;   // clock pads are PIO-owned and may be re-driven
static uint hdmi_clk_pin_base = 0;

static void hdmi_apply_clk_drive(void) {
    for (int i = 0; i < 2; i++) {
        if (hdmi_clk_soft) {
            gpio_set_drive_strength(hdmi_clk_pin_base + i, GPIO_DRIVE_STRENGTH_8MA);
            gpio_set_slew_rate(hdmi_clk_pin_base + i, GPIO_SLEW_RATE_SLOW);
        } else {
            gpio_set_drive_strength(hdmi_clk_pin_base + i, GPIO_DRIVE_STRENGTH_12MA);
            gpio_set_slew_rate(hdmi_clk_pin_base + i, GPIO_SLEW_RATE_FAST);
        }
    }
}

// Pad-register writes only — no PIO reprogramming — so this is safe while the
// link is live and takes effect on the next clock edge.
void hdmi_set_clock_drive(bool soft) {
    hdmi_clk_soft = soft;
    if (hdmi_clk_pins_ready) hdmi_apply_clk_drive();
}

// Per-level scanline gray (RGB888). Index by level 1..4, dark -> light.
// Level 2 == 0x202020 == the legacy look and the default. [0] unused.
static const uint32_t hdmi_scanline_gray_lut[5] = {
    0x202020, 0x101010, 0x202020, 0x404040, 0x606060
};
static inline uint32_t hdmi_scanline_gray(void) {
    return hdmi_scanline_gray_lut[(hdmi_scanline_level <= 4) ? hdmi_scanline_level : 2];
}

// ============================================================
// HDMI audio state (Data Island injection, RP2350 only)
//
// Architecture: every scanline (except those overlapping the vsync pulse)
// carries one HDMI Data Island placed at the start of the line buffer,
// inside the hsync pulse (the island's TERC4 ch0 transports the sync levels,
// exactly like PicoDVI does). Because each rendered ping-pong line buffer is
// transmitted TWICE (vertical pixel doubling), the island's 16 data bytes of
// buffer A reference conv_color set 0 and buffer B set 1; the set contents
// are rewritten between the two plays, so every transmitted line carries a
// unique packet (no duplicated audio samples).
// ============================================================
// Ring depth: this is NOT the stall cushion (that is the packet queue below,
// drained by the core1 ISR). Producer and consumer of THIS ring are both the
// core0 pcm tick — hdmi_audio_write_sample() upsamples into it and encodes
// packets out of it in the same call — and that same function hard-caps the
// backlog at HDMI_AUDIO_RING_DROP samples. So occupancy is ~2 samples in
// steady state (a tick writes 1-2 and the same call encodes up to 8 out) and
// grows only while the PACKET queue is full — and everything above the drop
// cap is thrown away anyway, being >10 ms late. 256 with the cap at 192 keeps
// 64 samples of headroom over the deepest backlog that can survive. Was 1024,
// then 512 (2026-09), each step returning 1-2 KB of heap with no audible
// sample changed. Must stay a power of two (RING_MASK).
#define HDMI_AUDIO_RING_SIZE 256
#define HDMI_AUDIO_RING_DROP 192
#define HDMI_AUDIO_RING_MASK (HDMI_AUDIO_RING_SIZE - 1)
// Heap-allocated together with aq_blob (3072 B total) by hdmi_audio_init();
// freed by hdmi_audio_deinit() via the HdmiAudio subsystem so the SRAM is
// spent only when Config::hdmiAudio() (Audio > Driver = HDMI).
static volatile int16_t *hdmi_audio_ring_L = NULL;
static volatile int16_t *hdmi_audio_ring_R = NULL;
static volatile uint32_t hdmi_audio_wr = 0;
static volatile uint32_t hdmi_audio_rd = 0;
static volatile bool hdmi_audio_enabled = false;

// HDMI sinks only accept the standard rate set (32/44.1/48/88.2/96/176.4/192
// kHz) — a non-standard rate in ACR/channel-status makes some TVs reject the
// whole input (SpeccyP hit the same wall). The pcm timer produces 31250 Hz
// (ESP_AUDIO_FREQ); we Bresenham-upsample it to the HDMI output rate.
// 48 kHz (ratio 1.536, alternating 1/2 samples per tick) is the most
// universally supported PCM rate — strict sinks (Sony/Philips) often refuse
// 32 kHz (not listed in their EDID SAD) and mute, while accepting 48 kHz.
// Trade-off vs the old 32 kHz (ratio 1.024, near-constant 1/tick): 48 kHz
// produces bursts that can stress shallow TV audio FIFOs, and the queue's
// stall-tolerance shrinks ~33% (the same packet count covers fewer ms) — the
// bang-bang pacing below absorbs the burst; the queue (~10.7 ms at 128 pkt)
// stays well above the 4 ms that once caused underrun, so depth is unchanged.
#define HDMI_AUDIO_FS    48000
#define HDMI_AUDIO_FS_IN 31250

// Audio InfoFrame SF field (CEA-861 / IEC 60958 sample-frequency code), derived
// from HDMI_AUDIO_FS so the declared rate can never drift from the actual one.
#define HDMI_AUDIO_SF_CODE ( \
    (HDMI_AUDIO_FS) == 32000  ? 1 : \
    (HDMI_AUDIO_FS) == 44100  ? 2 : \
    (HDMI_AUDIO_FS) == 48000  ? 3 : \
    (HDMI_AUDIO_FS) == 88200  ? 4 : \
    (HDMI_AUDIO_FS) == 96000  ? 5 : \
    (HDMI_AUDIO_FS) == 176400 ? 6 : \
    (HDMI_AUDIO_FS) == 192000 ? 7 : 0)

// Encoded-packet blobs: 32 words = 16 conv_color slot pairs = one island payload
typedef hdmi_word_t hdmi_di_blob_t[32];   // 32 characters, packed two per slot
static hdmi_di_blob_t blob_null, blob_acr;
static hdmi_di_blob_t blob_null_vs;  // Null packet with VSYNC=0 baked (vsync lines)

// Raw (un-encoded) packet: 4-byte header + 4x8-byte subpackets, ECC filled.
// 36 bytes against a blob's 32 words (256 B on PIO, 128 on HSTX) — the TERC4
// expansion (hdmi_pack_blob)
// is done by the ISR consumer straight into conv_color. Used for the three
// InfoFrames below and as the ISR's scratch for an audio packet rebuilt from
// its 16-byte queue entry (hdmi_aq_pkt_t / hdmi_aq_expand).
typedef struct { uint8_t hdr[4]; uint8_t sp[4][8]; } hdmi_audio_pkt_t;
// The three InfoFrames go out ONCE per frame each, on three vblank lines where
// the ISR renders nothing, so they are kept RAW (36 B each) and TERC4-encoded
// by hdmi_di_load exactly like an audio packet — instead of three pre-encoded
// blobs (2026-09-22, -660 B of .bss on the PIO back-end). Null and ACR stay pre-encoded: Null
// goes out on every line without audio and ACR on every 4th vblank line.
static hdmi_audio_pkt_t if_avi, if_vendor, if_audio;

// SPSC queue of raw audio-sample packets: core0 audio IRQ -> core1 video ISR.
// The consumer (hdmi_di_load) emits packets metered by the VIDEO LINE CLOCK
// (see hdmi_au_spl24 below), not greedily, so the queue must buffer the gap
// between the core0 producer timer (which can stall on SD/USB/flash/GS) and
// the steady line-locked drain. 128 packets x 4 samples / 48 kHz ≈ 10.7 ms of
// stall tolerance (was 32 = 4 ms, too shallow → underrun → TV audio mute).
#define HDMI_AQ_LEN 128
// Queue ENTRY: just the 4 stereo samples, 16 B. Everything else in an Audio
// Sample packet is derived — the header is two constants + the IEC block-start
// flags of a 192-frame counter, and each subpacket's zero bytes, parity bits and
// BCH are functions of the sample — so the consumer (hdmi_aq_expand, core1)
// rebuilds the 36-byte packet at pop time. Was 36 B per entry (2026-09-22:
// -2560 B of heap while HDMI audio is on), and the IEC counter moved to core1
// with it, where it has a single writer.
typedef struct { int16_t l[4], r[4]; } hdmi_aq_pkt_t;
static hdmi_aq_pkt_t *aq_blob = NULL;     // heap, see hdmi_audio_ring_L note
static volatile uint32_t aq_wr = 0, aq_rd = 0;

// Emission pacing: depth-targeted bang-bang around HDMI_AU_TARGET queued
// packets (64 pkt x 4 samples / 48 kHz ≈ 5.3 ms latency cushion). The ISR
// accrues per-line-pair credit (.24 fixed-point samples) at +1% over nominal
// while the queue is above target (drain backlog gently) and -1% at/below it
// (let the producer rebuild the cushion); hdmi_di_load pops one packet per
// 4<<24 credit and spends credit only on an actual pop. Long-run emission ==
// producer rate exactly (a zero-mean ±1% wobble the sink's FIFO absorbs).
// The cushion rides out core0 producer stalls (SD/USB/flash IRQ pressure —
// the dropouts seen at 378 MHz where a near-empty queue punched audible
// holes), and the +1% ceiling keeps the post-stall backlog from dumping at
// 1 pkt/line = 4x the ACR-declared 48 kHz (TV audio FIFO overflow -> ~0.5 s
// mute, the original rare-dropout cause).
// NB: the two rates must STRADDLE the producer rate with margin: the ISR
// line counter wraps 0..v_total INCLUSIVE (a 640x480 frame is 525 lines,
// not 524), so per-frame accrual misses ~0.19%; an all-below-nominal rate
// starves the sink into a permanent mute. ±1% absorbs that and any
// per-mode counting quirks.
#define HDMI_AU_TARGET 64

// Data-Island guard: how long the line ISR waits, from its own entry, before
// rewriting the OTHER buffer's island set. The line that has just started
// consumes its island bytes within ~1.8 µs of ISR entry (see the call site);
// this is the margin over that.
//
// It was a hard-coded 5. That spin runs on CORE1 in every render ISR — one per
// two scanlines, i.e. one per 63.5 µs — so it burned 5/63.5 = 7.9% of the core
// the TS-Conf renderer runs on, standing still, to protect a 1.8 µs window.
// Measured cost of HDMI audio as a whole (hw 2026-09-08, correlating
// hdmiDurMax against the packet queue over three firmware builds): the ISR
// takes 9 µs with HDMI audio off and 18-19 µs with it on, i.e. HDMI audio
// costs ~16% of core1 whether or not anything is playing — which is why a
// TS-Conf title that saturates core1 runs slower on HDMI audio than on I2S.
//
// 3 µs still leaves two thirds of margin over the 1.8 µs the guard needs.
// If a sink starts muting (~0.5 s dropouts = torn packet, bad BCH), build with
// -DHDMI_AU_DI_GUARD_US=5 to restore the old behaviour; the next step in the
// other direction is to drop the spin entirely by loading the island AFTER the
// render, which already takes ~9 µs (mind the early returns in that path).
#ifndef HDMI_AU_DI_GUARD_US
#define HDMI_AU_DI_GUARD_US 3
#endif
static uint32_t hdmi_au_spl24_hi = 0, hdmi_au_spl24_lo = 0;
static uint64_t hdmi_au_pos = 0;       // consumer-only (core1). Q24 samples — 64-bit, see hdmi_au_cap

// Health counters for the 1 Hz "HDMIAU:" line (hdmi_audio_health_dump). All
// written on core1 (ISR/di_load) except the dump's read-and-reset on core0 —
// lossy resets are fine for a diagnostic. This exists because every failure
// mode of this pipeline ("sound cuts out", "picture drops") is invisible
// without counters: skips transmit DUPLICATE packets (sink FIFO overflow →
// ~0.5 s mute), underruns transmit Nulls (audible hole), and neither leaves
// any other trace.
static volatile uint32_t hdmi_au_skip_ct = 0;  // di_load(b^1) skipped: ISR later than the 45 µs guard
static volatile uint32_t hdmi_au_dup_ct  = 0;  // ...and the stale set held an AUDIO packet (sink hears it twice)
static volatile uint32_t hdmi_au_und_ct  = 0;  // pop credit available but packet queue empty (producer starved)
static volatile uint32_t hdmi_au_qmin = 0xFFFFFFFFu, hdmi_au_qmax = 0; // queue depth watermarks
// Whether DI set N currently holds an audio-sample packet (vs Null/ACR/IF).
// core1-only; used to tell a harmless skip (stale Null repeats — sink ignores
// duplicates of those) from a duplicate audio packet that must be compensated.
static bool aq_set_audio[2] = { false, false };
// Credit ceiling. Must survive the longest run of consecutive lines that emit
// NO audio packet (InfoFrame burst + vsync), or banked credit is clamped away
// and the consumer systematically under-delivers -> sink mutes permanently.
// 576p50 puts vsync_start right after the 4 InfoFrame lines (9-line contiguous
// run) — at 48 kHz that needs ~14 samples of credit; the old fixed 8<<24 (2
// packets) clamped it (worked at 32 kHz, ~9 samples, by a hair). Computed per
// mode from spl24 in hdmi_audio_hw_init. The post-run catch-up burst is bounded
// by the actual queue backlog, not this ceiling, so a generous cap is safe.
// 64-bit on purpose: Q24 in a uint32 tops out at 255 samples, and the expander path
// banks a WHOLE vertical blanking of accrual through this cap — 82 pairs x 3.05 =
// ~250 samples on the 644-line 48.83 Hz modes, plus the base term = 264. As a uint32
// that wrapped to 10 samples (hw 2026-09-22, Speed Test: cr 3/10, 10936 pkt/s against
// 12000, queue pinned at 128), i.e. 9% of the audio never left and the sink muted
// ~250 ms every ~600 ms. Two extra instructions per ISR pair for the 64-bit add.
static uint64_t hdmi_au_cap = (8u << 24);

// ACR in the ACTIVE area too: a Null slot on an active line (vbl 0) carries an ACR when
// HDMI_ACR_ACTIVE_LINES lines have passed since the last one there. The vblank cadence
// alone (every 4th blanking line) leaves the whole active area without one: 576 lines =
// 19 ms on the 720x576 modes, where 640x480@50 spreads its ACRs over a 164-line blanking
// and has a 480-line gap. Real sources send one per CTS period (N/128fs = 1 ms at 48 kHz,
// N 6144), evenly. Owner 2026-12-01: ms dropouts on some sinks in 720x576 only (PIO and
// HSTX, emulator and Pico-Zx-Player alike), every source counter clean; 640 clean.
// Only a Null is replaced, so no audio packet moves. Logical-line numbers: the uint16
// difference wraps huge at the frame wrap, so the first active Null of a frame takes one.
#ifndef HDMI_ACR_ACTIVE_LINES
#define HDMI_ACR_ACTIVE_LINES 32
#endif
static uint16_t hdmi_acr_last_line;

// Per-character ch0 TERC4 base (sync levels + D3 first-char flag), mode-baked.
// _vs variant has VSYNC=0 (Null packets transmitted on vsync lines).
static uint8_t di_ch0_data[32];
static uint8_t di_ch0_data_vs[32];
// First logical line of the InfoFrame/ACR burst (v_active, or 0 if no vblank)
static uint di_if_base = 0;
// Cached vsync window for the ISR-side packet loader
static uint di_vs_start = 0, di_vs_end = 0;

// Per-argument TERC4 serialization LUTs: full pixel = lut_a1[ch2]|lut_a2[ch1]|lut_a3[ch0]
static hdmi_word_t terc_lut_a1[16], terc_lut_a2[16], terc_lut_a3[16];

// Forward declarations
static void __attribute__((noinline)) hdmi_audio_hw_init(void);
#if !HDMI_EXPANDER
static void hdmi_scanline_gray_write(void);   // the grey control slot (defined with the palette writers)
static bool hdmi_scanline_prepare(bool rebuild);
#endif
#if HDMI_EXPANDER
static bool hdmi_di_fill(uint32_t *chars, uint logical_line, bool vs);  // true = an AUDIO packet was written
static void hdmi_isl_second_play(uint o, uint sl);                     // refill a buffer's island for its 2nd play
static uint32_t *hdmi_isl_chars[2];                              // per line buffer: its island characters (or NULL),
static bool hdmi_isl_audio[2];                                   //   whether they hold an AUDIO packet,
static bool hdmi_isl_vs[2];                                      //   whether the line is inside vsync,
static uint hdmi_isl_line[2];                                    //   and the scheduling line it was built for
#else
static void hdmi_di_load(uint set, uint logical_line);
#endif
static void hdmi_odd_wrap(uint playing, uint v_total, uint32_t isr_t0);   // line 0 of an odd-line-count frame

// Diagnostic mode: cycle injection stages ~21 s each. 0 = no injection (pure
// DVI), 1 = islands on vblank lines only, 2 = + video preamble/guard on active
// lines, 3 = full per-line islands. 0 = staging off (always full scheme).
#define HDMI_AUDIO_DEBUG_STAGES 0
#if HDMI_AUDIO_DEBUG_STAGES
static volatile uint32_t hdmi_dbg_frame_ct = 0;
#endif

//программа конвертации адреса

#if !HDMI_EXPANDER
// Address converter: line byte -> palette slot address. Counted programs, one per
// pixel width; the whole story (records, pages, why the control words have a page of
// their own, the byte-replication tricks) is in hdmi_conv_prog.h, and
// tools/hdmi_conv_test.c runs these arrays through a PIO model against every PIO
// line geometry. Re-run it after touching either.
//
// 2-px: address = (Y << 17) | (page << 12) | (byte << 4), Y = conv_color >> 17
// (conv_color sits at 0x20020000, 128 KB aligned: hdmi_init checks it). Pixel bytes
// alternate page 1 / page 0 (the aperture grille: page A = even source pixels), or
// read one page for the whole row while the DS80 row palette patches instruction
// HDMI_CV2_PAGE_AT (hdmi_lp_instr); control bytes read page 2.
//
// Phase determinism: the program has no notion of a line. It parses the stream, so
// every buffer the DMA can play must be a well-formed line from the first byte the
// state machine eats: hdmi_init primes both line buffers and the scanline line
// before it starts the chain, and the ISR never leaves a half-written header.
const uint16_t pio_program_instructions_conv_HDMI[] = HDMI_CV2_INSTRUCTIONS;

const struct pio_program pio_program_conv_addr_HDMI = {
    .instructions = pio_program_instructions_conv_HDMI,
    .length = HDMI_CV2_LEN,
    .origin = -1,
};

// THREE output pixels per byte (the x3 modes), from a separate 16 KB-aligned block
// (hdmi_x3_page): one 8 KB palette set, or two for the DS80 row palette, then the control
// slots. A slot is 32 bytes = four 64-bit pixel words, and the data DMA moves THREE
// words: [w0 w1 w0] at phase 0 and [w1 w0 w1] at phase 1, so over every pair of bytes
// the six characters are three balanced pairs, exactly as in the 2-px modes. The
// phase is the record counter's bit 0 (hdmi_cv_phase); control slots are written per
// phase (hdmi_x3_cput). Addresses: hdmi_conv_prog.h.
const uint16_t pio_program_instructions_conv_HDMI_3px[] = HDMI_CV3_INSTRUCTIONS;
const struct pio_program pio_program_conv_addr_HDMI_3px = {
    .instructions = pio_program_instructions_conv_HDMI_3px,
    .length = HDMI_CV3_LEN,
    .origin = -1,
};
static const struct pio_program *hdmi_conv_prog = &pio_program_conv_addr_HDMI;
// The instruction of the loaded converter that the line-end DMA word replaces.
#define HDMI_PAGE_AT() (hdmi_conv_prog == &pio_program_conv_addr_HDMI_3px ? HDMI_CV3_PAGE_AT : HDMI_CV2_PAGE_AT)
#endif // !HDMI_EXPANDER

//программа видеовывода
static const uint16_t instructions_PIO_HDMI[] = {
    0x7006, //  0: out    pins, 6         side 2
    0x7006, //  1: out    pins, 6         side 2
    0x7006, //  2: out    pins, 6         side 2
    0x7006, //  3: out    pins, 6         side 2
    0x7006, //  4: out    pins, 6         side 2
    0x6806, //  5: out    pins, 6         side 1
    0x6806, //  6: out    pins, 6         side 1
    0x6806, //  7: out    pins, 6         side 1
    0x6806, //  8: out    pins, 6         side 1
    0x6806, //  9: out    pins, 6         side 1
};

static const struct pio_program program_PIO_HDMI = {
    .instructions = instructions_PIO_HDMI,
    .length = 10,
    .origin = -1,
};

// One output pixel's palette word — the 64-bit differential one on the PIO path,
// the 30-bit raw triple on HSTX (hdmi_word.h picks). Argument order is the
// historical (R, G, B) of every call site below, i.e. (ch2, ch1, ch0) — ch0 is
// blue and is the channel that carries the sync levels. The body, the board's
// R/G swap included, now lives in hdmi_word.h so the host test can prove the
// HSTX back-end drives every pin identically.
static hdmi_word_t get_ser_diff_data(const uint16_t dataR, const uint16_t dataG, const uint16_t dataB) {
    return hdmi_pack3(&hdmi_pins, dataR, dataG, dataB);
}

//конвертор TMDS
static __attribute__((unused)) uint tmds_encoder(const uint8_t d8) {
    int s1 = 0;
    for (int i = 0; i < 8; i++) s1 += (d8 & (1 << i)) ? 1 : 0;
    bool is_xnor = false;
    if ((s1 > 4) || ((s1 == 4) && ((d8 & 1) == 0))) is_xnor = true;
    uint16_t d_out = d8 & 1;
    uint16_t qi = d_out;
    for (int i = 1; i < 8; i++) {
        d_out |= ((qi << 1) ^ (d8 & (1 << i))) ^ (is_xnor << i);
        qi = d_out & (1 << i);
    }

    if (is_xnor) d_out |= 1 << 9;
    else d_out |= 1 << 8;

    return d_out;
}

#if !HDMI_EXPANDER
static void pio_set_x(PIO pio, const int sm, uint32_t v) {
    uint instr_shift = pio_encode_in(pio_x, 4);
    uint instr_mov = pio_encode_mov(pio_x, pio_isr);
    for (int i = 0; i < 8; i++) {
        const uint32_t nibble = (v >> (i * 4)) & 0xf;
        pio_sm_exec(pio, sm, pio_encode_set(pio_x, nibble));
        pio_sm_exec(pio, sm, instr_shift);
    }
    pio_sm_exec(pio, sm, instr_mov);
}

// Same for Y (the odd-pixel palette page base). pio_sm_init() preserves X/Y — it
// restarts the shift counters and PC, not the scratch registers — so, like
// pio_set_x, this may be called before init.
static void pio_set_y(PIO pio, const int sm, uint32_t v) {
    uint instr_shift = pio_encode_in(pio_y, 4);
    uint instr_mov = pio_encode_mov(pio_y, pio_isr);
    for (int i = 0; i < 8; i++) {
        const uint32_t nibble = (v >> (i * 4)) & 0xf;
        pio_sm_exec(pio, sm, pio_encode_set(pio_y, nibble));
        pio_sm_exec(pio, sm, instr_shift);
    }
    pio_sm_exec(pio, sm, instr_mov);
}
#endif // !HDMI_EXPANDER

uint8_t* getLineBuffer(int line);
void ESPectrum_vsync();
int get_video_mode();

static inline void* __not_in_flash_func(nf_memset)(void* ptr, int value, size_t len)
{
    uint8_t* p = (uint8_t*)ptr;
    uint8_t v8 = (uint8_t)value;

    // --- выравниваем до 4 байт ---
    while (len && ((uintptr_t)p & 3)) {
        *p++ = v8;
        len--;
    }

    // --- основной 32-битный цикл ---
    if (len >= 4) {
        uint32_t v32 = v8;
        v32 |= v32 << 8;
        v32 |= v32 << 16;

        uint32_t* p32 = (uint32_t*)p;
        size_t n32 = len >> 2;

        while (n32--) {
            *p32++ = v32;
        }

        p = (uint8_t*)p32;
        len &= 3;
    }

    // --- хвост ---
    while (len--) {
        *p++ = v8;
    }

    return ptr;
}

// Mode snapshot for the line ISR. graphics_get_video_mode() returns the 88-byte
// struct BY VALUE through flash-resident memcpy — at 31.5k IRQs/s, and with the
// GS-Z80 saturating the shared XIP path (GS backend=XIP on butter PSRAM) every
// one of those flash fetches misses the shared XIP cache and queues behind the
// PSRAM stream: worst-case ISR time went 33 → 54 µs with GS enabled (hw
// 2026-08-09, HDMIAU dur), past the 45 µs Data-Island guard and closing on the
// 63.5 µs two-line render budget — "sound or picture drops when GS is on".
// Snapshotted in hdmi_init() (ISR not yet running / DMA stopped on reinit);
// the ISR reads it through a pointer and never touches flash at all.
static struct video_mode_t hdmi_isr_mode;
static volatile uint32_t hdmi_frame_ct;   // +1 per frame wrap in the line ISR (Speed Test)
static volatile uint32_t hdmi_tmds_stall_frames;   // frames with a TMDS FIFO underrun (line ISR)

// RAM-resident word copy for the ISR path. A plain assignment loop here is
// converted by GCC's loop-distribute-patterns into a call to libc memcpy —
// which lives in FLASH (see hdmi_isr_mode above for why that is poison on this
// path). The volatile destination blocks the libcall transform.
static inline void __not_in_flash_func(nf_copy_words)(hdmi_word_t *dst, const hdmi_word_t *src, int n) {
    volatile hdmi_word_t *d = dst;
    for (int i = 0; i < n; i++) d[i] = src[i];
}

// Copy `nslots` Data-Island slots out of a packed blob into the palette table,
// honouring the slot stride. With 64-bit words the stride IS the packing and this
// is the plain run it always was; with 32-bit ones it writes the two used words of
// each 16-byte slot and skips the tail, which also halves what the ISR moves.
static inline void __not_in_flash_func(nf_copy_slots)(hdmi_word_t *dst, const hdmi_word_t *src, int nslots) {
#if HDMI_SLOT_WORDS == 2
    nf_copy_words(dst, src, nslots * 2);
#else
    volatile hdmi_word_t *d = dst;
    for (int i = 0; i < nslots; i++) {
        d[HDMI_SLOT_IX(i, 0)] = src[i * 2 + 0];
        d[HDMI_SLOT_IX(i, 1)] = src[i * 2 + 1];
    }
#endif
}

#if HDMI_EXPANDER
// Indices -> pixel words: even output positions read palette page A, odd ones page
// B (the CRT grille's two phases), each entry the (left, right) XRGB8888 pair as one
// 64-bit load and store. `n` is the source width (320/360), always even; the pixel
// area is 2n words. This is the whole per-pixel cost the expander build adds to the
// ISR against the PIO/raw paths' byte copy.
static inline __attribute__((always_inline))
void hdmi_idx_to_px(uint64_t *__restrict out, const uint8_t *__restrict idx, int n) {
    const uint64_t *__restrict la = (const uint64_t *)conv_color_b;
    const uint64_t *__restrict lb = (const uint64_t *)(conv_color_b + 512);
    for (int x = 0; x < n; x += 2) {
        out[x]     = la[idx[x]];
        out[x + 1] = lb[idx[x + 1]];
    }
}

// The common case in ONE pass: framebuffer row straight to pixel words, no index
// line in between. The fb stores each 4-pixel group in the ISR's x^2 order, so a
// 32-bit load rotated by 16 puts output pixel 4i+j in byte j — the same trick the
// DS80 fast path uses — and each byte goes straight through its palette page.
// Replaces the per-pixel bounds-checked byte loop (~13 cycles/px) plus
// hdmi_idx_to_px; valid when the row covers the whole active width with no shift.
// NOT inlined: SCRATCH_X (the ISR's bank, shared with core1's 2 KB stack) has no
// room for it; one call per line from main RAM costs nothing measurable.
static void __attribute__((noinline)) __not_in_flash_func(hdmi_fb_to_px)(
        uint64_t *__restrict out, const uint32_t *__restrict in, int n) {
    const uint64_t *__restrict la = (const uint64_t *)conv_color_b;
    const uint64_t *__restrict lb = (const uint64_t *)(conv_color_b + 512);
    for (int i = 0; i < (n >> 2); i++) {
        uint32_t v = in[i];
        v = (v >> 16) | (v << 16);
        out[0] = la[  v        & 0xFFu];
        out[1] = lb[ (v >>  8) & 0xFFu];
        out[2] = la[ (v >> 16) & 0xFFu];
        out[3] = lb[  v >> 24];
        out += 4;
    }
}

// The rare case — a shifted or narrower framebuffer row — the old two-pass way:
// bounds-checked byte loop into the index line, then hdmi_idx_to_px. Out of the line
// ISR's SCRATCH_X section on purpose (that bank also holds core1's stack and has no
// room); main RAM, never flash.
static void __attribute__((noinline)) __not_in_flash_func(hdmi_px_slow)(uint64_t *out, const uint8_t *in, int scr_w) {
    uint8_t *o = hdmi_idx_line;
    uint8_t *const o_end = o + scr_w;
    for (int i = graphics_buffer_shift_x; i-- > 0 && o < o_end;) *o++ = 255;
    // The x ^ 2 swizzle is tied to the ABSOLUTE byte position in the fb row, so a
    // negative shift skips source pixels by index (`skip`) and never moves `in` —
    // moving it by a non-multiple of 4 would break the swizzle. The bound is on that
    // same read index: the old byte loop compared two constants here and read past
    // the row instead of filling the right margin with 255.
    const size_t skip = graphics_buffer_shift_x < 0 ? (size_t)(-graphics_buffer_shift_x) : 0;
    const size_t in_len = graphics_buffer_width > 0 ? (size_t)graphics_buffer_width : 0;
    size_t x = 0;
    while (o < o_end) {
        const size_t sx = (x + skip) ^ 2;
        if (sx < in_len) {
            *o++ = in[sx];
        } else {
            *o++ = 255;   // x ^ 2 is not monotonic: test every position on its own
        }
        x++;
    }
    hdmi_idx_to_px(out, hdmi_idx_line, scr_w);
}

// A row outside the framebuffer: palette index 255 across the whole width.
static void __attribute__((noinline)) __not_in_flash_func(hdmi_px_blank)(uint64_t *out, int scr_w) {
    const uint64_t a = ((const uint64_t *)conv_color_b)[255];
    const uint64_t b = ((const uint64_t *)(conv_color_b + 512))[255];
    for (int x = 0; x < scr_w; x += 2) { out[x] = a; out[x + 1] = b; }
}

// The big modes (1024x768 x4 / x3, 800x600 x3) on the expander: one XRGB8888 word
// per OUTPUT pixel, each fb byte repeated `scale` times, even output positions from
// page A's left word and odd ones from page B's right word — exactly the pattern a
// standard line gives a doubled byte, so the CRT-grille phases carry over. Rows are
// mapped by the shared line map (hdmi_vmap_x4); margins and rows past the fb are
// palette index 255. Line buffers are heap (hdmi_tl_cap words each): the 1280-px line
// does not fit the static conv_color. Main RAM, never SCRATCH_X (no room there).
static uint8_t  hdmi_big_scale = 0;    // 0 = an ordinary mode
static uint16_t hdmi_big_fbx, hdmi_big_cols, hdmi_big_left;
static uint32_t hdmi_tl_cap = HDMI_TL_MAX_WORDS;   // words per line buffer
static int __attribute__((noinline)) __not_in_flash_func(hdmi_big_line)(
        uint32_t *buf, const uint8_t *row, int audio, uint32_t **chars) {
    uint32_t *out;
    const int n = hdmi_tl_active(buf, &hdmi_tl_g, &hdmi_tl_w, 1, audio, &out, chars);
    const uint32_t *__restrict la = conv_color_b;          // page A, (left, right) per slot
    const uint32_t *__restrict lb = conv_color_b + 512;    // page B
    const uint32_t bga = la[255 * 2], bgb = lb[255 * 2 + 1];
    const int act = hdmi_tl_g.active_px;
    int i = 0;
    if (row) {
        for (; i < hdmi_big_left; i += 2) { out[i] = bga; out[i + 1] = bgb; }
        const uint8_t *__restrict in = row + hdmi_big_fbx;   // fbx is a multiple of 4: x^2 holds
        const int cols = hdmi_big_cols;
        uint32_t *__restrict o = out + i;
        const uint16_t *__restrict ps = hdmi_pair_solid;
        if (hdmi_big_scale == 4 && profi_ds80_active && ps) {
            // Pair byte -> (L,L) and (R,R) solid slots: L L R R (see hdmi_pair_solid).
            for (int x = 0; x < cols; x++) {
                const uint s = ps[in[x ^ 2]], l = s & 0xFFu, r = s >> 8;
                o[0] = la[l * 2]; o[1] = lb[l * 2 + 1]; o[2] = la[r * 2]; o[3] = lb[r * 2 + 1];
                o += 4;
            }
        } else if (hdmi_big_scale == 4) {
            for (int x = 0; x < cols; x++) {
                const uint idx = in[x ^ 2];
                const uint32_t a = la[idx * 2], b = lb[idx * 2 + 1];
                o[0] = a; o[1] = b; o[2] = a; o[3] = b; o += 4;
            }
        } else if (hdmi_big_scale == 3) {
            // Two bytes = six pixels, parity a b a | b a b. A pair byte (DS80 etc.) is
            // L L R | L R R, as the PIO x3 page (hdmi_x3_mirror): L R L | R L R showed
            // every glyph stroke twice. One loop, only the slot half differs: code
            // growth here moves .bss (the Z80 registers) over the 0x20040000 bank line.
            const uint pr = profi_ds80_active ? 1 : 0;
            const uint32_t *__restrict lam = la + pr, *__restrict lbm = lb + 1 - pr;
            for (int x = 0; x < cols; x += 2) {
                const uint p = in[x ^ 2], q = in[(x + 1) ^ 2];
                o[0] = la[p * 2]; o[1] = lbm[p * 2]; o[2] = lam[p * 2];
                o[3] = lbm[q * 2]; o[4] = lam[q * 2]; o[5] = lb[q * 2 + 1]; o += 6;
            }
        } else {
            for (int x = 0; x < cols; x++) {
                const uint idx = in[x ^ 2];
                o[0] = la[idx * 2]; o[1] = lb[idx * 2 + 1]; o += 2;
            }
        }
        i = (int)(o - out);
    }
    for (; i < act; i += 2) { out[i] = bga; out[i + 1] = bgb; }
    return n;
}

// 720x576 16:9: the 360-byte fb row x1.5 into the centre 540 of the 720 pixel words
// (nearest: pixels a b -> a a b), 90 background words either side. Even words from
// page A's left half, odd from page B's right one, as everywhere else.
static void __attribute__((noinline)) __not_in_flash_func(hdmi_wide_px)(
        uint32_t *__restrict out, const uint32_t *__restrict in) {
    const uint32_t *__restrict la = conv_color_b;
    const uint32_t *__restrict lb = conv_color_b + 512;
    const uint32_t bga = la[255 * 2], bgb = lb[255 * 2 + 1];
    for (int i = 0; i < 90; i += 2) { out[i] = bga; out[i + 1] = bgb; }
    uint32_t *__restrict o = out + 90;
    for (int k = 0; k < 360 / 4; k++) {
        uint32_t v = in[k];
        v = (v >> 16) | (v << 16);                 // the fb's x^2 order -> pixels a b c d
        const uint a = v & 0xFFu, b = (v >> 8) & 0xFFu, c = (v >> 16) & 0xFFu, d = v >> 24;
        o[0] = la[a * 2]; o[1] = lb[a * 2 + 1]; o[2] = la[b * 2];
        o[3] = lb[c * 2 + 1]; o[4] = la[c * 2]; o[5] = lb[d * 2 + 1];
        o += 6;
    }
    for (int i = 630; i < 720; i += 2) { out[i] = bga; out[i + 1] = bgb; }
}
#endif

// 720x576 16:9 (Config::VM_720x576_169): AVI 16:9 + the x1.5 line (hdmi_wide_px).
static volatile bool hdmi_wide169 = false;

// Current HDMI scanline counter (exposed for Profi palette refresh sync).
#if !HDMI_UNI_COPY
volatile uint hdmi_current_line = 0;
#endif

// Framebuffer row the scanout beam is on (two display lines per row), or -1
// while it is in vertical blanking. Read from core0 by VIDEO::tsPalettePoll,
// which holds a guest palette change until the beam reaches the row the guest
// made it on — a palette applied at the wrong beam position shows as a split
// picture (old palette above, new below) for one display frame.
// Scanout line at which ESPectrum_vsync() fires; 0 = the default, v_active
// (blanking start). VIDEO moves it EARLIER for the TS-Conf whole-line renderer
// (hdmi_set_vsync_line): that renderer only gets its lines after the guest's
// frame-top DMA has landed (~4-5 ms on RobFgift) and the beam's first row comes
// 5.24 ms after blanking start, so the top rows raced the beam. Firing while the
// beam is still ~100 lines above the bottom hands the renderer that time; no
// renderer reaches the bottom rows within it, so the previous frame's tail is
// displayed intact.
#if !HDMI_UNI_COPY
volatile uint hdmi_vsync_line = 0;
#endif
void hdmi_set_vsync_line(uint line) { hdmi_vsync_line = line; }

int hdmi_beam_row(void) {
    const uint l = hdmi_current_line;
    return (l < hdmi_isr_mode.v_active) ? (int)(l >> 1) : -1;
}
// Lines of vertical blanking still ahead of the beam (0 = the last blanking
// line), -1 while the beam is inside the active area. The TS-Conf re-index
// release needs a KNOWN margin, not merely "in blanking": a release that starts
// on the last blanking lines finishes with the beam 100 rows into the picture.
int hdmi_blank_lines_left(void) {
    const uint l = hdmi_current_line;
    if (l < hdmi_isr_mode.v_active) return -1;
    return (l <= hdmi_isr_mode.v_total) ? (int)(hdmi_isr_mode.v_total - l) : 0;
}

// Total vertical blanking of the live mode in display lines (164 at 640x480
// 48.83 Hz, only 44 at 720x576 — a release window has to be judged against
// what the mode HAS, not a fixed number).
int hdmi_blank_lines_total(void) {
    return (int)(hdmi_isr_mode.v_total - hdmi_isr_mode.v_active);
}

// IRQ-latency diagnostic: largest gap between consecutive HDMI line IRQs (µs).
// If the IRQ is serviced late (line not ready in time), this spikes well above
// the nominal per-IRQ interval. Read+reset from core0 (Video PERF log).
#if !HDMI_UNI_COPY
volatile uint32_t hdmi_irq_max_gap_us = 0;
#endif

// Companion diagnostic: longest time SPENT inside the ISR (µs). The gap counter
// above cannot show this — it only spikes once the margin is already gone, so it
// tells you the ISR was late, never how close to late it is. Nominal budget: the
// render lands two line periods (2 × 31.78 µs) ahead of the DMA that reads it,
// and with HDMI audio the Data Island loads are skipped once a gap passes 45 µs.
#if !HDMI_UNI_COPY
volatile uint32_t hdmi_irq_max_dur_us = 0;
#endif

// Split by LINE TYPE and the refusal's read-pointer offset. Two diagnostics that
// each answered a question in one capture where reasoning had failed repeatedly
// (2026-09-23); ~32 B of RAM and a compare per ISR.
#if !HDMI_UNI_COPY
volatile uint32_t hdmi_irq_dur_blank_us = 0;
volatile uint32_t hdmi_irq_dur_active_us = 0;
#endif
// Cumulative time inside the line ISR (us, wraps). Differenced by consumers that
// need core1's real availability — the [FT812] render meter: everything core1
// measures on the wall clock includes the ISR's share, ~30% at 480p.
#if !HDMI_UNI_COPY
volatile uint32_t hdmi_irq_dur_total_us = 0;
#endif
#if HDMI_LIVE_AUDIO_DIAG
// Refills that finished after DMA left the current first play: the ordinary
// skip counter only tests the pointer BEFORE writing the 32 characters.
volatile uint32_t hdmi_au_late_write_ct = 0;
#endif
static volatile uint8_t hdmi_isr_was_blank = 0;
#if !HDMI_UNI_COPY
volatile int32_t  hdmi_au_skip_off_w = 0;
volatile uint32_t hdmi_au_skip_which = 0;
#endif

// The vertical-map decision for ISR line `line` (see the body): bit 0 = render
// line+1 (a new fb row), bit 1 = reload the island of the buffer playing now. It
// also accrues the audio credit for this ONE line (the legacy path does two per
// working ISR). Out of line, in main RAM: SCRATCH_X has no room for it.
static uint __not_in_flash_func(hdmi_vmap_step)(const uint16_t *vm, uint line) __attribute__((noinline));
static uint __not_in_flash_func(hdmi_vmap_step)(const uint16_t *vm, uint line) {
    const uint q = line - 1;
    const uint r = ((q == 0) || (vm[q] != vm[q - 1])) ? 1u : 0u;
    const uint l = ((line == 1) || (line >= 3 && vm[line - 2] == vm[line - 3])) ? 2u : 0u;
    if (hdmi_audio_enabled) {
        hdmi_au_pos += ((aq_wr - aq_rd) > HDMI_AU_TARGET ? hdmi_au_spl24_hi
                                                         : hdmi_au_spl24_lo);
        if (hdmi_au_pos > hdmi_au_cap) hdmi_au_pos = hdmi_au_cap;
    }
    return r | l;
}

#if !HDMI_EXPANDER
// ── the line as a stream of records (hdmi_conv_prog.h) ──────────────────────────
// This mode's layout, in RAM (the line ISR reads it). A line buffer is `len` stream
// bytes: the line's own plus the record headers, which differ between an active and a
// blanking line (a blanking line has no pixel record). The ISR fills the records and
// then stamps the headers; it only ever writes the buffer that is NOT playing (the
// one programmed for the next line is the one rendered by the previous working ISR),
// so the converter never parses a half-built line. It must not: the program has no
// line sync of its own, a wrong count would slide every line after it.
#define hdmi_cv_L (*(hdmi_cv_layout_t *)&conv_color[HDMI_CVL_WORD])   // in the block's tail, see HDMI_CONV_WORDS
static bool hdmi_cv_ok = false;      // false: no layout for this geometry — the ISR draws nothing
static volatile bool hdmi_cv_ready = false;   // hdmi_init has built the layout and started the chain
// In SCRATCH_X beside the ISR that calls it: the .dispovl window is what sets where
// .bss starts, and 60 bytes there moved the Z80 tables across the SRAM bank groups.
static void __attribute__((noinline)) __scratch_x("hdmi_cv_stamp") hdmi_cv_stamp(uint8_t *s, bool active) {
    const hdmi_cv_layout_t *l = &hdmi_cv_L;
    const uint16_t *pos = active ? l->apos : l->bpos;
    const uint8_t *val = active ? l->aval : l->bval;
    for (int k = active ? l->na : l->nb; k-- > 0;) ((volatile uint8_t *)s)[pos[k]] = val[k];
}
// Stream offset of line byte p of a BLANKING line (init-time: the scanline line).
static uint hdmi_cv_boff(uint p) {
    const hdmi_cv_layout_t *l = &hdmi_cv_L;
    if (p < l->hsbp) return 1 + p;
    const uint q = p - l->hsbp;
    return l->hsbp + 3u + q + 2u * (q / 256u);
}

// ── 1024x768 x3 (3 output pixels per line byte) ─────────────────────────────────
// The line is 1152 px = 384 bytes of 3 px: hsync 66 px (22 B), back porch 48 px
// (16 B), 1024 active px = 341 B + the first pixel of the "edge" byte, then 2 + 12
// px of front porch. The 960x720 picture sits 30 px from the left edge of the 1024
// (10 B of background before it, 11 after). Palette page: 8 KB, slot = 4 words.
// Line layouts in 3-px bytes. `rem` = output pixels of the active area that sit in
// the "edge" byte after the act bytes (the active width is not a multiple of 3);
// the rest of that byte is front-porch control. The content (cw fb bytes from fb
// x = fbx) starts `left` bytes into the active area; hs + bp + left must be a
// multiple of 4 (word stores), the line length even (byte parity picks the slot
// half), and the island (15 bytes) fits in hs.
typedef struct { uint16_t line, hs, bp, act, rem, left, cw, fbx; } hdmi_x3_layout_t;
static const hdmi_x3_layout_t hdmi_x3_layouts[11] = {
    // 1024x768 @540, 1152 px: hs 66 / bp 48 / 1024 (341 B + 1) / fp 14; 960 = 320 fb px from x 0
    { 384, 22, 16, 341, 1, 10, 320, 0 },
    // 1024x768 @504, 1278 px: hs 96 / bp 138 / 1024 / fp 20
    { 426, 32, 46, 341, 1, 10, 320, 0 },
    // 800x600 @378, 1008 px: hs 72 / bp 93 / 800 (266 B + 2) / fp 43; 792 = 264 fb px from x 28
    { 336, 24, 31, 266, 2,  1, 264, 28 },
    // 800x600 @504 (33.6 MHz), 1056 px: hs 96 / bp 93 / 800 / fp 67
    { 352, 32, 31, 266, 2,  1, 264, 28 },
    // 800x600 @540 (36 MHz), 1152 px: hs 96 / bp 93 / 800 / fp 163
    { 384, 32, 31, 266, 2,  1, 264, 28 },
    // 1280x720 @504 (50.4 MHz), 1344 px: hs 48 / bp 12 / 1280 (426 B + 2) / fp 4; 960 from px 156
    { 448, 16,  4, 426, 2, 52, 320,  0 },
    // 1280x720 @540 (54 MHz), 1440 px: hs 66 / bp 30 / 1280 / fp 64
    { 480, 22, 10, 426, 2, 52, 320,  0 },
    // 1440x576 @504 (50.4 MHz), 1614 px: hs 72 / bp 60 / 1440 (480 B, no edge) / fp 42; 1080 from px 180
    { 538, 24, 20, 480, 0, 60, 360,  0 },
    // 1440x576 @540 (54 MHz) = CEA 1440x576p50, 1728 px: hs 126 / bp 138 / 1440 / fp 24
    { 576, 42, 46, 480, 0, 60, 360,  0 },
    // 1440x480 @60 @540 = CEA 1440x480p60, 1716 px: hs 126 / bp 114 / 1440 / fp 36
    { 572, 42, 38, 480, 0, 60, 360,  0 },
    // 1440x480 @60 @504 (50.4 MHz), 1602 px: hs 72 / bp 60 / 1440 / fp 30
    { 534, 24, 20, 480, 0, 60, 360,  0 },
};
static hdmi_x3_layout_t hdmi_x3_L;   // the live one, in RAM (read by the line ISR)
#define HDMI_X3_LINE   (hdmi_x3_L.line)
#define HDMI_X3_HS     (hdmi_x3_L.hs)
#define HDMI_X3_BP     (hdmi_x3_L.bp)
#define HDMI_X3_ACT    (hdmi_x3_L.act)
#define HDMI_X3_EDGE   (HDMI_X3_HS + HDMI_X3_BP + HDMI_X3_ACT)
#define HDMI_X3_LEFT   (hdmi_x3_L.left)
#define IDX_X3_EDGE    HDMI_CV_X3_EDGE   // the byte the active area ends in
#define IDX_X3_VPRE    HDMI_CV_X3_VPRE   // +0..3: control + video preamble + guard, 4 bytes
#define IDX_X3_FILL    HDMI_CV_X3_FILL   // a background byte of the active area, see hdmi_x3_fill
// The x3 block: hdmi_x3_sets palette sets of 256 slots (8 KB each), then the control
// slots. The second set exists only when the machine is a Profi / Karabas at boot
// (hdmi_x3_two_sets, Video.cpp): the DS80 row palette shows one set while the line ISR
// writes the next row's colours into the other.
#define HDMI_X3_SET    (8192u / sizeof(hdmi_word_t))
static hdmi_word_t *hdmi_x3_page = NULL;
static hdmi_word_t *hdmi_x3_ctl = NULL;
static uint8_t hdmi_x3_sets = 0;
extern bool hdmi_x3_two_sets;
static volatile bool hdmi_x3_on = false;
// 1: the active area is an odd number of bytes above 255, which a pixel record cannot
// count (hdmi_cv_pix_ok). Its last byte, background in every layout, is then the first
// byte of the record after it: a control slot that holds the background colour.
static uint8_t hdmi_x3_fill = 0;

static bool hdmi_x3_alloc(void) {
    if (!hdmi_x3_page) {
        extern void *memalign(size_t, size_t);
        for (int n = hdmi_x3_two_sets ? 2 : 1; n && !hdmi_x3_page; n--) {
            hdmi_x3_page = (hdmi_word_t *)memalign(16384, (n * HDMI_X3_SET + HDMI_CV_NCTL * 4) * sizeof(hdmi_word_t));
            hdmi_x3_ctl = hdmi_x3_page + n * HDMI_X3_SET;
            hdmi_x3_sets = (uint8_t)n;
        }
        if (!hdmi_x3_page) printf("hdmi: no heap for the x3 palette block - x3 off\n");
    }
    return hdmi_x3_page != NULL;
}
// always_inline, both: they are read from the line ISR's island path (RAM), and an
// out-of-line copy lands in flash behind a veneer.
static inline __attribute__((always_inline)) hdmi_word_t hdmi_pa(uint slot, uint px) {
    return HDMI_PAGE_A[HDMI_SLOT_IX(slot, px)];
}
// A word of control slot n of the 2-px control page: where hdmi_di_load and
// hdmi_audio_hw_init keep the control words, whatever the pixel width.
static inline __attribute__((always_inline)) hdmi_word_t hdmi_cw(uint n, uint px) {
    return HDMI_CTL[HDMI_SLOT_IX(n, px)];
}
// Three characters of x3 control slot n as read at phase ph: the converter reads
// words 0..2 of a slot at phase 0 and 1..3 at phase 1.
static inline void __not_in_flash_func(hdmi_x3_cput)(uint n, uint ph, hdmi_word_t a,
                                                      hdmi_word_t b, hdmi_word_t c) {
    volatile hdmi_word_t *w = &hdmi_x3_ctl[n * 4 + (ph & 1)];
    w[0] = a; w[1] = b; w[2] = c;
}
static void hdmi_x3_edge(void);
// A colour slot: the 2-px pair (w0, w1) of page A as [w0 w1 w0 w1] — both halves
// are one colour there. In a packed-pair mode (DS80/ATM/GMX/TS TEXT/Timex hi-res)
// they are two DIFFERENT pixels, and that pattern shows L R L / R L R: every glyph
// doubled. [w0 w0 w1 w1] stretches the pair to L L R (phase 0) / L R R (phase 1), i.e.
// two source pixels -> three output pixels; over two bytes it is still 3 x w0 +
// 3 x w1, so the pair's DC balance holds.
static bool hdmi_x3_pairs = false;
// Flash: every caller (hdmi_emit_slot, the page rebuilds) is flash code already.
static void hdmi_x3_mirror(uint slot) {
    if (!hdmi_x3_page) return;
    const hdmi_word_t w0 = hdmi_pa(slot, 0), w1 = hdmi_pa(slot, 1);
    for (int n = 0; n < hdmi_x3_sets; n++) {
        volatile hdmi_word_t *w = &hdmi_x3_page[n * HDMI_X3_SET + slot * 4];
        w[0] = w0;
        w[1] = hdmi_x3_pairs ? w0 : w1;
        w[2] = hdmi_x3_pairs ? w1 : w0;
        w[3] = w1;
    }
}
// The Data Island of set `set` (line bytes 0..14): hsync control, 8 preamble, 2
// guard, 32 data, 2 trailing guard = 45 characters, read out of the control page
// where hdmi_di_load and hdmi_audio_hw_init keep them for the 2-px modes.
static inline hdmi_word_t __not_in_flash_func(hdmi_x3_isl_char)(uint k, uint set, bool vs) {
    if (k == 0)  return hdmi_cw(BASE_HDMI_CTRL_INX + (vs ? 3 : 1), 0);
    if (k < 9)   return hdmi_cw(vs ? IDX_DI_PREAMBLE_VS : IDX_DI_PREAMBLE, k & 1);
    if (k < 11)  return hdmi_cw(vs ? IDX_DI_GUARD_VS : IDX_DI_GUARD, (k - 9) & 1);
    if (k < 43)  return hdmi_cw((set ? IDX_DI_DATA2_BASE : IDX_DI_DATA_BASE) + ((k - 11) >> 1), (k - 11) & 1);
    return hdmi_cw(vs ? IDX_DI_GUARD_TRAIL_VS : IDX_DI_GUARD_TRAIL, (k - 43) & 1);
}
// The island bytes sit in the line's first record (hs + bp bytes) on every line
// kind, so their phase is one function of the position.
static void __not_in_flash_func(hdmi_x3_pack_island)(uint set, bool vs) {
    const uint d = set ? IDX_DI_DATA2_BASE : IDX_DI_DATA_BASE;
    const uint n = hdmi_cv_L.hsbp;
    for (uint k = 0; k < 15; k++)
        hdmi_x3_cput(d + k, hdmi_cv_phase(n, k), hdmi_x3_isl_char(3 * k, set, vs),
                     hdmi_x3_isl_char(3 * k + 1, set, vs), hdmi_x3_isl_char(3 * k + 2, set, vs));
}
// The background bytes the control half holds: the fill byte (hdmi_x3_fill) and the
// edge byte, the active area's last `rem` pixels + control. Both continue the w0 / w1
// alternation of the pixel record, whose last byte (phase 0) ends on w0.
static void hdmi_x3_edge(void) {
    const hdmi_word_t c = hdmi_cw(BASE_HDMI_CTRL_INX, 0);
    const hdmi_word_t f0 = hdmi_pa(255, 0), f1 = hdmi_pa(255, 1);
    const uint n = hdmi_cv_L.post_n;
    uint i = 0;
    hdmi_word_t a = f1, b = f0;
    if (hdmi_x3_fill) {
        hdmi_x3_cput(IDX_X3_FILL, hdmi_cv_phase(n, i), f1, f0, f1);
        i++; a = f0; b = f1;
    }
    const uint ph = hdmi_cv_phase(n, i);
    if (hdmi_x3_L.rem == 2)      hdmi_x3_cput(IDX_X3_EDGE, ph, a, b, c);
    else if (hdmi_x3_L.rem == 1) hdmi_x3_cput(IDX_X3_EDGE, ph, a, c, c);
    else                         hdmi_x3_cput(IDX_X3_EDGE, ph, c, c, c);   // active ends on a byte
}
// Position-dependent control slots. The four sync slots are one character at any
// phase. Video preamble block (the 4 bytes before the active area): 2 control, 8
// preamble, 2 guard — the guard ends exactly where the active area starts.
static void hdmi_x3_build_static(void) {
    for (uint k = 0; k < 4; k++) {
        const hdmi_word_t w = hdmi_cw(BASE_HDMI_CTRL_INX + k, 0);
        hdmi_x3_cput(BASE_HDMI_CTRL_INX + k, 0, w, w, w);
        hdmi_x3_cput(BASE_HDMI_CTRL_INX + k, 1, w, w, w);
    }
    const hdmi_word_t c  = hdmi_cw(BASE_HDMI_CTRL_INX, 0);
    const hdmi_word_t p  = hdmi_cw(IDX_VIDEO_PREAMBLE, 0);
    const hdmi_word_t g0 = hdmi_cw(IDX_VIDEO_GUARD, 0), g1 = hdmi_cw(IDX_VIDEO_GUARD, 1);
    const hdmi_word_t q[12] = { c, c, p,  p, p, p,  p, p, p,  p, g0, g1 };
    const uint n = hdmi_cv_L.hsbp, pos = n - 4;
    for (uint k = 0; k < 4; k++)
        hdmi_x3_cput(IDX_X3_VPRE + k, hdmi_cv_phase(n, pos + k), q[3 * k], q[3 * k + 1], q[3 * k + 2]);
    hdmi_x3_edge();
}
// One line into stream `s`. `row` = the 320-byte fb row (x^2 order) or NULL for background.
static void __not_in_flash_func(hdmi_x3_line)(uint8_t *s, bool active, const uint8_t *row,
                                              bool vsl, bool island, bool vguard, uint set)
                                              __attribute__((noinline));
static void __not_in_flash_func(hdmi_x3_line)(uint8_t *s, bool active, const uint8_t *row,
                                              bool vsl, bool island, bool vguard, uint set) {
    const hdmi_cv_layout_t *l = &hdmi_cv_L;
    uint8_t *buf = s + 1;                                   // line byte 0
    nf_memset(buf + HDMI_X3_HS, (uint8_t)(BASE_HDMI_CTRL_INX + (vsl ? 2 : 0)), l->len - 1 - HDMI_X3_HS);
    nf_memset(buf, (uint8_t)(BASE_HDMI_CTRL_INX + (vsl ? 3 : 1)), HDMI_X3_HS);
    if (island) {
        const uint d = set ? IDX_DI_DATA2_BASE : IDX_DI_DATA_BASE;
        for (uint k = 0; k < 15; k++) buf[k] = (uint8_t)(d + k);
    }
    if (!active) { hdmi_cv_stamp(s, false); return; }
    if (vguard) {
        uint8_t *v = buf + HDMI_X3_HS + HDMI_X3_BP - 4;
        v[0] = (uint8_t)(IDX_X3_VPRE);     v[1] = (uint8_t)(IDX_X3_VPRE + 1);
        v[2] = (uint8_t)(IDX_X3_VPRE + 2); v[3] = (uint8_t)(IDX_X3_VPRE + 3);
    }
    uint8_t *a = s + l->pix;
    nf_memset(a, 255, l->pixn);
    if (row) {
        uint32_t *o = (uint32_t *)(a + HDMI_X3_LEFT);
        const uint32_t *in = (const uint32_t *)(row + hdmi_x3_L.fbx);
        const int words = hdmi_x3_L.cw >> 2;
        for (int k = 0; k < words; k++) { const uint32_t v = in[k]; o[k] = (v >> 16) | (v << 16); }
    }
    uint8_t *e = s + l->post;
    if (hdmi_x3_fill) *e++ = (uint8_t)(IDX_X3_FILL);
    *e = (uint8_t)(IDX_X3_EDGE);
    hdmi_cv_stamp(s, true);
}
#endif

extern volatile bool hdmi_lpal_on;
static uint32_t hdmi_lp_pal_last[16];          // tentative: defined with the row palette below
static const uint8_t *hdmi_lp_pair_lut;
#if !HDMI_EXPANDER
static void __attribute__((noinline)) hdmi_lpal_line(uint line);
#else
static void __attribute__((noinline)) hdmi_lpal_row_x(int y);
#endif
static void __scratch_x("hdmi_driver") dma_handler_HDMI_body() {
    static uint32_t inx_buf_dma;
    static uint line = 0;
    uint32_t isr_t0 = time_us_32();
    uint32_t isr_gap;
    {
        static uint32_t last_irq_us = 0;
        isr_gap = isr_t0 - last_irq_us;
        last_irq_us = isr_t0;
        if (isr_gap > hdmi_irq_max_gap_us) hdmi_irq_max_gap_us = isr_gap;
    }
    const struct video_mode_t * const modep = &hdmi_isr_mode;  // no flash memcpy — see hdmi_isr_mode
    irq_inx++;

    dma_hw->ints0 = 1u << dma_chan_ctrl;

    // Решаем источник для следующей строки (line+1) до её начала, чтобы
    // ctrl-канал был перезаряжен ровно один раз. Подмена адреса задним
    // числом, как в v1.2.13, давала срыв синхры на чувствительных приёмниках.
    uint next_line = (line >= modep->v_total) ? 1 : (line + 1);
    bool next_is_scanline = hdmi_scanlines
                         && (next_line <= modep->v_active)
                         && !(next_line & 1);
    if (next_is_scanline) {
        // scanline-строка играет из статичного буфера, ping-pong не трогаем
        dma_channel_set_read_addr(dma_chan_ctrl, HDMI_DESC_ADDR(2), false);
    } else {
        dma_channel_set_read_addr(dma_chan_ctrl, HDMI_DESC_ADDR(inx_buf_dma & 1), false);
    }

    if (line >= modep->v_total ) {
        line = 0;
        hdmi_frame_ct++;
#if !HDMI_HSTX
        {   // TMDS state machine waited on an empty FIFO this frame = a pixel came late
            const uint32_t bit = 1u << (PIO_FDEBUG_TXSTALL_LSB + (uint)SM_video);
            if (PIO_VIDEO->fdebug & bit) { PIO_VIDEO->fdebug = bit; hdmi_tmds_stall_frames++; }
        }
#endif
        {
            const uint16_t *m = hdmi_vmap_req;
            hdmi_vmap_cur = (m && hdmi_vmap_req_n == modep->v_active && !hdmi_scanlines) ? m
                          : ((modep->x4_offset || modep->x3 || modep->x2_pad) ? hdmi_vmap_x4 : NULL);
        }
    } else {
        ++line;
    }
    hdmi_current_line = line; // expose to main context for palette refresh sync
#if !HDMI_EXPANDER
    if (hdmi_lpal_on) hdmi_lpal_line(line);   // DS80 row palette (main RAM, see there)
#endif

#if HDMI_AUDIO_DEBUG_STAGES
    // Stage clock must tick before the per-line early returns below
    if (line == 0) hdmi_dbg_frame_ct++;
#endif

    // Сигнализируем vsync в начале blanking-периода (после последней видимой строки),
    // чтобы эмулятор рендерил следующий кадр во время blanking,
    // пока HDMI не читает frameBuffer — предотвращает тиринг в верхней части экрана
    {
        const uint vs = hdmi_vsync_line;
        if (line == (vs ? vs : modep->v_active)) ESPectrum_vsync();
    }

    // Pixel-doubling: рендерим один раз на пару строк.
    // Без scanlines — рендер на нечётных (исторически).
    // Со scanlines — нечётная активная строка играет статический серый
    // буфер (адрес уже перезаряжен на прошлом IRQ), чётная — рендерится из FB.
    // Граничная line == v_active (чётная) — это первая строка blanking;
    // её надо пропустить, иначе получаем лишнюю активную строку (482).
    // With a vertical map (hdmi_vmap_cur, borderless) the active lines follow the
    // table instead of the pair rule. ISR `line` sets the buffer for line `line`
    // (done above) and prepares line+1, whose physical index is q = line-1 (the
    // default map q>>1 gives exactly the old odd-line renders). Two things can be
    // due: RENDER — line+1 starts a new fb row, draw it into the other buffer; and
    // RELOAD — line `line` replays the buffer that is playing now, so its island
    // set needs the packet for this line (the old "second play", now also a third).
    // Every line therefore still gets exactly one island load. Blanking and the
    // table-less case keep the old parity rule byte for byte.
    const uint16_t *vm = hdmi_vmap_cur;
    const bool vmode = vm && line >= 1 && line <= modep->v_active;
    bool do_render = true, do_reload = true;
    bool cv_late = false;                    // the buffer was flipped on the line before (below)
    if (vmode) {
        const uint st = hdmi_vmap_step(vm, line);
        do_render = st & 1;
        do_reload = (st & 2) != 0;
        if (!st) return;
    } else if (line < modep->v_active) {
        if (hdmi_scanlines) {
#if !HDMI_EXPANDER
            // An odd v_total (720x576 here is 619): line 0 plays for a third time the
            // buffer drawn on the last blanking line, and line 0's own draw goes into
            // that very buffer. Bytes changing under the DMA were harmless; the record
            // headers are not - a blank line turning into an active one in mid-play
            // slides the counted converter for good (hdmi_conv_prog.h has no line sync;
            // owner on hw 2026-12-18: scanlines broken, the model in video-hdmi-vga.md).
            // So line 0 only flips the buffer and line 1, when it is free, draws it.
            // (written for size: SCRATCH_X had 64 bytes left)
            if (line < 2 && (modep->v_total & 1)) {
                if (!line) { inx_buf_dma++; return; }
                cv_late = true;
            } else
#endif
            if (line & 1) return;            // нечётные = серая, ничего не пишем
        } else if (!(line & 1)) {
            // An odd line count (lines 0..v_total with v_total EVEN — 640x480 @50 128K
            // at 540 is 631 lines, 720x576 128K/48K at 504 605, CEA 576p 625, @60 525):
            // the last line and line 0 are both even, so the buffer rendered on the last
            // odd line plays THREE times across the frame wrap, its island included —
            // one audio packet sent twice every frame, the sink over-fed by 4 samples a
            // frame and muting in "waves" (hw 2026-10-09: 128K and Next at 540 waved,
            // the 646-line Pentagon twin did not, a 630-line build of the 128K twin
            // fixed it). Line 0 of such a frame refreshes that island for the third play
            // (hdmi_odd_wrap: main RAM, this ISR's SCRATCH_X bank is full).
            if (line == 0 && !(modep->v_total & 1) && hdmi_audio_enabled)
                hdmi_odd_wrap(inx_buf_dma & 1, modep->v_total, isr_t0);
            return;                          // чётные пропускаются (доигрывают пред. буфер)
        }
    } else {
        if (!(line & 1)) return;             // в blanking пропускаем чётные (включая v_active)
    }
    if (do_render && !cv_late) inx_buf_dma++;
    // The buffer transmitting right now (and, on a reload, again on the next line).
    const uint playing = do_render ? ((inx_buf_dma & 1) ^ 1) : (inx_buf_dma & 1);
    (void)playing;

#if HDMI_EXPANDER
    uint32_t *wbuf = dma_lines[inx_buf_dma & 1];
#else
    // The line buffer is a stream of records (hdmi_conv_prog.h): one header byte,
    // then line byte 0. activ_buf keeps meaning "line byte 0"; the pixel record and
    // what follows it sit one more header further (hdmi_cv_L.pix / .post).
    uint8_t* const cv_s = (uint8_t *)dma_lines[inx_buf_dma & 1];
    uint8_t* activ_buf = cv_s + 1;
#endif

    const int h_sync = modep->h_sync_bytes;
    const int h_bp = modep->h_bp_bytes;
    const int h_fp = modep->h_fp_bytes;
    const int scr_w = modep->screen_width;
#if HDMI_EXPANDER
    (void)h_sync; (void)h_bp; (void)h_fp;   // geometry comes from hdmi_tl_g here
#else
    (void)h_fp;
    const int cv_len = hdmi_cv_L.len;
#endif

    // HDMI-audio packet loads run BEFORE the render: the set for the next
    // scanline must be written before that line starts, and doing it after
    // the render leaves too little margin when the ISR fires late (SD/USB
    // IRQ pressure) — torn packets have bad BCH and make the sink mute.
    bool au_ok_now = false, au_ok_prev = false, au_video_guards = false, au_pair_vs = false;
    // DS80 mode is island-compatible: when HDMI audio is on, init_profi_pair_lookup
    // (Video.cpp) keeps the DI palette indices (184..199, 216..239) out of pair_lut.
    if (hdmi_audio_enabled) {
        const uint b = inx_buf_dma & 1;
        au_pair_vs = (line >= modep->vsync_start) && (line < modep->vsync_end);
        au_ok_now = true; au_ok_prev = true; au_video_guards = true;
        // Line-clock credit, bang-bang by queue depth vs target (see the
        // hdmi_au_spl24_hi declaration). This ISR covers exactly 2
        // transmitted lines (pixel doubling); with scanlines enabled the gray
        // 2nd play carries no island and its di_load call is skipped, so
        // accrue per pair HERE — metering per call would halve the delivered
        // rate. Cap (hdmi_au_cap) sized per mode to the longest no-pop run so
        // credit banked through the ACR/InfoFrame/vsync span is never clamped
        // away (that under-delivers and mutes the sink — 576p50 @48kHz).
        if (!vmode) {
            hdmi_au_pos += ((aq_wr - aq_rd) > HDMI_AU_TARGET ? hdmi_au_spl24_hi
                                                             : hdmi_au_spl24_lo) * 2;
            if (hdmi_au_pos > hdmi_au_cap) hdmi_au_pos = hdmi_au_cap;
        }
#if HDMI_AUDIO_DEBUG_STAGES
        {
            const uint stage = (hdmi_dbg_frame_ct >> 10) & 3;
            if (stage == 0) { au_ok_now = false; au_ok_prev = false; au_video_guards = false; }
            else if (stage <= 2) {
                au_ok_now  = (line >= (uint)modep->v_active);
                au_ok_prev = ((line - 2) >= (uint)modep->v_active);
                au_video_guards = (stage == 2);
            }
        }
#endif
#if HDMI_EXPANDER
        // The island is written INTO the buffer being rendered (hdmi_di_fill, below),
        // so there is no shared slot to guard and nothing to skip for THIS buffer.
        (void)au_ok_prev;
        // The OTHER buffer plays now and again on the next line: its second play
        // gets its own packet here, at the TOP of the ISR. Its window is ONE line
        // period — from the moment the DMA is past the island at the head of the
        // list to the moment the second play starts — where the rest of the ISR has
        // TWO (the buffer being rendered does not play until the line after next).
        // The call used to sit after the render, ~15-20 us in, which fits a 31.75 us
        // line and does NOT fit the 21.16 us line of the 47.25 kHz "fast" @75/@90
        // modes: it was refused on the edge every pair, so those modes ran at one
        // island per PAIR (the pre-round-7 occupancy that mutes this sink) with the
        // picture untouched. Wait the island out rather than guessing at a delay —
        // it is HDMI_TL_DI_WORDS at the head of the list and the DMA clears it
        // inside ~1.2 us; the bound is the same one the PIO path spins on, and a
        // timeout simply falls through to the refusal that was there before.
        if (do_reload && !next_is_scanline) {
            const uint32_t past = (uint32_t)dma_lines[playing] + 4u * HDMI_TL_DI_WORDS;
            while (dma_hw->ch[dma_chan].read_addr < past
                   && time_us_32() - isr_t0 < HDMI_AU_DI_GUARD_US)
                tight_loop_contents();
            hdmi_isl_second_play(playing, line - 1);
        }
#else
        // Packet for the OTHER buffer's 2nd play (transmits on the next
        // scanline). The line that just started consumes its island bytes
        // within ~1.8 µs of ISR entry — wait that out first. With scanlines
        // enabled the 2nd play of an active pair is the static gray buffer
        // (no island) — skip so audio packets aren't lost.
        // An extremely late ISR (gap well past the ~32 µs line period) can't
        // finish this write before the next line starts reading the set — a
        // torn packet has bad BCH and the sink mutes. Skip instead: the
        // previous packet repeats (valid, minor artifact, no mute).
        if (do_reload && au_ok_prev && !(hdmi_scanlines && !vmode && (line + 1) <= modep->v_active)) {
            if (isr_gap < 45) {
                while (time_us_32() - isr_t0 < HDMI_AU_DI_GUARD_US) tight_loop_contents();
                hdmi_di_load(playing, line - 1);
            } else {
                // The stale set transmits again. A repeated Null/ACR is free;
                // a repeated AUDIO packet delivers 4 extra samples the pacing
                // never accounted for — a burst of late ISRs (flash op freezing
                // core1, IRQ storm) floods the sink's FIFO that way and it
                // mutes for ~0.5 s. Compensate: burn one packet of pop credit
                // so a future pop is deferred and long-run delivery stays at
                // the credit rate exactly.
                hdmi_au_skip_ct++;
                if (aq_set_audio[playing]) {
                    hdmi_au_dup_ct++;
                    hdmi_au_pos = (hdmi_au_pos >= (4u << 24)) ? hdmi_au_pos - (4u << 24) : 0;
                }
            }
        }
        // Packet for the just-rendered buffer's 1st play; its set was last
        // read at the start of the previous scanline — safe immediately.
        if (do_render && au_ok_now) hdmi_di_load(b, line);
#endif // !HDMI_EXPANDER
    }
    if (!do_render) return;   // a replay: nothing to draw, the island is done
#if !HDMI_EXPANDER
    if (!hdmi_cv_ok) return;                // no layout (x3 without its block, a geometry the records cannot count): the primed blank lines keep playing
    if (hdmi_x3_on) {
        const bool act = line < modep->v_active;
        const uint8_t *row = NULL;
        if (act) {
            const int y = (vmode ? (int)vm[line - 1] : (int)(line >> 1)) + modep->v_offset;
            if (y >= 0 && y < graphics_buffer_height) row = getLineBuffer(y);
        }
        const bool vsl = !act && (line >= modep->vsync_start) && (line < modep->vsync_end);
        hdmi_isr_was_blank = act ? 0 : 1;
        hdmi_x3_line(cv_s, act, row, vsl, hdmi_audio_enabled && au_ok_now,
                     hdmi_audio_enabled && au_video_guards, inx_buf_dma & 1);
        return;
    }
#endif

    if (line < modep->v_active ) {
#if HDMI_EXPANDER
        uint8_t* output_buffer = hdmi_idx_line;   // indices first, pixel words after
        uint32_t *tl_px = 0, *tl_chars = 0;
        int tl_n = 0;
        bool px_done = false;
#else
        uint8_t* output_buffer = cv_s + hdmi_cv_L.pix;
#endif
        int y = (vmode ? (int)vm[line - 1] : (int)(line >> 1)) + modep->v_offset;
        //область изображения
#if !HDMI_EXPANDER
        // The line-mapped modes put rows past the framebuffer (0x7FFF) above and
        // below a centred picture: background, and never an index into the fb.
        if ((modep->x4_offset || modep->x2_pad) && (y < 0 || y >= graphics_buffer_height)) {
            nf_memset(output_buffer, 255, scr_w);
            goto ex;
        }
#endif
#if HDMI_EXPANDER
        if (hdmi_big_scale) {
            if (hdmi_lpal_on && y >= 0 && y < graphics_buffer_height) hdmi_lpal_row_x(y);
            tl_n = hdmi_big_line(wbuf, (y >= 0 && y < graphics_buffer_height) ? getLineBuffer(y) : NULL,
                                 (au_ok_now && au_video_guards) ? 1 : 0, &tl_chars);
            px_done = true;
            goto ex;
        }
#endif
        uint8_t* input_buffer = getLineBuffer(y);
        if (!input_buffer) return;
#if HDMI_EXPANDER
        if (hdmi_lpal_on) hdmi_lpal_row_x(y);   // DS80 row palette: pages are read below
        // The command list first (it does not depend on the pixels), so the fast path
        // below can write pixel words straight into it. One call site: it inlines.
        tl_n = hdmi_tl_active(wbuf, &hdmi_tl_g, &hdmi_tl_w, 1,
                              (au_ok_now && au_video_guards) ? 1 : 0, &tl_px, &tl_chars);
#endif
        // заполняем пространство сверху и снизу графического буфера
        if (false || (graphics_buffer_shift_y > y) || (y >= (graphics_buffer_shift_y + graphics_buffer_height))
            || (graphics_buffer_shift_x >= scr_w) || (
                (graphics_buffer_shift_x + graphics_buffer_width) < 0)) {
#if HDMI_EXPANDER
            hdmi_px_blank((uint64_t *)tl_px, scr_w);
            px_done = true;
#else
            nf_memset(output_buffer, 255, scr_w);
#endif
            goto ex;
        }
#if HDMI_EXPANDER
        if (hdmi_wide169 && scr_w == 360) {
            hdmi_wide_px(tl_px, (const uint32_t *)input_buffer);
            px_done = true;
            goto ex;
        }
        if (graphics_buffer_shift_x == 0 && graphics_buffer_width >= scr_w) {
            hdmi_fb_to_px((uint64_t *)tl_px, (const uint32_t *)input_buffer, scr_w);
        } else {
            hdmi_px_slow((uint64_t *)tl_px, input_buffer, scr_w);
        }
        px_done = true;
        goto ex;
#else

        uint8_t* activ_buf_end = output_buffer + scr_w;

        // 1024x768 x4: the centre 256 bytes of the fb row, each byte twice (the PIO
        // converter turns one byte into two output pixels, so twice = four). The fb
        // is stored in the ISR's x^2 order: one 32-bit word = bytes 2,3,0,1, which
        // the half-swap below undoes, two output words per source word.
        // 800x600 x2: the whole fb row (scr_w - 2 * x2_pad bytes) centred, background
        // either side.
        if (modep->x2_pad) {
            const int pad = modep->x2_pad, w = scr_w - 2 * pad;
            nf_memset(output_buffer, 255, pad);
            nf_memset(output_buffer + pad + w, 255, pad);
            const uint32_t* __restrict in32  = (const uint32_t*)input_buffer;
            uint32_t* __restrict       out32 = (uint32_t*)(output_buffer + pad);
            for (int i = 0; i < (w >> 2); i++) { const uint32_t v = in32[i]; out32[i] = (v >> 16) | (v << 16); }
            goto ex;
        }
        if (modep->x4_offset) {
            const uint32_t* __restrict in32  = (const uint32_t*)(input_buffer + modep->x4_offset);
            uint32_t* __restrict       out32 = (uint32_t*)output_buffer;
            const int words = scr_w >> 3;            // 4 source bytes -> 8 line bytes
            const uint16_t* __restrict ps = hdmi_pair_solid;
            if (profi_ds80_active && ps) {
                // A pair byte -> its (L,L) and (R,R) solid slots: L L R R, not L R L R.
                for (int i = 0; i < words; i++) {
                    const uint32_t v = in32[i];      // fb x^2 order: bytes 2,3,0,1
                    out32[2 * i]     = ps[(v >> 16) & 0xFFu] | (uint32_t)ps[v >> 24] << 16;
                    out32[2 * i + 1] = ps[v & 0xFFu] | (uint32_t)ps[(v >> 8) & 0xFFu] << 16;
                }
                goto ex;
            }
            for (int i = 0; i < words; i++) {
                const uint32_t v = in32[i];
                const uint32_t a = (v >> 16) & 0xFFFFu, b = v & 0xFFFFu;   // bytes 0,1 / 2,3 in order
                out32[2 * i]     = (a & 0xFFu) * 0x0101u | ((a >> 8) * 0x0101u) << 16;
                out32[2 * i + 1] = (b & 0xFFu) * 0x0101u | ((b >> 8) * 0x0101u) << 16;
            }
            goto ex;
        }

        // DS80 fast path: replace the byte-loop x^2 read with a 32-bit pair-swap.
        // The ^2 swap (x XOR 2) within each 4-byte group = rotate the 32-bit word
        // by 16 bits (swap high and low 16-bit halves).  Sequential 32-bit loads
        // are cache-friendly; measured ~4.9x faster than the byte loop (~13 vs
        // ~2.6 cycles/pixel on M33), i.e. ~7.4 µs saved per 360-pixel line at
        // 504 MHz.
        //
        // The "margin went from ~1.3 µs to ~2.1 µs at 504 MHz" figures that used
        // to be here were wrong and self-contradicting — you cannot save 7.4 µs
        // out of a 1.3 µs margin — and no instrument in the tree could have
        // produced them (hdmi_irq_max_gap_us measures the ~31.8 µs inter-IRQ gap).
        // The real budget: this render lands two line periods (63.55 µs) ahead of
        // the DMA that reads it, of which the byte loop costs ~12.4 µs at 378 MHz
        // for 360 px. With HDMI audio the binding limit is instead the
        // `isr_gap < 45` Data-Island guard below. hdmi_irq_max_dur_us is the
        // counter to watch when changing anything in here.
        if (profi_ds80_active) {
            const uint32_t* __restrict in32  = (const uint32_t*)input_buffer;
            uint32_t* __restrict       out32 = (uint32_t*)output_buffer;
            const int words = scr_w >> 2;
            for (int i = 0; i < words; i++) {
                uint32_t v = in32[i];
                out32[i] = (v >> 16) | (v << 16);
            }
            goto ex;
        }

        // рисуем пространство слева от буфера
        for (int i = graphics_buffer_shift_x; i-- > 0;) {
            *output_buffer++ = 255;
        }

        // рисуем сам видеобуфер+пространство справа
        const uint8_t* input_buffer_end = input_buffer + graphics_buffer_width;
        if (graphics_buffer_shift_x < 0) input_buffer -= graphics_buffer_shift_x;
        register size_t x = 0;
        while (activ_buf_end > output_buffer) {
            if (input_buffer < input_buffer_end) {
                // Direct 8-bit palette index — no mask or lookup needed
                *output_buffer++ = input_buffer[(x++) ^ 2];
            }
            else
                *output_buffer++ = 255;
        }
#endif // !HDMI_EXPANDER
ex:
#if HDMI_EXPANDER
        // The line as a command list: control words, the indices just rendered turned
        // into XRGB8888 pixel pairs through the two palette pages, and the island for
        // THIS buffer — its own words, nothing shared with the buffer in flight.
        {
            hdmi_isr_was_blank = 0;
            (void)px_done; (void)output_buffer;   // every EXPANDER path wrote the pixels
            uint32_t *chars = tl_chars;
            const int n = tl_n;
            const uint k = inx_buf_dma & 1;
            hdmi_isl_chars[k] = chars;
            hdmi_isl_vs[k] = au_pair_vs;
            hdmi_isl_line[k] = line;
            hdmi_isl_audio[k] = chars ? hdmi_di_fill(chars, line, au_pair_vs) : false;
            hdmi_desc[k][0] = (uint32_t)n;
            hdmi_desc[k][1] = (uint32_t)wbuf;
        }
    }
    else {
        const int vsl = ((line >= modep->vsync_start) && (line < modep->vsync_end)) ? 0 : 1;
        uint32_t *chars;
        hdmi_isr_was_blank = 1;
        const int n = hdmi_tl_blank(wbuf, &hdmi_tl_g, &hdmi_tl_w, vsl, au_ok_now ? 1 : 0, &chars);
        const uint k = inx_buf_dma & 1;
        hdmi_isl_chars[k] = chars;
        hdmi_isl_vs[k] = au_pair_vs;
        hdmi_isl_line[k] = line;
        hdmi_isl_audio[k] = chars ? hdmi_di_fill(chars, line, au_pair_vs) : false;
        hdmi_desc[k][0] = (uint32_t)n;
        hdmi_desc[k][1] = (uint32_t)wbuf;
    }
#else

        //ССИ — горизонтальная синхронизация
        nf_memset(activ_buf + h_sync, BASE_HDMI_CTRL_INX, h_bp);
        nf_memset(activ_buf, BASE_HDMI_CTRL_INX + 1, h_sync);
        // front porch, to the end of the stream (the headers are stamped over it)
        nf_memset(cv_s + hdmi_cv_L.post, BASE_HDMI_CTRL_INX, cv_len - hdmi_cv_L.post);
        hdmi_cv_stamp(cv_s, true);
    }
    else {
        int blanking_rest = cv_len - 1 - h_sync;   // to the end of the stream
        if ((line >= modep->vsync_start) && (line < modep->vsync_end)) {
            //кадровый синхроимпульс
            nf_memset(activ_buf + h_sync, BASE_HDMI_CTRL_INX + 2, blanking_rest);
            nf_memset(activ_buf, BASE_HDMI_CTRL_INX + 3, h_sync);
        }
        else {
            //ССИ без изображения
            nf_memset(activ_buf + h_sync, BASE_HDMI_CTRL_INX, blanking_rest);
            nf_memset(activ_buf, BASE_HDMI_CTRL_INX + 1, h_sync);
        };
        hdmi_cv_stamp(cv_s, false);
    }

    if (hdmi_audio_enabled) {
        // Byte-level decoration (after the sync memsets above). Vsync lines
        // carry VSYNC=0 variants (Null packets), matching the memset branch.
        if (au_ok_now) {
            // Self-contained island inside the hsync pulse:
            // [0..3] DI preamble, [4] leading guard, [5..20] packet, [21] trailing guard
            uint8_t *p = activ_buf;
            const uint8_t pre = au_pair_vs ? IDX_DI_PREAMBLE_VS : IDX_DI_PREAMBLE;
            p[0] = pre; p[1] = pre; p[2] = pre; p[3] = pre;
            p[4] = au_pair_vs ? IDX_DI_GUARD_VS : IDX_DI_GUARD;
            const uint8_t dbase = (inx_buf_dma & 1) ? IDX_DI_DATA2_BASE : IDX_DI_DATA_BASE;
            for (int i = 0; i < 16; i++) p[5 + i] = dbase + i;
            p[21] = au_pair_vs ? IDX_DI_GUARD_TRAIL_VS : IDX_DI_GUARD_TRAIL;
        }
        if (au_video_guards && line < modep->v_active) {
            // HDMI mode requires a video preamble + guard band before active video
            uint8_t *bp_end = activ_buf + h_sync + h_bp;
            bp_end[-5] = IDX_VIDEO_PREAMBLE; bp_end[-4] = IDX_VIDEO_PREAMBLE;
            bp_end[-3] = IDX_VIDEO_PREAMBLE; bp_end[-2] = IDX_VIDEO_PREAMBLE;
            bp_end[-1] = IDX_VIDEO_GUARD;
        }
    }
#endif // !HDMI_EXPANDER
}

// Thin timing wrapper so every early return of the body is covered by one exit
// measurement. The body is static and called once, so it inlines here.
static void __scratch_x("hdmi_driver") dma_handler_HDMI() {
    const uint32_t t0 = time_us_32();
    dma_handler_HDMI_body();
    const uint32_t dur = time_us_32() - t0;
    hdmi_irq_dur_total_us += dur;
    if (dur > hdmi_irq_max_dur_us) hdmi_irq_max_dur_us = dur;
    if (hdmi_isr_was_blank) { if (dur > hdmi_irq_dur_blank_us)  hdmi_irq_dur_blank_us = dur; }
    else                    { if (dur > hdmi_irq_dur_active_us) hdmi_irq_dur_active_us = dur; }
}


static inline void irq_remove_handler_DMA_core1() {
    irq_set_enabled(VIDEO_DMA_IRQ, false);
    irq_remove_handler(VIDEO_DMA_IRQ, irq_get_exclusive_handler(VIDEO_DMA_IRQ));
}

static inline void irq_set_exclusive_handler_DMA_core1() {
    irq_set_exclusive_handler(VIDEO_DMA_IRQ, dma_handler_HDMI);
    irq_set_priority(VIDEO_DMA_IRQ, 0);
    irq_set_enabled(VIDEO_DMA_IRQ, true);
}

//деинициализация - инициализация ресурсов
static inline bool hdmi_init() {
    //выключение прерывания DMA
    if (VIDEO_DMA_IRQ == DMA_IRQ_0) {
        dma_channel_set_irq0_enabled(dma_chan_ctrl, false);
    }
    else {
        dma_channel_set_irq1_enabled(dma_chan_ctrl, false);
    }

    irq_remove_handler_DMA_core1();


    //остановка всех каналов DMA
#if HDMI_EXPANDER
    dma_hw->abort = (1u << dma_chan_ctrl) | (1u << dma_chan);
#else
    dma_hw->abort = (1 << dma_chan_ctrl) | (1 << dma_chan) | (1 << dma_chan_pal_conv) | (
                        1 << dma_chan_pal_conv_ctrl);
#endif
    while (dma_hw->abort) tight_loop_contents();

    //выключение SM основной и конвертора

#if ZERO2 || BOARD_UNIVERSAL
    if (BOARD_IS(ZERO2)) {      // HDMI on GPIO32-39
        pio_set_gpio_base(PIO_VIDEO, 16);
        pio_set_gpio_base(PIO_VIDEO_ADDR, 16);
    }
#endif

#if HDMI_HSTX
    hdmi_hstx_stop();
#else
    // pio_sm_restart(PIO_VIDEO, SM_video);
    pio_sm_set_enabled(PIO_VIDEO, SM_video, false);
#endif

#if !HDMI_EXPANDER
    //pio_sm_restart(PIO_VIDEO_ADDR, SM_conv);
    pio_sm_set_enabled(PIO_VIDEO_ADDR, SM_conv, false);
#endif


#if !HDMI_EXPANDER
    //удаление программ из соответствующих PIO
    // Only if we ever loaded them: offs_prg0/1 start at 0, so on the FIRST call
    // this used to free instruction slots 0..9 and 0..7 of a PIO we do not own
    // yet — silently, since pio_remove_program only asserts in debug builds.
    if (hdmi_progs_loaded) {
        pio_remove_program(PIO_VIDEO_ADDR, hdmi_conv_prog, offs_prg1);
#if !HDMI_HSTX
        pio_remove_program(PIO_VIDEO, &program_PIO_HDMI, offs_prg0);
#endif
        hdmi_progs_loaded = false;
    }

    // Both programs must fit, or pio_add_program() hard_asserts on core1 and the
    // firmware comes up with no video and no message (that was the m1 "нет видео"
    // bug — see PIO_VIDEO in hdmi.h). Say so first; the panic is still the right
    // outcome, there is nothing to fall back to.
    {
        const struct video_mode_t m = graphics_get_video_mode(get_video_mode());
        hdmi_conv_prog = (m.x3 && hdmi_x3_alloc()) ? &pio_program_conv_addr_HDMI_3px : &pio_program_conv_addr_HDMI;
    }
    if (!pio_can_add_program(PIO_VIDEO_ADDR, hdmi_conv_prog)) {
        printf("hdmi_init: PIO%d has no room for the %d-instruction address converter\n",
               (int)PIO_NUM(PIO_VIDEO_ADDR), (int)hdmi_conv_prog->length);
    }
    offs_prg1 = pio_add_program(PIO_VIDEO_ADDR, hdmi_conv_prog);
#if !HDMI_HSTX
    if (!pio_can_add_program(PIO_VIDEO, &program_PIO_HDMI)) {
        printf("hdmi_init: PIO%d has no room for the %d-instruction TMDS program\n",
               (int)PIO_NUM(PIO_VIDEO), (int)program_PIO_HDMI.length);
    }
    offs_prg0 = pio_add_program(PIO_VIDEO, &program_PIO_HDMI);
#endif
    hdmi_progs_loaded = true;
    // X is the record counter (the program loads it); Y the block the slots are in.
    if (hdmi_conv_prog == &pio_program_conv_addr_HDMI_3px) {
        pio_set_y(PIO_VIDEO_ADDR, SM_conv, hdmi_cv3_y((uint32_t)hdmi_x3_page, (uint32_t)hdmi_x3_ctl));
    } else {
        // The 128 KB block conv_color starts. The control page is found as page 2
        // through the low bits of this very value (`in y, 4` = 1): check both.
        if (((uint32_t)conv_color & 0x1FFFFu) || (((uint32_t)conv_color >> 17) & 0xFu) != 1u)
            printf("hdmi_init: conv_color %p is not where the converter expects it - the picture will be garbage\n",
                   (void *)conv_color);
        pio_set_y(PIO_VIDEO_ADDR, SM_conv, ((uint32_t)conv_color >> 17));
    }
    pio_set_x(PIO_VIDEO_ADDR, SM_conv, 0);
    // The word the line-end DMA writes over the page instruction when nothing asks
    // for another page: the instruction that is there (not a jmp: no relocation).
    hdmi_lp_idle = hdmi_conv_prog->instructions[HDMI_PAGE_AT()];
    if (!hdmi_lpal_on) hdmi_lp_instr = hdmi_lp_idle;
#endif // !HDMI_EXPANDER

#if HDMI_EXPANDER
    // Every index is a colour here (the scanline grey is a pixel word in its own
    // static line, sync and islands are command-list words).
    for (int ci = 0; ci < 256; ci++) graphics_set_palette((uint8_t)ci, palette[ci]);
#else
    //заполнение палитры: every index is a colour (255 = the background outside the fb)
    for (int ci = 0; ci < 256; ci++) graphics_set_palette((uint8_t)ci, palette[ci]);

    // Scanline color: gray RGB888 for the current brightness level (a control slot)
    hdmi_scanline_gray_write();

    // служебные данные (синхра) — the four sync slots of the control page
    {
    hdmi_word_t* conv_color_w = HDMI_CTL;
    const uint16_t b0 = 0b1101010100;
    const uint16_t b1 = 0b0010101011;
    const uint16_t b2 = 0b0101010100;
    const uint16_t b3 = 0b1010101011;
    const int base_inx = BASE_HDMI_CTRL_INX;

    conv_color_w[HDMI_SLOT_IX(base_inx + 0, 0)] = get_ser_diff_data(b0, b0, b3);
    conv_color_w[HDMI_SLOT_IX(base_inx + 0, 1)] = get_ser_diff_data(b0, b0, b3);

    conv_color_w[HDMI_SLOT_IX(base_inx + 1, 0)] = get_ser_diff_data(b0, b0, b2);
    conv_color_w[HDMI_SLOT_IX(base_inx + 1, 1)] = get_ser_diff_data(b0, b0, b2);

    conv_color_w[HDMI_SLOT_IX(base_inx + 2, 0)] = get_ser_diff_data(b0, b0, b1);
    conv_color_w[HDMI_SLOT_IX(base_inx + 2, 1)] = get_ser_diff_data(b0, b0, b1);

    conv_color_w[HDMI_SLOT_IX(base_inx + 3, 0)] = get_ser_diff_data(b0, b0, b0);
    conv_color_w[HDMI_SLOT_IX(base_inx + 3, 1)] = get_ser_diff_data(b0, b0, b0);
    }

    //настройка PIO SM для конвертации

    pio_sm_config c_c = pio_get_default_sm_config();
    sm_config_set_wrap(&c_c, offs_prg1, offs_prg1 + hdmi_conv_prog->length - 1);
    sm_config_set_in_shift(&c_c, true, false, 32);

    pio_sm_init(PIO_VIDEO_ADDR, SM_conv, offs_prg1, &c_c);
    pio_sm_set_enabled(PIO_VIDEO_ADDR, SM_conv, true);
#endif // !HDMI_EXPANDER

    struct video_mode_t hdmi_mode = graphics_get_video_mode(get_video_mode());
    // ISR mode snapshot (see hdmi_isr_mode): filled here because the line ISR is
    // guaranteed not to be running yet — this runs once, before it is installed
    // below.
    hdmi_isr_mode = hdmi_mode;
    if (hdmi_mode.x4_offset || hdmi_mode.x3 || hdmi_mode.x2_pad) {
        // 1024x768 / 800x600: every fb row on `scale` lines through a line map.
        // Scanlines would take every other line and the map is ignored with them
        // on, so they are off here. Rows that do not fill the height are centred:
        // the lines above and below map to a row past the framebuffer, which the
        // render paints as background.
        hdmi_scanlines = false;
        // Vertical scale: x3 across with x2_pad set (1440x576) is x2 down, from the
        // 360x288 fb; otherwise the same as the horizontal one.
        const int scale = hdmi_mode.x4_offset ? 4 : (hdmi_mode.x3 && !hdmi_mode.x2_pad) ? 3 : 2;
        // x2 down from the 360-wide fb: 360x288, or 360x240 for a 480-line mode
        const int fbrows = (hdmi_mode.x2_pad && hdmi_mode.v_active >= 576) ? 288 : 240;
        int rows = hdmi_mode.v_active / scale;
        if (rows > fbrows - hdmi_mode.v_offset) rows = fbrows - hdmi_mode.v_offset;
        const int top = (hdmi_mode.v_active - rows * scale) / 2;
        const uint32_t kind = (uint32_t)scale | ((uint32_t)rows << 4) | ((uint32_t)top << 16);
        if (!hdmi_vmap_x4) {
            extern void* tryMalloc(size_t n);
            hdmi_vmap_x4 = (uint16_t *)tryMalloc((hdmi_mode.v_active > 768 ? hdmi_mode.v_active : 768)
                                                 * sizeof(uint16_t));   // the tallest map
            hdmi_vmap_x4_kind = 0;
        }
        if (hdmi_vmap_x4 && hdmi_vmap_x4_kind != kind) {
            for (int q = 0; q < hdmi_mode.v_active; q++)
                hdmi_vmap_x4[q] = (q < top || q >= top + rows * scale) ? (uint16_t)0x7FFF
                                                                        : (uint16_t)((q - top) / scale);
            hdmi_vmap_x4_kind = kind;
        }
        if (!hdmi_vmap_x4) printf("hdmi: no heap for the line map - picture will be wrong\n");
    }
#if !HDMI_EXPANDER
    hdmi_x3_on = false;
    hdmi_x3_fill = 0;
    hdmi_cv_ready = false;
    hdmi_cv_ok = false;
    if (hdmi_conv_prog == &pio_program_conv_addr_HDMI_3px) {
        const int li = (hdmi_mode.x3 >= 1 && hdmi_mode.x3 <= 11) ? hdmi_mode.x3 - 1 : 0;
        hdmi_x3_L = hdmi_x3_layouts[li];
        // The line as records. An active area a pixel record cannot count gives its
        // last byte (background) to the record after it: hdmi_x3_fill.
        uint pixn = HDMI_X3_ACT;
        if (!hdmi_cv_pix_ok(pixn)) { pixn--; hdmi_x3_fill = 1; }
        hdmi_cv_ok = hdmi_cv_layout(&hdmi_cv_L, HDMI_X3_LINE, HDMI_X3_HS + HDMI_X3_BP, pixn) != 0;
        if (hdmi_cv_ok) {
            // The palette and the control page are complete here (sync, and the audio
            // slots set up by hdmi_audio_hw_init on core0): derive every x3 slot from
            // them, then the position-dependent ones. From now on palette writes
            // mirror themselves.
            for (uint sl = 0; sl < 256; sl++) hdmi_x3_mirror(sl);
            hdmi_x3_build_static();
            hdmi_x3_pack_island(0, false);
            hdmi_x3_pack_island(1, false);
            hdmi_x3_on = true;
            printf("hdmi: x3, 3 px per byte, palette block %p, line %d + %d header bytes\n",
                   (void *)hdmi_x3_page, (int)HDMI_X3_LINE, (int)hdmi_cv_L.len - (int)HDMI_X3_LINE);
        }
    } else if (!hdmi_mode.x3) {
        hdmi_cv_ok = hdmi_mode.line_bytes <= HDMI_LINE_BYTES_MAX
                  && hdmi_cv_layout(&hdmi_cv_L, (unsigned)hdmi_mode.line_bytes,
                                    (unsigned)(hdmi_mode.h_sync_bytes + hdmi_mode.h_bp_bytes),
                                    (unsigned)hdmi_mode.screen_width) != 0;
    }
    if (!hdmi_cv_ok) {
        // x3 without its block, or a line the records cannot count: no picture. The
        // converter still needs well-formed lines to parse, so give it the 640x480
        // ones; the ISR draws nothing (hdmi_cv_ok) and the primed blank lines play.
        printf("hdmi: no record layout for this mode (line %d, hs+bp %d, width %d) - no picture\n",
               (int)hdmi_mode.line_bytes, (int)(hdmi_mode.h_sync_bytes + hdmi_mode.h_bp_bytes),
               (int)hdmi_mode.screen_width);
        hdmi_cv_layout(&hdmi_cv_L, 400, 72, 320);
    }
#endif

#if HDMI_HSTX
    // The serializer replaces the whole TMDS state machine — no program, no SM, no
    // side-set clock, and the eight function selects are its own (hdmi_hstx.c). The
    // line ISR, the converter SM and the DMA chain above are untouched; only the
    // word format (hdmi_word.h) and the sink below it change.
    hdmi_hstx_start((unsigned)(hdmi_mode.tmds_mhz ? hdmi_mode.tmds_mhz : 252), HDMI_EXPANDER != 0);
#if HDMI_EXPANDER
    hdmi_tl_setup();
    hdmi_scanline_line_rebuild(hdmi_audio_enabled);
    hdmi_progs_loaded = true;   // "hdmi_init has run" — what hdmi_update_mode_timing tests
#endif
#else
    //настройка PIO SM для вывода данных
    c_c = pio_get_default_sm_config();
    sm_config_set_wrap(&c_c, offs_prg0, offs_prg0 + (program_PIO_HDMI.length - 1));

    //настройка side set
    sm_config_set_sideset_pins(&c_c,beginHDMI_PIN_clk);
    sm_config_set_sideset(&c_c, 2,false,false);
    for (int i = 0; i < 2; i++) pio_gpio_init(PIO_VIDEO, beginHDMI_PIN_clk + i);

#if ZERO2 || BOARD_UNIVERSAL
    if (BOARD_IS(ZERO2)) {
    // Настройка направлений пинов для state machines
    pio_sm_set_consecutive_pindirs(PIO_VIDEO, SM_video, g_board.hdmi_base, 8, true);
    pio_sm_set_consecutive_pindirs(PIO_VIDEO_ADDR, SM_conv, g_board.hdmi_base, 8, true);

    // clk pins are 38/39 on ZERO2 — shift in 64-bit (3u << 38 would be UB on a 32-bit int)
    uint64_t mask64 = ((uint64_t)3u << beginHDMI_PIN_clk);
    pio_sm_set_pins_with_mask64(PIO_VIDEO, SM_video, mask64, mask64);
    pio_sm_set_pindirs_with_mask64(PIO_VIDEO, SM_video, mask64, mask64);
    // пины
    }
#endif
#if !ZERO2
    if (!BOARD_IS(ZERO2)) {
    pio_sm_set_pins_with_mask(PIO_VIDEO, SM_video, 3u << beginHDMI_PIN_clk, 3u << beginHDMI_PIN_clk);
    pio_sm_set_pindirs_with_mask(PIO_VIDEO, SM_video, 3u << beginHDMI_PIN_clk, 3u << beginHDMI_PIN_clk);
    // пины
    }
#endif

    for (int i = 0; i < 6; i++) {
        gpio_set_slew_rate(beginHDMI_PIN_data + i, GPIO_SLEW_RATE_FAST);
        pio_gpio_init(PIO_VIDEO, beginHDMI_PIN_data + i);
        gpio_set_drive_strength(beginHDMI_PIN_data + i, GPIO_DRIVE_STRENGTH_12MA);
        gpio_set_slew_rate(beginHDMI_PIN_data + i, GPIO_SLEW_RATE_FAST);
    }
    pio_sm_set_consecutive_pindirs(PIO_VIDEO, SM_video, beginHDMI_PIN_data, 6, true);
    //конфигурация пинов на выход
    sm_config_set_out_pins(&c_c, beginHDMI_PIN_data, 6);

    //
    sm_config_set_out_shift(&c_c, true, true, 30);
    sm_config_set_fifo_join(&c_c, PIO_FIFO_JOIN_TX);

    // Use pre-computed clean divider (integer or half-integer) to avoid PIO clock jitter
    sm_config_set_clkdiv(&c_c, hdmi_mode.pio_clk_div);
    pio_sm_init(PIO_VIDEO, SM_video, offs_prg0, &c_c);
    pio_sm_set_enabled(PIO_VIDEO, SM_video, true);
#endif  // !HDMI_HSTX

    // Clock-pair drive is a USER setting (Video > HDMI > Clock drive), applied here
    // and re-applied live by hdmi_set_clock_drive():
    //  * Normal = 12 mA + fast slew, the same as the data pairs. Needed on the
    //    Waveshare RP2350B-Plus-W at 378 MHz (hw 2026-09-06): its 3V3 is an LDO
    //    (ME6217) with a smaller TMDS swing, and a softened clock edge there cost
    //    the receiver its clock recovery — sync loss + coloured streaks in every
    //    channel, while frank-386 with a 12 mA clock held the same board fine.
    //  * Soft = 8 mA + slow slew. The clock is the board's strongest aggressor
    //    and runs right next to a data pair (display base 6: blue on GPIO 8/9
    //    beside the clock on 6/7 — which is why blue breaks up there). Ported from
    //    pico-spec 43ea8c8 as the best A/B variant on m1p1 + Samsung S27AG300N and
    //    confirmed with a capture card here (hw 2026-08-06, with LEVEL_CLAMP).
    // The build default is -DHDMI_SOFT_CLK (OFF = Normal); Config overrides it.
    // Pad state only, so it is the same call whichever back-end owns the pins —
    // but it has to come AFTER whatever set their function select.
    hdmi_clk_pin_base = beginHDMI_PIN_clk;
    hdmi_apply_clk_drive();
    hdmi_clk_pins_ready = true;

#if HDMI_EXPANDER
    // One DMA transfer per line: the data channel streams a whole command list into
    // the HSTX FIFO (DREQ_HSTX), and on completion chains to the ctrl channel, which
    // copies the next line's {count, address} descriptor into the data channel's
    // al3_transfer_count + al3_read_addr_trig — the second write is the trigger —
    // and raises the line IRQ. The line ISR points ctrl's read address at the right
    // descriptor a line ahead, as it always has; ctrl's write address is an 8-byte
    // ring so it lands on the same two registers every time. Two channels instead
    // of the four the palette converter needed.
    dma_lines[0] = &conv_color[0];
    dma_lines[1] = &conv_color[HDMI_TL_MAX_WORDS];
    hdmi_tl_cap = HDMI_TL_MAX_WORDS;
    hdmi_big_scale = 0;
    const bool big_mode = hdmi_mode.x4_offset || hdmi_mode.x3 || hdmi_mode.x2_pad;
    if (big_mode || (uint32_t)hdmi_tl_g.total_px + 64u > HDMI_TL_MAX_WORDS) {
        // The big modes, and the 630 MHz twins (1000 / 1040-px lines): a line (a word
        // per pixel even on a blanking line) does not fit conv_color; two heap
        // buffers, kept for the session (the line length is fixed until a reboot).
        extern void* tryMalloc(size_t n);
        static uint32_t *big_lines = NULL;
        static uint32_t  big_cap = 0;
        const uint32_t cap = (uint32_t)hdmi_tl_g.total_px + 64u;
        if (!big_lines) {
            big_lines = (uint32_t *)tryMalloc(2u * cap * sizeof(uint32_t));
            if (big_lines) big_cap = cap;
        }
        if (big_lines && cap > big_cap) big_lines = NULL;   // never overrun a smaller block
        if (big_lines && !big_mode) {
            dma_lines[0] = big_lines;
            dma_lines[1] = big_lines + cap;
            hdmi_tl_cap = cap;
            printf("hdmi: %d px line on heap line buffers\n", hdmi_tl_g.total_px);
        } else if (big_lines) {
            const int scale = hdmi_mode.x4_offset ? 4 : hdmi_mode.x3 ? 3 : 2;
            const int act = hdmi_tl_g.active_px, fbw = hdmi_mode.x2_pad ? 360 : 320;
            int cols = act / scale; if (cols > fbw) cols = fbw; cols &= ~3;
            hdmi_big_cols  = (uint16_t)cols;
            hdmi_big_fbx   = (uint16_t)(((fbw - cols) / 2) & ~3);   // x4: 1024 -> 32
            hdmi_big_left  = (uint16_t)(((act - cols * scale) / 2) & ~1);
            dma_lines[0] = big_lines;
            dma_lines[1] = big_lines + cap;
            hdmi_tl_cap = cap;
            hdmi_big_scale = (uint8_t)scale;
            printf("hdmi: big mode x%d, %d px line, fb %d bytes from %d, left %d px\n",
                   scale, hdmi_tl_g.total_px, cols, hdmi_big_fbx, hdmi_big_left);
        } else {
            // conv_color cannot hold this line either: building it there would run
            // past the buffer. No picture, no overrun.
            printf("hdmi: no heap for the %d px line buffers (%u B) - no picture\n",
                   hdmi_tl_g.total_px, (unsigned)(2u * cap * sizeof(uint32_t)));
            return false;
        }
    }
    // Prime both buffers with a blanking line so the first plays are well-formed.
    for (int k = 0; k < 2; k++) {
        uint32_t *chars;
        const int n = hdmi_tl_blank(dma_lines[k], &hdmi_tl_g, &hdmi_tl_w, 1, 0, &chars);
        hdmi_desc[k][0] = (uint32_t)n;
        hdmi_desc[k][1] = (uint32_t)dma_lines[k];
    }

    dma_channel_config cfg_dma = dma_channel_get_default_config(dma_chan);
    channel_config_set_transfer_data_size(&cfg_dma, DMA_SIZE_32);
    channel_config_set_chain_to(&cfg_dma, dma_chan_ctrl);
    channel_config_set_high_priority(&cfg_dma, true);   // feeds the serializer, same rationale as the PIO chain
    channel_config_set_read_increment(&cfg_dma, true);
    channel_config_set_write_increment(&cfg_dma, false);
    channel_config_set_dreq(&cfg_dma, DREQ_HSTX);
    dma_channel_configure(
        dma_chan,
        &cfg_dma,
        hdmi_hstx_fifo(),        // Write address
        dma_lines[0],            // read address (ctrl reloads it per line)
        hdmi_desc[0][0],         // count (ctrl reloads it per line)
        false                    // Don't start yet
    );

    cfg_dma = dma_channel_get_default_config(dma_chan_ctrl);
    channel_config_set_transfer_data_size(&cfg_dma, DMA_SIZE_32);
    channel_config_set_chain_to(&cfg_dma, dma_chan_ctrl);   // itself = no chain: the trig alias starts the data channel
    channel_config_set_read_increment(&cfg_dma, true);
    channel_config_set_write_increment(&cfg_dma, true);
    channel_config_set_ring(&cfg_dma, true, 3);              // write side wraps every 8 bytes
    dma_channel_configure(
        dma_chan_ctrl,
        &cfg_dma,
        &dma_hw->ch[dma_chan].al3_transfer_count,   // then al3_read_addr_trig
        &hdmi_desc[0][0],
        2,
        false
    );
#else
    //настройки DMA
    // The DMA line is the record stream (hdmi_cv_L): the line's bytes and its headers.
    // A stream starts 2 bytes into a word, see HDMI_STREAM_BYTES_MAX. Buffer 0 sits
    // behind the control slots of page 2, buffer 1 in .bss (see HDMI_CONV_WORDS).
    const int line_dma = hdmi_cv_L.len;
    dma_lines[0] = (uint32_t *)((uint8_t *)&conv_color[HDMI_LINE0_WORD] + 2);
    dma_lines[1] = (uint32_t *)((uint8_t *)hdmi_line1 + 2);
    // Prime both with a blanking line: the converter parses whatever plays first.
    {
        const uint8_t idle = (uint8_t)BASE_HDMI_CTRL_INX;
        for (int k = 0; k < 2; k++) {
            nf_memset(dma_lines[k], idle, line_dma);
            hdmi_cv_stamp((uint8_t *)dma_lines[k], false);
        }
    }

    //основной рабочий канал
    dma_channel_config cfg_dma = dma_channel_get_default_config(dma_chan);
    channel_config_set_transfer_data_size(&cfg_dma, DMA_SIZE_8);
    channel_config_set_chain_to(&cfg_dma, dma_chan_pg); // -> page word -> ctrl (next line)
    // Win DMA-arbiter against other channels (audio I2S, SD, PSRAM): this feeds
    // the TMDS PIO FIFO; starving it underruns the line → HDMI sync loss.
    channel_config_set_high_priority(&cfg_dma, true);

    channel_config_set_read_increment(&cfg_dma, true);
    channel_config_set_write_increment(&cfg_dma, false);


    // pio_get_dreq() instead of a hand-rolled pio0/pio1 pick: PIO_VIDEO* is pio2
    // now (see hdmi.h) and the old two-way test would have silently produced a
    // pio1 DREQ for it.
    uint dreq = pio_get_dreq(PIO_VIDEO_ADDR, SM_conv, true);

    channel_config_set_dreq(&cfg_dma, dreq);

    dma_channel_configure(
        dma_chan,
        &cfg_dma,
        &PIO_VIDEO_ADDR->txf[SM_conv], // Write address
        &dma_lines[0][0], // read address
        line_dma, //
        false // Don't start yet
    );

    // The page word (see hdmi_lp_instr): one 32-bit write into the converter's
    // instruction memory, over the pixel loop's page instruction, when the line's
    // bytes are all in its FIFO — the bytes still queued there are front-porch
    // ones, a control record. Then the ctrl channel, as before.
    cfg_dma = dma_channel_get_default_config(dma_chan_pg);
    channel_config_set_transfer_data_size(&cfg_dma, DMA_SIZE_32);
    channel_config_set_chain_to(&cfg_dma, dma_chan_ctrl);
    channel_config_set_high_priority(&cfg_dma, true);   // in the line chain: no bubble
    channel_config_set_read_increment(&cfg_dma, false);
    channel_config_set_write_increment(&cfg_dma, false);
    dma_channel_configure(
        dma_chan_pg,
        &cfg_dma,
        &PIO_VIDEO_ADDR->instr_mem[offs_prg1 + HDMI_PAGE_AT()],
        (const void *)&hdmi_lp_instr,
        1,
        false
    );

    //контрольный канал для основного
    cfg_dma = dma_channel_get_default_config(dma_chan_ctrl);
    channel_config_set_transfer_data_size(&cfg_dma, DMA_SIZE_32);
    channel_config_set_chain_to(&cfg_dma, dma_chan); // chain to other channel

    channel_config_set_read_increment(&cfg_dma, false);
    channel_config_set_write_increment(&cfg_dma, false);

    DMA_BUF_ADDR[0] = &dma_lines[0][0];
    DMA_BUF_ADDR[1] = &dma_lines[1][0];
    // The static scanline line: built here when scanlines are already asked for
    // (the chain is stopped, so a rebuild is safe), else by hdmi_set_scanlines. No
    // heap for it = no scanlines. Slot 2 must always name a well-formed line.
    DMA_BUF_ADDR[2] = DMA_BUF_ADDR[0];
    if (hdmi_scanlines && !hdmi_scanline_prepare(true)) hdmi_scanlines = false;

    dma_channel_configure(
        dma_chan_ctrl,
        &cfg_dma,
        &dma_hw->ch[dma_chan].read_addr, // Write address
        &DMA_BUF_ADDR[0], // read address
        1, //
        false // Don't start yet
    );

    //канал - конвертер палитры

    cfg_dma = dma_channel_get_default_config(dma_chan_pal_conv);
    channel_config_set_transfer_data_size(&cfg_dma, DMA_SIZE_32);
    channel_config_set_chain_to(&cfg_dma, dma_chan_pal_conv_ctrl); // chain to other channel
    channel_config_set_high_priority(&cfg_dma, true); // index→TMDS feeder, same rationale

    channel_config_set_read_increment(&cfg_dma, true);
    channel_config_set_write_increment(&cfg_dma, false);

#if HDMI_HSTX
    dreq = DREQ_HSTX;
#else
    dreq = pio_get_dreq(PIO_VIDEO, SM_video, true);
#endif

    channel_config_set_dreq(&cfg_dma, dreq);

    // Two output pixels per palette index, whatever a pixel is: four 32-bit
    // transfers for the PIO's pair of 64-bit words, two for HSTX's pair of raw ones.
    dma_channel_configure(
        dma_chan_pal_conv,
        &cfg_dma,
#if HDMI_HSTX
        hdmi_hstx_fifo(), // Write address
#else
        &PIO_VIDEO->txf[SM_video], // Write address
#endif
        &conv_color[0], // read address
        hdmi_x3_on ? HDMI_DMA_WORDS_PER_INDEX * 3 / 2 : HDMI_DMA_WORDS_PER_INDEX, // x3: three pixels per index
        false // Don't start yet
    );

    //канал управления конвертером палитры

    cfg_dma = dma_channel_get_default_config(dma_chan_pal_conv_ctrl);
    channel_config_set_transfer_data_size(&cfg_dma, DMA_SIZE_32);
    channel_config_set_chain_to(&cfg_dma, dma_chan_pal_conv); // chain to other channel
    channel_config_set_high_priority(&cfg_dma, true); // must keep pace with dma_pal_conv/dma_chan

    channel_config_set_read_increment(&cfg_dma, false);
    channel_config_set_write_increment(&cfg_dma, false);

    dreq = pio_get_dreq(PIO_VIDEO_ADDR, SM_conv, false);   // RX: converter -> DMA

    channel_config_set_dreq(&cfg_dma, dreq);

    dma_channel_configure(
        dma_chan_pal_conv_ctrl,
        &cfg_dma,
        &dma_hw->ch[dma_chan_pal_conv].read_addr, // Write address
        &PIO_VIDEO_ADDR->rxf[SM_conv], // read address
        1, //
        true // start yet
    );
#endif // !HDMI_EXPANDER

    //стартуем прерывание и канал
    if (VIDEO_DMA_IRQ == DMA_IRQ_0) {
        dma_channel_acknowledge_irq0(dma_chan_ctrl);
        dma_channel_set_irq0_enabled(dma_chan_ctrl, true);
    }
    else {
        dma_channel_acknowledge_irq1(dma_chan_ctrl);
        dma_channel_set_irq1_enabled(dma_chan_ctrl, true);
    }

    irq_set_exclusive_handler_DMA_core1();

    // Give the DMA bus master priority over the two cores at the SRAM/AHB arbiter.
    // Without this, a busy core0 (emulator + per-frame video work) can win SRAM
    // arbitration and stall the video feeder DMAs mid-line → PIO FIFO underrun →
    // HDMI sync loss. Worse at higher core0 clock (more bus pressure per line
    // time), which matches the "drops out at 504 MHz" symptom. Video DMA bursts
    // are short, so cores lose only a few cycles — a safe, standard setting.
    bus_ctrl_hw->priority = BUSCTRL_BUS_PRIORITY_DMA_R_BITS | BUSCTRL_BUS_PRIORITY_DMA_W_BITS;

    dma_start_channel_mask((1u << dma_chan_ctrl));

#if !HDMI_EXPANDER
    // Scanlines asked for by core0 while this ran, after the check above: catch up.
    hdmi_cv_ready = true;
    if (hdmi_scanlines && !hdmi_scanline_buf && !hdmi_scanline_prepare(false)) hdmi_scanlines = false;
#endif
    return true;
};

// In VGA_HDMI mode, also update the VGA palette LUT
#ifdef VGA_HDMI
extern void vga_set_palette_entry(uint8_t i, uint32_t color888);
#endif

// Live vertical-timing update — see hdmi.h for what it is for.
//
// The 50 Hz mode families ([1] Pentagon / [2] 48K / [3] 128K at 640x480, and
// [4]/[5]/[6] at 720x576) are IDENTICAL except for v_total, so publishing that
// one field needs no PIO clock, DMA length or Data-Island rebuild: it is a
// single aligned 32-bit store, which the line ISR on core1 either sees or does
// not — at worst one frame comes out a line long or short. Anything else
// differing means the CONFIGURED video mode changed, which is reboot-class here
// (Config::savePendingVideoMode + esp_hard_reset), so refuse rather than hand
// the ISR a snapshot the hardware disagrees with.
void hdmi_update_mode_timing(void) {
    if (!hdmi_progs_loaded) return;   // hdmi_init() has not run yet: it fills the snapshot itself
    struct video_mode_t m = graphics_get_video_mode(get_video_mode());
    if (m.v_total == hdmi_isr_mode.v_total) return;
    if (m.v_active     != hdmi_isr_mode.v_active     ||
        m.vsync_start  != hdmi_isr_mode.vsync_start  ||
        m.vsync_end    != hdmi_isr_mode.vsync_end    ||
        m.screen_width != hdmi_isr_mode.screen_width ||
        m.h_sync_bytes != hdmi_isr_mode.h_sync_bytes ||
        m.h_bp_bytes   != hdmi_isr_mode.h_bp_bytes   ||
        m.h_fp_bytes   != hdmi_isr_mode.h_fp_bytes   ||
        m.line_bytes   != hdmi_isr_mode.line_bytes   ||
        m.v_offset     != hdmi_isr_mode.v_offset     ||
        m.pio_clk_div  != hdmi_isr_mode.pio_clk_div) return;
    hdmi_isr_mode.v_total = m.v_total;
}

// ── Vertical scaler in scanout (graphics_set_vmap) ──────────────────────────
// A table of v_active entries: display line -> framebuffer row, the value the
// ISR otherwise derives as line/2. The borderless mode uses it to show the 192
// paper lines at an exact x3 (576p) or an even 3,2,3,2 (480p) instead of the
// 2,4 / 2,2,2,4 pattern a fb row pair gives. The ISR latches it once per frame
// (at the line counter wrap), so a table swap can never start mid-frame; the
// caller double-buffers and must not rewrite a table hdmi_vmap_in_use() returns.
// Every run of equal rows must be at least 2 lines: the ping-pong line buffers
// render the next row while the current one is still playing, so a row has to
// play twice before the other buffer is free again. Ignored with scanlines on
// (their gray line IS the second play of every pair).

void hdmi_set_vmap(const uint16_t *map, int n) {
    hdmi_vmap_req_n = 0;
    __dmb();
    hdmi_vmap_req = map;
    __dmb();
    hdmi_vmap_req_n = (uint16_t)(map ? n : 0);
}

// The table the scanout is running THIS frame (NULL = none). A caller that wants
// to free a table sets NULL and waits two frame wraps (hdmi_frame_count): the ISR
// may have sampled the old pointer an instant before the NULL landed.
const uint16_t *hdmi_vmap_latched(void) { return hdmi_vmap_cur; }
uint32_t hdmi_frame_count(void) { return hdmi_frame_ct; }

// Write the TMDS pair for one palette slot. left888 is the first output pixel of
// the pair, right888 the second. Both DS80 (two different source pixels) and the
// CRT aperture grille (same pixel, dimmed twin) go through here.
//
// DC balance is the load-bearing part, and the two cases are NOT interchangeable:
//
//  * left == right — both characters come from tmds_balanced_pair(), which picks
//    legal TMDS words whose one-counts sum to 10, so the pair leaves NO running
//    disparity behind. See HDMI_TMDS_BALANCED_PAIR below for why that matters and
//    what it replaced.
//    The pairing it replaced, kept under -DHDMI_TMDS_BALANCED_PAIR=0: the second
//    character is the opposite-disparity variant of the first — flip TMDS data
//    bits D0-7 AND the inversion flag D9 (keep D8). An even older mask
//    (0x0003ffffffffffff) flipped only D0-7, producing characters outside the
//    legal TMDS code set: DVI sinks decode them anyway (±1 LSB colour error), but
//    strict HDMI-mode receivers classify every character and reject the video
//    period — black screen with working Data Island audio. Serialized layout:
//    symbol bit b occupies bits [6b+2(b>=5) .. +5], so D0-7 = bits 0..49,
//    D9 = bits 56..61.
//
//  * left != right — that shortcut no longer applies and each channel needs its
//    OWN complement decision: complement the right pixel's data bits 0-7 when the
//    two halves have same-sign disparity on that channel. Channels with
//    opposite-sign disparity are already balanced. A single combined decision
//    would leave R and G at ±16 for e.g. bright-red (+8,-8,-8) next to
//    bright-green (-8,+8,-8), and drops sync.
//
// Residual balance of the different-colour case is NOT free: worst
// |disp(left) + disp(right')| is 8, and 8 is not a property of the rule —
// minimising over {R, R^0xFF, R^0x2FF, R^0x200} gives the same 8, because when the
// right character is already DC-balanced no complement can cancel an unbalanced
// left one. hw 2026-07-31: an aperture grille built on a plain multiplier hit that
// case at channel value 255 (grille levels 1-2) and DROPPED SYNC on an HDMI
// monitor while a capture card — DVI-lenient — showed it fine. The caller must
// therefore choose right888 from values that balance; see hdmi_crt_dim_lut.
static __attribute__((unused)) int hdmi_tmds_disp(uint v) { return (int)__builtin_popcount(v & 0x3FF) * 2 - 10; }

// Residual of the pair (l, r) under the exact complement rule used below. Callers
// use this to pick a right-hand value that balances instead of hoping one does.
static __attribute__((unused)) int hdmi_pair_residual(uint8_t l, uint8_t r) {
    const uint L = tmds_encoder(l), R = tmds_encoder(r);
    const int dL = hdmi_tmds_disp(L);
    return dL + hdmi_tmds_disp(R ^ ((dL * hdmi_tmds_disp(R) >= 0) ? 0xFF : 0));
}

// ============================================================
// TMDS level clamp (HDMI_TMDS_LEVEL_CLAMP)
//
// Balance is not the only thing that decides how kind a pixel pair is to a
// receiver. Two more properties of the emitted 20 bits matter:
//   swing   peak |running disparity| inside the pair — the baseline wander the
//           sink's DC restore has to follow
//   run     longest stretch of identical bits, counted over TWO periods because
//           the pair repeats across a run of same-coloured pixels (the wrap can
//           be the worst spot) — how long the CDR coasts without an edge
//
// Measured over all 256 values of the identical-colour pair this driver USED to
// emit (A = tmds_encoder(v), B = A ^ 0x2FF — the left == right case in
// hdmi_write_pair, now HDMI_TMDS_BALANCED_PAIR's #else branch; the numbers below
// belong to THAT pair construction, and the grille's left != right path still
// uses it): mean swing 4.33 / worst 9, mean run 5.55 / worst 11. The worst
// values are 0x01/0xFE (9, 11) followed by 0x00/0xFF (8, 10) — i.e. black and full
// brightness, which is most of a ZX screen, and exactly what a uniform fill
// repeats for a whole line.
//
// CLAMP keeps every channel inside [LO..HI], which moves the black and white ends
// off those worst patterns: worst swing 9 -> 7, worst run 11 -> 10. Costs ~3% of
// black level and ~4% of white (0x00 -> 0x08, 0xFF -> 0xF6) — the price of a stable
// link on a marginal receiver. hw-confirmed 2026-08-06 (pico-speccy + capture card,
// together with HDMI_SOFT_CLK); ported from pico-spec 43ea8c8, where it is
// confirmed on m1p1 + Samsung S27AG300N (yellow streaks over a white screen and a
// coloured left-edge column both gone).
//
// WHAT WAS TRIED AND REMOVED — HDMI_TMDS_LEVEL_SNAP (2026-08-06). pico-spec pairs
// CLAMP with a "snap": nudge each channel by ≤2 codes to the neighbour with the
// lowest (swing, run). On paper it is the bigger win of the two — measured here,
// mean swing 4.33 -> 3.44, ZX worst run 10 -> 6, Gigascreen worst swing 7 -> 5 —
// and the level shift is ≤2 codes, invisible. On hardware it broke the new UI both
// ways it was built:
//   * per-channel (pico-spec's form): each channel snaps independently and by a
//     different amount, so neutral greys pick up a cast (C_BG 0x0F1218 ->
//     0x101316 is R+1 G+1 B-2). It also quantises hard — 154 of the 255 steps
//     collapse, 0x1A..0x1E all become 0x1C. src/ui's palette is 16 closely-spaced
//     neutral greys, the one thing in this firmware that cannot absorb either.
//   * spread-aware (a shared offset for near-neutral colours, per-channel for
//     saturated ones): measured hue drift 0 on every near-neutral colour of every
//     palette this firmware installs, keeping nearly all of the signal win. The UI
//     was STILL broken on hw — and not as a colour fault: entering the menu left
//     the guest frame on screen with noise in vertical bands, i.e. the menu never
//     painted. No mechanism was found by which a legal 8-bit level value per
//     channel could do that (the pair construction, the palette indices and
//     palette[]/VGA all stay identical), so the cause is unexplained and was NOT
//     colour.
// Removed rather than left switchable: an option that breaks the menu for reasons
// nobody understands is worse than the signal margin it buys. Reinstate only with
// that mechanism in hand — the maths is in git history (this file, 2026-08-06), and
// re-measure it, because those numbers belong to THIS pair construction.
//
// Applies to the HDMI TMDS words ONLY: graphics_set_palette stores palette[] and
// updates the VGA LUT before this runs, so VGA output and the OSD's own colour
// logic see the exact colour. The CRT grille taps are derived from the clamped
// value and keep their own residual balancing (hdmi_crt_tap / hdmi_balanced_near
// are NOT re-clamped), so the grille loses none of its depth. Sync, porch and
// Data Island slots never come through here — they are written as raw code words.
#ifndef HDMI_TMDS_LEVEL_CLAMP
#define HDMI_TMDS_LEVEL_CLAMP 1
#endif
#define HDMI_TMDS_LEVEL_LO      0x08
#define HDMI_TMDS_LEVEL_HI      0xF6

#if HDMI_TMDS_LEVEL_CLAMP
static inline uint8_t hdmi_tmds_level(uint32_t v) {
    return (v < HDMI_TMDS_LEVEL_LO) ? HDMI_TMDS_LEVEL_LO
         : ((v > HDMI_TMDS_LEVEL_HI) ? HDMI_TMDS_LEVEL_HI : (uint8_t)v);
}

// Condition a whole RGB888 colour on its way into the TMDS encoder.
static inline uint32_t hdmi_tmds_level888(uint32_t c) {
    return ((uint32_t)hdmi_tmds_level((c >> 16) & 0xff) << 16)
         | ((uint32_t)hdmi_tmds_level((c >>  8) & 0xff) <<  8)
         |  (uint32_t)hdmi_tmds_level( c        & 0xff);
}
#else
static inline uint32_t hdmi_tmds_level888(uint32_t c) { return c; }
#endif

// ============================================================
// DC-balanced pair for the identical-colour case (HDMI_TMDS_BALANCED_PAIR)
//
// Ported from pico-spec 1.2.30, where it is hw-confirmed on m1p1 + Samsung
// S27AG300N (it is the fix for yellow horizontal streaks over a white screen and
// a coloured column at the left edge; a more tolerant NEC panel never showed
// either). It replaces the "second character = first with D0-7 and D9 flipped"
// pairing below, which is NEVER DC balanced: those two characters' one-counts add
// up to 9 or 11, never 10, so every doubled pixel leaves ±2 of running disparity
// behind — +2 for the 128 byte values the encoder XOR-codes, -2 for the 128 it
// XNOR-codes. Uniform content drifts by ±640 per 320-byte line, and because the
// drift is content-dependent it steps from line to line; a receiver with a slow
// DC-restore loop walks its slicing threshold off and the channel with the least
// margin starts making bit errors.
//
// Fix: pick the two characters as legal TMDS words whose one-counts add up to
// exactly 10. A single byte value cannot always do that (its two legal
// characters add up to 9 or 11), so the SECOND character may carry v±1 —
// verified over all 256 values that ±1 always suffices, and one LSB on every
// other pixel of a doubled pair is invisible. The first character always carries
// v exactly.
//
// Second benefit, specific to this encoder: tmds_encoder() emits {D9=1, D8=0,
// q_m} for the 128 XNOR-coded (bright) values. That IS a legal code word — but
// it is the legal word for the neighbouring level: a receiver inverts the data
// bits because D9 is set, and the XNOR chain then reproduces v with bit 0
// flipped. So the old FIRST character carries a systematic 1-LSB error on half
// the palette (measured, 128/256 values). tmds_qm/tmds_rep below build the
// characters from the value itself, and the first one always decodes to exactly
// v.
//
// Scope: the IDENTICAL-colour case only, which is every palette slot whenever
// the CRT aperture grille is off (the default). With the grille on, left != right
// and the pair falls through to the per-channel complement rule below, which has
// its own balancing story (hdmi_balanced_near / hdmi_crt_dim_lut) — pico-spec has
// no grille and therefore no such path.
//
// NOT ported with it: pico-spec's HDMI_TMDS_LEVEL_SNAP. That one was tried here
// and removed for breaking the nm:: UI on hardware — see the LEVEL_CLAMP comment
// above. This is a different mechanism (it never moves the FIRST character's
// value, and the second moves by at most one code), and CLAMP still runs upstream
// in hdmi_emit_slot, so the value arriving here is already conditioned.
//
// The Spectrum Next branch independently hit the SAME defect this replaces — an
// olive striped NextZXOS backdrop from the G3R3B2 colour cube's mid-level channel
// values (0x6D/0xB6/0xAA) while XOR-class legacy ZX values stayed clean (hw
// 2026-08-03) — and fixed it with a full reference-DVI two-character encoder
// (tmds_ref_pair). That work predates this file's balanced pair and was dropped
// at the merge: the systematic 1-LSB error on the 128 XNOR-coded values is
// exactly what tmds_qm/tmds_rep remove, so the two fixes have one root cause.
// Recheck that backdrop on hardware; if it stripes again, the reference encoder
// is in git history at 0e59c36.
//
// Build with -DHDMI_TMDS_BALANCED_PAIR=0 to A/B against the old pairing.
#ifndef HDMI_TMDS_BALANCED_PAIR
#define HDMI_TMDS_BALANCED_PAIR 1
#endif

#if HDMI_TMDS_BALANCED_PAIR
#include "tmds_pair.h"
#endif // HDMI_TMDS_BALANCED_PAIR

#if HDMI_EXPANDER
// Two XRGB8888 pixels per palette slot; the hardware encodes them, so there is no
// pairing and no disparity to balance (0x00RRGGBB is exactly the field layout
// hdmi_hstx.c programs into EXPAND_TMDS).
//
// The LEVEL CLAMP DOES apply, and it is applied HERE so that every writer of the
// pages gets it (hdmi_emit_slot, the page rebuilds, the DS80/GMX/Timex pair tables,
// the CRT taps — which the PIO path deliberately leaves unclamped because its pair
// construction balances them itself; the hardware encoder has no such help). The
// first expander build shipped without it, on the reasoning above ("the hardware
// encodes them"), and that is the one thing the RAW back-end — same pads, same
// clock, same island words, same ISR cadence — did differently from it: RAW's
// video symbols were clamped and pair-balanced, the expander's were the encoder's
// own for 0x00/0xFF, i.e. the ±8 disparity swing / run-8 patterns the clamp exists
// to keep off THIS board's marginal receivers (see the LEVEL_CLAMP comment). A ZX
// screen is mostly black and white, so the link ran at its worst case for whole
// lines; audio islands sitting in that stream take the bit errors, fail their
// BCH, and the sink mutes and re-locks (~300 ms of every 550 ms on the capture
// card, "distorted" on a TV that conceals instead) while every source-side
// counter stays clean. hw 2026-09-23, PCp2.
static inline void hdmi_write_pair(hdmi_word_t *ccw, uint8_t slot, uint32_t left888, uint32_t right888) {
    ccw[HDMI_PX_IX(slot, 0)] = hdmi_tmds_level888(left888  & 0x00ffffffu);
    ccw[HDMI_PX_IX(slot, 1)] = hdmi_tmds_level888(right888 & 0x00ffffffu);
}
#else
#if HDMI_TMDS_BALANCED_PAIR
// tmds_balanced_pair() is a SEARCH — three candidate levels x four
// representations, each scored by a 40-step run walk — i.e. ~1000 operations per
// channel, ~20k cycles per palette slot with both pages. Written once per boot
// that is nothing; written 184 slots at a time it is 7-14 ms on core0, which is
// how a TS-Conf 256c palette flush (ts256ProgramBank, every held re-index) ran
// PAST the vertical blanking it was scheduled into: the beam reached the top of
// the re-rendered picture with half the slots still holding the previous
// palette — a "negative" frame at every palette change (TGV / ppal / keft, hw
// 2026-09-30; `flush=7..14 ms` on the [TSPAL] rel: line, blanking ~6 ms). The
// pair depends on the 8-bit level alone, so it is memoised per level: 1 KB +
// 32 B of .bss, filled lazily, ~30 cycles per channel afterwards.
static uint16_t hdmi_bal_a[256], hdmi_bal_b[256];
static uint32_t hdmi_bal_valid[8];
static inline void hdmi_balanced_pair_lut(uint8_t v, uint16_t *a, uint16_t *b) {
    const uint32_t bit = 1u << (v & 31);
    if (!(hdmi_bal_valid[v >> 5] & bit)) {
        tmds_balanced_pair(v, &hdmi_bal_a[v], &hdmi_bal_b[v]);
        hdmi_bal_valid[v >> 5] |= bit;
    }
    *a = hdmi_bal_a[v]; *b = hdmi_bal_b[v];
}
#endif
// Same for the plain encoder (the CRT-tap pages, where left != right): a bit walk
// per channel, memoised into 512 B.
static uint16_t hdmi_enc_lut[256];
static uint32_t hdmi_enc_valid[8];
static inline uint16_t tmds_encoder_lut(uint8_t v) {
    const uint32_t bit = 1u << (v & 31);
    if (!(hdmi_enc_valid[v >> 5] & bit)) { hdmi_enc_lut[v] = (uint16_t)tmds_encoder(v); hdmi_enc_valid[v >> 5] |= bit; }
    return hdmi_enc_lut[v];
}
static void hdmi_write_pair(hdmi_word_t *ccw, uint8_t slot, uint32_t left888, uint32_t right888) {
    if (((left888 ^ right888) & 0x00ffffff) == 0) {
#if HDMI_TMDS_BALANCED_PAIR
        uint16_t rA, rB, gA, gB, bA, bB;
        hdmi_balanced_pair_lut((left888 >> 16) & 0xff, &rA, &rB);
        hdmi_balanced_pair_lut((left888 >>  8) & 0xff, &gA, &gB);
        hdmi_balanced_pair_lut( left888        & 0xff, &bA, &bB);
        ccw[HDMI_SLOT_IX(slot, 0)] = get_ser_diff_data(rA, gA, bA);
        ccw[HDMI_SLOT_IX(slot, 1)] = get_ser_diff_data(rB, gB, bB);
#else
        ccw[HDMI_SLOT_IX(slot, 0)] = get_ser_diff_data(tmds_encoder((left888 >> 16) & 0xff),
                                               tmds_encoder((left888 >>  8) & 0xff),
                                               tmds_encoder( left888        & 0xff));
        ccw[HDMI_SLOT_IX(slot, 1)] = ccw[HDMI_SLOT_IX(slot, 0)] ^ HDMI_PAIR_FLIP_MASK;
#endif
        return;
    }

    const uint R_l = tmds_encoder_lut((left888 >> 16) & 0xff);
    const uint G_l = tmds_encoder_lut((left888 >>  8) & 0xff);
    const uint B_l = tmds_encoder_lut( left888        & 0xff);
    ccw[HDMI_SLOT_IX(slot, 0)] = get_ser_diff_data(R_l, G_l, B_l);

    const uint R_r = tmds_encoder_lut((right888 >> 16) & 0xff);
    const uint G_r = tmds_encoder_lut((right888 >>  8) & 0xff);
    const uint B_r = tmds_encoder_lut( right888        & 0xff);
    ccw[HDMI_SLOT_IX(slot, 1)] = get_ser_diff_data(
        R_r ^ ((hdmi_tmds_disp(R_l) * hdmi_tmds_disp(R_r) >= 0) ? 0xFF : 0),
        G_r ^ ((hdmi_tmds_disp(G_l) * hdmi_tmds_disp(G_r) >= 0) ? 0xFF : 0),
        B_r ^ ((hdmi_tmds_disp(B_l) * hdmi_tmds_disp(B_r) >= 0) ? 0xFF : 0));
}
#endif // !HDMI_EXPANDER

// CRT mask. Each palette index owns two output pixels, and the conv PIO resolves
// even/odd source pixels through two different palette pages — so the mask profile
// spans FOUR output pixels with four independent levels, at zero scanout cost:
//
//   output x:      0        1        2        3        (repeats)
//   page:        A.left   A.right  B.left   B.right
//   tap:           0        1        2        3
//
// Profile is a raised cosine centred on tap 0: [1, (1+lo)/2, lo, (1+lo)/2]. A hard
// two-level period-2 grille (what this was first) reads as a wire mesh; a soft
// four-level profile reads as vertical phosphor stripes, which is what a real tube
// does and what the eye accepts. Numerators are /256 code-value fractions.
// Levels 4..6 are the same machinery at PITCH 2: taps 2/3 repeat taps 0/1, so both
// palette pages come out identical and the profile is a plain two-column grille.
// Kept as separate levels because a pitch-2 pattern beats much harder against a
// display's own upscaler — that moire IS the slow left-to-right envelope a real
// tube's phosphor pitch produces, and on a non-integer-scaling monitor it reads
// more natural than the mathematically nicer pitch-4 profile.
#define HDMI_CRT_LEVELS 7
static const uint16_t hdmi_crt_mask[HDMI_CRT_LEVELS][4] = {
    { 256, 256, 256, 256 },   // 0 Off
    { 256, 228, 200, 228 },   // 1 Soft    pitch 4, lo = 0.78
    { 256, 207, 159, 207 },   // 2 Medium  pitch 4, lo = 0.62
    { 256, 186, 115, 186 },   // 3 Strong  pitch 4, lo = 0.45
    { 256, 171, 256, 171 },   // 4 Grille soft  pitch 2, 2/3
    { 256, 148, 256, 148 },   // 5 Grille med   pitch 2
    { 256, 128, 256, 128 },   // 6 Grille hard  pitch 2, 1/2
};
static uint8_t hdmi_crt_level = 0;

// Per-channel dimmed values, DC-BALANCED BY CONSTRUCTION rather than by luck.
//
// hw 2026-07-31: a plain (v * num) >> 8 multiplier dropped sync on an HDMI monitor
// (a capture card, being DVI-lenient, showed it fine) because some ideal values —
// notably 255 — leave the pair at |residual| 8, which drifts the running disparity
// 4x faster than anything that already ships. So each pair's RIGHT value is the
// nearest one whose residual is within ±2, the bound the identical-colour twin has
// by construction. Balancing is per PAIR, so tap 1 is balanced against tap 0 (the
// colour itself) and tap 3 against tap 2 — tap 2, being a pair's left pixel, is its
// own reference and takes the plain target.
//
// Measured: such a value always exists within ~12 code units of the ideal (≈4.5%
// brightness, invisible on a mask column) for all 256 values at every level.
// 768 B of BSS, rebuilt only on a level change.
#define HDMI_CRT_DIM_SEARCH 16
static uint8_t hdmi_crt_tap1[256];   // page A right — balanced against v
static uint8_t hdmi_crt_tap2[256];   // page B left  — plain target, own reference
static uint8_t hdmi_crt_tap3[256];   // page B right — balanced against tap 2
static uint8_t hdmi_crt_lut_level = 0xFF;

// Nearest value to `target` whose pair residual against `ref` is within ±2.
static __attribute__((unused)) uint8_t hdmi_balanced_near(uint8_t ref, int target) {
    int r = hdmi_pair_residual(ref, (uint8_t)target);
    int best_d = target, best_res = r < 0 ? -r : r;
    for (int rad = 1; rad <= HDMI_CRT_DIM_SEARCH && best_res > 2; rad++) {
        for (int sg = -1; sg <= 1; sg += 2) {
            const int d = target + sg * rad;
            if (d < 0 || d > 255) continue;
            r = hdmi_pair_residual(ref, (uint8_t)d);
            if (r < 0) r = -r;
            if (r < best_res) { best_res = r; best_d = d; }
            if (best_res <= 2) break;
        }
    }
    return (uint8_t)best_d;
}

static void hdmi_build_crt_dim_lut(uint8_t level) {
    if (hdmi_crt_lut_level == level) return;
    hdmi_crt_lut_level = level;
    const uint16_t *m = hdmi_crt_mask[level < HDMI_CRT_LEVELS ? level : 0];
    for (int v = 0; v < 256; v++) {
#if HDMI_EXPANDER
        // Hardware TMDS keeps the running disparity itself: the taps are the plain
        // targets, exact to the code unit.
        hdmi_crt_tap1[v] = (uint8_t)(((uint32_t)v * m[1]) >> 8);
        hdmi_crt_tap2[v] = (uint8_t)(((uint32_t)v * m[2]) >> 8);
        hdmi_crt_tap3[v] = (uint8_t)(((uint32_t)v * m[3]) >> 8);
#else
        hdmi_crt_tap1[v] = hdmi_balanced_near((uint8_t)v, (int)(((uint32_t)v * m[1]) >> 8));
        hdmi_crt_tap2[v] = (uint8_t)(((uint32_t)v * m[2]) >> 8);
        hdmi_crt_tap3[v] = hdmi_balanced_near(hdmi_crt_tap2[v], (int)(((uint32_t)v * m[3]) >> 8));
#endif
    }
}

// Apply mask tap 1/2/3 to a whole RGB888 colour. Tap 0 is the colour itself.
static inline uint32_t hdmi_crt_tap(uint32_t c, const uint8_t *lut) {
    if (!hdmi_crt_level) return c;
    return ((uint32_t)lut[(c >> 16) & 0xff] << 16)
         | ((uint32_t)lut[(c >>  8) & 0xff] <<  8)
         |  (uint32_t)lut[ c        & 0xff];
}

// The grille applies to EVERY colour slot, the OSD's own palette (152..167)
// included. It was exempted at first so menu text would stay unstriped, but a
// display-level mask that skips part of the screen is not one: with the OSD
// exempt, selecting a level in the fullscreen menu showed no change at all until
// the menu closed, while Scanlines — which dims physical lines — previewed
// immediately. Same reason a real CRT's mask covers the whole tube.
// Sync/Data-Island/border slots are structural and are filtered out separately.

// True when index i owns a writable palette pair. Every index does, on both
// back-ends: sync, preambles, guard bands, the Data Islands and the scanline grey are
// command-list words on the HSTX expander (hdmi_tmds_line.h) and slots of the control
// page on the PIO path (hdmi_conv_prog.h, 2026-12-18; until then 240..254 and, with
// audio, 184..199 + 216..239 were structure here). Kept as the one place to say so.
static inline bool hdmi_palette_slot_writable(uint8_t i) {
    (void)i;
    return true;
}

// Write one palette index's TMDS pair, applying the aperture grille.
// Re-derive palette page B's colour slots from palette[], leaving page A alone.
// Used on DS80 exit: page A comes back from conv_color_std_snapshot, and rebuilding
// page B this way avoids growing that snapshot by another 4 KB — which would make
// DS80 refuse to start on the ~10 KB-heap m1p2 Profi. Page B's structural slots are
// never touched by DS80 (pair_lut excludes the sync range).
static void hdmi_rebuild_page_b(void);

#if !HDMI_EXPANDER
// The scanline grey: a control slot, both pixels of it (no grille on a dimmed line).
static void hdmi_scanline_gray_write(void) {
    const uint32_t c = hdmi_tmds_level888(hdmi_scanline_gray());
    hdmi_write_pair(HDMI_CTL, IDX_SCANLINE, c, c);
}
// The static scanline line: dark gray content + valid HDMI sync, played by the DMA
// directly on every scanline-affected line (no per-line rendering in the IRQ). The
// grey is a CONTROL slot (IDX_SCANLINE), so the whole line is control records: a
// blanking line's layout with grey where the picture is. Allocated on first use.
// `rebuild`: the DMA chain is stopped (hdmi_init) — otherwise an existing line is
// left alone, it may be playing and its headers must not flicker.
// false: no layout for this mode, an x3 mode, or no heap.
static bool hdmi_scanline_prepare(bool rebuild) {
    if (!hdmi_cv_ok || hdmi_x3_on) return false;
    uint8_t *b = hdmi_scanline_buf;
    if (b && !rebuild) return true;
    if (!b) {
        extern void* tryMalloc(size_t n);
        b = (uint8_t *)tryMalloc(HDMI_STREAM_WORDS * 4);
        if (!b) { printf("hdmi: no heap for the scanline line - scanlines off\n"); return false; }
    }
    const struct video_mode_t *m = &hdmi_isr_mode;
    uint8_t *sl = b + 2;
    const int hs = m->h_sync_bytes, bp = m->h_bp_bytes, sw = m->screen_width;
    nf_memset(sl, BASE_HDMI_CTRL_INX, hdmi_cv_L.len);
    nf_memset(sl + 1, BASE_HDMI_CTRL_INX + 1, hs);                                        // hsync
    for (int i = 0; i < sw; i++) sl[hdmi_cv_boff((uint)(hs + bp + i))] = IDX_SCANLINE;    // dark gray content
    if (hdmi_audio_enabled) {
        // HDMI (audio) mode: active lines need video preamble + guard band
        for (int i = 0; i < 4; i++) sl[1 + hs + bp - 5 + i] = IDX_VIDEO_PREAMBLE;
        sl[1 + hs + bp - 1] = IDX_VIDEO_GUARD;
    }
    hdmi_cv_stamp(sl, false);
    hdmi_scanline_buf = b;
    DMA_BUF_ADDR[2] = (uint32_t *)sl;
    __dmb();
    return true;
}
#endif

static inline void hdmi_emit_slot(uint8_t i, uint32_t c) {
    // Level conditioning happens HERE, not in graphics_set_palette: palette[] and
    // the VGA LUT must keep the exact colour (see hdmi_tmds_level888).
    c = hdmi_tmds_level888(c);
    hdmi_write_pair(HDMI_PAGE_A, i, c,
                    hdmi_crt_tap(c, hdmi_crt_tap1));
    hdmi_write_pair(HDMI_PAGE_B, i, hdmi_crt_tap(c, hdmi_crt_tap2),
                    hdmi_crt_tap(c, hdmi_crt_tap3));
#if !HDMI_EXPANDER
    if (hdmi_x3_on) {
        hdmi_x3_mirror(i);
        if (i == 255) hdmi_x3_edge();   // the background lives in two control slots too
    }
#endif
}

// The x3 modes (1280x720 / 1440x576 / 1024x768 x3 on the PIO path) scan out of their
// own palette page, a mirror of page A. Every writer that fills page A directly —
// the DS80/GMX/ATM/TS-TEXT/Timex pair tables and their restore — must re-mirror,
// or those modes keep showing the previous table (only the plain ZX palette, which
// goes through hdmi_emit_slot, used to reach them).
static void hdmi_x3_resync(bool pairs) {
    (void)pairs;
#if !HDMI_EXPANDER
    hdmi_x3_pairs = pairs;
    if (!hdmi_x3_on) return;
    for (int i = 0; i < 256; i++) hdmi_x3_mirror((uint)i);
    hdmi_x3_edge();
#endif
}

#if ELM_PALW
// eLeMeNt HGFX palette probe (CMake ELM_PALW, test builds only): a write into a slot
// HGFX owns from anybody but VIDEO::elmPaletteSet is queued with its caller, and
// hdmi_palw_verify() tells whether a slot's TMDS words still encode palette[].
volatile uint32_t g_palw_own[8];        // slots HGFX owns (ElmHgfx sets them)
volatile uint8_t g_palw_elm;            // VIDEO::elmPaletteSet is writing
typedef struct { uint8_t slot; uint32_t was, c, ra; } palw_ev_t;
palw_ev_t g_palw_ev[16];
volatile uint32_t g_palw_n;
static void __attribute__((noinline)) palw_note(uint8_t i, uint32_t c, uint32_t ra) {
    const uint32_t n = g_palw_n++;
    if (n < 16) { g_palw_ev[n].slot = i; g_palw_ev[n].was = palette[i]; g_palw_ev[n].c = c; g_palw_ev[n].ra = ra; }
}
uint32_t hdmi_palw_rgb(uint8_t i) { return palette[i]; }
// 1: page A of slot i does not encode palette[i]. The words are put back as they were,
// so the probe never repairs what it is looking for.
int hdmi_palw_verify(uint8_t i) {
#if HDMI_EXPANDER
    (void)i; return 0;
#else
    if (!conv_color || profi_ds80_active || !hdmi_palette_slot_writable(i)) return 0;
    hdmi_word_t *a = HDMI_PAGE_A, *b = HDMI_PAGE_B;
    const hdmi_word_t a0 = a[HDMI_SLOT_IX(i, 0)], a1 = a[HDMI_SLOT_IX(i, 1)];
    const hdmi_word_t b0 = b[HDMI_SLOT_IX(i, 0)], b1 = b[HDMI_SLOT_IX(i, 1)];
    hdmi_emit_slot(i, palette[i]);
    const int bad = a[HDMI_SLOT_IX(i, 0)] != a0 || a[HDMI_SLOT_IX(i, 1)] != a1;
    a[HDMI_SLOT_IX(i, 0)] = a0; a[HDMI_SLOT_IX(i, 1)] = a1;
    b[HDMI_SLOT_IX(i, 0)] = b0; b[HDMI_SLOT_IX(i, 1)] = b1;
    return bad;
#endif
}
#endif

void graphics_set_palette(uint8_t i, uint32_t color888) {
#if ELM_PALW
    if (!g_palw_elm && ((g_palw_own[i >> 5] >> (i & 31)) & 1) && palette[i] != (color888 & 0x00ffffff))
        palw_note(i, color888 & 0x00ffffff, (uint32_t)__builtin_return_address(0));
#endif
    palette[i] = color888 & 0x00ffffff;

#ifdef VGA_HDMI
    // Update VGA palette LUT in parallel
    vga_set_palette_entry(i, color888);
#endif

    if (!hdmi_palette_slot_writable(i)) return; //не записываем "служебные" цвета

    // conv_color is NULL on VGA boots (allocated only for HDMI, see
    // graphics_init_hdmi) — the parallel vga_set_palette_entry() above already
    // updated the live VGA LUT, so there is nothing more to do here.
    if (!conv_color) return;
    // Grille applies here rather than only in a one-shot walk because ULA+ rewrites
    // palette entries at runtime from the emulation path (applyUlaPlusPalette) —
    // a walk-only design would silently un-grille every entry the guest touches.
    hdmi_emit_slot(i, color888 & 0x00ffffff);
};

static void hdmi_rebuild_page_b(void) {
    if (!conv_color) return;
    hdmi_word_t *ccb = HDMI_PAGE_B;
    for (int i = 0; i < 256; i++) {
        if (!hdmi_palette_slot_writable((uint8_t)i)) continue;
        // Same conditioning as hdmi_emit_slot — page B must not diverge from page A.
        const uint32_t c = hdmi_tmds_level888(palette[i]);
        hdmi_write_pair(ccb, (uint8_t)i, hdmi_crt_tap(c, hdmi_crt_tap2),
                                         hdmi_crt_tap(c, hdmi_crt_tap3));
    }
}

// The page-A twin of the above, and the reason the ~5 KB snapshot is OPTIONAL:
// palette[] describes exactly the slots hdmi_palette_slot_writable() allows, so
// both pages can be re-derived from it and the structural slots (sync, border,
// the Data-Island range while audio is live) are skipped by both — which is
// precisely what the snapshot restore below skips as well. With the snapshot
// mandatory, DS80/TEXT REFUSED TO START on a thin heap (720x576 + TS-Conf), and
// a TS-Conf frame that mixes a TEXT band with graphics then lost the whole band.
static void hdmi_rebuild_page_a(void) {
    if (!conv_color) return;
    hdmi_word_t *cca = HDMI_PAGE_A;
    for (int i = 0; i < 256; i++) {
        if (!hdmi_palette_slot_writable((uint8_t)i)) continue;
        const uint32_t c = hdmi_tmds_level888(palette[i]);
        hdmi_write_pair(cca, (uint8_t)i, c, hdmi_crt_tap(c, hdmi_crt_tap1));
    }
}

#define RGB888(r, g, b) ((r<<16) | (g << 8 ) | b )

// Profi DS80 "packed nibble" mode:
//   Normally conv_color[i*2] and conv_color[i*2+1] hold TMDS for one palette
//   index, so 1 fb byte → 2 identical HDMI pixels (hardware doubling).
//
//   In DS80 mode we switch PIO X register to a *separate* conv_color_ds80
//   buffer where entries 0..255 are encoded as packed pairs: each fb byte 'b'
//   yields 2 different HDMI pixels (high nibble = left, low = right).
//   Entries 220..244 (HDMI sync/control) are mirrored from conv_color so the
//   HDMI stream stays well-formed.
//
//   The switch happens at vsync time (HDMI ISR honors a pending flag) so we
//   never tear scanout mid-frame.
extern volatile bool profi_ds80_active; // defined in vga.c, shared with VGA path

// Profi DS80 packed-pair palette setup.
// active=true:
//   - Snapshot the current conv_color (for full restore on disable, including audio/sync).
//   - For every (ink,paper) pair encoded in pair_lut[ink*16+paper], write
//     conv_color[slot] = (TMDS(palette[ink]), TMDS(palette[paper])).
//     pair_lut never references sync slots 240-244 or border 255; with HDMI
//     audio on it also avoids the Data Island indices 184-199/216-239
//     (init_profi_pair_lookup, Video.cpp) — islands keep running through DS80.
//   - Explicitly set slot 255 = (TMDS(black), TMDS(black)) so HDMI border fill is black.
// active=false: restore from snapshot (skipping live DI slots, see below).
// Idempotent in both directions.
void hdmi_set_profi_ds80_mode(bool active,
                               const uint32_t *palette16_rgb888,
                               const uint8_t  *pair_lut) {
    // active=true with palette args: activate OR refresh palette (no early-return)
    // active=true without args: skip
    // active=false: deactivate (skip if already inactive)
    if (active && (!palette16_rgb888 || !pair_lut)) return;
    if (!active && !profi_ds80_active) return;
    // The row palette owns the two pages; a whole-table write takes them back.
    if (hdmi_lpal_on) hdmi_lpal_enable(false, NULL, NULL, 0);
    if (active) {
        for (int i = 0; i < 16; i++) hdmi_lp_pal_last[i] = palette16_rgb888[i] & 0x00ffffff;
        hdmi_lp_pair_lut = pair_lut;
    } else {
        hdmi_lp_pair_lut = NULL;
    }

    if (active) {
        // Snapshot only on first activation, not on refresh
        if (!profi_ds80_active) {
            // Lazily allocate the ~5 KB snapshot now (freed again on DS80 disable).
            // If it fails, refuse to enter DS80 (stay in std mode) rather than crash
            // or leave no way to restore — degraded but safe.
            //
            // tryMalloc (src/app/TryAlloc.h), NOT malloc: pico_malloc PANICS on NULL, so
            // the refusal below was dead code — TS-BIOS Setup (TEXT mode, this pair
            // driver) on 576p + TS-Conf + NeoGS took the firmware down with
            // "*** PANIC *** Out of memory" out of tsVideoApplyPending (hw 2026-09-14).
            extern void* tryMalloc(size_t n);
            extern size_t getLargestAllocatable(void);
            // ...and on a THIN heap it is not even attempted: it is a speed-up of the
            // exit path, and 5 KB taken while a Next 640 pair frame is on was what
            // left F5 no room at 720x576 (hw 2026-10-11, PANIC Out of memory).
            if (!conv_color_std_snapshot
                && getLargestAllocatable() >= HDMI_SNAP_WORDS * sizeof(uint32_t) + 16384)
                conv_color_std_snapshot = (uint32_t *) tryMalloc(HDMI_SNAP_WORDS * sizeof(uint32_t));
            // No snapshot is no longer a refusal: the exit path re-derives page A
            // from palette[] exactly as it already does page B. Refusing instead
            // cost the TEXT band of a mixed TS-Conf frame at 720x576, where the
            // heap is a few KB (hw 2026-09-17) — and it was STICKY, because
            // Video.cpp latches the refusal until the guest leaves TEXT.
            if (conv_color_std_snapshot) {
                for (int i = 0; i < HDMI_SNAP_WORDS; i++) conv_color_std_snapshot[i] = HDMI_SNAP_SRC[i];
                conv_color_std_snapshot_valid = true;
            }
        }

#if HDMI_EXPANDER
        // Hardware TMDS: a pair slot is simply (ink colour, paper colour) per page,
        // grille taps applied — no encoding, no per-channel disparity juggling.
        // [pg][p]: page A takes mask taps 0/1, page B taps 2/3; ink is the pair's LEFT
        // tap, paper the RIGHT one — the same assignment as the PIO path.
        uint32_t ink_c[2][16], pap_c[2][16];
        for (int p = 0; p < 16; p++) {
            const uint32_t c = palette16_rgb888[p] & 0x00ffffff;
            ink_c[0][p] = c;                               pap_c[0][p] = hdmi_crt_tap(c, hdmi_crt_tap1);
            ink_c[1][p] = hdmi_crt_tap(c, hdmi_crt_tap2);  pap_c[1][p] = hdmi_crt_tap(c, hdmi_crt_tap3);
        }
        bool written[256] = {};
        for (int pg = 0; pg < 2; pg++) {
            hdmi_word_t *ccp = pg ? HDMI_PAGE_B : HDMI_PAGE_A;
            for (int i = 0; i < 256; i++) written[i] = false;
            for (int ink = 0; ink < 16; ink++) {
                for (int paper = 0; paper < 16; paper++) {
                    const uint8_t slot = pair_lut[ink * 16 + paper];
                    if (written[slot]) continue;       // paper=8 -> 0 merges keep the canonical entry
                    written[slot] = true;
                    hdmi_write_pair(ccp, slot, ink_c[pg][ink], pap_c[pg][paper]);
                }
            }
            hdmi_write_pair(ccp, 255, ink_c[pg][0], ink_c[pg][0]);   // border fill: black
        }
#else
        // Per-channel TMDS values (10-bit) and per-channel disparity (ones×2 - 10).
        // Separate R/G/B disparity is critical: for colors like bright-red (+8,-8,-8)
        // and bright-green (-8,+8,-8), the combined disparity is same-sign (-8×-8=+64)
        // but individual channels need OPPOSITE complement decisions — using a single
        // combined use_compl would leave R and G at ±16, causing sync loss.
        //
        // Ink and paper are encoded separately per palette PAGE so the CRT mask can
        // give each of the four output positions its own level. With the filter off
        // hdmi_crt_tap() is the identity and both pages come out identical, so there
        // is still only one code path.
        //
        // Deliberately NOT routed through hdmi_write_pair(): that would re-encode
        // both colours for each of ~250 slots instead of 16 once, and this runs on
        // every deferred palette apply (a guest animating the Profi palette hits it
        // per frame).
        //
        // [pg][p]: pg 0 = page A (mask taps 0/1), pg 1 = page B (taps 2/3).
        // ink takes the pair's LEFT tap, paper the RIGHT one.
        // Narrow types on purpose (10-bit symbols, disparity -10..+10): with uint/int
        // and the bool tables this was a 2.3 KB frame, and it runs at the bottom of a
        // .pss load from the menu (STKOF on core0, hw 2026-12-15).
        uint16_t R_ink[2][16], G_ink[2][16], B_ink[2][16];
        int8_t disp_R[2][16], disp_G[2][16], disp_B[2][16];
        uint16_t R_pap[2][16], G_pap[2][16], B_pap[2][16];
        int8_t disp_R_p[2][16], disp_G_p[2][16], disp_B_p[2][16];
        hdmi_word_t tmds16_pg[2][16];
        for (int p = 0; p < 16; p++) {
            // Conditioned like every other colour entering the TMDS path — this also
            // covers the (black, black) border slot 255 written from entry 0 below.
            const uint32_t c = hdmi_tmds_level888(palette16_rgb888[p] & 0x00ffffff);
            const uint32_t ink[2]  = { c, hdmi_crt_tap(c, hdmi_crt_tap2) };
            const uint32_t pap[2]  = { hdmi_crt_tap(c, hdmi_crt_tap1),
                                       hdmi_crt_tap(c, hdmi_crt_tap3) };
            for (int pg = 0; pg < 2; pg++) {
                R_ink[pg][p] = tmds_encoder((ink[pg] >> 16) & 0xff);
                G_ink[pg][p] = tmds_encoder((ink[pg] >>  8) & 0xff);
                B_ink[pg][p] = tmds_encoder( ink[pg]        & 0xff);
                tmds16_pg[pg][p] = get_ser_diff_data(R_ink[pg][p], G_ink[pg][p], B_ink[pg][p]);
                disp_R[pg][p] = hdmi_tmds_disp(R_ink[pg][p]);
                disp_G[pg][p] = hdmi_tmds_disp(G_ink[pg][p]);
                disp_B[pg][p] = hdmi_tmds_disp(B_ink[pg][p]);

                R_pap[pg][p] = tmds_encoder((pap[pg] >> 16) & 0xff);
                G_pap[pg][p] = tmds_encoder((pap[pg] >>  8) & 0xff);
                B_pap[pg][p] = tmds_encoder( pap[pg]        & 0xff);
                disp_R_p[pg][p] = hdmi_tmds_disp(R_pap[pg][p]);
                disp_G_p[pg][p] = hdmi_tmds_disp(G_pap[pg][p]);
                disp_B_p[pg][p] = hdmi_tmds_disp(B_pap[pg][p]);
            }
        }
        // Write all unique slots referenced by pair_lut.
        // pixel-0 = ink  (first  HDMI pixel clock of the pair)
        // pixel-1 = paper (second HDMI pixel clock of the pair)
        //
        // DC balance: for each channel independently, complement paper's data bits 0-7
        // (via ^ 0xFF on the 10-bit TMDS value) when ink and paper have same-sign
        // disparity on that channel.  Channels with opposite-sign disparity are already
        // balanced without complementing.  Per-channel decisions are passed to
        // get_ser_diff_data, which assembles the pair word normally.
        //
        // pair_lut normalises paper=8 → paper=0 (bright-black bg = black bg), so
        // (ink, paper=8) shares the slot of (ink, paper=0).  The written[] guard
        // ensures the canonical paper=0 TMDS value is NOT overwritten by paper=8.
        // ink=8 has independent slots (different from ink=0) so palette[8] renders
        // independently; changing palette[8] cannot corrupt black-ink pixels.
        uint32_t written[8];                      // bit per slot
        for (int pg = 0; pg < 2; pg++) {
            hdmi_word_t *ccp = pg ? HDMI_PAGE_B : HDMI_PAGE_A;
            memset(written, 0, sizeof(written));
            for (int ink = 0; ink < 16; ink++) {
                for (int paper = 0; paper < 16; paper++) {
                    uint8_t slot = pair_lut[ink * 16 + paper];
                    // pair_lut guarantees slot is never in sync/border range
                    if (!(written[slot >> 5] & (1u << (slot & 31)))) {
                        written[slot >> 5] |= 1u << (slot & 31);
                        ccp[HDMI_SLOT_IX(slot, 0)] = tmds16_pg[pg][ink];
                        // Per-channel complement: flip data bits 0-7 when same-sign disparity.
                        uint R_p = R_pap[pg][paper] ^ ((disp_R[pg][ink] * disp_R_p[pg][paper] >= 0) ? 0xFF : 0);
                        uint G_p = G_pap[pg][paper] ^ ((disp_G[pg][ink] * disp_G_p[pg][paper] >= 0) ? 0xFF : 0);
                        uint B_p = B_pap[pg][paper] ^ ((disp_B[pg][ink] * disp_B_p[pg][paper] >= 0) ? 0xFF : 0);
                        ccp[HDMI_SLOT_IX(slot, 1)] = get_ser_diff_data(R_p, G_p, B_p);
                    }
                }
            }
            // Slot 255: border fill byte — must be (black, black) in both pages.
            // Black: all channels disp=-8 (same-sign self) → complement all channels.
            ccp[HDMI_SLOT_IX(255, 0)] = tmds16_pg[pg][0];
            ccp[HDMI_SLOT_IX(255, 1)] = get_ser_diff_data(R_ink[pg][0] ^ 0xFF,
                                                 G_ink[pg][0] ^ 0xFF,
                                                 B_ink[pg][0] ^ 0xFF);
        }

#endif // !HDMI_EXPANDER

        // x4 pair -> solid slots (hdmi_pair_solid). A slot shows its FIRST writer in
        // the (ink, paper) walk above (merged pairs keep the canonical entry), so the
        // halves are taken from that writer, and the solid slot of colour c is the one
        // whose first writer is (c, c) — pair_lut's diagonal unless c was merged away.
        if (!hdmi_pair_solid) {
            extern void* tryMalloc(size_t n);
            hdmi_pair_solid = (uint16_t *)tryMalloc(256 * sizeof(uint16_t));
            // Slots outside the pair table (border 255 etc.) stay themselves.
            if (hdmi_pair_solid)
                for (int i = 0; i < 256; i++) hdmi_pair_solid[i] = (uint16_t)(i | i << 8);
        }
        if (hdmi_pair_solid) {
            uint8_t solid[16];
            uint32_t seen[8];                     // bit per slot
            for (int c = 0; c < 16; c++) solid[c] = pair_lut[c * 17];
            for (int pass = 0; pass < 2; pass++) {   // 0: find the solids, 1: fill
                memset(seen, 0, sizeof(seen));
                for (int ink = 0; ink < 16; ink++)
                    for (int paper = 0; paper < 16; paper++) {
                        const uint8_t slot = pair_lut[ink * 16 + paper];
                        if (seen[slot >> 5] & (1u << (slot & 31))) continue;
                        seen[slot >> 5] |= 1u << (slot & 31);
                        if (pass == 0) { if (ink == paper) solid[ink] = slot; }
                        else hdmi_pair_solid[slot] = (uint16_t)(solid[ink] | solid[paper] << 8);
                    }
            }
        }

        hdmi_x3_resync(true);
        __dmb(); // ensure all conv_color writes are visible to core1 before flag is set
        profi_ds80_active = true;
    } else {
        if (!conv_color_std_snapshot_valid || !conv_color_std_snapshot) {
            hdmi_rebuild_page_a();
        } else {
            // (No island or sync slot to step around: on neither back-end do the
            // palette pages hold line structure any more.)
            for (int i = 0; i < HDMI_SNAP_WORDS; i++) HDMI_SNAP_SRC[i] = conv_color_std_snapshot[i];
        }
        hdmi_rebuild_page_b();      // page A restored above; B is re-derived
        hdmi_x3_resync(false);
        profi_ds80_active = false;
        // Release the ~5 KB snapshot while DS80 is off (re-taken on next enable).
        free(conv_color_std_snapshot);
        conv_color_std_snapshot = (uint32_t *) 0;
        conv_color_std_snapshot_valid = false;
    }
}

// ============================================================
// DS80 palette per fb row (docs/ds80-line-palette-plan.md, graphics.h hdmi_lpal_*)
//
// Page A and page B become two whole table sets: row k is shown from set k & 1, and
// while row k-1 is on screen the line ISR writes row k's changed cells into the
// other set. The converter's pixel loop reads ONE page for the whole row: its page
// instruction is replaced by the word dma_chan_pg writes at every line end
// (hdmi_lp_instr, hdmi_conv_prog.h HDMI_CV2_PAGE_AT). Timing, with pixel
// doubling: the buffer rendered on odd line 2k+1 (fb row k) plays on lines 2k+2 and
// 2k+3, so the even ISR at line 2k switches X to row k-1 (starting now) and fills
// set k & 1, which nothing shows until line 2k+2: race-free, and the even ISRs did
// no work before. Sync, porch and island slots are in the control page, out of both sets.
// x3: the two sets of its own block. Off: the CRT grille (pages differ). Scanlines: the
// sets are written by the odd ISRs instead (hdmi_lpal_line).
// ============================================================
#if !HDMI_EXPANDER
typedef struct {
    hdmi_word_t w[3];         // the colour's symbol per channel, packed alone (ch0 = blue)
    int8_t d[3];              // its disparity per channel (sign decides the paper complement)
} hdmi_lp_rec_t;

typedef struct {
    hdmi_word_t bitw[3][10];  // packed word of each symbol bit, per channel (XOR basis)
    hdmi_word_t zero[3];      // packed word of symbol 0, per channel
    hdmi_word_t cmask[3];     // XOR that complements data bits 0..7 of a packed channel
    uint16_t sym[256];        // TMDS symbol of a channel value (level-clamped)
    int8_t dsp[256];          // its disparity
    uint16_t owner[256];      // (ink << 4) | paper that wrote the slot, 0xFFFF = none
    hdmi_lp_rec_t rec[2][16]; // encodings of the colours each set holds
    uint32_t rgb[2][16];      // ... and the colours (raw RGB888)
    uint32_t run[16];         // the palette of the row being prepared
} hdmi_lp_state_t;

volatile bool hdmi_lpal_on = false;
static hdmi_lp_state_t *hdmi_lp = NULL;
static const uint16_t *volatile hdmi_lp_rows = NULL;
static const uint8_t *volatile hdmi_lp_cnt = NULL;
static volatile int hdmi_lp_n = 0;
static uint32_t hdmi_lp_base[2][16];
static volatile uint8_t hdmi_lp_base_ix = 0;
volatile uint32_t hdmi_lp_late_ct = 0;         // rows whose cells did not all fit the line
static uint32_t hdmi_lp_pal_last[16];          // the palette both pages hold (last push)
static const uint8_t *hdmi_lp_pair_lut = NULL;
// Profi 3-bit level -> 8 bits: {0,43,85,128,170,213,255,255} (Video.cpp's table),
// as arithmetic: a const table would land in flash and the ISR must not read flash.
static inline __attribute__((always_inline)) uint32_t hdmi_lp_lv(uint32_t v) {
    const uint32_t x = (v * 85u + 1u) >> 1;
    return x > 255u ? 255u : x;
}

static inline __attribute__((always_inline)) hdmi_word_t hdmi_lp_pack(const hdmi_lp_state_t *st, uint32_t sym, int ch) {
    hdmi_word_t w = st->zero[ch];
    for (int b = 0; b < 10; b++) if (sym & (1u << b)) w ^= st->bitw[ch][b];
    return w;
}

static void __not_in_flash_func(hdmi_lp_encode)(hdmi_lp_state_t *st, hdmi_lp_rec_t *r, uint32_t rgb) {
    const uint8_t v[3] = { (uint8_t)rgb, (uint8_t)(rgb >> 8), (uint8_t)(rgb >> 16) };   // ch0 = B
    for (int ch = 0; ch < 3; ch++) {
        r->w[ch] = hdmi_lp_pack(st, st->sym[v[ch]], ch);
        r->d[ch] = st->dsp[v[ch]];
    }
}

// The pair word of (ink, paper): the paper's channels complemented where their
// disparity has the ink's sign — hdmi_set_profi_ds80_mode's DC balance, per channel.
static inline __attribute__((always_inline)) hdmi_word_t hdmi_lp_paper(const hdmi_lp_state_t *st, const hdmi_lp_rec_t *ink,
                                        const hdmi_lp_rec_t *pap) {
    hdmi_word_t w = 0;
    for (int ch = 0; ch < 3; ch++)
        w |= pap->w[ch] ^ ((ink->d[ch] * pap->d[ch] >= 0) ? st->cmask[ch] : 0);
    return w;
}

static inline __attribute__((always_inline)) void hdmi_lp_put(hdmi_word_t *pg, uint x3, uint ix, hdmi_word_t w) {
    pg += ix << x3;
    pg[0] = w;
    pg[x3] = w;
}
// Cell c of set s becomes rgb: every slot it owns as ink or as paper.
static void __not_in_flash_func(hdmi_lp_cell)(hdmi_lp_state_t *st, int s, int c, uint32_t rgb) {
    hdmi_lp_rec_t *rec = st->rec[s];
    hdmi_lp_encode(st, &rec[c], rgb);
    st->rgb[s][c] = rgb;
    // 2 px: slot words (ink, paper) of page s; x3: (ink ink paper paper) of set s.
    const uint x3 = hdmi_x3_on ? 1 : 0;
    hdmi_word_t *pg = x3 ? hdmi_x3_page + s * HDMI_X3_SET : (hdmi_word_t *)(conv_color + s * 1024);
    const uint8_t *lut = hdmi_lp_pair_lut;
    const hdmi_word_t ink_c = rec[c].w[0] | rec[c].w[1] | rec[c].w[2];
    for (int p = 0; p < 16; p++) {
        const uint8_t slot = lut[c * 16 + p];
        if (st->owner[slot] != (uint16_t)(c << 4 | p)) continue;
        hdmi_lp_put(pg, x3, HDMI_SLOT_IX(slot, 0), ink_c);
        hdmi_lp_put(pg, x3, HDMI_SLOT_IX(slot, 1), hdmi_lp_paper(st, &rec[c], &rec[p]));
    }
    for (int i = 0; i < 16; i++) {
        if (i == c) continue;
        const uint8_t slot = lut[i * 16 + c];
        if (st->owner[slot] != (uint16_t)(i << 4 | c)) continue;
        hdmi_lp_put(pg, x3, HDMI_SLOT_IX(slot, 1), hdmi_lp_paper(st, &rec[i], &rec[c]));
    }
}

// From the line ISR (main RAM: SCRATCH_X is full), every line while the row palette runs.
static void __attribute__((noinline)) __not_in_flash_func(hdmi_lpal_line)(uint line) {
    hdmi_lp_state_t *st = hdmi_lp;
    if (!st) return;
    const struct video_mode_t *m = &hdmi_isr_mode;
    const uint16_t *vm = hdmi_vmap_cur;
    // Row r is rendered by the odd ISR 2r+1 and PLAYS on lines 2r+3 and 2r+4 (the
    // render ISR reprograms the ctrl channel for line+1 with the buffer of the row
    // BEFORE, then renders into the other one; hw 2026-11-26: the first cut assumed
    // 2r+2/2r+3 and the second play of every row came out with the next row's
    // palette, 1-px runs in the border). So: the word dma_chan_pg writes at the end
    // of this line is the page of line+1 = row ((line+1)-3)>>1, and the even ISR L
    // writes row (L>>1)-1 — line L plays row (L>>1)-2 from the OTHER set, line L+1
    // starts the row being written. Blanking keeps the last row's page.
    // Scanlines (`line` here is the ISR's line AFTER its ++, the one whose buffer the
    // ISR just chose): the even ISR 2r picks the grey buffer and renders row r
    // (y = line >> 1), the odd ISR 2r+1 picks row r's buffer. So row r plays ONCE,
    // on the line chosen by ISR 2r+1, and its page word must come from that ISR:
    // row ((line-1)>>1). The odd ISR, idle otherwise, writes row r into set r & 1
    // while the grey line plays (hw [LPALD] 2026-12-15: the data DMA is inside the
    // grey buffer at both ends of every write, 9 us max) — row r-1 used the other
    // set, so nothing on screen reads it. The first cut kept the pair formula here
    // and every row showed the row above's palette (owner: stripes out of step).
    // Set s is the block's page s (hdmi_lp_cell): `in null, 1` reads page 0, `in y, 1` page 1.
    // Line map (x4 / x2-pad modes, a row on `scale` >= 2 lines; never with scanlines):
    // the same schedule with vm[q] for q >> 1. ISR L renders row vm[L-1] if it is new,
    // that buffer plays from line L+2 on: so the page of line L+1 is row vm[L-2], and
    // the ISR after a render writes that row's set (the row before it is playing from
    // the other set, the one before that has ended). 0x7FFF = background rows.
    // All three in one: q = the active line whose row plays on line+1.
    const uint q = line - (hdmi_scanlines ? 1u : 2u);
    if (q >= (uint)m->v_active) return;      // before the first one (wraps) or past the last
    const uint k = vm ? vm[q] : q >> 1;
    hdmi_lp_instr = !(k & 1) ? HDMI_CV_IN_NULL1 : hdmi_x3_on ? HDMI_CV_IN_OSR1 : HDMI_CV_IN_Y1;
    if (q && (vm ? vm[q - 1] : (q - 1) >> 1) == k) return;   // its set is written already
    const uint rows = (uint)m->v_active >> 1;
    if (k >= rows) return;
    const uint32_t t0 = time_us_32();
    if (k == 0) {
        const uint32_t *b = hdmi_lp_base[hdmi_lp_base_ix & 1];
        for (int i = 0; i < 16; i++) st->run[i] = b[i];
    }
    const int y = (int)k + m->v_offset;
    const uint16_t *tab = hdmi_lp_rows;
    const uint8_t *cnt = hdmi_lp_cnt;
    // The first shown row takes the entries of the rows cut off above it as well.
    if (tab && cnt && y < hdmi_lp_n) for (int r = k ? y : 0; r <= y; r++) {
        int n = cnt[r];
        if (n > LPAL_K) n = LPAL_K;
        for (int j = 0; j < n; j++) {
            const uint16_t e = tab[r * LPAL_K + j];
            st->run[(e >> 9) & 15] = (hdmi_lp_lv((e >> 3) & 7) << 16)
                                   | (hdmi_lp_lv((e >> 6) & 7) << 8) | hdmi_lp_lv(e & 7);
        }
    }
    // The set must be complete before line L+1 starts, i.e. within this line: stop
    // at ~18 us after entry (a cell is ~2-3 us at 378 MHz). Cells left over keep
    // their old colour for this row and are caught when this set is next written
    // (row k+2 compares against the whole running palette again).
    const int s = (int)(k & 1);
    for (int c = 0; c < 16; c++)
        if (st->run[c] != st->rgb[s][c]) {
            // (14 under a line map: the 1024x768 lines are 21 us)
            if (time_us_32() - t0 > (vm ? 14u : 18u)) { hdmi_lp_late_ct++; break; }
            hdmi_lp_cell(st, s, c, st->run[c]);
        }
}

bool hdmi_lpal_enable(bool on, const uint16_t *rows, const uint8_t *cnt, int nrows) {
    if (!on) {
        if (!hdmi_lpal_on) return true;
        hdmi_lpal_on = false;
        // Let any ISR inside hdmi_lpal_line finish (it runs at the top of a line).
        const uint l0 = hdmi_current_line;
        const uint32_t t0 = time_us_32();
        while (hdmi_current_line == l0 && time_us_32() - t0 < 2000) tight_loop_contents();
        const uint l1 = hdmi_current_line;
        while (hdmi_current_line == l1 && time_us_32() - t0 < 2000) tight_loop_contents();
        hdmi_lp_instr = hdmi_lp_idle;   // back to the grille's `in x, 1` at the next line end
        hdmi_lp_rows = NULL; hdmi_lp_cnt = NULL; hdmi_lp_n = 0;
        free(hdmi_lp); hdmi_lp = NULL;
        return true;
    }
    if (hdmi_lpal_on) return true;
    const struct video_mode_t *m = &hdmi_isr_mode;
    if (!profi_ds80_active || !hdmi_lp_pair_lut || !rows || !cnt || nrows <= 0
        || (m->x3 && (!hdmi_x3_on || hdmi_x3_sets < 2)) || hdmi_crt_level || !hdmi_cv_ok) {
        if (hdmi_x3_on && hdmi_x3_sets < 2)
            printf("hdmi_lpal: one x3 palette set (not a Profi at boot, or no heap) - restart to get the row palette\n");
        return false;
    }
    extern void* tryMalloc(size_t n);
    hdmi_lp_state_t *st = (hdmi_lp_state_t *)tryMalloc(sizeof *st);
    if (!st) return false;
    for (int ch = 0; ch < 3; ch++) {
        st->zero[ch] = hdmi_pack1(&hdmi_pins, 0, ch);
        for (int b = 0; b < 10; b++) st->bitw[ch][b] = hdmi_pack1(&hdmi_pins, (uint16_t)(1u << b), ch) ^ st->zero[ch];
        st->cmask[ch] = hdmi_pack1(&hdmi_pins, 0xFF, ch) ^ st->zero[ch];
    }
    for (int v = 0; v < 256; v++) {
        const uint8_t lv = (uint8_t)hdmi_tmds_level888((uint32_t)v);
        st->sym[v] = (uint16_t)tmds_encoder(lv);
        st->dsp[v] = (int8_t)hdmi_tmds_disp(st->sym[v]);
    }
    // The packing must be per-channel XOR-linear for the above to hold: prove it on
    // the colours the pages hold now before trusting it in the ISR.
    for (int i = 0; i < 16; i++) {
        const uint32_t c = hdmi_lp_pal_last[i] & 0x00ffffff;
        const uint32_t cl = hdmi_tmds_level888(c);
        const hdmi_word_t ref = get_ser_diff_data(tmds_encoder((cl >> 16) & 0xff),
                                                  tmds_encoder((cl >> 8) & 0xff), tmds_encoder(cl & 0xff));
        hdmi_lp_encode(st, &st->rec[0][i], c);
        if ((st->rec[0][i].w[0] | st->rec[0][i].w[1] | st->rec[0][i].w[2]) != ref) {
            printf("hdmi_lpal: packed words do not compose - row palette off\n");
            free(st);
            return false;
        }
    }
    for (int i = 0; i < 256; i++) st->owner[i] = 0xFFFF;
    for (int ink = 0; ink < 16; ink++)
        for (int paper = 0; paper < 16; paper++) {
            const uint8_t slot = hdmi_lp_pair_lut[ink * 16 + paper];
            if (st->owner[slot] == 0xFFFF) st->owner[slot] = (uint16_t)(ink << 4 | paper);
        }
    for (int s = 0; s < 2; s++)
        for (int i = 0; i < 16; i++) {
            st->rgb[s][i] = hdmi_lp_pal_last[i] & 0x00ffffff;
            if (s) st->rec[1][i] = st->rec[0][i];
        }
    for (int i = 0; i < 16; i++) {
        st->run[i] = hdmi_lp_base[0][i] = hdmi_lp_base[1][i] = hdmi_lp_pal_last[i] & 0x00ffffff;
    }
    hdmi_lp_rows = rows; hdmi_lp_cnt = cnt; hdmi_lp_n = nrows;
    hdmi_lp = st;
    __dmb();
    // Both pages hold the same palette now (the grille is off), so the rows that
    // still play through `in x, 1` until the first page word lands are right too.
    hdmi_lpal_on = true;
    return true;
}

void hdmi_lpal_base(const uint32_t *pal) {
    if (!pal) return;
    const uint8_t ix = (uint8_t)((hdmi_lp_base_ix & 1) ^ 1);
    for (int i = 0; i < 16; i++) hdmi_lp_base[ix][i] = pal[i] & 0x00ffffff;
    __dmb();
    hdmi_lp_base_ix = ix;
}
#else
// ---- the HSTX command-expander build ----
// Pixels are XRGB8888 words taken from the two pages (conv_color_b, HDMI_PX_IX) by the
// line ISR when it RENDERS a line (hdmi_fb_to_px & co.) and TMDS-encoded by the HSTX
// itself, so the VGA scheme applies: no second set, no page switch, no encoding —
// before fb row y is rendered its entries go into a running palette and the changed
// cells' words are rewritten in place (hdmi_write_pair's expander form: level888).
// Off: CRT mask (the pages differ).
typedef struct {
    uint16_t owner[256];      // (ink << 4) | paper that wrote the slot, 0xFFFF = none
    uint32_t cur[16];         // the colours the pages hold
    uint32_t run[16];         // the palette of the row being rendered
    int      last_y;          // last fb row applied (-1 = none this frame)
} hdmi_lp_state_t;

volatile bool hdmi_lpal_on = false;
static hdmi_lp_state_t *hdmi_lp = NULL;
static const uint16_t *volatile hdmi_lp_rows = NULL;
static const uint8_t *volatile hdmi_lp_cnt = NULL;
static volatile int hdmi_lp_n = 0;
static uint32_t hdmi_lp_base[2][16];
static volatile uint8_t hdmi_lp_base_ix = 0;

static inline __attribute__((always_inline)) uint32_t hdmi_lp_lv(uint32_t v) {
    const uint32_t x = (v * 85u + 1u) >> 1;
    return x > 255u ? 255u : x;
}
static inline __attribute__((always_inline)) uint32_t hdmi_lp_lvl8(uint32_t v) {
#if HDMI_TMDS_LEVEL_CLAMP
    return v < HDMI_TMDS_LEVEL_LO ? HDMI_TMDS_LEVEL_LO : (v > HDMI_TMDS_LEVEL_HI ? HDMI_TMDS_LEVEL_HI : v);
#else
    return v;
#endif
}
// hdmi_tmds_level888, inlined here so the ISR path stays in RAM.
static inline __attribute__((always_inline)) uint32_t hdmi_lp_level888(uint32_t c) {
    return (hdmi_lp_lvl8((c >> 16) & 0xff) << 16) | (hdmi_lp_lvl8((c >> 8) & 0xff) << 8)
         | hdmi_lp_lvl8(c & 0xff);
}

static void __attribute__((noinline)) __not_in_flash_func(hdmi_lpal_row_x)(int y) {
    hdmi_lp_state_t *st = hdmi_lp;
    if (!st || y == st->last_y) return;
    int r = st->last_y + 1;
    if (y < st->last_y || st->last_y < 0) {           // a new frame: from the base
        const uint32_t *b = hdmi_lp_base[hdmi_lp_base_ix & 1];
        for (int i = 0; i < 16; i++) st->run[i] = b[i];
        r = 0;
    }
    const uint16_t *tab = hdmi_lp_rows;
    const uint8_t *cnt = hdmi_lp_cnt;
    const int n = hdmi_lp_n;
    for (; r <= y; r++) {
        if (r < 0) continue;
        if (!tab || !cnt || r >= n) break;
        int k = cnt[r];
        if (k > LPAL_K) k = LPAL_K;
        for (int j = 0; j < k; j++) {
            const uint16_t e = tab[r * LPAL_K + j];
            st->run[(e >> 9) & 15] = (hdmi_lp_lv((e >> 3) & 7) << 16)
                                   | (hdmi_lp_lv((e >> 6) & 7) << 8) | hdmi_lp_lv(e & 7);
        }
    }
    st->last_y = y;
    hdmi_word_t *pa = HDMI_PAGE_A, *pb = HDMI_PAGE_B;
    const uint8_t *lut = hdmi_lp_pair_lut;
    for (int c = 0; c < 16; c++) {
        if (st->run[c] == st->cur[c]) continue;
        st->cur[c] = st->run[c];
        const hdmi_word_t w = hdmi_lp_level888(st->cur[c]);
        for (int q = 0; q < 16; q++) {
            uint8_t slot = lut[c * 16 + q];                  // c as ink: the left word
            if (st->owner[slot] == (uint16_t)(c << 4 | q)) pa[HDMI_PX_IX(slot, 0)] = pb[HDMI_PX_IX(slot, 0)] = w;
            slot = lut[q * 16 + c];                          // c as paper: the right word
            if (st->owner[slot] == (uint16_t)(q << 4 | c)) pa[HDMI_PX_IX(slot, 1)] = pb[HDMI_PX_IX(slot, 1)] = w;
        }
    }
}

bool hdmi_lpal_enable(bool on, const uint16_t *rows, const uint8_t *cnt, int nrows) {
    if (!on) {
        if (!hdmi_lpal_on) return true;
        hdmi_lpal_on = false;
        const uint l0 = hdmi_current_line;
        const uint32_t t0 = time_us_32();
        while (hdmi_current_line == l0 && time_us_32() - t0 < 2000) tight_loop_contents();
        const uint l1 = hdmi_current_line;
        while (hdmi_current_line == l1 && time_us_32() - t0 < 2000) tight_loop_contents();
        hdmi_lp_rows = NULL; hdmi_lp_cnt = NULL; hdmi_lp_n = 0;
        free(hdmi_lp); hdmi_lp = NULL;
        return true;
    }
    if (hdmi_lpal_on) return true;
    if (!profi_ds80_active || !hdmi_lp_pair_lut || !rows || !cnt || nrows <= 0
        || hdmi_crt_level)
        return false;
    extern void* tryMalloc(size_t n);
    hdmi_lp_state_t *st = (hdmi_lp_state_t *)tryMalloc(sizeof *st);
    if (!st) return false;
    for (int i = 0; i < 256; i++) st->owner[i] = 0xFFFF;
    for (int ink = 0; ink < 16; ink++)
        for (int paper = 0; paper < 16; paper++) {
            const uint8_t slot = hdmi_lp_pair_lut[ink * 16 + paper];
            if (st->owner[slot] == 0xFFFF) st->owner[slot] = (uint16_t)(ink << 4 | paper);
        }
    for (int i = 0; i < 16; i++)
        st->cur[i] = st->run[i] = hdmi_lp_base[0][i] = hdmi_lp_base[1][i] = hdmi_lp_pal_last[i];
    st->last_y = -1;
    hdmi_lp_rows = rows; hdmi_lp_cnt = cnt; hdmi_lp_n = nrows;
    hdmi_lp = st;
    __dmb();
    hdmi_lpal_on = true;
    return true;
}

void hdmi_lpal_base(const uint32_t *pal) {
    if (!pal) return;
    const uint8_t ix = (uint8_t)((hdmi_lp_base_ix & 1) ^ 1);
    for (int i = 0; i < 16; i++) hdmi_lp_base[ix][i] = pal[i] & 0x00ffffff;
    __dmb();
    hdmi_lp_base_ix = ix;
}
#endif

void graphics_init_hdmi() {
    // PIO и DMA
    // Name the PIO before dying: this runs on core1, which core0 does not wait
    // for outside SOFTTV builds, so an exhausted PIO shows up only as a reboot
    // loop ending in the SDK's bare "No PIO state machines are available"
    // (z0p2 2026-08-13, when PIO-USB and HDMI both wanted pio2 — see PIO_VIDEO
    // in hdmi.h). Claim non-fatally first, report, then let the fatal claim run:
    // there is nothing to fall back to, but at least the message says which PIO.
#if !HDMI_HSTX
    int sm = pio_claim_unused_sm(PIO_VIDEO, false);
    if (sm < 0)
        printf("graphics_init_hdmi: PIO%d has no free state machine\n", (int)PIO_NUM(PIO_VIDEO));
    SM_video = sm >= 0 ? sm : pio_claim_unused_sm(PIO_VIDEO, true);
    sm = pio_claim_unused_sm(PIO_VIDEO_ADDR, false);
#elif !HDMI_EXPANDER
    // The serializer needs no state machine: only the address converter is left on
    // PIO, so an HSTX build hands ten instructions and one SM back to the block.
    int sm = pio_claim_unused_sm(PIO_VIDEO_ADDR, false);
#endif
#if !HDMI_EXPANDER
    if (sm < 0)
        printf("graphics_init_hdmi: PIO%d has no free state machine\n", (int)PIO_NUM(PIO_VIDEO_ADDR));
    SM_conv = sm >= 0 ? sm : pio_claim_unused_sm(PIO_VIDEO_ADDR, true);
#endif
    dma_chan_ctrl = dma_claim_unused_channel(true);
    dma_chan = dma_claim_unused_channel(true);
#if !HDMI_EXPANDER
    dma_chan_pal_conv_ctrl = dma_claim_unused_channel(true);
    dma_chan_pal_conv = dma_claim_unused_channel(true);
    dma_chan_pg = dma_claim_unused_channel(true);
#endif
    // (The command expander build claims no PIO at all: the line ISR writes pixel
    // words itself. BoardPins::auxPio() still assumes HDMI owns pio2 — untrue here
    // and harmless: under HDMI it answers pio0, which the W boards' radio (MURM2_WS,
    // PCp2w) then has to itself; pio2 simply stays empty.)

    // Palette is initialized centrally by Video.cpp Init()
    hdmi_init();

#if HDMI_HSTX && HDMI_HSTX_TRACE
    // Proof that the serializer is the thing driving the pins, and that it is
    // draining at the pixel rate. The whole DMA chain is paced by DREQ_HSTX: if the
    // engine were not consuming, the FIFO would sit FULL, the palette channel would
    // block, and the line IRQ would never advance. So a line rate of ~31.5 kHz is
    // not a hint — it is the pixel clock, measured at the far end of the chain.
    {
        hdmi_hstx_dump_config();
        const uint32_t i0 = irq_inx, s0 = hdmi_hstx_fifo_stat();
        const uint32_t t0 = time_us_32();
        sleep_ms(4);
        const uint32_t dt = time_us_32() - t0;
        const uint32_t i1 = irq_inx, s1 = hdmi_hstx_fifo_stat();
        const uint32_t rate = dt ? (uint32_t)(((uint64_t)(i1 - i0) * 1000000u) / dt) : 0;
        printf("hdmi_hstx: %u line IRQs in %u us = %u/s (one per scanline), "
               "fifo %08x -> %08x%s\n",
               (unsigned)(i1 - i0), (unsigned)dt, (unsigned)rate,
               (unsigned)s0, (unsigned)s1,
               (s1 & (1u << 10)) ? "  <-- WOF: the DMA wrote a FULL fifo" : "");
    }
#endif

    if (hdmi_audio_enabled) {
        hdmi_audio_hw_init();
    }
}

void graphics_set_bgcolor_hdmi(uint32_t color888) //определяем зарезервированный цвет в палитре
{
    graphics_set_palette(255, color888);
};

void hdmi_set_scanlines(uint8_t level) {
    if (level > 4) level = 4;
    bool on = (level != 0) && !hdmi_isr_mode.x4_offset && !hdmi_isr_mode.x3 && !hdmi_isr_mode.x2_pad;
#if !HDMI_EXPANDER
    // The scanline line must exist before the ISR may pick it. Before hdmi_init
    // there is no layout to build it from: hdmi_init does it then.
    if (on && hdmi_cv_ready && !hdmi_scanline_prepare(false)) on = false;
#endif
    hdmi_scanlines = on;
    // Off keeps the previous brightness so toggling back is cheap; a real level
    // change re-tints the scanline palette index live (no mode switch needed).
    if (level != 0 && level != hdmi_scanline_level) {
        hdmi_scanline_level = level;
#if HDMI_EXPANDER
        graphics_set_palette(IDX_SCANLINE, hdmi_scanline_gray());
        hdmi_scanline_line_rebuild(hdmi_audio_enabled);
#else
        hdmi_scanline_gray_write();
#endif
    }
}

// CRT aperture grille level (0=Off, 1..3). Stores the level and re-emits the
// cached palette so the change is live — the same shape as vga_set_scanlines().
//
// Deliberately re-emits conv_color directly instead of going through
// graphics_set_palette(): that would also drive vga_set_palette_entry(), which
// clears vga_color_solid[] and would start dithering the 16 ZX colours. vga_set_crt()
// does its own solid-aware walk.
//
// DS80 is not re-emitted here: conv_color holds the pair table while DS80 is
// active, and VIDEO::applyCrtFilter() marks profi_palette_dirty so EndFrame
// re-emits it from blanking, where writing conv_color is safe.
void hdmi_set_crt(uint8_t level) {
    if (level >= HDMI_CRT_LEVELS) level = 0;
    hdmi_build_crt_dim_lut(level);      // must precede any hdmi_crt_tap() use
    hdmi_crt_level = level;
    if (!conv_color || profi_ds80_active) return;
    for (int i = 0; i < 256; i++)
        if (hdmi_palette_slot_writable((uint8_t)i)) hdmi_emit_slot((uint8_t)i, palette[i]);
}

// ============================================================
// HDMI Audio — Data Island encoding (RP2350 only)
//
// Reference implementation: PICO-BK drivers/libdvi (ikjordan/DnCraptor
// PicoDVI audio fork, hw-confirmed working) + HDMI 1.4b spec.
// ============================================================

// TERC4 encoding table: 4-bit value → 10-bit codeword (HDMI 1.4b Table 5-4)
static const uint16_t __not_in_flash("hdmi_audio") terc4_table[16] = {
    0b1010011100, 0b1001100011, 0b1011100100, 0b1011100010,
    0b0101110001, 0b0100011110, 0b0110001110, 0b0100111100,
    0b1011001100, 0b0100111001, 0b0110011100, 0b1011000110,
    0b1010001110, 0b1001110001, 0b0101100011, 0b1011000011
};

// BCH(64,56)/(32,24) ECC table, polynomial x^8+x^4+x^3+x^2+1 — in RAM because
// the encoder runs in IRQ context and XIP flash stalls under PSRAM traffic.
// The annotation is LOAD-BEARING and was missing until 2026-09-08: a plain
// `static uint8_t tbl[] = {...}` is never written, so GCC promotes it to
// .rodata, which this project's linker script sends to FLASH — nm put it at
// 0x101f7d92 while this very comment claimed RAM. Same trap as Z80::reg8.
// 12000 audio packets/s on core0, each a handful of lookups here plus a call
// to hdmi_bch3/7, all of it competing for the XIP cache with the TS-Conf
// renderer's PSRAM stream: this is why HDMI audio costs more frame time than
// I2S. Check with nm (0x2xxxxxxx) after touching any of it.
static const uint8_t __not_in_flash("hdmi_audio") hdmi_bch_table[256] = {
    0x00, 0xd9, 0xb5, 0x6c, 0x6d, 0xb4, 0xd8, 0x01, 0xda, 0x03, 0x6f, 0xb6, 0xb7, 0x6e, 0x02, 0xdb,
    0xb3, 0x6a, 0x06, 0xdf, 0xde, 0x07, 0x6b, 0xb2, 0x69, 0xb0, 0xdc, 0x05, 0x04, 0xdd, 0xb1, 0x68,
    0x61, 0xb8, 0xd4, 0x0d, 0x0c, 0xd5, 0xb9, 0x60, 0xbb, 0x62, 0x0e, 0xd7, 0xd6, 0x0f, 0x63, 0xba,
    0xd2, 0x0b, 0x67, 0xbe, 0xbf, 0x66, 0x0a, 0xd3, 0x08, 0xd1, 0xbd, 0x64, 0x65, 0xbc, 0xd0, 0x09,
    0xc2, 0x1b, 0x77, 0xae, 0xaf, 0x76, 0x1a, 0xc3, 0x18, 0xc1, 0xad, 0x74, 0x75, 0xac, 0xc0, 0x19,
    0x71, 0xa8, 0xc4, 0x1d, 0x1c, 0xc5, 0xa9, 0x70, 0xab, 0x72, 0x1e, 0xc7, 0xc6, 0x1f, 0x73, 0xaa,
    0xa3, 0x7a, 0x16, 0xcf, 0xce, 0x17, 0x7b, 0xa2, 0x79, 0xa0, 0xcc, 0x15, 0x14, 0xcd, 0xa1, 0x78,
    0x10, 0xc9, 0xa5, 0x7c, 0x7d, 0xa4, 0xc8, 0x11, 0xca, 0x13, 0x7f, 0xa6, 0xa7, 0x7e, 0x12, 0xcb,
    0x83, 0x5a, 0x36, 0xef, 0xee, 0x37, 0x5b, 0x82, 0x59, 0x80, 0xec, 0x35, 0x34, 0xed, 0x81, 0x58,
    0x30, 0xe9, 0x85, 0x5c, 0x5d, 0x84, 0xe8, 0x31, 0xea, 0x33, 0x5f, 0x86, 0x87, 0x5e, 0x32, 0xeb,
    0xe2, 0x3b, 0x57, 0x8e, 0x8f, 0x56, 0x3a, 0xe3, 0x38, 0xe1, 0x8d, 0x54, 0x55, 0x8c, 0xe0, 0x39,
    0x51, 0x88, 0xe4, 0x3d, 0x3c, 0xe5, 0x89, 0x50, 0x8b, 0x52, 0x3e, 0xe7, 0xe6, 0x3f, 0x53, 0x8a,
    0x41, 0x98, 0xf4, 0x2d, 0x2c, 0xf5, 0x99, 0x40, 0x9b, 0x42, 0x2e, 0xf7, 0xf6, 0x2f, 0x43, 0x9a,
    0xf2, 0x2b, 0x47, 0x9e, 0x9f, 0x46, 0x2a, 0xf3, 0x28, 0xf1, 0x9d, 0x44, 0x45, 0x9c, 0xf0, 0x29,
    0x20, 0xf9, 0x95, 0x4c, 0x4d, 0x94, 0xf8, 0x21, 0xfa, 0x23, 0x4f, 0x96, 0x97, 0x4e, 0x22, 0xfb,
    0x93, 0x4a, 0x26, 0xff, 0xfe, 0x27, 0x4b, 0x92, 0x49, 0x90, 0xfc, 0x25, 0x24, 0xfd, 0x91, 0x48,
};

static inline uint8_t __not_in_flash_func(hdmi_bch3)(const uint8_t *p) {
    uint8_t v = hdmi_bch_table[p[0]];
    v = hdmi_bch_table[p[1] ^ v];
    v = hdmi_bch_table[p[2] ^ v];
    return v;
}

static inline uint8_t __not_in_flash_func(hdmi_bch7)(const uint8_t *p) {
    uint8_t v = hdmi_bch_table[p[0]];
    for (int i = 1; i < 7; i++) v = hdmi_bch_table[p[i] ^ v];
    return v;
}

// Byte parity (even parity bit), packed 1 bit per value (in RAM, IRQ path)
static const uint8_t __not_in_flash("hdmi_audio") hdmi_parity_table[32] = {
    0x96, 0x69, 0x69, 0x96, 0x69, 0x96, 0x96, 0x69, 0x69, 0x96, 0x96, 0x69, 0x96, 0x69, 0x69, 0x96,
    0x69, 0x96, 0x96, 0x69, 0x96, 0x69, 0x69, 0x96, 0x96, 0x69, 0x69, 0x96, 0x69, 0x96, 0x96, 0x69
};
static inline uint8_t __not_in_flash_func(hdmi_parity8)(uint8_t x) {
    return (hdmi_parity_table[x >> 3] >> (x & 7)) & 1;
}

// Serialize ONE argument slot of get_ser_diff_data (other channels contribute
// zero bits). full_pixel == ser_arg(a,1)|ser_arg(b,2)|ser_arg(c,3) for
// get_ser_diff_data(a,b,c) — channel bit positions in each 6-bit group are
// disjoint, so per-channel LUTs can be OR-combined.
static hdmi_word_t hdmi_ser_one_arg(uint16_t data, int arg) {
    // arg 1/2/3 are this file's R/G/B, i.e. ch2/ch1/ch0.
    const int ch = (arg == 1) ? 2 : (arg == 2) ? 1 : 0;
    return hdmi_pack1(&hdmi_pins, data, ch);
}

static void hdmi_build_terc_luts(void) {
    for (int v = 0; v < 16; v++) {
        terc_lut_a1[v] = hdmi_ser_one_arg(terc4_table[v], 1);  // ch2 (arg "R")
        terc_lut_a2[v] = hdmi_ser_one_arg(terc4_table[v], 2);  // ch1 (arg "G")
        terc_lut_a3[v] = hdmi_ser_one_arg(terc4_table[v], 3);  // ch0 (arg "B")
    }
}

// Pack a 31-byte HDMI packet (4-byte header + 4×8-byte subpackets, ECC already
// filled) into 32 island characters (= 16 conv_color entry pairs).
// Channel mapping per HDMI 1.4b §5.2.3.4:
//   ch0: D0=HSYNC D1=VSYNC D2=header bit D3=1 (0 on first island character)
//   ch1: D0..D3 = bit 2t of subpackets 0..3
//   ch2: D0..D3 = bit 2t+1 of subpackets 0..3
// Sync levels and D3 come pre-baked in di_ch0_data (mode geometry dependent).
// `outb` is the second palette page (conv_color_b) or NULL. The island bytes
// must decode identically through both pages, and this used to be pack-into-A
// followed by a 32-character copy A->B in the caller — a whole extra pass over
// the island through nf_copy_words' volatile loop, in the core1 ISR. Storing each
// character to both pages as it is computed costs one predictable branch per
// character instead (2026-09-08).
// `sw` is the destination's slot stride in words: HDMI_BLOB_SW for a standalone
// blob (packed), HDMI_SLOT_WORDS when packing straight into the palette table.
static void __not_in_flash_func(hdmi_pack_blob_ch0)(hdmi_word_t *out, hdmi_word_t *outb,
                                                    const uint8_t hdr[4],
                                                    const uint8_t sp[4][8], const uint8_t *ch0base,
                                                    const int sw) {
    uint32_t hdr_bits = hdr[0] | (hdr[1] << 8) | ((uint32_t)hdr[2] << 16) | ((uint32_t)hdr[3] << 24);
    for (int i = 0; i < 8; i++) {
        // 4x8 bit transpose (PICO-BK encode_subpacket)
        uint32_t v = sp[0][i] | (sp[1][i] << 8) | ((uint32_t)sp[2][i] << 16) | ((uint32_t)sp[3][i] << 24);
        uint32_t t = (v ^ (v >> 7)) & 0x00aa00aa; v = v ^ t ^ (t << 7);
        t = (v ^ (v >> 14)) & 0x0000cccc; v = v ^ t ^ (t << 14);
        const int pc = i * 4;
        const uint8_t c1[4] = { (uint8_t)(v & 15), (uint8_t)((v >> 16) & 15),
                                (uint8_t)((v >> 4) & 15), (uint8_t)((v >> 20) & 15) };
        const uint8_t c2[4] = { (uint8_t)((v >> 8) & 15), (uint8_t)((v >> 24) & 15),
                                (uint8_t)((v >> 12) & 15), (uint8_t)((v >> 28) & 15) };
        for (int k = 0; k < 4; k++) {
            uint8_t ch0 = ch0base[pc + k] | (((hdr_bits >> (pc + k)) & 1) << 2);
            const hdmi_word_t w = terc_lut_a1[c2[k]] | terc_lut_a2[c1[k]] | terc_lut_a3[ch0];
            out[HDMI_CHAR_AT(sw, pc + k)] = w;
            if (outb) outb[HDMI_CHAR_AT(sw, pc + k)] = w;
        }
    }
}

static void __not_in_flash_func(hdmi_pack_blob)(hdmi_word_t *out, hdmi_word_t *outb,
                                                const uint8_t hdr[4], const uint8_t sp[4][8],
                                                const int sw) {
    hdmi_pack_blob_ch0(out, outb, hdr, sp, di_ch0_data, sw);
}

// ---------- static packets ----------

static void hdmi_build_null_blob(void) {
    uint8_t hdr[4] = { 0, 0, 0, 0 };
    uint8_t sp[4][8];
    nf_memset(sp, 0, sizeof(sp));
    hdmi_pack_blob(blob_null, NULL, hdr, sp, HDMI_BLOB_SW);
    hdmi_pack_blob_ch0(blob_null_vs, NULL, hdr, sp, di_ch0_data_vs, HDMI_BLOB_SW);
}

static void hdmi_build_acr_blob(uint32_t cts, uint32_t n) {
    uint8_t hdr[4] = { 0x01, 0x00, 0x00, 0 };
    hdr[3] = hdmi_bch3(hdr);
    uint8_t sp[4][8];
    nf_memset(sp, 0, sizeof(sp));
    sp[0][0] = 0;
    sp[0][1] = (cts >> 16) & 0xFF;
    sp[0][2] = (cts >> 8) & 0xFF;
    sp[0][3] = cts & 0xFF;
    sp[0][4] = (n >> 16) & 0xFF;
    sp[0][5] = (n >> 8) & 0xFF;
    sp[0][6] = n & 0xFF;
    sp[0][7] = hdmi_bch7(sp[0]);
    for (int s = 1; s < 4; s++) memcpy(sp[s], sp[0], 8);
    hdmi_pack_blob(blob_acr, NULL, hdr, sp, HDMI_BLOB_SW);
}

// InfoFrame checksum over header + payload, stored in PB0
static void hdmi_if_checksum(uint8_t hdr[4], uint8_t sp[4][8]) {
    int s = hdr[0] + hdr[1] + hdr[2];
    int n = hdr[2] + 1;
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 7 && n; i++, n--)
            s += sp[j][i];
    sp[0][0] = (uint8_t)(-s);
    hdr[3] = hdmi_bch3(hdr);
    for (int j = 0; j < 4; j++) sp[j][7] = hdmi_bch7(sp[j]);
}

static void hdmi_build_audio_if_blob(void) {
    uint8_t hdr[4] = { 0x84, 0x01, 0x0A, 0 };
    uint8_t sp[4][8];
    nf_memset(sp, 0, sizeof(sp));
    // CT/SF/SS = 0, "refer to stream header": what CEA-861 asks of HDMI LPCM and what
    // the HSTX test card sends. The rate is carried by ACR and the IEC channel status.
    // (Was CT=1, SF=48k, SS=16-bit; not what fixed the m2p2 CRT converter — that was
    // audio on the vsync lines — but the spec value, hw-checked on PCp2 and m2p2.)
    sp[0][1] = 0x01;  // CT=0, CC=1 (2 channels)
    sp[0][2] = 0x00;  // SF=0, SS=0
    sp[0][4] = 0x00;  // CA = FL/FR
    sp[0][5] = 0x00;  // LSV=0, DM_INH=0
    hdmi_if_checksum(hdr, sp);
    memcpy(if_audio.hdr, hdr, 4); memcpy(if_audio.sp, sp, 32);   // raw, encoded per frame by hdmi_di_load
}

// 720x576 16:9 (Config::VM_720x576_169): the AVI says 16:9 and the line ISR scales
// the 360-px fb row x1.5 into the centre 540 px (TMDS expander; see hdmi_wide_px).
static uint32_t hdmi_avi_pix = 0;   // pix_hz of the last AVI build (0 = not built yet)
static void hdmi_build_avi_if_blob(const struct video_mode_t *mode, uint32_t pix_hz) {
    uint8_t hdr[4] = { 0x82, 0x02, 0x0D, 0 };
    uint8_t sp[4][8];
    nf_memset(sp, 0, sizeof(sp));
    // VIC 1 describes 640x480p60, not merely a 640-pixel-wide image.
    // The 50/75/90 Hz modes and our non-CEA 720-wide timings must announce
    // VIC 0. In particular, 37.8 MHz at 640x480 is ~90 Hz, not VIC 1.
    // v_total is the inclusive last line index in the HDMI ISR (524 -> 525).
    uint8_t vic = (mode->screen_width == 320 && mode->v_active == 480
                     && mode->line_bytes == 400 && mode->v_total == 524
                     && pix_hz == 25200000u) ? 1 : 0;
    // ...and CEA 576p50 (the 128K 720x576 mode at sys_clk 540): 864 x 625 at 27 MHz.
    if (mode->screen_width == 360 && mode->v_active == 576
        && mode->line_bytes == 432 && mode->v_total == 624
        && pix_hz == 27000000u) vic = 17;
    // ...and CEA 1440x576p50 16:9 (VIC 30): 1728 x 625 at 54 MHz, the 128K line count.
    if (mode->screen_width == 720 && mode->v_active == 576
        && mode->line_bytes == 864 && mode->v_total == 624
        && pix_hz == 54000000u) vic = 30;
    // ...and CEA 1440x480p60 16:9 (VIC 15): 1716 x 525 at 54 MHz.
    if (mode->screen_width == 720 && mode->v_active == 480
        && mode->line_bytes == 858 && mode->v_total == 524
        && pix_hz == 54000000u) vic = 15;
    hdmi_avi_pix = pix_hz;
    if (hdmi_wide169 && vic == 17) vic = 18;   // the same timing, 16:9 picture
    sp[0][1] = 0x00;  // Y=0 RGB, no scan/active-format info
    sp[0][2] = hdmi_wide169 ? 0x28 : 0x08;  // M=10 16:9 (else none); R=8 same-as-picture
    sp[0][3] = 0x00;  // Q=0 default range
    sp[0][4] = vic;
    sp[0][5] = 0x00;  // no pixel repetition
    hdmi_if_checksum(hdr, sp);
    memcpy(if_avi.hdr, hdr, 4); memcpy(if_avi.sp, sp, 32);   // raw, encoded per frame by hdmi_di_load
}

void hdmi_set_wide169(bool on) {
    if (hdmi_wide169 == on) return;
    hdmi_wide169 = on;
    if (hdmi_avi_pix) {   // already built (audio up): rebuild the AVI with the new aspect
        const struct video_mode_t m = graphics_get_video_mode(get_video_mode());
        hdmi_build_avi_if_blob(&m, hdmi_avi_pix);
    }
}

static void hdmi_build_vendor_if_blob(void) {
    uint8_t hdr[4] = { 0x81, 0x01, 0x05, 0 };
    uint8_t sp[4][8];
    nf_memset(sp, 0, sizeof(sp));
    sp[0][1] = 0x03;  // IEEE OUI 0x000C03 (HDMI Licensing), LSB first
    sp[0][2] = 0x0C;
    sp[0][3] = 0x00;
    hdmi_if_checksum(hdr, sp);
    memcpy(if_vendor.hdr, hdr, 4); memcpy(if_vendor.sp, sp, 32);   // raw, encoded per frame by hdmi_di_load
}

// ---------- audio sample packets (IEC 60958 framing) ----------

// IEC 60958 consumer channel-status block, 192 frames = 24 bytes:
// byte0 0x04 = consumer/PCM/copyright-not-asserted, byte3 = 0x02 (48 kHz),
// byte4 = 0xD2 (16-bit word length, original fs 48 kHz)
static inline uint8_t hdmi_cs_bit(int frame_index) {
    uint8_t byte;
    switch (frame_index >> 3) {
        case 0:  byte = 0x04; break;
        case 3:  byte = 0x02; break;
        case 4:  byte = 0xD2; break;
        default: byte = 0x00; break;
    }
    return (byte >> (frame_index & 7)) & 1;
}

// IEC 60958 192-frame block counter. CONSUMER-side (core1, hdmi_aq_expand)
// since the queue went raw: it must advance once per packet actually emitted,
// and core1 is where that happens. PICO-BK convention: frame_index = (192 - ct) & 191.
static int hdmi_iec_frame_ct = 0;

// Producer: take the next 4 stereo samples off the ring into a queue entry.
// Runs on core0 in the 31250 Hz pcm timer IRQ (every ~2.6th tick). The packet
// framing (header, parity, BCH) is built by the consumer — see hdmi_aq_expand.
static void __not_in_flash_func(hdmi_encode_audio_blob)(hdmi_aq_pkt_t *out) {
    uint32_t rd = hdmi_audio_rd;
    for (int s = 0; s < 4; s++) {
        out->l[s] = hdmi_audio_ring_L[(rd + s) & HDMI_AUDIO_RING_MASK];
        out->r[s] = hdmi_audio_ring_R[(rd + s) & HDMI_AUDIO_RING_MASK];
    }
    hdmi_audio_rd = rd + 4;
}

// Consumer: rebuild the Audio Sample packet (4 samples L+R, 16-bit) from a
// queue entry. ~40 RAM table lookups (4 x bch7 + bch3 + 8 parity) on the
// core1 line ISR, once per audio line — a fraction of a microsecond against
// the 17-19 us the ISR already takes; every table and helper it touches is
// RAM-resident (the hdmi_isr_mode rule).
// IEC 60958 channel status byte 3 (sampling frequency) for HDMI_AUDIO_FS.
#define HDMI_CS_RATE ((HDMI_AUDIO_FS) == 32000 ? 0x03 : (HDMI_AUDIO_FS) == 44100 ? 0x00 : \
                      (HDMI_AUDIO_FS) == 48000 ? 0x02 : (HDMI_AUDIO_FS) == 96000 ? 0x0A : 0x01)
static void __not_in_flash_func(hdmi_aq_expand)(const hdmi_aq_pkt_t *in, hdmi_audio_pkt_t *out) {
    int ct = hdmi_iec_frame_ct;
    uint8_t *hdr = out->hdr;
    hdr[0] = 0x02;
    hdr[1] = 0x0F;                              // layout=0, samples 0-3 present
    hdr[2] = (ct < 4 ? (1 << ct) : 0) << 4;     // B.x: IEC block start flags
    hdr[3] = hdmi_bch3(hdr);
    for (int s = 0; s < 4; s++) {
        const int16_t l = in->l[s], r = in->r[s];
        // IEC 60958 channel status, one C bit per frame (V=0, U=0). It used to be
        // all zeros ("exactly what SpeccyP transmits"), which is NOT "unspecified":
        // byte 0 bit 2 = 0 is copyright ASSERTED, byte 3 = 0 is 44.1 kHz (our ACR
        // and Audio InfoFrame say 48), byte 4 = 0 no word length. Now what the HSTX
        // test card sends: byte 0 = 0x04 (consumer LPCM, copy permitted), byte 3 =
        // the sample rate code, byte 4 = 0x02 (16-bit word). Frame f of the block:
        // ct counts down to the block start at 0, so f = (192 - ct) % 192; the only
        // set bits are f = 2 (byte 0 bit 2), 24 + rate bits, 33 (byte 4 bit 1).
        const int f = ct ? 192 - ct : 0;
        const int cs = (f == 2) || (f >= 24 && f < 32 && ((HDMI_CS_RATE >> (f - 24)) & 1)) || (f == 33);
        uint8_t *d = out->sp[s];
        d[0] = 0;                               // 24-bit sample, low byte 0
        d[1] = l & 0xFF;
        d[2] = (l >> 8) & 0xFF;
        d[3] = 0;
        d[4] = r & 0xFF;
        d[5] = (r >> 8) & 0xFF;
        uint8_t pl = hdmi_parity8(d[1]) ^ hdmi_parity8(d[2]);
        uint8_t pr = hdmi_parity8(d[4]) ^ hdmi_parity8(d[5]);
        // C on both channels (bits 2 and 6); P is even parity over the bits it
        // covers, so a set C flips it too — hence 0xCC.
        d[6] = (uint8_t)(((pl << 3) | (pr << 7)) ^ (cs ? 0xCC : 0x00));
        d[7] = hdmi_bch7(d);
        if (--ct < 0) ct = 191;
    }
    hdmi_iec_frame_ct = ct;
}

// ---------- ISR-side packet loader ----------

// Copy the packet for logical line `l` into conv_color data set `set`.
// AVI/Vendor/Audio InfoFrames go out once per frame on vblank lines 2..4 (or
// lines 2..4 when the mode has no vblank); ACR goes out on vblank line 1 and
// every 4th vblank line after (strict sinks need a dense ACR stream); audio
// packets whenever the producer queue has one; Null packet otherwise.
#if HDMI_EXPANDER
// Write the 32 packet characters of the island of the line buffer being rendered.
// One island per rendered PAIR (the buffer plays twice with the same words), so the
// selection walks blanking PAIRS: ACR on the first, the three InfoFrames on the next
// three, an ACR on every second one after that (= every fourth line, as the PIO path
// sends them — strict sinks want a dense ACR stream), audio packets by credit
// everywhere else. 48 kHz needs 0.76 packets per pair, so one slot per pair carries
// it with ~24% to spare; the credit accrual above is per pair already.
//
// Audio stays on the BLANKING pairs too, and that took a hardware round to learn: a
// build that put audio on active pairs only (a 45-line = 1.4 ms silence every frame,
// with the credit banked and paid out afterwards) muted the sink ~300 ms of every
// 550 ms, WORSE than the duplicate-packet build before it — the sink's audio FIFO
// does not ride out a gap that long. Real sources spread packets through vblank for
// the same reason. What made blanking pairs a problem in the first place was the DMA
// cadence of a 43-word line, fixed in hdmi_tl_blank (paced word per pixel), not the
// packets themselves.
static bool __not_in_flash_func(hdmi_di_fill)(uint32_t *chars, uint logical_line, bool vs) {
    const hdmi_word_t *src = NULL;
    const hdmi_audio_pkt_t *qpkt = NULL;
    hdmi_audio_pkt_t apkt;
    bool from_q = false;
    // Blanking LINE index, 1-based — the PIO path's own numbering, because this
    // build now carries one island per transmitted LINE as well (see
    // hdmi_isl_second_play). `vs` comes from the caller: the island's ch0 sync
    // bits are baked, so they must match the control words of the buffer they
    // sit in, not the line number used to pick the packet.
    const uint vbl = (di_if_base != 0 && logical_line > di_if_base)
                   ? logical_line - di_if_base
                   : (di_if_base == 0 ? logical_line : 0);
    // Audio packets go out on vsync lines too, encoded with VSYNC=0 in ch0 (ACR and
    // InfoFrames stay out of vsync). The HDMI->VGA converter in front of m2p2's CRT
    // takes no audio at all without them — a ~6-line hole per frame in the sample
    // stream (hw 2026-09-25: D and DF silent, DV and DFV play). The HSTX test card
    // does the same.
    if (vs) {
        if (hdmi_au_pos >= (4u << 24)) {
            const uint32_t qd = aq_wr - aq_rd;
            if (qd != 0 && qd <= HDMI_AQ_LEN) {
                hdmi_au_pos -= (4u << 24);
                hdmi_aq_expand(&aq_blob[aq_rd & (HDMI_AQ_LEN - 1)], &apkt);
                hdmi_pack_blob_ch0(chars, NULL, apkt.hdr, apkt.sp, di_ch0_data_vs, HDMI_BLOB_SW);
                __dmb();
                aq_rd = aq_rd + 1;
                return true;
            }
            hdmi_au_und_ct++;
        }
        src = blob_null_vs;
    }
    else if (vbl == 1) src = blob_acr;
    else if (vbl == 2) qpkt = &if_avi;
    else if (vbl == 3) qpkt = &if_vendor;
    else if (vbl == 4) qpkt = &if_audio;
    // Extra ACR every 4th blanking LINE — the PIO path's cadence exactly (~2000/s on
    // the 644-line modes). Strict sinks recover the audio clock from the ACR stream
    // and stay silent when it is too sparse; see the twin comment in hdmi_di_load.
    else if (vbl != 0 && (vbl & 3) == 0) src = blob_acr;
    else if (hdmi_au_pos >= (4u << 24)) {
        const uint32_t qd = aq_wr - aq_rd;
        if (qd < hdmi_au_qmin) hdmi_au_qmin = qd;
        if (qd > hdmi_au_qmax) hdmi_au_qmax = qd;
        if (qd != 0 && qd <= HDMI_AQ_LEN) {
            hdmi_au_pos -= (4u << 24);
            hdmi_aq_expand(&aq_blob[aq_rd & (HDMI_AQ_LEN - 1)], &apkt);
            qpkt = &apkt;
            from_q = true;
        }
        else { src = blob_null; hdmi_au_und_ct++; }
    }
    else src = blob_null;
    if (src == blob_null && vbl == 0 && HDMI_ACR_ACTIVE_LINES
        && (uint16_t)(logical_line - hdmi_acr_last_line) >= HDMI_ACR_ACTIVE_LINES) {
        src = blob_acr;
        hdmi_acr_last_line = (uint16_t)logical_line;
    }
    if (qpkt) {
        // HDMI_BLOB_SW makes HDMI_CHAR_AT the identity: 32 contiguous words.
        hdmi_pack_blob(chars, NULL, qpkt->hdr, qpkt->sp, HDMI_BLOB_SW);
        if (from_q) {
            __dmb();
            aq_rd = aq_rd + 1;
        }
    } else {
        nf_copy_words(chars, src, 32);
    }
    return from_q;
}

// The island of buffer `o` is about to be transmitted a SECOND time (the buffer plays
// on two consecutive lines with the same words), so it is REFILLED here with the
// packet that line is due — one island per transmitted LINE, which is what the PIO
// path has always done (two palette sets, hdmi_di_load called twice per ISR).
//
// It used to substitute the Null packet instead, because a repeated AUDIO packet is
// four extra samples the pacing never accounted for ("clicks, no music", hw
// 2026-09-22). That was correct and not enough: it left this build with ONE audio
// slot per line PAIR against the PIO path's one per LINE, i.e. 83% slot occupancy
// against 41%, so every ACR / InfoFrame island displaced a whole pair's worth of
// samples and took several pairs to pay back. This sink mutes on gaps that small —
// the same sensitivity the 2026-09-22 round-3 note measured at 1.4 ms — and it kept
// muting ~300 ms of every ~680 ms with the source counters perfect (12000 pkt/s,
// q 64..71, und/skip/dup 0), the link clean (zero bad pixels in 531 captured frames)
// and the video untouched. Refilling doubles the slots and halves every gap.
//
// ORDER MATTERS: this runs BEFORE the newly rendered buffer's own island is filled,
// because `o`'s second play transmits on the NEXT line while the new buffer's island
// transmits a line later — filling the new one first would pop the queue out of
// order and transmit the two 4-sample groups swapped. The PIO path loads `b ^ 1`
// before `b` for exactly this reason.
//
// The caller runs it at the TOP of the ISR, after spinning out the island: the
// deadline is the start of `o`'s SECOND play, i.e. ONE line period, where everything
// else in the ISR has two. The first play is reading `o` right now, the island sits
// at the head of the line, and the read pointer says where the DMA really is — if it
// is not past the island inside `o` (a very late ISR: the second play may already
// have started), the words are left alone, the previous packet repeats, and a repeat
// of an AUDIO packet has its credit burned, exactly as the PIO path's late-ISR skip
// does. With scanlines enabled the second play is the static gray buffer and carries
// no island at all, so the caller skips this entirely — a packet popped there would
// never be transmitted.
static void __not_in_flash_func(hdmi_isl_second_play)(uint o, uint sl) {
    uint32_t *chars = hdmi_isl_chars[o];
    if (!chars) return;
    const uint32_t buf = (uint32_t)dma_lines[o];
    const uint32_t ra = dma_hw->ch[dma_chan].read_addr;
    if (ra >= buf + 4u * HDMI_TL_DI_WORDS && ra <= buf + 4u * hdmi_tl_cap) {
        hdmi_isl_audio[o] = hdmi_di_fill(chars, sl, hdmi_isl_vs[o]);
#if HDMI_LIVE_AUDIO_DIAG
        const uint32_t after = dma_hw->ch[dma_chan].read_addr;
        if (after < buf + 4u * HDMI_TL_DI_WORDS ||
            after > buf + 4u * hdmi_tl_cap)
            hdmi_au_late_write_ct++;
#endif
    } else {
        hdmi_au_skip_ct++;
        hdmi_au_skip_off_w = (int32_t)((int32_t)(ra - buf) / 4);
        hdmi_au_skip_which = o;
        if (hdmi_isl_audio[o]) {
            hdmi_au_dup_ct++;
            hdmi_au_pos = (hdmi_au_pos >= (4u << 24)) ? hdmi_au_pos - (4u << 24) : 0;
        }
    }
}
#else
static void __not_in_flash_func(hdmi_di_load)(uint set, uint logical_line) {
    const hdmi_word_t *src = NULL;
    const hdmi_audio_pkt_t *qpkt = NULL;
    hdmi_audio_pkt_t apkt;      // an audio packet rebuilt from its queue entry
    bool from_q = false;

    // The line-clock audio meter credit (hdmi_au_pos) is accrued by the ISR
    // once per line pair — this loader only SPENDS it, because with scanlines
    // enabled it runs once (not twice) per pair.

    // Pair-level vsync check: the pair's render line is the odd one.
    const uint pr = (logical_line & 1) ? logical_line : logical_line - 1;
    const uint vbl = (di_if_base != 0 && logical_line > di_if_base)
                         ? logical_line - di_if_base
                         : (di_if_base == 0 ? logical_line : 0);
    // Vsync pairs carry AUDIO too, with VSYNC=0 baked into ch0 (see the twin comment
    // in the expander's hdmi_di_fill: the m2p2 CRT converter needs it); ACR and the
    // InfoFrames stay out of vsync.
    const bool vsp = (pr >= di_vs_start) && (pr < di_vs_end);
    if (vsp) {
        src = blob_null_vs;
        if (hdmi_au_pos >= (4u << 24)) {
            const uint32_t qd = aq_wr - aq_rd;
            if (qd != 0 && qd <= HDMI_AQ_LEN) {
                hdmi_au_pos -= (4u << 24);
                hdmi_aq_expand(&aq_blob[aq_rd & (HDMI_AQ_LEN - 1)], &apkt);
                qpkt = &apkt;
                from_q = true;
                src = NULL;
            } else hdmi_au_und_ct++;
        }
    }
    else if (vbl == 1) src = blob_acr;                          // ACR — first of many per frame (see below)
    else if (vbl == 2) qpkt = &if_avi;                          // AVI once per frame (raw, encoded below)
    else if (vbl == 3) qpkt = &if_vendor;                       // Vendor Specific (HDMI mode signal — keeps sink in HDMI, not DVI)
    else if (vbl == 4) qpkt = &if_audio;                        // Audio InfoFrame once per frame
    else if (vbl != 0 && (vbl & 3) == 0) src = blob_acr;        // extra ACR every 4th vblank line (vbl 8,12,16,...). Strict sinks (Philips/Sony) recover the audio clock from the ACR stream and need it FAR more often than once/frame to lock the PLL — they stay silent at 1/frame even though lenient sinks (Xiaomi) accept it. frank-nes/SpeccyP send ACR this often. Displaced audio-packet lines are recovered by the credit metering (long-run delivery unchanged).
    else if (hdmi_au_pos >= (4u << 24)) {
        // Credit for one packet (4 samples) available. Pop only when the
        // queue has one (and the depth is sane; a desynced/wrapped pair —
        // defensive, see hdmi_audio_init — is treated as empty). Credit is
        // spent ONLY on an actual pop: an empty queue emits Null and keeps
        // the credit (capped by the ISR), so emission resumes the moment the
        // producer catches up.
        const uint32_t qd = aq_wr - aq_rd;
        if (qd < hdmi_au_qmin) hdmi_au_qmin = qd;
        if (qd > hdmi_au_qmax) hdmi_au_qmax = qd;
        if (qd != 0 && qd <= HDMI_AQ_LEN) {
            hdmi_au_pos -= (4u << 24);
            hdmi_aq_expand(&aq_blob[aq_rd & (HDMI_AQ_LEN - 1)], &apkt);
            qpkt = &apkt;
            from_q = true;
        }
        else { src = blob_null; hdmi_au_und_ct++; }
    }
    else src = blob_null;
    if (src == blob_null && vbl == 0 && HDMI_ACR_ACTIVE_LINES
        && (uint16_t)(logical_line - hdmi_acr_last_line) >= HDMI_ACR_ACTIVE_LINES) {
        src = blob_acr;
        hdmi_acr_last_line = (uint16_t)logical_line;
    }
    aq_set_audio[set] = from_q;

    // The set's 16 slots of the control page. One copy: the island bytes are in a
    // control record, which reads this page whatever the byte's position (until
    // 2026-12-18 they were palette slots and had to be written to both pages).
    const uint slot = HDMI_SLOT_IX(set ? IDX_DI_DATA2_BASE : IDX_DI_DATA_BASE, 0);
    hdmi_word_t *dst  = HDMI_CTL + slot;
    hdmi_word_t *dstb = NULL;
    // nf_copy_*, not plain loops: GCC turns these into flash-resident memcpy
    // calls, which stall behind GS/Gigascreen XIP traffic (see hdmi_isr_mode).
    if (qpkt) {
        // Encode the raw packet (an audio packet from the queue, or one of the
        // three InfoFrames) straight into the control page (see
        // hdmi_audio_pkt_t). hdmi_pack_blob writes all 32 characters of each.
        hdmi_pack_blob_ch0(dst, dstb, qpkt->hdr, qpkt->sp, vsp ? di_ch0_data_vs : di_ch0_data,
                           HDMI_SLOT_WORDS);
        if (from_q) {
            __dmb();
            aq_rd = aq_rd + 1;
        }
    } else {
        // Skipping this copy when the set already holds the same static blob was
        // tried and REVERTED (hw 2026-09-08): measured nothing. copying the 32
        // characters is ~128 cycles, the sets alternate with audio packets so a
        // same-blob repeat lands ~38% of the time, and 0.38 x 2 x 0.34 µs is
        // 0.06 ms a frame — below the noise on c1, which did not move (15.3 ms
        // before and after). Not worth the per-set state plus an invalidation
        // contract resting on three other places continuing to skip the DI slots.
        nf_copy_slots(dst, src, 16);
    }
    if (hdmi_x3_on) hdmi_x3_pack_island(set, vsp);
}
#endif // !HDMI_EXPANDER

// Line 0 of a frame with an odd line count (lines 0..v_total, v_total even): the
// buffer rendered on the last odd line plays a third time on the next line, so give
// it a fresh island (a new packet, not the one already sent twice) and the one line
// of audio credit the pair accrual does not cover. See the call in the line ISR.
static void __attribute__((noinline)) __not_in_flash_func(hdmi_odd_wrap)(uint playing, uint v_total, uint32_t isr_t0) {
    if (!hdmi_vmap_cur) {
        hdmi_au_pos += (aq_wr - aq_rd) > HDMI_AU_TARGET ? hdmi_au_spl24_hi : hdmi_au_spl24_lo;
        if (hdmi_au_pos > hdmi_au_cap) hdmi_au_pos = hdmi_au_cap;
    }
#if HDMI_EXPANDER
    const uint32_t past = (uint32_t)dma_lines[playing] + 4u * HDMI_TL_DI_WORDS;
    while (dma_hw->ch[dma_chan].read_addr < past && time_us_32() - isr_t0 < HDMI_AU_DI_GUARD_US)
        tight_loop_contents();
    hdmi_isl_second_play(playing, v_total);
#else
    while (time_us_32() - isr_t0 < HDMI_AU_DI_GUARD_US) tight_loop_contents();
    hdmi_di_load(playing, v_total);
#endif
}


// ---------- init ----------

// Pick ACR N/CTS for the real TMDS pixel clock (clk_sys / (pio_div * 10)).
// The CEA-861/HDMI recommended N for the configured Fs goes FIRST: strict sinks
// size their audio clock-regeneration PLL for it. The list used to start with a
// flat 4096 — the recommended N for the OLD 32 kHz rate — which at 48 kHz sits
// at the very bottom of the spec's allowed window (128*Fs/1500 = 4096) and both
// divide 25.2 MHz cleanly, so the scan always picked the marginal one
// (N=4096/CTS=16800 instead of 6144/25200, seen in every boot log).
// Fall back to other N if the clock doesn't divide cleanly.
static void hdmi_pick_acr(uint32_t pix_hz, uint32_t *n_out, uint32_t *cts_out) {
    const uint64_t denom = 128ull * HDMI_AUDIO_FS;  // 6,144,000 @48k
    static const uint16_t n_cand[] = {
        (HDMI_AUDIO_FS == 32000) ? 4096 : (HDMI_AUDIO_FS == 44100) ? 6272 : 6144,
        4096, 6144, 6272, 6000, 6720, 5120, 12288 };
    for (unsigned i = 0; i < sizeof(n_cand) / sizeof(n_cand[0]); i++) {
        uint64_t num = (uint64_t)pix_hz * n_cand[i];
        if (num % denom == 0) {
            *n_out = n_cand[i];
            *cts_out = (uint32_t)(num / denom);
            return;
        }
    }
    *n_out = 6144;
    *cts_out = (uint32_t)(((uint64_t)pix_hz * 6144 + denom / 2) / denom);
}

#if HDMI_EXPANDER
// Geometry and control words of the current mode, from the same constants the PIO
// path bakes into palette slots 240..243 and 216..239. A pure function of the mode;
// called from hdmi_init (core1) and hdmi_audio_hw_init (core0, which may run first).
static void hdmi_tl_setup(void) {
    const struct video_mode_t m = graphics_get_video_mode(get_video_mode());
    hdmi_tl_g = hdmi_tl_geom(m.h_sync_bytes, m.h_bp_bytes, m.h_fp_bytes, m.screen_width);
    // TMDS control symbols CTL(c0, c1); on ch0 they are (H, V).
    const uint16_t CTL00 = 0b1101010100, CTL01 = 0b0010101011;
    const uint16_t CTL10 = 0b0101010100, CTL11 = 0b1010101011;
    const uint16_t GB_DI = 0b0100110011, GB_VID = 0b1011001100;
    // Argument order of get_ser_diff_data is (ch2, ch1, ch0); ch0 carries the syncs.
    hdmi_tl_w.sync[1][1] = get_ser_diff_data(CTL00, CTL00, CTL11);   // blanking idle
    hdmi_tl_w.sync[1][0] = get_ser_diff_data(CTL00, CTL00, CTL10);   // hsync pulse
    hdmi_tl_w.sync[0][1] = get_ser_diff_data(CTL00, CTL00, CTL01);   // vsync line, idle
    hdmi_tl_w.sync[0][0] = get_ser_diff_data(CTL00, CTL00, CTL00);   // hsync inside vsync
    // Data Island preamble CTL0=1 CTL1=0 CTL2=1 CTL3=0 over the asserted hsync.
    hdmi_tl_w.di_pre[1] = get_ser_diff_data(CTL01, CTL01, CTL10);
    hdmi_tl_w.di_pre[0] = get_ser_diff_data(CTL01, CTL01, CTL00);
    // Island guard bands: ch0 = TERC4({1,1,V,H}), ch1 = ch2 = 0b0100110011. The
    // trailing pair (px 42,43) may already be in the back porch on the 32-px-sync
    // modes, where H is 1.
    const int hs_px = hdmi_tl_g.hs_px;
    for (int p = 0; p < 2; p++) {
        const uint8_t h_trail = ((HDMI_TL_DI_PX - HDMI_TL_DI_GUARD_PX + p) < hs_px) ? 0 : 1;
        hdmi_tl_w.di_guard[1][p] = get_ser_diff_data(GB_DI, GB_DI, terc4_table[0b1110]);
        hdmi_tl_w.di_trail[1][p] = get_ser_diff_data(GB_DI, GB_DI, terc4_table[0b1110 | h_trail]);
        hdmi_tl_w.di_guard[0][p] = get_ser_diff_data(GB_DI, GB_DI, terc4_table[0b1100]);
        hdmi_tl_w.di_trail[0][p] = get_ser_diff_data(GB_DI, GB_DI, terc4_table[0b1100 | h_trail]);
    }
    // Video preamble CTL0=1 CTL1=0 CTL2=0 CTL3=0 at the end of the back porch, then
    // the video guard band (HDMI 1.4b §5.2.2.1).
    hdmi_tl_w.video_pre   = get_ser_diff_data(CTL00, CTL01, CTL11);
    hdmi_tl_w.video_guard = get_ser_diff_data(GB_VID, GB_DI, GB_VID);
    hdmi_tl_ready = true;
}

static void hdmi_scanline_line_rebuild(bool audio) {
    if (!hdmi_tl_ready) return;
    // hdmi_tl_scanline paces the front porch a word per pixel: ~12 words + fp_px must
    // fit the 64-word buffer. A mode with a longer front porch (none ship one; the big
    // modes, which have scanlines off anyway, keep theirs at 32 px) gets no scanline
    // line rather than a buffer overrun — a 416-px porch once wrote ~430 words here
    // and took both cores down (hw 2026-10-09, 1280x720 @378 test build).
    if (12u + hdmi_tl_g.fp_px > sizeof(hdmi_scanline_line) / sizeof(hdmi_scanline_line[0])) {
        hdmi_scanline_line_n = 0;
        return;
    }
    hdmi_scanline_line_n = hdmi_tl_scanline(hdmi_scanline_line, &hdmi_tl_g, &hdmi_tl_w,
                                            audio ? 1 : 0, hdmi_tmds_level888(hdmi_scanline_gray() & 0x00ffffffu));
    hdmi_desc[2][0] = (uint32_t)hdmi_scanline_line_n;
    hdmi_desc[2][1] = (uint32_t)hdmi_scanline_line;
}
#endif // HDMI_EXPANDER

// What the Speed Test's SRAM row reports beside its MB/s: which back-end drives the
// pins and how much the video DMA moves per line (all its channels together).
void hdmi_video_stats(const char **backend, unsigned *dma_bytes_per_line) {
    const struct video_mode_t m = graphics_get_video_mode(get_video_mode());
#if HDMI_EXPANDER
    *backend = "HDMI HSTX (TMDS encoder)";
    // Active line: island block, porch runs, preamble + guard, the TMDS command, one
    // word per output pixel, the front porch — one 32-bit transfer per word.
    // (A blanking line is paced word per pixel and moves about as much — hdmi_tl_blank.)
    *dma_bytes_per_line = 4u * (unsigned)((hdmi_audio_enabled ? 39 + 4 : 0) + 4 + 1
                                          + 2 * m.screen_width + 2);
#elif HDMI_HSTX
    *backend = "HDMI HSTX (raw words)";
    *dma_bytes_per_line = (unsigned)m.line_bytes * (1u + 4u + 2u * 4u);   // byte, address, two words
#else
    *backend = "HDMI PIO";
    *dma_bytes_per_line = (unsigned)m.line_bytes * (1u + 4u + 4u * 4u);   // byte, address, four words
#endif
}

static uint32_t hdmi_acr_n, hdmi_acr_cts;

// Configured serializer clock, not a physical frequency measurement.
// Speed Test: the timing the line ISR really runs (the snapshot, v_total included
// as last published by hdmi_update_mode_timing) and the frame count it keeps.
void hdmi_live_mode(struct video_mode_t *out) { *out = hdmi_isr_mode; }
uint32_t hdmi_frames(void) { return hdmi_frame_ct; }

void hdmi_audio_clock_stats(uint32_t *pixel_hz, uint32_t *n, uint32_t *cts) {
#if HDMI_HSTX
    *pixel_hz = clock_get_hz(clk_hstx) / HDMI_HSTX_CLKDIV;
#else
    const struct video_mode_t m = graphics_get_video_mode(get_video_mode());
    *pixel_hz = (uint32_t)((float)clock_get_hz(clk_sys) / (m.pio_clk_div * 10.0f));
#endif
    *n = hdmi_acr_n;
    *cts = hdmi_acr_cts;
}

bool hdmi_audio_meter(uint32_t *pops, uint32_t *credit_spl, uint32_t *cap_spl) {
    *pops = aq_rd;
    *credit_spl = (uint32_t)(hdmi_au_pos >> 24);
    *cap_spl = (uint32_t)(hdmi_au_cap >> 24);
    return hdmi_audio_enabled;
}

static void __attribute__((noinline)) hdmi_audio_hw_init(void) {
    // Buffers not allocated (subsystem off / OOM) — audio stays disabled
    if (!aq_blob) return;
    struct video_mode_t mode = graphics_get_video_mode(get_video_mode());
    // Island block (22 bytes) + ≥2 bytes control + video preamble (4) + guard (1)
    // must fit into hsync + back porch
    if (mode.h_sync_bytes + mode.h_bp_bytes < 31) return;

    // All conv_color entries and static blobs are constants of the video mode
    // (which can't change without a reboot). On subsequent resets, skip the
    // write entirely: overwriting conv_color preamble/guard entries while the
    // core1 HDMI ISR is reading them produces a torn symbol → invalid
    // TERC4 → TV loses signal lock (picture goes black).
    if (hdmi_audio_enabled) return;

    hdmi_build_terc_luts();

    // ch0 of the 32 packet characters: D0=HSYNC level, D1=VSYNC level, D3=1
    // except the first character. Line layout (SpeccyP placement — the one
    // this TV's audio decoder accepted): bytes [0..3] DI preamble (inside the
    // hsync pulse), [4] leading guard, [5..20] packet (px 10..41), [21]
    // trailing guard. On 32px-sync modes the tail crosses into the back
    // porch (level 1) — the per-character bake handles both.
    const int hs_px = mode.h_sync_bytes * 2;
    for (int pc = 0; pc < 32; pc++) {
        const int px = 10 + pc;  // 8px preamble + 2px leading guard before the packet
        const uint8_t h = (px < hs_px) ? 0 : 1;
        di_ch0_data[pc]    = h | 0b0010 | (pc == 0 ? 0 : 0b1000);
        di_ch0_data_vs[pc] = h |          (pc == 0 ? 0 : 0b1000);
    }
    di_if_base = (mode.v_active < mode.v_total) ? (uint)mode.v_active : 0;
    di_vs_start = (uint)mode.vsync_start;
    di_vs_end = (uint)mode.vsync_end;

#if HDMI_EXPANDER
    hdmi_tl_setup();   // the control and guard words above live in hdmi_tl_w
#else
    // Static control-page entries. Argument order of get_ser_diff_data is
    // (ch2, ch1, ch0) — ch0 carries syncs.
    {
    hdmi_word_t *cc = HDMI_CTL;
    const uint16_t CTL00 = 0b1101010100;        // CTLx = {0,0}
    const uint16_t CTL01 = 0b0010101011;        // CTLx = {0,1}
    const uint16_t SYNC_H1V1 = 0b1010101011;    // ch0 control: blanking idle
    const uint16_t SYNC_H0V1 = 0b0101010100;    // ch0 control: hsync pulse
    const uint16_t SYNC_H0V0 = 0b1101010100;    // ch0 control: hsync pulse, vsync line
    const uint16_t GB_DI = 0b0100110011;        // data island guard, ch1/ch2
    const uint16_t GB_VID = 0b1011001100;       // video guard, ch0/ch2

    // Data island preamble: CTL0=1 CTL1=0 CTL2=1 CTL3=0; px 0..7, inside the
    // hsync pulse (ch0 carries the asserted sync levels)
    hdmi_word_t pre = get_ser_diff_data(CTL01, CTL01, SYNC_H0V1);
    cc[HDMI_SLOT_IX(IDX_DI_PREAMBLE, 0)] = pre;
    cc[HDMI_SLOT_IX(IDX_DI_PREAMBLE, 1)] = pre;
    hdmi_word_t pre_vs = get_ser_diff_data(CTL01, CTL01, SYNC_H0V0);
    cc[HDMI_SLOT_IX(IDX_DI_PREAMBLE_VS, 0)] = pre_vs;
    cc[HDMI_SLOT_IX(IDX_DI_PREAMBLE_VS, 1)] = pre_vs;
    // Island guard bands: ch0 = TERC4({1,1,VSYNC,HSYNC}), ch1=ch2=0b0100110011.
    // Leading guard px 8,9 (inside hsync); trailing guard px 42,43.
    for (int p = 0; p < 2; p++) {
        const uint8_t h_trail = ((42 + p) < hs_px) ? 0 : 1;
        cc[HDMI_SLOT_IX(IDX_DI_GUARD, p)]          = get_ser_diff_data(GB_DI, GB_DI, terc4_table[0b1110]);
        cc[HDMI_SLOT_IX(IDX_DI_GUARD_TRAIL, p)]    = get_ser_diff_data(GB_DI, GB_DI, terc4_table[0b1110 | h_trail]);
        cc[HDMI_SLOT_IX(IDX_DI_GUARD_VS, p)]       = get_ser_diff_data(GB_DI, GB_DI, terc4_table[0b1100]);
        cc[HDMI_SLOT_IX(IDX_DI_GUARD_TRAIL_VS, p)] = get_ser_diff_data(GB_DI, GB_DI, terc4_table[0b1100 | h_trail]);
    }
    // Video preamble: CTL0=1 CTL1=0 CTL2=0 CTL3=0; sits at the end of back porch
    hdmi_word_t vp = get_ser_diff_data(CTL00, CTL01, SYNC_H1V1);
    cc[HDMI_SLOT_IX(IDX_VIDEO_PREAMBLE, 0)] = vp;
    cc[HDMI_SLOT_IX(IDX_VIDEO_PREAMBLE, 1)] = vp;
    // Video guard band: fixed 10-bit patterns per HDMI 1.4b §5.2.2.1
    hdmi_word_t vg = get_ser_diff_data(GB_VID, GB_DI, GB_VID);
    cc[HDMI_SLOT_IX(IDX_VIDEO_GUARD, 0)] = vg;
    cc[HDMI_SLOT_IX(IDX_VIDEO_GUARD, 1)] = vg;
    }

    // The static scanline (gray) buffer plays as active video — it needs the
    // video preamble + guard band too (no island: its line head stays control)
    {
        // (stream offset of line byte p in the first record: 2 + 1 + p)
        const int bp_end = 3 + mode.h_sync_bytes + mode.h_bp_bytes;
        if (hdmi_scanline_buf && hdmi_cv_ok && !hdmi_x3_on) {
            for (int i = 0; i < 4; i++) hdmi_scanline_buf[bp_end - 5 + i] = IDX_VIDEO_PREAMBLE;
            hdmi_scanline_buf[bp_end - 1] = IDX_VIDEO_GUARD;
        }
    }
#endif // !HDMI_EXPANDER

    // ACR for the real pixel clock; 31250 Hz is declared via N/CTS only
    // The pixel clock is the mode's TMDS rate / 10 whatever clk_sys is. Deriving it
    // from clk_sys / pio_clk_div gave the BOOT clock's answer: this runs in setup(),
    // before the switch to Config::cpu_mhz, and the 27/54 MHz modes (sys_clk 540)
    // then declared 25.2 MHz in ACR. Identical for every other mode. The HSTX path had
    // the same bug through hdmi_hstx_pixel_hz(), which reads the live clk_sys: on PCp2
    // (boot clock 252) every 540 MHz mode sent CTS 25200 for a 27 MHz pixel and paced
    // the audio packets for it — an empty queue and no sound (hw 2026-10-09). The modes
    // HSTX offers all have an exact clk_hstx divider, so TMDS / 10 is the real figure.
    uint32_t pix_hz = (uint32_t)(mode.tmds_mhz ? mode.tmds_mhz : TMDS_STD_MHZ) * 100000u;
    uint32_t acr_n, acr_cts;
    hdmi_pick_acr(pix_hz, &acr_n, &acr_cts);
    hdmi_acr_n = acr_n; hdmi_acr_cts = acr_cts;

    // Bang-bang credit rates per transmitted line, .24 fixed point. pix_hz is
    // the TMDS pixel clock; each line buffer byte (conv_color symbol) covers 2
    // pixels, so lines/sec = pix_hz / (2 * line_bytes). Nominal credit is
    // Fs * 2^24 / lines_per_sec; hi/lo = ±1% (see hdmi_au_spl24_hi declaration).
    const uint32_t lines_per_sec = pix_hz / (2u * (uint32_t)mode.line_bytes);
    const uint32_t spl24 = (uint32_t)(((uint64_t)HDMI_AUDIO_FS * (1u << 24)
                                       + lines_per_sec / 2) / lines_per_sec);
    hdmi_au_spl24_hi = spl24 + spl24 / 100;
    hdmi_au_spl24_lo = spl24 - spl24 / 100;

    // Credit ceiling = enough to bank the longest no-pop run (InfoFrame burst +
    // vsync) without clamping; clamping there under-delivers and the sink mutes
    // (576p50 @48kHz: 9-line contiguous run, vsync_start right after the 4
    // InfoFrame lines). InfoFrames span 4 lines from di_if_base+1 (lines 1..4
    // when no vblank); vsync is [vsync_start, vsync_end). The runs merge into
    // one when adjacent/overlapping, else the longest is max(4, vsync width).
    const uint if0 = (di_if_base ? di_if_base : 0) + 1;
    const uint if1 = if0 + 4;
    const uint vs0 = (uint)mode.vsync_start, vs1 = (uint)mode.vsync_end;
    uint nopop_run;
    if (if0 <= vs1 && vs0 <= if1) {                       // merged run
        const uint lo = if0 < vs0 ? if0 : vs0;
        const uint hi = if1 > vs1 ? if1 : vs1;
        nopop_run = hi - lo;
    } else {                                              // disjoint
        const uint vw = vs1 - vs0;
        nopop_run = vw > 4 ? vw : 4;
    }
    // run*spl24_hi (per-line credit at the +1% accrual) + 2 packets headroom
    // for start-of-run leftover and pair quantization. The post-run catch-up is
    // bounded by the queue backlog, not this cap, so the headroom is harmless.
    uint64_t cap = (uint64_t)nopop_run * hdmi_au_spl24_hi + (8u << 24);
#if HDMI_EXPANDER
    // One island per rendered PAIR, and the ACR on every second blanking pair: over
    // vertical blanking the credit accrues on every pair (0.76 packets each) but can
    // be spent on only about half of them, so the difference (~8 packets at 480p)
    // must be BANKED and paid out over the active lines — where every pair carries
    // audio, 240 slots against ~183 packets. The run-sized cap above clamped exactly
    // that away: ~8% of the samples never left, the producer queue overflowed every
    // ~1.5 s, and the sink heard a click each time (hw 2026-09-22, PCp2, first TMDS
    // build). The catch-up is at most 1 packet per pair = 1.3x the nominal rate, for
    // a few milliseconds a frame — not the 4x-per-line burst the small cap guarded
    // against on the PIO path. The whole accrual is banked rather than the exact
    // excess: a few packets of slack cost nothing here.
    {
        const uint blank_pairs = (uint)(mode.v_total - mode.v_active + 1) / 2u;
        cap += (uint64_t)blank_pairs * 2u * hdmi_au_spl24_hi;
    }
#endif
    hdmi_au_cap = cap < (8u << 24) ? (8u << 24) : cap;

    printf("hdmi_audio_hw_init: mode=%d hs=%d bp=%d v_act=%d v_tot=%d pix=%lu N=%lu CTS=%lu lps=%lu spl24=%lu run=%u cap=%lu\n",
           get_video_mode(), mode.h_sync_bytes, mode.h_bp_bytes, mode.v_active, mode.v_total,
           (unsigned long)pix_hz, (unsigned long)acr_n, (unsigned long)acr_cts,
           (unsigned long)lines_per_sec, (unsigned long)spl24,
           nopop_run, (unsigned long)(hdmi_au_cap >> 24));

    hdmi_build_null_blob();
    hdmi_build_acr_blob(acr_cts, acr_n);
    hdmi_build_audio_if_blob();
    hdmi_build_avi_if_blob(&mode, pix_hz);
    hdmi_build_vendor_if_blob();

    if (!hdmi_audio_enabled) {
        // Null-fill only on first init: once the ISR is running it manages both
        // sets itself, and a concurrent memcpy would produce a torn BCH packet
        // that makes the TV mute for ~0.5 s.
#if !HDMI_EXPANDER
        nf_copy_slots(&HDMI_CTL[HDMI_SLOT_IX(IDX_DI_DATA_BASE, 0)],  blob_null, 16);
        nf_copy_slots(&HDMI_CTL[HDMI_SLOT_IX(IDX_DI_DATA2_BASE, 0)], blob_null, 16);
#endif
        aq_set_audio[0] = aq_set_audio[1] = false;
        hdmi_au_pos = 0;
#if HDMI_HSTX && HDMI_HSTX_TRACE && !HDMI_EXPANDER
        // The Data Island is the one place where the HSTX word size changes the
        // LAYOUT and not just the content: 32 characters into 16 slots of which
        // only the first two words are used. Print what actually landed — a flat
        // copy would fill eight slots and leave eight stale, which the sink reports
        // as nothing at all while the picture stays perfect.
        {
            const hdmi_word_t *cc0 = HDMI_CTL;
            int zero = 0, tail = 0;
            for (int i = 0; i < 16; i++) {
                for (int px = 0; px < 2; px++)
                    if (!cc0[HDMI_SLOT_IX(IDX_DI_DATA_BASE + i, px)]) zero++;
                for (int w = 2; w < HDMI_SLOT_WORDS; w++)
                    if (cc0[(IDX_DI_DATA_BASE + i) * HDMI_SLOT_WORDS + w]) tail++;
            }
            printf("hdmi_hstx: DI set0 slots %d..%d: %d/32 words zero, %d tail words dirty\n",
                   IDX_DI_DATA_BASE, IDX_DI_DATA_BASE + 15, zero, tail);
            for (int i = 0; i < 16; i += 4) {
                printf("hdmi_hstx:   %2d: %08x %08x  %08x %08x  %08x %08x  %08x %08x\n", i,
                    (unsigned)cc0[HDMI_SLOT_IX(IDX_DI_DATA_BASE + i + 0, 0)],
                    (unsigned)cc0[HDMI_SLOT_IX(IDX_DI_DATA_BASE + i + 0, 1)],
                    (unsigned)cc0[HDMI_SLOT_IX(IDX_DI_DATA_BASE + i + 1, 0)],
                    (unsigned)cc0[HDMI_SLOT_IX(IDX_DI_DATA_BASE + i + 1, 1)],
                    (unsigned)cc0[HDMI_SLOT_IX(IDX_DI_DATA_BASE + i + 2, 0)],
                    (unsigned)cc0[HDMI_SLOT_IX(IDX_DI_DATA_BASE + i + 2, 1)],
                    (unsigned)cc0[HDMI_SLOT_IX(IDX_DI_DATA_BASE + i + 3, 0)],
                    (unsigned)cc0[HDMI_SLOT_IX(IDX_DI_DATA_BASE + i + 3, 1)]);
            }
            printf("hdmi_hstx: DI pre=%08x guard=%08x trail=%08x vidpre=%08x vidguard=%08x\n",
                   (unsigned)cc0[HDMI_SLOT_IX(IDX_DI_PREAMBLE, 0)],
                   (unsigned)cc0[HDMI_SLOT_IX(IDX_DI_GUARD, 0)],
                   (unsigned)cc0[HDMI_SLOT_IX(IDX_DI_GUARD_TRAIL, 0)],
                   (unsigned)cc0[HDMI_SLOT_IX(IDX_VIDEO_PREAMBLE, 0)],
                   (unsigned)cc0[HDMI_SLOT_IX(IDX_VIDEO_GUARD, 0)]);
        }
#endif
        // Pre-fill the latency cushion with silent audio packets (the sample
        // ring is still zeroed — audio isn't enabled yet, so no concurrency):
        // the full target depth exists from the very first emitted island and
        // the bang-bang never has to build it by underpacing real audio.
        for (int i = 0; i < HDMI_AU_TARGET; i++)
            hdmi_encode_audio_blob(&aq_blob[(aq_wr + i) & (HDMI_AQ_LEN - 1)]);
        aq_wr = aq_wr + HDMI_AU_TARGET;
        hdmi_audio_rd = hdmi_audio_wr;  // encoding consumed zeroed ring; rewind
        __dmb();
        hdmi_audio_enabled = true;
#if HDMI_EXPANDER
        hdmi_scanline_line_rebuild(true);   // active lines now carry the video guards
#endif
    }
}

int hdmi_audio_dbg_stage(void) {
#if HDMI_AUDIO_DEBUG_STAGES
    if (!hdmi_audio_enabled) return -1;
    return (hdmi_dbg_frame_ct >> 10) & 3;
#else
    return -1;
#endif
}

void hdmi_audio_dbg_stats(uint32_t *q_prod, uint32_t *q_cons, uint32_t *s_prod, uint32_t *s_cons) {
    *q_prod = aq_wr;
    *q_cons = aq_rd;
    *s_prod = hdmi_audio_wr;
    *s_cons = hdmi_audio_rd;
}

// 1 Hz health line, called from ESPectrum::loop (core0). Read-and-reset is
// lossy against the core1 writers — fine for a diagnostic. q= packet-queue
// watermarks (target 64/128; min pinned at 0 = producer starved, max pinned at
// 128 = consumer starved), skip/dup = late-ISR set-rewrite skips (dup = the
// repeat carried an audio packet — each is 4 extra samples at the sink),
// und = pops that found the queue empty (each is a 4-sample hole), gap/dur =
// worst inter-ISR gap / time inside the ISR since the last line (µs; the
// isr_gap<45 guard and the ~32 µs line period are the scales to read them
// against). NB: Video.cpp's PERF_TRACE block read-and-resets gap/dur too — with
// both enabled each line sees only its share.
// Read-and-reset the audio health counters for a caller's own log line (the
// [PERF] aud: line in Video.cpp). Same counters as hdmi_audio_health_dump —
// with both enabled each sees only its share of the window.
void hdmi_audio_health_snapshot(uint32_t *und, uint32_t *skip, uint32_t *dup,
                                uint32_t *qmin, uint32_t *qmax) {
    *und = hdmi_au_und_ct; *skip = hdmi_au_skip_ct; *dup = hdmi_au_dup_ct;
    *qmin = (hdmi_au_qmin == 0xFFFFFFFFu) ? 0 : hdmi_au_qmin; *qmax = hdmi_au_qmax;
    hdmi_au_und_ct = 0; hdmi_au_skip_ct = 0; hdmi_au_dup_ct = 0;
    hdmi_au_qmin = 0xFFFFFFFFu; hdmi_au_qmax = 0;
}

// Session totals for the Speed Test (2026-11-28, m2p2 HSTX 720x576: a rare ~1 s mute
// during AY music, picture fine). The Speed Test's own window is one second with the
// OSD up and the guest paused, so it can never catch a rare event during play. Core0
// folds the 1 s counters in here once a second (flash, cold: one call a frame from the
// main loop) — the ISR is untouched. A "bad" second had und/skip/dup; `hold` is the PCM
// timer finding no ZX sample (a late emulated frame: the guest, not the HDMI path);
// a late ISR is a gap past 3 line periods. If a mute is heard and every total stays
// zero, the source sent a clean stream and the sink muted on its own.
static uint32_t hs_und, hs_skip, hs_dup, hs_hold, hs_bad, hs_late, hs_gap, hs_secs;
static uint32_t hs_qmin = 0xFFFFFFFFu, hs_hold_last;
static uint64_t hs_next, hs_bad_us;
void hdmi_audio_session_tick(uint32_t hold_ct) {
    if (!hdmi_audio_enabled) return;
    const uint64_t now = time_us_64();
    if (now < hs_next) return;
    // A window that ran long (the OSD held core0, the guest paused) is not play: its
    // holds are the pause itself. Fold only ~1 s windows.
    const bool first = (hs_next == 0) || (now - hs_next > 500000ull);
    hs_next = now + 1000000ull;
    uint32_t und, skip, dup, qmin, qmax;
    const uint32_t gap = hdmi_irq_max_gap_us;
    hdmi_irq_max_gap_us = 0;   // nobody else resets it on HSTX (hdmi_tmds_stall_log is PIO-only)
    hdmi_audio_health_snapshot(&und, &skip, &dup, &qmin, &qmax);
    const uint32_t hold = hold_ct - hs_hold_last;
    hs_hold_last = hold_ct;
    if (first) return;         // the first window started at boot: not play
    hs_secs++;
    hs_und += und; hs_skip += skip; hs_dup += dup; hs_hold += hold;
    if (und | skip | dup) { hs_bad++; hs_bad_us = now; }
    if (qmax && qmin < hs_qmin) hs_qmin = qmin;
    if (gap > hs_gap) hs_gap = gap;
    if (gap > 100) hs_late++;
}
void hdmi_audio_session_stats(uint32_t out[10]) {
    out[0] = hs_secs; out[1] = hs_und; out[2] = hs_skip; out[3] = hs_dup; out[4] = hs_hold;
    out[5] = hs_bad;  out[6] = hs_bad_us ? (uint32_t)((time_us_64() - hs_bad_us) / 1000000ull) : 0;
    out[7] = hs_qmin == 0xFFFFFFFFu ? 0 : hs_qmin; out[8] = hs_gap; out[9] = hs_late;
}

// The TMDS state machine never waits on its FIFO while the DMA chain keeps up: the
// stream is continuous through blanking. A TXSTALL means a pixel came late, i.e.
// the line ran long and a strict sink (a capture card) loses lock. Logged once a
// second, only when it happened (1024x768 x3 runs the chain at one index per pixel).
// Counted per frame in the line ISR, printed here at most once a second. Called from
// ESPectrum::netBackgroundTick(), i.e. from loop() AND from every modal wait — the
// "keep this video mode?" box included, which is where a new mode is first seen.
void hdmi_tmds_stall_log(void) {
#if !HDMI_HSTX
    static uint64_t next = 0;
    static uint32_t last_st = 0, last_fr = 0, lines = 0;
    static bool perf_on = false;
    const uint64_t now = time_us_64();
    if (now < next) return;
    next = now + 1000000ull;
    const uint32_t st = hdmi_tmds_stall_frames, fr = hdmi_frame_ct;
    // The line ISR's worst inter-IRQ gap and duration over the same second: they split
    // an underrun into "the ISR came late" (gap well past the ~32 us line period: core1
    // had IRQs off, or was parked) and "the ISR was on time, the feeder DMA was not"
    // (gap and dur ordinary). Read and reset here once a second; the Speed Test
    // measures its own window with sleep_ms and never comes through this tick meanwhile.
    const uint32_t gap = hdmi_irq_max_gap_us, dur = hdmi_irq_max_dur_us;
    hdmi_irq_max_gap_us = 0;
    hdmi_irq_max_dur_us = 0;
    // Bus-fabric performance counters (RP2350 BUSCTRL, 24-bit saturating, cleared by a
    // write), per second: FASTPERI is the bridge the PIO FIFOs and the DMA registers
    // sit behind — the HDMI feeder writes the TMDS FIFO through it; XIP_MAIN0 is core0's
    // XIP port (saturated whenever a machine streams PSRAM — normal). These never named
    // the 2026-10-22 underruns by themselves (they moved with core0's polling, the
    // underruns did not); what did was tagging core0's code and probing TXSTALL from
    // core1 — see cyw43_bus_pio_spi_speccy.c. Kept because they are cheap and they
    // separate "the bridge is busy" from "nothing on the bus explains this".
    if (!perf_on) {
        perf_on = true;
        busctrl_hw->counter[0].sel = BUSCTRL_PERFSEL0_VALUE_FASTPERI_ACCESS_CONTESTED;
        busctrl_hw->counter[1].sel = BUSCTRL_PERFSEL0_VALUE_FASTPERI_STALL_DOWNSTREAM;
        busctrl_hw->counter[2].sel = BUSCTRL_PERFSEL0_VALUE_FASTPERI_STALL_UPSTREAM;
        busctrl_hw->counter[3].sel = BUSCTRL_PERFSEL0_VALUE_XIP_MAIN0_STALL_DOWNSTREAM;
        for (int i = 0; i < 4; i++) busctrl_hw->counter[i].value = 0;
        busctrl_hw->perfctr_en = 1;
    }
    uint32_t pc[4];
    for (int i = 0; i < 4; i++) { pc[i] = busctrl_hw->counter[i].value; busctrl_hw->counter[i].value = 0; }
    if (st != last_st && lines < 60) {
        lines++;
        printf("hdmi: TMDS FIFO underrun in %u of %u frames (last second), isr gap max %u us dur max %u us, bus fastperi cont=%u dn=%u up=%u xip stall %u prio=%x\n",
               (unsigned)(st - last_st), (unsigned)(fr - last_fr), (unsigned)gap, (unsigned)dur,
               (unsigned)pc[0], (unsigned)pc[1], (unsigned)pc[2], (unsigned)pc[3],
               (unsigned)bus_ctrl_hw->priority);
    }
    last_st = st; last_fr = fr;
#endif
}

void hdmi_audio_health_dump(void) {
    if (!hdmi_audio_enabled) return;
    const uint32_t qmin = hdmi_au_qmin, qmax = hdmi_au_qmax;
    const uint32_t skip = hdmi_au_skip_ct, dup = hdmi_au_dup_ct, und = hdmi_au_und_ct;
    const uint32_t gap = hdmi_irq_max_gap_us, dur = hdmi_irq_max_dur_us;
    // rd before wr: the core0 timer IRQ advances both between our two loads —
    // this order can only overestimate depth, never underflow to ~4e9.
    const uint32_t ring_rd = hdmi_audio_rd, ring_wr = hdmi_audio_wr;
    hdmi_au_qmin = 0xFFFFFFFFu; hdmi_au_qmax = 0;
    hdmi_au_skip_ct = 0; hdmi_au_dup_ct = 0; hdmi_au_und_ct = 0;
    hdmi_irq_max_gap_us = 0; hdmi_irq_max_dur_us = 0;
    printf("HDMIAU: q=%lu..%lu/%u ring=%lu skip=%lu dup=%lu und=%lu gap=%luus dur=%luus\n",
           (unsigned long)(qmin == 0xFFFFFFFFu ? 0 : qmin), (unsigned long)qmax,
           (unsigned)HDMI_AQ_LEN,
           (unsigned long)(ring_wr - ring_rd),
           (unsigned long)skip, (unsigned long)dup, (unsigned long)und,
           (unsigned long)gap, (unsigned long)dur);
}

bool hdmi_audio_init(void) {
    // init_sound() re-runs on every machine reset/arch switch. Once audio is
    // live, the SPSC indices are owned by the core0 timer IRQ (producer) and
    // the core1 video ISR (consumer) — zeroing them here races their
    // increments (lost update leaves aq_rd "ahead" of aq_wr, wedging the
    // queue forever and feeding garbage blobs to the sink). Reset only on
    // the first bring-up.
    if (!hdmi_audio_enabled) {
        if (!aq_blob) {
            // Sample queue + both sample rings in one block (3072 B):
            // 128x16 B queue (raw samples, framed at pop) + 2x256x2 B rings.
            // Paid only while HDMI audio is enabled.
            // tryCalloc (src/app/TryAlloc.h), NOT calloc: pico_malloc PANICS on NULL,
            // so the failure branch below was dead code — hw 2026-09-21, a 576p +
            // TS-Conf + NeoGS boot with 17 KB free but no 6.6 KB hole died here
            // ("*** PANIC *** Out of memory" after "AY init done"). Declining
            // leaves HDMI audio off for the session, which is the right trade.
            extern void *tryCalloc(size_t n);
            uint8_t *blk = (uint8_t *)tryCalloc(HDMI_AQ_LEN * sizeof(hdmi_aq_pkt_t)
                                                + 2 * HDMI_AUDIO_RING_SIZE * sizeof(int16_t));
            if (!blk) return false;
            aq_blob = (hdmi_aq_pkt_t *)blk;
            hdmi_audio_ring_L = (volatile int16_t *)(blk + HDMI_AQ_LEN * sizeof(hdmi_aq_pkt_t));
            hdmi_audio_ring_R = hdmi_audio_ring_L + HDMI_AUDIO_RING_SIZE;
        }
        hdmi_audio_wr = 0;
        hdmi_audio_rd = 0;
        aq_wr = 0;
        aq_rd = 0;
        nf_memset((void *)hdmi_audio_ring_L, 0, HDMI_AUDIO_RING_SIZE * sizeof(int16_t));
        nf_memset((void *)hdmi_audio_ring_R, 0, HDMI_AUDIO_RING_SIZE * sizeof(int16_t));
    }
    // Init order safe both ways: graphics_init_hdmi() (core1 startup) calls
    // hdmi_audio_hw_init() when the flag is already set; if init_sound() runs
    // later, this direct call brings the hardware tables up instead.
    hdmi_audio_hw_init();
    return hdmi_audio_enabled;
}

void hdmi_audio_deinit(void) {
    if (hdmi_audio_enabled) {
        hdmi_audio_enabled = false;
        __dmb();
        // An in-flight core1 scanline ISR that sampled the flag before the
        // clear may still read aq_blob; it finishes within one line period
        // (~32 µs) — wait that out with margin before freeing.
        busy_wait_us(200);
#if HDMI_EXPANDER
        hdmi_scanline_line_rebuild(false);
#endif
    }
    free((void *)aq_blob);  // single block, see hdmi_audio_init
    aq_blob = NULL;
    hdmi_audio_ring_L = NULL;
    hdmi_audio_ring_R = NULL;
}

#if HDMI_LIVE_AUDIO_DIAG
// Sample range handed to the HDMI path since the last read (min L, max L, min R,
// max R): says whether the packets carry signal at all, which pkt/s cannot.
static volatile int16_t hdmi_au_lvl[4] = { 32767, -32768, 32767, -32768 };
void hdmi_audio_levels(int16_t out[4]) {
    for (int i = 0; i < 4; i++) out[i] = hdmi_au_lvl[i];
    hdmi_au_lvl[0] = 32767; hdmi_au_lvl[1] = -32768; hdmi_au_lvl[2] = 32767; hdmi_au_lvl[3] = -32768;
}
#endif

void __not_in_flash_func(hdmi_audio_write_sample)(int16_t left, int16_t right) {
    if (!hdmi_audio_enabled) return;
#if HDMI_LIVE_AUDIO_DIAG
    if (left  < hdmi_au_lvl[0]) hdmi_au_lvl[0] = left;
    if (left  > hdmi_au_lvl[1]) hdmi_au_lvl[1] = left;
    if (right < hdmi_au_lvl[2]) hdmi_au_lvl[2] = right;
    if (right > hdmi_au_lvl[3]) hdmi_au_lvl[3] = right;
#endif
    // Bresenham upsample 31250 -> 48000 with linear interpolation between
    // consecutive input samples (plain sample-and-hold leaves audible HF
    // imaging on AY tones). Long-run output rate is exactly 48000/31250.
    static uint32_t accum = 0;
    static int16_t prevL = 0, prevR = 0;
    uint32_t wr = hdmi_audio_wr;
    accum += HDMI_AUDIO_FS;
    while (accum >= HDMI_AUDIO_FS_IN) {
        accum -= HDMI_AUDIO_FS_IN;
        // Output position inside the (prev, current) input interval:
        // f = (FS - accum) / FS in [0..1] (16-bit fixed point)
        const uint32_t f16 = ((HDMI_AUDIO_FS - accum) << 16) / HDMI_AUDIO_FS;
        const int16_t l = (int16_t)(prevL + (((int32_t)(left - prevL) * (int32_t)f16) >> 16));
        const int16_t r = (int16_t)(prevR + (((int32_t)(right - prevR) * (int32_t)f16) >> 16));
        hdmi_audio_ring_L[wr & HDMI_AUDIO_RING_MASK] = l;
        hdmi_audio_ring_R[wr & HDMI_AUDIO_RING_MASK] = r;
        wr++;
    }
    prevL = left;
    prevR = right;
    hdmi_audio_wr = wr;
    uint32_t avail = wr - hdmi_audio_rd;
    // If the consumer stalled (paranoia — the core1 ISR drains every line,
    // including DS80 mode), drop the backlog instead of replaying
    // half-overwritten ring data afterwards
    if (avail > HDMI_AUDIO_RING_DROP) {
        hdmi_audio_rd = wr - 4;
        avail = 4;
    }
    // Encode up to 2 packets per tick (steady state needs ~0.4/tick; the cap
    // bounds IRQ time while still allowing catch-up after a backlog)
    for (int k = 0; k < 2 && avail >= 4 && (aq_wr - aq_rd) < HDMI_AQ_LEN; k++) {
        hdmi_encode_audio_blob(&aq_blob[aq_wr & (HDMI_AQ_LEN - 1)]);
        __dmb();
        aq_wr = aq_wr + 1;
        avail = hdmi_audio_wr - hdmi_audio_rd;
    }
}


