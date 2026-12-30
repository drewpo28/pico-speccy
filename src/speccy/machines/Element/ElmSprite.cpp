#include "ElmSprite.h"
#include <string.h>
#include "app/Buffer.h"

namespace ElmSprite {

// Registers + table + palette: 3.1 KB, taken with the patterns (32 KB) on the first
// write, so a machine that never enables a sprite window pays nothing. The draw's list
// (the visible sprites of the frame, in framebuffer rows) lives with them.
enum { ROWS = 320 };
struct Vis { int16_t x, y, fy0, fy1; uint16_t w, h, pat; uint8_t fl, co; };
struct Mem {
    uint8_t reg[REG_BYTES], sdt[SDT_BYTES], pal[PAL_BYTES], pat[PAT_BANK * PAT_BANKS];
    Vis vis[128];
    uint8_t rows[ROWS];                 // bit 0: a sprite on the row in this frame, bit 1: in the last drawn one
};
static Mem* s_m;
static uint8_t* s_px;                // pattern banks 4-7 (g_zxi_070 bit 1): 32 KB more, on their first write
static volatile uint32_t s_gen, s_palGen;
static bool s_on;
// The frame being drawn (core1).
static struct { int16_t ox, oy, wx0, wy0, wx1, wy1; uint8_t n, shx, shy; bool force; } s_f;
// The table as latched at the frame end (core0, latch()).
static struct { uint32_t gen; int16_t wx0, wy0, wx1, wy1; uint8_t n, par; } s_l;
static uint32_t s_genDrawn = ~0u;
static int16_t s_oxDrawn, s_oyDrawn;

static bool need() {
    if (s_m) return true;
    s_m = (Mem*)Buffer::palloc(sizeof(Mem), Buffer::NEED_POINTER | Buffer::PREFER_PSRAM);
    if (s_m) memset(s_m, 0, sizeof(Mem));
    return s_m != nullptr;
}

void control(uint8_t g70) { s_on = g70 & 1; s_gen = s_gen + 1; }
uint32_t gen() { return s_gen; }
uint32_t palGen() { return s_palGen; }

static inline int16_t s16(const uint8_t* p) { return (int16_t)(p[0] | p[1] << 8); }

// core0, at the frame end that posts the draw (the drawing core is idle then): the table
// as the machine has it at its vertical blank. Taken by the drawing core at its own time
// the list was whatever the program had written of the NEXT frame's table - WOLF2026
// rebuilds its digits every frame and they blinked (hw 2026-12-30, wolf3).
void latch() {
    if (!s_m) return;
    Mem* M = s_m;
    s_l.gen = s_gen;
    const uint8_t par = M->reg[0];
    s_l.par = par;
    const int wx = s16(M->reg + 1), wy = s16(M->reg + 3);
    if (par & 1) { s_l.wx0 = (int16_t)wx; s_l.wy0 = (int16_t)wy; s_l.wx1 = (int16_t)(wx + s16(M->reg + 5)); s_l.wy1 = (int16_t)(wy + s16(M->reg + 7)); }
    else { s_l.wx0 = s_l.wy0 = -32768; s_l.wx1 = s_l.wy1 = 32767; }
    int n = 0;
    for (int i = 0; s_on && i < 128; i++) {
        const uint8_t* e = M->sdt + i * 16;
        if (!(e[0] & 1)) continue;
        Vis& v = M->vis[n++];
        v.fl = e[0]; v.co = e[1];
        v.x = (int16_t)(s16(e + 2) + (par & 2 ? wx : 0)); v.y = (int16_t)(s16(e + 4) + (par & 2 ? wy : 0));
        v.w = e[6] ? e[6] : 256; v.h = e[7] ? e[7] : 256;
        v.pat = (uint16_t)(e[8] | e[9] << 8);
    }
    s_l.n = (uint8_t)n;
}

bool frame(int pictX, int pictY) {
    if (!s_m) return false;
    Mem* M = s_m;
    const uint32_t g = s_l.gen;
    const uint8_t par = s_l.par;
    // Scale 2x = one framebuffer pixel (two HDMI pixels) a sprite unit, 1x = half of one.
    s_f.shx = par & 4 ? 0 : 1; s_f.shy = par & 8 ? 0 : 1;
    // Origin: the mode picture's corner, or the visible HDMI area's (720 x 576: the
    // picture sits 52 / 48 framebuffer pixels inside it).
    s_f.ox = (int16_t)(par & 0x10 ? pictX : pictX - 52); s_f.oy = (int16_t)(par & 0x10 ? pictY : pictY - 48);
    s_f.wx0 = s_l.wx0; s_f.wy0 = s_l.wy0; s_f.wx1 = s_l.wx1; s_f.wy1 = s_l.wy1;
    bool had = false;
    for (int r = 0; r < ROWS; r++) { const uint8_t b = M->rows[r]; had |= b != 0; M->rows[r] = (uint8_t)((b & 1) << 1); }
    const int n = s_l.n;
    for (int i = 0; i < n; i++) {
        Vis& v = M->vis[i];
        const int zs = v.fl & 0x20 ? 1 : 0;
        int y0 = v.y, y1 = v.y + (v.h << zs) - 1;
        if (y0 < s_f.wy0) y0 = s_f.wy0;
        if (y1 >= s_f.wy1) y1 = s_f.wy1 - 1;
        // Half-scale: the framebuffer row shows the even unit row.
        int f0 = s_f.oy + ((y0 + s_f.shy) >> s_f.shy), f1 = s_f.oy + (y1 >> s_f.shy);
        if (f0 < 0) f0 = 0;
        if (f1 >= ROWS) f1 = ROWS - 1;
        v.fy0 = (int16_t)f0; v.fy1 = (int16_t)f1;   // f1 < f0: on no row
        for (int r = f0; r <= f1; r++) M->rows[r] |= 1;
    }
    s_f.n = (uint8_t)n;
    s_f.force = g != s_genDrawn || s_f.ox != s_oxDrawn || s_f.oy != s_oyDrawn;
    s_genDrawn = g; s_oxDrawn = s_f.ox; s_oyDrawn = s_f.oy;
    return n || had;
}

bool rowNeeds(int fy) { return s_f.force && (unsigned)fy < ROWS && s_m && s_m->rows[fy]; }

// One sprite row, unit step: B4 = 4 bpp (c counts nibbles), TR = colour 0 is transparent,
// BH = behind the background (bg != 0 keeps the picture).
template <bool B4, bool TR, bool BH>
static inline __attribute__((always_inline)) void rowLoop(const uint8_t* src, int c, int d, uint8_t* out, const uint8_t* bg,
                                                         int n, const uint8_t* cmap, uint8_t co) {
    for (int k = 0; k < n; k++, c += d) {
        uint8_t px;
        if (B4) { px = src[c >> 1]; px = c & 1 ? px & 15 : px >> 4; }
        else px = src[c];
        if (TR && !px) continue;
        if (BH && bg[k]) continue;
        out[k] = cmap[B4 ? (uint8_t)(px + co) : px];
    }
}
static void rowFast(int kind, const uint8_t* src, int c, int d, uint8_t* out, const uint8_t* bg, int n, const uint8_t* cmap, uint8_t co) {
    switch (kind) {
    case 0: rowLoop<false, false, false>(src, c, d, out, bg, n, cmap, co); break;
    case 1: rowLoop<false, false, true>(src, c, d, out, bg, n, cmap, co); break;
    case 2: rowLoop<false, true, false>(src, c, d, out, bg, n, cmap, co); break;
    case 3: rowLoop<false, true, true>(src, c, d, out, bg, n, cmap, co); break;
    case 4: rowLoop<true, false, false>(src, c, d, out, bg, n, cmap, co); break;
    case 5: rowLoop<true, false, true>(src, c, d, out, bg, n, cmap, co); break;
    case 6: rowLoop<true, true, false>(src, c, d, out, bg, n, cmap, co); break;
    default: rowLoop<true, true, true>(src, c, d, out, bg, n, cmap, co); break;
    }
}

void row(int fx, int fy, uint8_t* out, const uint8_t* bg, int n, const uint8_t* cmap) {
    if (!s_m || (unsigned)fy >= ROWS || !(s_m->rows[fy] & 1)) return;
    const Mem* M = s_m;
    const int shx = s_f.shx, uy = (fy - s_f.oy) << s_f.shy;
    for (int i = 0; i < s_f.n; i++) {
        const Vis& v = M->vis[i];
        if (fy < v.fy0 || fy > v.fy1) continue;
        const int zs = v.fl & 0x20 ? 1 : 0;
        int r = (uy - v.y) >> zs;
        if (r < 0 || r >= v.h) continue;
        if (v.fl & 8) r = v.h - 1 - r;
        // The unit columns shown on this row, then the framebuffer pixels they fall on.
        int u0 = v.x, u1 = v.x + (v.w << zs);
        if (u0 < s_f.wx0) u0 = s_f.wx0;
        if (u1 > s_f.wx1) u1 = s_f.wx1;
        int k0 = s_f.ox + ((u0 + shx) >> shx) - fx, k1 = s_f.ox + ((u1 - 1) >> shx) - fx;
        if (k0 < 0) k0 = 0;
        if (k1 >= n) k1 = n - 1;
        const bool b4 = v.fl & 2, tr = v.fl & 0x10, mx = v.fl & 4, behind = (v.fl & 0x40) && bg;
        const uint32_t base = v.pat + (uint32_t)r * (b4 ? (v.w + 1u) >> 1 : v.w);
        const uint8_t* const px1 = s_px;
        // The usual sprite: one unit a framebuffer pixel, no zoom, its row inside one
        // pattern half. A pointer walk then, the flags folded out of the loop (SCION's
        // playfield is two sprites, 55 K pixels a frame: 79 cycles a pixel through the
        // general loop held the draw at 40 FPS, hw 2026-12-30).
        const uint32_t last = base + (b4 ? (v.w - 1u) >> 1 : v.w - 1u);
        if (!shx && !zs && k0 <= k1 && last < 0x10000 && !((base ^ last) & 0x8000) && (px1 || !(base & 0x8000))) {
            const uint8_t* const src = (base & 0x8000 ? px1 : M->pat) + (base & 0x7FFF);
            int c = fx + k0 - s_f.ox - v.x;
            const int d = mx ? -1 : 1;
            if (mx) c = v.w - 1 - c;
            const int kind = (b4 ? 4 : 0) | (tr ? 2 : 0) | (behind ? 1 : 0);
            const uint8_t co = v.co;
            rowFast(kind, src, c, d, out + k0, behind ? bg + k0 : nullptr, k1 - k0 + 1, cmap, co);
            continue;
        }
        const auto pat = [&](uint32_t a) -> uint8_t {
            return a & 0x8000 ? (px1 ? px1[a & 0x7FFF] : 0) : M->pat[a & 0x7FFF];
        };
        for (int k = k0; k <= k1; k++) {
            int c = (((fx + k - s_f.ox) << shx) - v.x) >> zs;
            if (mx) c = v.w - 1 - c;
            uint8_t px;
            if (b4) {
                px = pat(base + ((uint32_t)c >> 1));
                px = c & 1 ? px & 15 : px >> 4;
                if (tr && !px) continue;
                px = (uint8_t)(px + v.co);
            } else {
                px = pat(base + (uint32_t)c);
                if (tr && !px) continue;
            }
            if (behind && bg[k]) continue;
            out[k] = cmap[px];
        }
    }
}

void reset() {
    if (!s_m) return;
    s_gen = s_gen + 1;
    memset(s_m->reg, 0, sizeof s_m->reg);
    memset(s_m->sdt, 0, sizeof s_m->sdt);
}

#if HOST_BUILD
static unsigned s_wr[4];
#endif
void write(uint8_t kind, uint16_t off, uint8_t v) {
    if (!need()) return;
#if HOST_BUILD
    s_wr[kind & 3]++;
#endif
    if (kind == K_PAL) s_palGen = s_palGen + 1;
    s_gen = s_gen + 1;
    switch (kind) {
    case K_REG: if (off < 0x0F) s_m->reg[off] = v; break;          // h0F status, h10-h1F collision map: the hardware's
    case K_SDT: if (off < SDT_BYTES) s_m->sdt[off] = v; break;
    case K_PAL: if (off < PAL_BYTES) s_m->pal[off] = v; break;
    case K_PAT: {
        const uint8_t bank = s_m->reg[9];
        if (off >= PAT_BANK) break;
        if (bank < PAT_BANKS) s_m->pat[bank * PAT_BANK + off] = v;
        else if (bank < 2 * PAT_BANKS) {
            // Banks 4-7 (g_zxi_070 bit 1, HGFX 06-09): the hardware keeps them in the ZX
            // screen memory, unused in those modes; here they have their own 32 KB (SCION).
            if (!s_px && (s_px = (uint8_t*)Buffer::palloc(PAT_BANK * PAT_BANKS, Buffer::NEED_POINTER | Buffer::PREFER_PSRAM)))
                memset(s_px, 0, PAT_BANK * PAT_BANKS);
            if (s_px) s_px[(bank - PAT_BANKS) * PAT_BANK + off] = v;
        }
        break;
    }
    }
}

#if HOST_BUILD
#include <stdio.h>
void dump(uint8_t g70) {
    if (!s_m) { fprintf(stderr, "[SPR] no memory\n"); return; }
    fprintf(stderr, "[SPR] writes reg %u sdt %u pat %u pal %u\n", s_wr[0], s_wr[1], s_wr[2], s_wr[3]);
    unsigned nz = 0; for (unsigned i = 0; i < sizeof s_m->pat; i++) nz += s_m->pat[i] != 0;
    fprintf(stderr, "[SPR] pattern bytes non-zero: %u\n", nz);
    fprintf(stderr, "[SPR] g70=%02X regs:", g70);
    for (int i = 0; i < 16; i++) fprintf(stderr, " %02X", s_m->reg[i]);
    fprintf(stderr, "\n");
    for (int n = 0; n < 128; n++) {
        const uint8_t* e = s_m->sdt + n * 16;
        bool any = false; for (int i = 0; i < 16; i++) any |= e[i] != 0;
        if (!any) continue;
        fprintf(stderr, "[SPR] %3d fl=%02X co=%02X x=%d y=%d w=%u h=%u pat=%04X grp=%02X\n", n, e[0], e[1],
                (int16_t)(e[2] | e[3] << 8), (int16_t)(e[4] | e[5] << 8), e[6] ? e[6] : 256, e[7] ? e[7] : 256, e[8] | e[9] << 8, e[11]);
    }
    fprintf(stderr, "[SPR] pal:");
    for (int i = 0; i < 24; i++) fprintf(stderr, " %02X", s_m->pal[i]);
    fprintf(stderr, "\n");
}
#endif

uint8_t reg(uint8_t r) { return s_m && r < REG_BYTES ? s_m->reg[r] : 0; }
const uint8_t* sdt() { return s_m ? s_m->sdt : nullptr; }
const uint8_t* palette() { return s_m ? s_m->pal : nullptr; }
const uint8_t* patterns() { return s_m ? s_m->pat : nullptr; }

}
