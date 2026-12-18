// HDMI_SIO_BENCH: how fast is the RP2350 SIO TMDS encoder on real TS-Conf rows?
//
// A feasibility probe, NOT a video path: nothing here drives the display. Every
// SIO_BENCH_EVERY frames TsConf::endFrame calls sioBenchTick(), which takes the live
// framebuffer (the same 8 bpp palette-index rows the HDMI ISR reads, x^2 byte
// order) and the live host palette, and times on core0, row by row, with IRQs off:
//
//   copy   the PIO path's CPU share today: the row bytes copied as words (the
//          palette itself is applied by DMA + the PIO address converter, 0 CPU);
//   lut64  the HSTX TMDS (command expander) path's share: hdmi_fb_to_px replica,
//          one 64-bit palette-page load per source pixel;
//   sio3   SIO, planar: one WDATA per source pixel (RGB565, PIX2_NOSHIFT = pixel
//          doubling), PEEK_DOUBLE L0, PEEK_DOUBLE L1, POP_DOUBLE L2 -> three lane
//          words of two 10-bit symbols each (what a 4-SM planar PIO serializer, the
//          pico-mm Stage 11 transport, would eat);
//   sioraw SIO, one 30-bit ch0|ch1<<10|ch2<<20 word per OUTPUT pixel (PEEK_SINGLE
//          then POP_SINGLE per source pixel) — the HSTX RAW word format;
//   sw     an exact software TMDS encoder with running disparity, per output pixel
//          (the reference; every SIO word is compared against it).
//
// Core0 has its own TMDS encoder (the unit is per core) and nobody else uses it.
// Core1 keeps running the HDMI ISR and the TS-Conf line jobs meanwhile, so the bus
// contention is the real one; core1 timing itself is NOT measured here.
//
// SIO colour window is 16 bits, so the palette goes in as RGB565: the encoder sees
// the 5/6/5 MSBs with zero LSBs (white = F8/FC/F8, not FF). TS-Conf colours are
// 15-bit anyway; the reference encoder is fed exactly the same 8-bit values.
//
// Output: one [SIOB] line on the UART console and in /.config/pico-speccy/debug.log.
// NOT hw-tested (2026-12-18).
#if HDMI_SIO_BENCH

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#include "pico.h"
#include "hardware/sync.h"
#include "hardware/clocks.h"
#include "hardware/structs/tmds_encode.h"
#include "hardware/regs/sio.h"
#include "app/TryAlloc.h"
void debug_log(const char *fmt, ...);      // app/Debug.h (a C++ header)
void debug_log2sd(const char *fmt, ...);

#ifndef SIO_BENCH_EVERY
#define SIO_BENCH_EVERY 300   // frames between runs (~6 s at 50 Hz): ~10-60 ms stall each
#endif
#define SIO_BENCH_MAXW  368   // widest fb row the bench takes (360 + slack)

// Shadow of the host palette (RGB888), written by graphics_set_palette in hdmi.c.
uint32_t sio_bench_pal[256];

uint8_t *getLineBuffer(int line);
int get_framebuffer_width(void);
int get_framebuffer_height(void);

// --- cycle counter (DWT) ------------------------------------------------------
#define SB_DEMCR      (*(volatile uint32_t *)0xE000EDFCu)
#define SB_DWT_CTRL   (*(volatile uint32_t *)0xE0001000u)
#define SB_DWT_CYCCNT (*(volatile uint32_t *)0xE0001004u)
static inline uint32_t sb_cyc(void) { return SB_DWT_CYCCNT; }

// --- SIO TMDS control: RGB565, red MSB, pixel doubling --------------------------
#define SB_CTRL ( SIO_TMDS_CTRL_PIX2_NOSHIFT_BITS                          \
                | (0u  << SIO_TMDS_CTRL_PIX_SHIFT_LSB)                     \
                | (4u  << SIO_TMDS_CTRL_L2_NBITS_LSB)   /* red   5 bits */ \
                | (5u  << SIO_TMDS_CTRL_L1_NBITS_LSB)   /* green 6 bits */ \
                | (4u  << SIO_TMDS_CTRL_L0_NBITS_LSB)   /* blue  5 bits */ \
                | (8u  << SIO_TMDS_CTRL_L2_ROT_LSB)     /* 15:11 -> 7:3 */ \
                | (3u  << SIO_TMDS_CTRL_L1_ROT_LSB)     /* 10:5  -> 7:2 */ \
                | (13u << SIO_TMDS_CTRL_L0_ROT_LSB))    /*  4:0  -> 7:3 */

// --- kernels (RAM, never flash: they are what a line ISR would run) ----------------
// O3 here only: MinSizeRel would keep the 4-pixel inner loop rolled, which no real
// line renderer would ship.
#pragma GCC push_options
#pragma GCC optimize("O3")
// `in` is the fb row as words; v = rot16(word) puts output pixel 4i+j in byte j
// (the fb stores each 4-pixel group in x^2 order, see hdmi_fb_to_px).

static void __no_inline_not_in_flash_func(sb_k_copy)(uint32_t *__restrict o,
        const uint32_t *__restrict in, int words) {
    for (int i = 0; i < words; i++) o[i] = in[i];
}

static void __no_inline_not_in_flash_func(sb_k_lut64)(uint64_t *__restrict out,
        const uint32_t *__restrict in, int n, const uint64_t *__restrict la,
        const uint64_t *__restrict lb) {
    for (int i = 0; i < (n >> 2); i++) {
        uint32_t v = in[i];
        v = (v >> 16) | (v << 16);
        out[0] = la[ v        & 0xFFu];
        out[1] = lb[(v >>  8) & 0xFFu];
        out[2] = la[(v >> 16) & 0xFFu];
        out[3] = lb[ v >> 24];
        out += 4;
    }
}

static void __no_inline_not_in_flash_func(sb_k_sio3)(uint32_t *__restrict l0,
        uint32_t *__restrict l1, uint32_t *__restrict l2,
        const uint32_t *__restrict in, int n, const uint32_t *__restrict pal) {
    tmds_encode_hw_t *const h = tmds_encode_hw;
    h->tmds_ctrl = SB_CTRL | SIO_TMDS_CTRL_CLEAR_BALANCE_BITS;
    for (int i = 0; i < (n >> 2); i++) {
        uint32_t v = in[i];
        v = (v >> 16) | (v << 16);
        for (int j = 0; j < 4; j++) {
            h->tmds_wdata = pal[v & 0xFFu];
            v >>= 8;
            *l0++ = h->tmds_peek_double_l0;
            *l1++ = h->tmds_peek_double_l1;
            *l2++ = h->tmds_pop_double_l2;
        }
    }
}

static void __no_inline_not_in_flash_func(sb_k_sioraw)(uint32_t *__restrict o,
        const uint32_t *__restrict in, int n, const uint32_t *__restrict pal) {
    tmds_encode_hw_t *const h = tmds_encode_hw;
    h->tmds_ctrl = SB_CTRL | SIO_TMDS_CTRL_CLEAR_BALANCE_BITS;
    for (int i = 0; i < (n >> 2); i++) {
        uint32_t v = in[i];
        v = (v >> 16) | (v << 16);
        for (int j = 0; j < 4; j++) {
            h->tmds_wdata = pal[v & 0xFFu];
            v >>= 8;
            o[0] = h->tmds_peek_single;
            o[1] = h->tmds_pop_single;
            o += 2;
        }
    }
}

#pragma GCC pop_options

// --- exact software reference (DVI 1.0 encoder, running disparity per lane) -----
static uint32_t sb_sym(uint32_t v, int *rd) {
    const uint32_t n = (uint32_t)__builtin_popcount(v & 0xFFu);
    const uint32_t xnor = (n > 4) || (n == 4 && !(v & 1u));
    uint32_t q = v & 1u;
    for (uint32_t i = 1; i < 8; ++i)
        q |= (((q >> (i - 1)) ^ (v >> i) ^ xnor) & 1u) << i;
    const int bal = 2 * __builtin_popcount(q) - 8;
    const uint32_t m = !xnor;                 // q_m[8]
    uint32_t s;
    if (*rd == 0 || bal == 0)
        s = m ? (q | 0x100u) : ((q ^ 0xFFu) | 0x200u);
    else if ((*rd > 0) == (bal > 0))
        s = (q ^ 0xFFu) | (m << 8) | 0x200u;
    else
        s = q | (m << 8);
    *rd += 2 * __builtin_popcount(s) - 10;
    return s;
}

// lane values as the encoder sees them: 5/6/5 MSBs, zero LSBs
static inline uint32_t sb_lane(uint32_t c565, int lane) {
    return lane == 0 ? (c565 & 0x1Fu) << 3
         : lane == 1 ? ((c565 >> 5) & 0x3Fu) << 2
         :             ((c565 >> 11) & 0x1Fu) << 3;
}

static void __no_inline_not_in_flash_func(sb_k_sw)(uint32_t *__restrict l0,
        uint32_t *__restrict l1, uint32_t *__restrict l2,
        const uint8_t *__restrict row, int n, const uint32_t *__restrict pal) {
    int rd0 = 0, rd1 = 0, rd2 = 0;
    for (int x = 0; x < n; x++) {
        const uint32_t c = pal[row[x ^ 2]];
        const uint32_t b = sb_lane(c, 0), g = sb_lane(c, 1), r = sb_lane(c, 2);
        uint32_t s;
        s = sb_sym(b, &rd0); l0[x] = s | (sb_sym(b, &rd0) << 10);
        s = sb_sym(g, &rd1); l1[x] = s | (sb_sym(g, &rd1) << 10);
        s = sb_sym(r, &rd2); l2[x] = s | (sb_sym(r, &rd2) << 10);
    }
}

// --- the run ----------------------------------------------------------------------
typedef struct { uint64_t sum; uint32_t max; } sb_acc_t;
static inline void sb_add(sb_acc_t *a, uint32_t d) { a->sum += d; if (d > a->max) a->max = d; }

static uint32_t s_frames;
static uint32_t s_runs;

static void sb_run(void) {
    const int W = get_framebuffer_width(), H = get_framebuffer_height();
    if (W <= 0 || H <= 0 || W > SIO_BENCH_MAXW || (W & 3) || !getLineBuffer(0)) {
        debug_log("[SIOB] skip: fb %dx%d", W, H);
        return;
    }
    // heap, one run's life: 4 KB LUT pages + 1 KB pal + rows (~13 KB at W=360)
    const size_t need = 512 * 8 + 256 * 4 + (size_t)W * 4 * 7 + (size_t)W * 8;
    uint8_t *blk = (uint8_t *)tryMalloc(need + 8);
    if (!blk) { debug_log("[SIOB] skip: no %u B of heap", (unsigned)need); return; }
    uint8_t *p = (uint8_t *)(((uintptr_t)blk + 7u) & ~(uintptr_t)7u);
    uint64_t *la = (uint64_t *)p;          p += 256 * 8;
    uint64_t *lb = (uint64_t *)p;          p += 256 * 8;
    uint32_t *pal = (uint32_t *)p;         p += 256 * 4;
    uint32_t *s0 = (uint32_t *)p;          p += W * 4;   // sio3 lanes
    uint32_t *s1 = (uint32_t *)p;          p += W * 4;
    uint32_t *s2 = (uint32_t *)p;          p += W * 4;
    uint32_t *r0 = (uint32_t *)p;          p += W * 4;   // reference lanes
    uint32_t *r1 = (uint32_t *)p;          p += W * 4;
    uint32_t *r2 = (uint32_t *)p;          p += W * 4;
    uint32_t *cp = (uint32_t *)p;          p += W * 4;   // copy target (W/4 words used) / lut64 shares
    uint32_t *raw = (uint32_t *)p;                       // 2W words; lut64 output (W x 8 B) reuses it

    for (int i = 0; i < 256; i++) {
        const uint32_t c = sio_bench_pal[i] & 0xFFFFFFu;
        const uint32_t r = (c >> 16) & 0xFFu, g = (c >> 8) & 0xFFu, b = c & 0xFFu;
        pal[i] = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
        la[i] = lb[i] = ((uint64_t)c << 32) | c;
    }

    SB_DEMCR |= 1u << 24;      // TRCENA
    SB_DWT_CTRL |= 1u;         // CYCCNTENA

    sb_acc_t a_cp = {0}, a_lut = {0}, a_s3 = {0}, a_raw = {0}, a_sw = {0};
    uint32_t err3 = 0, errraw = 0, f_y = 0, f_x = 0, f_l = 0, f_want = 0, f_got = 0;
    uint32_t distinct = 0, prev_sum = 0;

    for (int y = 0; y < H; y++) {
        const uint8_t *row = getLineBuffer(y);
        if (!row) continue;
        const uint32_t *in = (const uint32_t *)row;
        uint32_t t, irq;

        irq = save_and_disable_interrupts();
        t = sb_cyc(); sb_k_copy(cp, in, W >> 2);             sb_add(&a_cp, sb_cyc() - t);
        t = sb_cyc(); sb_k_lut64((uint64_t *)raw, in, W, la, lb); sb_add(&a_lut, sb_cyc() - t);
        t = sb_cyc(); sb_k_sio3(s0, s1, s2, in, W, pal);     sb_add(&a_s3, sb_cyc() - t);
        t = sb_cyc(); sb_k_sioraw(raw, in, W, pal);          sb_add(&a_raw, sb_cyc() - t);
        restore_interrupts(irq);

        // the reference with IRQs on (it is slow); the fb row may have changed
        // under core1 in between only if the guest wrote it, so a mismatch is
        // re-checked against a fresh SIO pass of the same row before it counts
        t = sb_cyc(); sb_k_sw(r0, r1, r2, row, W, pal);      sb_add(&a_sw, sb_cyc() - t);

        uint32_t sum = 0;
        for (int x = 0; x < W; x++) sum = sum * 31u + row[x];
        if (y == 0 || sum != prev_sum) distinct++;
        prev_sum = sum;

        for (int pass = 0; pass < 2; pass++) {
            uint32_t bad3 = 0, badraw = 0;
            for (int x = 0; x < W; x++) {
                const uint32_t w0 = r0[x], w1 = r1[x], w2 = r2[x];
                if (s0[x] != w0 || s1[x] != w1 || s2[x] != w2) {
                    if (!bad3 && pass == 1 && !err3) {
                        f_y = (uint32_t)y; f_x = (uint32_t)x;
                        f_l = s0[x] != w0 ? 0 : s1[x] != w1 ? 1 : 2;
                        f_want = f_l == 0 ? w0 : f_l == 1 ? w1 : w2;
                        f_got = f_l == 0 ? s0[x] : f_l == 1 ? s1[x] : s2[x];
                    }
                    bad3++;
                }
                const uint32_t e0 = (w0 & 0x3FFu) | ((w1 & 0x3FFu) << 10) | ((w2 & 0x3FFu) << 20);
                const uint32_t e1 = (w0 >> 10) | ((w1 >> 10) << 10) | ((w2 >> 10) << 20);
                if ((raw[2 * x] & 0x3FFFFFFFu) != e0 || (raw[2 * x + 1] & 0x3FFFFFFFu) != e1) badraw++;
            }
            if (!bad3 && !badraw) break;
            if (pass == 1) { err3 += bad3 ? 1 : 0; errraw += badraw ? 1 : 0; break; }
            // re-run everything on this row once: a guest write between passes is not an error
            irq = save_and_disable_interrupts();
            sb_k_sio3(s0, s1, s2, in, W, pal);
            sb_k_sioraw(raw, in, W, pal);
            restore_interrupts(irq);
            sb_k_sw(r0, r1, r2, row, W, pal);
        }
    }
    free(blk);

    const uint32_t mhz = clock_get_hz(clk_sys) / 1000000u;
    const uint32_t hz = mhz ? mhz : 1;
#define SB_AVG(a) ((uint32_t)((a).sum / (uint64_t)H))
#define SB_NS(c)  ((uint32_t)((uint64_t)(c) * 1000u / hz))
    s_runs++;
    debug_log("[SIOB] #%u %uMHz fb %dx%d rows=%d distinct=%u | cyc/row avg/max: copy %u/%u lut64 %u/%u"
              " sio3 %u/%u sioraw %u/%u sw %u/%u",
              (unsigned)s_runs, (unsigned)mhz, W, H, H, (unsigned)distinct,
              (unsigned)SB_AVG(a_cp), (unsigned)a_cp.max, (unsigned)SB_AVG(a_lut), (unsigned)a_lut.max,
              (unsigned)SB_AVG(a_s3), (unsigned)a_s3.max, (unsigned)SB_AVG(a_raw), (unsigned)a_raw.max,
              (unsigned)SB_AVG(a_sw), (unsigned)a_sw.max);
    debug_log("[SIOB] ns/row avg: copy %u lut64 %u sio3 %u sioraw %u sw %u | err rows sio3=%u raw=%u"
              " first y%u x%u L%u want %05X got %05X",
              (unsigned)SB_NS(SB_AVG(a_cp)), (unsigned)SB_NS(SB_AVG(a_lut)), (unsigned)SB_NS(SB_AVG(a_s3)),
              (unsigned)SB_NS(SB_AVG(a_raw)), (unsigned)SB_NS(SB_AVG(a_sw)),
              (unsigned)err3, (unsigned)errraw, (unsigned)f_y, (unsigned)f_x, (unsigned)f_l,
              (unsigned)f_want, (unsigned)f_got);
    if (s_runs <= 3 || (s_runs % 10) == 0) {
        debug_log2sd("[SIOB] #%u %uMHz fb %dx%d distinct=%u cyc/row avg/max: copy %u/%u lut64 %u/%u"
                     " sio3 %u/%u sioraw %u/%u sw %u/%u err sio3=%u raw=%u first y%u x%u L%u want %05X got %05X",
                     (unsigned)s_runs, (unsigned)mhz, W, H, (unsigned)distinct,
                     (unsigned)SB_AVG(a_cp), (unsigned)a_cp.max, (unsigned)SB_AVG(a_lut), (unsigned)a_lut.max,
                     (unsigned)SB_AVG(a_s3), (unsigned)a_s3.max, (unsigned)SB_AVG(a_raw), (unsigned)a_raw.max,
                     (unsigned)SB_AVG(a_sw), (unsigned)a_sw.max, (unsigned)err3, (unsigned)errraw,
                     (unsigned)f_y, (unsigned)f_x, (unsigned)f_l, (unsigned)f_want, (unsigned)f_got);
    }
#undef SB_AVG
#undef SB_NS
}

void sioBenchTick(void) {
    if (++s_frames < SIO_BENCH_EVERY) return;
    s_frames = 0;
    sb_run();
}

#endif // HDMI_SIO_BENCH
