#pragma once
// The PIO address converter of the HDMI PIO path, as COUNTED programs (2026-12-18).
//
// The converter turns a line-buffer byte into the address of its palette slot. Until
// this file the page of that address did not depend on where in the line the byte
// was, so sync, preamble, guard and Data Island words had to be palette entries of the
// SAME pages as the pixels: 56 of the 256 indices were not colours (168 colour slots
// against the 222 of the HSTX command expander). Here the line buffer is a stream of
// RECORDS, `[count][bytes...]`, alternately a CONTROL record and a PIXEL record, and
// the program picks the page by record kind:
//
//   control record   bytes resolve in the control page (2-px: page 2 of the 128 KB
//                    block conv_color starts; x3: a table of its own, hdmi_cv3_y)
//   pixel record     bytes resolve in the palette pages, every index a colour
//
// Zero CPU per line, as before: the counts are header bytes the line ISR stamps into
// the buffer, the DMA feeds them like any other byte and the program eats them
// without pushing an address. A pixel count of 0 skips the pixel record (a blanking
// line, or two control records in a row).
//
// The DMA writes BYTES into the TX FIFO and the bus replicates a narrow write, so a
// pulled OSR is the byte four times over (b * 0x01010101). `out x, 9` on a count byte
// leans on it: b | (b & 1) << 8, a pixel record is an odd count up to 255 or an even one
// 258..512, from ONE header byte (every 2-px active width is even and >= 320).
//
// X is the down counter, Y the block base (2-px: conv_color >> 17, a value whose low
// bits happen to be 0x1001 & 0x1F = 1 and & 0xF = 1: `in y, 4` after `in null, 1` is
// page 2; x3: see hdmi_cv3_y). The aperture-grille page of a pixel byte (even source
// pixel / odd source pixel) is the counter's bit 0: pixel counts are even, so the
// FIRST byte of a record reads page 1 and the next page 0. HDMI_CV2_PAGE_AT is that
// one instruction; the DS80 row palette overwrites it in instruction memory through
// the line-end DMA word (`in null, 1` = page 0 for the whole row, `in y, 1` = page 1).
//
// Instruction budget: the TMDS output program is 10 and shares the PIO block, so a
// converter may be 22 at most. 2-px: 19, x3: 22 (the block is full in an x3 mode).
//
// Shared with the host model (tools/hdmi_conv_test.c), which runs these very arrays
// through a PIO interpreter against every PIO line geometry of the mode table.
#include <stdint.h>

// ---- 2 output pixels per byte ------------------------------------------------
// address = (Y << 17) | (page << 12) | (byte << 4)
#define HDMI_CV2_LEN      19
#define HDMI_CV2_PAGE_AT  14              // the pixel loop's page instruction
#define HDMI_CV_IN_X1     0x4021u         // in x, 1    : grille (page = counter bit 0)
#define HDMI_CV_IN_NULL1  0x4061u         // in null, 1 : page 0 for the whole record
#define HDMI_CV_IN_Y1     0x4041u         // in y, 1    : page 1 for the whole record
#define HDMI_CV2_CTL_PAGE 2
// The first byte of a pixel record (an even source pixel) reads this page, the
// second the other one.
#define HDMI_CV2_EVEN_PAGE 1
#define HDMI_CV2_ODD_PAGE  0
#define HDMI_CV2_INSTRUCTIONS { \
    /*     .wrap_target */ \
    0x80a0, /*  0: pull   block                                            */ \
    0x6028, /*  1: out    x, 8        ; control bytes - 1                  */ \
    0x80a0, /*  2: pull   block       ; -- control byte                    */ \
    0x40e8, /*  3: in     osr, 8                                           */ \
    0x4061, /*  4: in     null, 1                                          */ \
    0x4044, /*  5: in     y, 4        ; page 2                             */ \
    0x404f, /*  6: in     y, 15                                            */ \
    0x8020, /*  7: push   block                                            */ \
    0x0042, /*  8: jmp    x--, 2                                           */ \
    0x80a0, /*  9: pull   block                                            */ \
    0x6029, /* 10: out    x, 9        ; pixel bytes - 1, 0 = no record     */ \
    0x0020, /* 11: jmp    !x, 0                                            */ \
    0x80a0, /* 12: pull   block       ; -- pixel byte                      */ \
    0x40e8, /* 13: in     osr, 8                                           */ \
    0x4021, /* 14: in     x, 1        ; page = counter bit 0 (patched: DS80 row palette) */ \
    0x4064, /* 15: in     null, 4                                          */ \
    0x404f, /* 16: in     y, 15                                            */ \
    0x8020, /* 17: push   block                                            */ \
    0x004c, /* 18: jmp    x--, 12                                          */ \
    /*     .wrap */ \
}

// ---- 3 output pixels per byte (the x3 modes) -----------------------------------
// pixel byte:   address = block   | (set << 13) | (byte << 5) | (phase << 3)
// control byte: address = control               | (byte << 5) | (phase << 3)
// A slot is 32 bytes = four pixel words; the data DMA moves three, from word 0 at
// phase 0 and from word 1 at phase 1. The phase is the counter's bit 0, i.e. the
// distance to the END of the record: hdmi_cv_phase().
// block = 16 KB aligned, one or two 8 KB palette sets; HDMI_CV3_PAGE_AT picks the set and
// is what the line-end DMA word replaces (DS80 row palette). control = 8 KB aligned.
#define HDMI_CV3_LEN      22
#define HDMI_CV3_PAGE_AT  18
#define HDMI_CV_IN_OSR1   0x40e1u         // in osr, 1  : set 1 (OSR is all ones there)
#define HDMI_CV3_INSTRUCTIONS { \
    /*     .wrap_target */ \
    0x80a0, /*  0: pull   block                                            */ \
    0x6028, /*  1: out    x, 8        ; control bytes - 1                  */ \
    0x80a0, /*  2: pull   block       ; -- control byte                    */ \
    0x4021, /*  3: in     x, 1        ; phase                              */ \
    0x4061, /*  4: in     null, 1                                          */ \
    0x40e8, /*  5: in     osr, 8                                           */ \
    0xa0f2, /*  6: mov    osr, ::y                                         */ \
    0x40f3, /*  7: in     osr, 19     ; control >> 13                      */ \
    0x8020, /*  8: push   block                                            */ \
    0x0042, /*  9: jmp    x--, 2                                           */ \
    0x80a0, /* 10: pull   block                                            */ \
    0x6029, /* 11: out    x, 9        ; pixel bytes - 1, 0 = no record     */ \
    0x0020, /* 12: jmp    !x, 0                                            */ \
    0x80a0, /* 13: pull   block       ; -- pixel byte                      */ \
    0x4021, /* 14: in     x, 1        ; phase                              */ \
    0x4061, /* 15: in     null, 1                                          */ \
    0x40e8, /* 16: in     osr, 8                                           */ \
    0xa0eb, /* 17: mov    osr, ~null                                       */ \
    0x4061, /* 18: in     null, 1     ; set 0 (patched: in osr, 1 = set 1) */ \
    0x4052, /* 19: in     y, 18       ; block >> 14                        */ \
    0x8020, /* 20: push   block                                            */ \
    0x004d, /* 21: jmp    x--, 13                                          */ \
    /*     .wrap */ \
}
// Y for that program. Bits 17..0 = block >> 14. Read backwards, its low 19 bits are
// control >> 13: the free bits 31..18 give address bits 13..26, and bits 17..13 - the
// block's own address bits 31..27, 00100 for all of SRAM - come out as address bits
// 27..31 = 00100 again, the same pattern either way round.
static inline uint32_t hdmi_cv3_y(uint32_t block, uint32_t control) {
    uint32_t y = block >> 14;
    for (int i = 0; i < 14; i++) if (control & (1u << (13 + i))) y |= 1u << (31 - i);
    return y;
}

// ---- control slots -------------------------------------------------------------
// Control words have a page of their own, so their numbers are free: 0..HDMI_CV_NCTL-1,
// in the order below; a line byte of a control record is the number itself.
enum {
    HDMI_CV_SYNC = 0,           // 0..3: (V idle, H idle), (V idle, H), (V, H idle), (V, H)
    HDMI_CV_DI_PRE = 4,         // Data Island preamble, V idle
    HDMI_CV_DI_PRE_VS,          // ... on vsync lines
    HDMI_CV_DI_GUARD,           // leading guard band
    HDMI_CV_DI_GUARD_VS,
    HDMI_CV_DI_TRAIL,           // trailing guard band
    HDMI_CV_DI_TRAIL_VS,
    HDMI_CV_V_PRE,              // video preamble
    HDMI_CV_V_GUARD,            // video leading guard band
    HDMI_CV_DI_DATA0 = 12,      // 12..27: island set 0 (16 slots = 32 characters)
    HDMI_CV_DI_DATA1 = 28,      // 28..43: island set 1
    HDMI_CV_GRAY = 44,          // the scanline grey (the static scanline line's "pixels")
    HDMI_CV_NCTL2 = 45,         // slots of the 2-px control page; the rest are x3 only
    HDMI_CV_X3_VPRE = 45,       // 45..48: x3 control + video preamble + guard, 4 bytes
    HDMI_CV_X3_EDGE = 49,       // x3: the byte the active area ends in
    HDMI_CV_X3_FILL = 50,       // x3: a background byte moved out of the pixel record
    HDMI_CV_NCTL = 51
};

// ---- record counts -------------------------------------------------------------
// Header byte of a control record of n bytes, 1..256.
static inline uint8_t hdmi_cv_ctl_count(unsigned n) { return (uint8_t)(n - 1); }
// Whether a pixel record can be n bytes long: 0 (none), odd 3..255, even 258..512.
static inline int hdmi_cv_pix_ok(unsigned n) {
    if (n == 0) return 1;
    if (n & 1) return n >= 3 && n <= 255;
    return n >= 258 && n <= 512;
}
// Its header byte.
static inline uint8_t hdmi_cv_pix_count(unsigned n) {
    if (n == 0) return 0;
    return (uint8_t)((n & 1) ? n - 1 : n - 257);
}

// ---- line layout ---------------------------------------------------------------
// A line of L bytes (hs + bp, then the pixel record, then the rest) as a stream:
//
//   active  [c][hs+bp bytes][p][pixel bytes][c][post bytes ...][0] ([c][byte][0])*
//   blank   [c][hs+bp bytes][0] ([c][up to 256 bytes][0])*
//
// Both are `len` stream bytes: the data DMA's count is one number per mode, so the
// active line is padded with one-byte control records at its very end (plain front
// porch there) up to the blank line's header count. The first record is the same in
// both, which keeps the island and the hsync bytes at one offset — and, in x3, at
// one phase.
#define HDMI_CV_MAXH 8
typedef struct {
    uint16_t len;                 // stream bytes per line
    uint16_t pix;                 // active: stream offset of the first pixel byte (= hsbp + 2)
    uint16_t post;                // active: stream offset of the first byte after the pixel record
    uint16_t post_n;              // active: bytes of that first post record
    uint16_t hsbp, pixn, line;    // as given
    uint8_t  na, nb;              // header bytes of an active / a blank line
    uint16_t apos[HDMI_CV_MAXH];  // their stream offsets ...
    uint8_t  aval[HDMI_CV_MAXH];  // ... and values
    uint16_t bpos[HDMI_CV_MAXH];
    uint8_t  bval[HDMI_CV_MAXH];
} hdmi_cv_layout_t;

// 0 = this geometry cannot be expressed (the caller keeps the picture off).
static inline int hdmi_cv_layout(hdmi_cv_layout_t *l, unsigned line, unsigned hsbp, unsigned pixn) {
    l->line = (uint16_t)line; l->hsbp = (uint16_t)hsbp; l->pixn = (uint16_t)pixn;
    l->na = l->nb = 0;
    if (hsbp < 1 || hsbp > 256 || !hdmi_cv_pix_ok(pixn) || pixn == 0 || hsbp + pixn >= line) return 0;
    const unsigned rest = line - hsbp;                 // blank: bytes after the first record
    const unsigned nrec = (rest + 255) / 256;          // ... in this many control records
    const unsigned post = line - hsbp - pixn;          // active: bytes after the pixel record
    // Header bytes: blank 2 + 2 * nrec; active 4 + 2 * pad.
    const unsigned hb = 2 + 2 * nrec;
    if (hb < 4 || hb > HDMI_CV_MAXH) return 0;
    const unsigned pad = (hb - 4) / 2;                 // one-byte records at the end of an active line
    if (post < pad + 1 || post - pad > 256) return 0;
    l->len = (uint16_t)(line + hb);

    unsigned o = 0, n = 0;
    // blank
    l->bpos[n] = (uint16_t)o; l->bval[n++] = hdmi_cv_ctl_count(hsbp); o += 1 + hsbp;
    l->bpos[n] = (uint16_t)o; l->bval[n++] = 0; o += 1;
    for (unsigned left = rest; left; ) {
        const unsigned c = left > 256 ? 256 : left;
        l->bpos[n] = (uint16_t)o; l->bval[n++] = hdmi_cv_ctl_count(c); o += 1 + c;
        l->bpos[n] = (uint16_t)o; l->bval[n++] = 0; o += 1;
        left -= c;
    }
    l->nb = (uint8_t)n;
    if (o != l->len) return 0;
    // active
    o = 0; n = 0;
    l->apos[n] = (uint16_t)o; l->aval[n++] = hdmi_cv_ctl_count(hsbp); o += 1 + hsbp;
    l->apos[n] = (uint16_t)o; l->aval[n++] = hdmi_cv_pix_count(pixn); o += 1;
    l->pix = (uint16_t)o; o += pixn;
    l->apos[n] = (uint16_t)o; l->aval[n++] = hdmi_cv_ctl_count(post - pad); o += 1;
    l->post = (uint16_t)o; l->post_n = (uint16_t)(post - pad); o += post - pad;
    l->apos[n] = (uint16_t)o; l->aval[n++] = 0; o += 1;
    for (unsigned k = 0; k < pad; k++) {
        l->apos[n] = (uint16_t)o; l->aval[n++] = hdmi_cv_ctl_count(1); o += 2;
        l->apos[n] = (uint16_t)o; l->aval[n++] = 0; o += 1;
    }
    l->na = (uint8_t)n;
    return o == l->len;
}

// x3: the phase (0 = slot words 0..2, 1 = words 1..3) of the byte `i` bytes into a
// record of n bytes.
static inline unsigned hdmi_cv_phase(unsigned n, unsigned i) { return (n - 1 - i) & 1u; }
