#include "ElmSprite.h"
#include <string.h>
#include "app/Buffer.h"

namespace ElmSprite {

// Registers + table + palette: 3.1 KB, taken with the patterns (32 KB) on the first
// write, so a machine that never enables a sprite window pays nothing. The draw's list
// (the visible sprites of the frame, in framebuffer rows) lives with them.
enum { ROWS = 320, VIS_MAX = 255, EV_MAX = 1024, EV_NIL = 0xFFFF, BEAM_ROWS = 288 };
// r0..r1: the HDMI-area rows (0-287) this version of the entry is shown on (the table is
// read on every line: a write at beam row R shows from R down).
struct Vis { int16_t x, y, fy0, fy1, r0, r1; uint16_t w, h, pat; uint8_t fl, co, idx, grp, msk; };
struct Ev { int16_t row; uint16_t next; uint8_t off, v; };
struct Mem {
    uint8_t reg[REG_BYTES], sdt[SDT_BYTES], pal[PAL_BYTES], pat[PAT_BANK * PAT_BANKS];
    uint8_t sdt0[SDT_BYTES];            // the table at the first visible line of the frame
    Ev ev[EV_MAX];                      // its writes below that line, in time order, chained per sprite
    uint16_t evHead[128], evTail[128];
    Vis vis[VIS_MAX];
    uint8_t rows[ROWS];                 // bit 0: a sprite on the row in this frame, bit 1: in the last drawn one
};
static Mem* s_m;
static uint8_t* s_px;                // pattern banks 4-7 (g_zxi_070 bit 1): 32 KB more, on their first write
static volatile uint32_t s_gen, s_palGen;
static bool s_on;
static uint16_t s_evN;              // events of the running frame
static bool s_evOver, s_sdtLate;    // the log overflowed (the frame shows its end table); sdt is ahead of sdt0
static bool s_latched;              // latch() ran in this frame (frameEnd)
#if HOST_BUILD
static unsigned s_evStat[3];        // frames with versions, events, overflows
#endif
static bool s_collided;             // the frame that ended had a collision (collide)
// The frame being drawn (core1).
static struct { int16_t ox, oy, wx0, wy0, wx1, wy1; uint8_t n, shx, shy; bool force; int16_t bx0, bx1, by0, by1; } s_f;
// The table as latched at the frame end (core0, latch()).
static struct { uint32_t gen; int16_t wx0, wy0, wx1, wy1; uint8_t n, par; } s_l;
static uint32_t s_genDrawn = ~0u;
static int16_t s_oxDrawn, s_oyDrawn;

static bool need() {
    if (s_m) return true;
    s_m = (Mem*)Buffer::palloc(sizeof(Mem), Buffer::NEED_POINTER | Buffer::PREFER_PSRAM);
    if (s_m) { memset(s_m, 0, sizeof(Mem)); memset(s_m->evHead, 0xFF, sizeof s_m->evHead); }
    return s_m != nullptr;
}

void control(uint8_t g70) { s_on = g70 & 1; s_gen = s_gen + 1; }
uint32_t gen() { return s_gen; }
uint32_t palGen() { return s_palGen; }

static inline int16_t s16(const uint8_t* p) { return (int16_t)(p[0] | p[1] << 8); }

// Collisions (Reference, "Sprite Collisions"): at the vertical blank the hardware writes
// Status (h0F), the collision map (h10-h1F) and each reporting sprite's Collision Sprite
// Index (h0D) for the frame that ended. A reports B when A.mask & B.group; both visible,
// both with a group; rectangles in sprite units (zoom counted, the WorkingWindow when
// Parameters bit 0 clips), a sprite with transparency counts only its non-zero pixels.
// Nothing is tested while no sprite has both a group and a mask (WOLF2026, SCION, PF2027).
static inline bool opaque(const Mem* M, const Vis& v, int ux, int uy) {
    if (!(v.fl & 0x10)) return true;
    const int zs = v.fl & 0x20 ? 1 : 0;
    int c = (ux - v.x) >> zs, r = (uy - v.y) >> zs;
    if (v.fl & 4) c = v.w - 1 - c;
    if (v.fl & 8) r = v.h - 1 - r;
    const bool b4 = v.fl & 2;
    const uint32_t a = v.pat + (uint32_t)r * (b4 ? (v.w + 1u) >> 1 : v.w) + (b4 ? (uint32_t)c >> 1 : (uint32_t)c);
    uint8_t px = a & 0x8000 ? (s_px ? s_px[a & 0x7FFF] : 0) : M->pat[a & 0x7FFF];
    if (a >= 0x10000) px = 0;
    if (b4) px = c & 1 ? px & 15 : px >> 4;
    return px != 0;
}
static void collide(int n, bool any) {
    Mem* M = s_m;
    static bool had;
    if (!any && !had) return;            // nothing to test and nothing to clear
    had = any;
    uint8_t map[16] = {};
    bool hit = false;
    for (int a = 0; any && a < n; a++) {
        const Vis& A = M->vis[a];
        if (!A.grp || !A.msk) continue;
        const int az = A.fl & 0x20 ? 1 : 0;
        for (int b = 0; b < n; b++) {    // index order: the first hit is the lowest index
            const Vis& B = M->vis[b];
            if (b == a || !(A.msk & B.grp) || B.r0 > A.r1 || A.r0 > B.r1) continue;   // never on screen together
            const int bz = B.fl & 0x20 ? 1 : 0;
            int x0 = A.x > B.x ? A.x : B.x, y0 = A.y > B.y ? A.y : B.y;
            int x1 = A.x + (A.w << az), y1 = A.y + (A.h << az);
            if (B.x + (B.w << bz) < x1) x1 = B.x + (B.w << bz);
            if (B.y + (B.h << bz) < y1) y1 = B.y + (B.h << bz);
            if (x0 < s_l.wx0) x0 = s_l.wx0;
            if (y0 < s_l.wy0) y0 = s_l.wy0;
            if (x1 > s_l.wx1) x1 = s_l.wx1;
            if (y1 > s_l.wy1) y1 = s_l.wy1;
            if (x0 >= x1 || y0 >= y1) continue;
            bool touch = !((A.fl | B.fl) & 0x10);
            for (int y = y0; !touch && y < y1; y++)
                for (int x = x0; x < x1; x++) if (opaque(M, A, x, y) && opaque(M, B, x, y)) { touch = true; break; }
            if (!touch) continue;
            map[A.idx >> 3] |= (uint8_t)(1u << (A.idx & 7));
            M->sdt[A.idx * 16 + 0x0D] = B.idx;
            hit = true;
            break;
        }
    }
    M->reg[0x0F] = (uint8_t)((M->reg[0x0F] & ~1) | (hit ? 1 : 0));
    memcpy(M->reg + 0x10, map, 16);
    s_collided = hit;
}
bool collided() { return s_collided; }

// core0, at the frame end that posts the draw (the drawing core is idle then): the table
// as the machine has it at its vertical blank. Taken by the drawing core at its own time
// the list was whatever the program had written of the NEXT frame's table - WOLF2026
// rebuilds its digits every frame and they blinked (hw 2026-12-30, wolf3).
void latch(int pictRow) {
    if (!s_m) return;
    Mem* M = s_m;
    s_l.gen = s_gen;
    const uint8_t par = M->reg[0];
    s_l.par = par;
    const int wx = s16(M->reg + 1), wy = s16(M->reg + 3);
    if (par & 1) { s_l.wx0 = (int16_t)wx; s_l.wy0 = (int16_t)wy; s_l.wx1 = (int16_t)(wx + s16(M->reg + 5)); s_l.wy1 = (int16_t)(wy + s16(M->reg + 7)); }
    else { s_l.wx0 = s_l.wy0 = -32768; s_l.wx1 = s_l.wy1 = 32767; }
    int n = 0;
    bool anyMask = false;
    const auto put = [&](const uint8_t* e, int i, int r0, int r1) {
        if (!(e[0] & 1) || n >= VIS_MAX) return;
        Vis& v = M->vis[n++];
        v.fl = e[0]; v.co = e[1];
        v.x = (int16_t)(s16(e + 2) + (par & 2 ? wx : 0)); v.y = (int16_t)(s16(e + 4) + (par & 2 ? wy : 0));
        v.w = e[6] ? e[6] : 256; v.h = e[7] ? e[7] : 256;
        v.pat = (uint16_t)(e[8] | e[9] << 8);
        v.idx = (uint8_t)i; v.grp = e[0x0B]; v.msk = e[0x0C];
        v.r0 = (int16_t)r0; v.r1 = (int16_t)r1;
        anyMask |= v.grp && v.msk;
    };
    // The table was written below the first visible line. The hardware reads it on every
    // line; here an entry gets a second version from the write's row down only when the
    // sprite it held is already drawn, whole, above the beam - the multiplex case. A write
    // to an entry the beam is inside of, or has not reached, changes the whole frame's
    // sprite as before: SCION rewrites its table (the playfield is two sprites) below the
    // first line on its heavy frames, and with every write split at its row one frame in
    // fifteen showed half-written entries (4 bpp flags on 8 bpp patterns; bench 2026-12-30).
    // Index order is kept (the versions of one sprite share no row).
    const bool lines = s_evN && !s_evOver && !s_latched;
    const int shy = par & 8 ? 0 : 1, org = par & 0x10 ? pictRow : 0;
    const auto lastRow = [&](const uint8_t* e) -> int {       // the entry's last HDMI-area row, -1: not shown
        if (!(e[0] & 1)) return -1;
        const int zs = e[0] & 0x20 ? 1 : 0;
        int y1 = s16(e + 4) + (par & 2 ? wy : 0) + ((e[7] ? e[7] : 256) << zs) - 1;
        if (y1 >= s_l.wy1) y1 = s_l.wy1 - 1;
        return org + (y1 >> shy);
    };
    for (int i = 0; s_on && i < 128; i++) {
        if (!lines || M->evHead[i] == EV_NIL) { put((lines ? M->sdt0 : M->sdt) + i * 16, i, 0, BEAM_ROWS - 1); continue; }
        uint8_t cur[16];
        memcpy(cur, M->sdt0 + i * 16, 16);
        int start = 0;
        for (uint16_t k = M->evHead[i]; k != EV_NIL; k = M->ev[k].next) {
            const Ev& E = M->ev[k];
            if (E.row > start) {
                const int b = lastRow(cur);
                if (b >= start && b < E.row) { put(cur, i, start, E.row - 1); start = E.row; }
            }
            cur[E.off] = E.v;
        }
        put(cur, i, start, BEAM_ROWS - 1);
    }
#if HOST_BUILD
    if (lines) s_evStat[0]++;
#endif
    s_l.n = (uint8_t)n;
    collide(n, anyMask);
    s_latched = true;
}

// core0, every frame end, after the latch (if this frame had one): the next frame's log
// starts empty from the table as it is now.
void frameEnd() {
    if (!s_m) return;
    if (s_evN) { memset(s_m->evHead, 0xFF, sizeof s_m->evHead); s_evN = 0; }
    if (s_sdtLate) { memcpy(s_m->sdt0, s_m->sdt, SDT_BYTES); s_sdtLate = false; }
    s_evOver = false;
    s_latched = false;
}

bool frame(int pictX, int pictY, bool fullScreen) {
    if (!s_m) return false;
    Mem* M = s_m;
    const uint32_t g = s_l.gen;
    const uint8_t par = s_l.par;
    // Scale 2x = one framebuffer pixel (two HDMI pixels) a sprite unit, 1x = half of one.
    s_f.shx = par & 4 ? 0 : 1; s_f.shy = par & 8 ? 0 : 1;
    // Origin: the mode picture's corner, or the visible HDMI area's (720 x 576: the
    // picture sits 52 / 48 framebuffer pixels inside it).
    // A 360 x 288 / 720 x 576 mode IS the HDMI area: both origins are its corner (PF2027's
    // pixel counter at HDMI y 560 sat 48 rows too high).
    const bool pict = (par & 0x10) || fullScreen;
    s_f.ox = (int16_t)(pict ? pictX : pictX - 52); s_f.oy = (int16_t)(pict ? pictY : pictY - 48);
    s_f.wx0 = s_l.wx0; s_f.wy0 = s_l.wy0; s_f.wx1 = s_l.wx1; s_f.wy1 = s_l.wy1;
    bool had = false;
    for (int r = 0; r < ROWS; r++) { const uint8_t b = M->rows[r]; had |= b != 0; M->rows[r] = (uint8_t)((b & 1) << 1); }
    const int n = s_l.n;
    const int top = pict && !fullScreen ? pictY - 48 : s_f.oy;   // the HDMI area's first row in the framebuffer
    s_f.bx0 = s_f.by0 = 32767; s_f.bx1 = s_f.by1 = -32768;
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
        if (f0 < top + v.r0) f0 = top + v.r0;       // the rows this version of the entry was in the table
        if (f1 > top + v.r1) f1 = top + v.r1;
        v.fy0 = (int16_t)f0; v.fy1 = (int16_t)f1;   // f1 < f0: on no row
        if (f1 >= f0) {                             // the frame's bounding box (outside())
            int u0 = v.x, u1 = v.x + (v.w << zs) - 1;
            if (u0 < s_f.wx0) u0 = s_f.wx0;
            if (u1 >= s_f.wx1) u1 = s_f.wx1 - 1;
            const int x0 = s_f.ox + (u0 >> s_f.shx), x1 = s_f.ox + (u1 >> s_f.shx);
            if (x0 < s_f.bx0) s_f.bx0 = (int16_t)(x0 < -32768 ? -32768 : x0);
            if (x1 > s_f.bx1) s_f.bx1 = (int16_t)(x1 > 32767 ? 32767 : x1);
            if (f0 < s_f.by0) s_f.by0 = (int16_t)f0;
            if (f1 > s_f.by1) s_f.by1 = (int16_t)f1;
        }
        for (int r = f0; r <= f1; r++) M->rows[r] |= 1;
    }
    s_f.n = (uint8_t)n;
    s_f.force = g != s_genDrawn || s_f.ox != s_oxDrawn || s_f.oy != s_oyDrawn;
    s_genDrawn = g; s_oxDrawn = s_f.ox; s_oyDrawn = s_f.oy;
    return n || had;
}

bool outside(int x0, int y0, int w, int h) {
    return s_f.bx1 >= s_f.bx0 && (s_f.bx0 < x0 || s_f.bx1 >= x0 + w || s_f.by0 < y0 || s_f.by1 >= y0 + h);
}
bool rowHas(int fy) { return (unsigned)fy < ROWS && s_m && s_m->rows[fy]; }
bool visible() { return s_on && s_m && s_l.n; }
bool rowOn(int fy) { return (unsigned)fy < ROWS && s_m && (s_m->rows[fy] & 1); }
bool changed() { return s_f.force; }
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

#if HOST_BUILD
static unsigned s_wr[4];
#endif
void reset() {
    if (!s_m) return;
    s_gen = s_gen + 1;
    memset(s_m->reg, 0, sizeof s_m->reg);
    memset(s_m->sdt, 0, sizeof s_m->sdt);
    memset(s_m->sdt0, 0, sizeof s_m->sdt0);
    memset(s_m->evHead, 0xFF, sizeof s_m->evHead);
    s_evN = 0; s_evOver = s_sdtLate = false;
}

// A table write with the beam at HDMI-area row `row` (< 1: before the picture, >= 288:
// after it). Above the picture the whole frame sees it; below it the next frame does;
// inside it the rows from `row` down do (latch).
void sdtWrite(uint16_t off, uint8_t v, int row) {
    if (off >= SDT_BYTES || !need()) return;
    Mem* M = s_m;
#if HOST_BUILD
    s_wr[K_SDT]++;
#endif
    if (M->sdt[off] == v && (s_evN || M->sdt0[off] == v)) return;
    s_gen = s_gen + 1;
    M->sdt[off] = v;
    if (row < 1 && !s_evN) { M->sdt0[off] = v; return; }
    s_sdtLate = true;
    if (row >= BEAM_ROWS || s_evOver) return;
    if (s_evN >= EV_MAX) {
        s_evOver = true;
#if HOST_BUILD
        s_evStat[2]++;
#endif
        return;
    }
    const uint16_t k = s_evN++;
    const int i = off >> 4;
    M->ev[k] = { (int16_t)(row < 1 ? 1 : row), EV_NIL, (uint8_t)(off & 15), v };
    if (M->evHead[i] == EV_NIL) M->evHead[i] = k; else M->ev[M->evTail[i]].next = k;
    M->evTail[i] = k;
#if HOST_BUILD
    s_evStat[1]++;
#endif
}

void write(uint8_t kind, uint16_t off, uint8_t v) {
    if (!need()) return;
#if HOST_BUILD
    s_wr[kind & 3]++;
#endif
    if (kind == K_PAL) s_palGen = s_palGen + 1;
    s_gen = s_gen + 1;
    switch (kind) {
    case K_REG: if (off < 0x0F) s_m->reg[off] = v; break;          // h0F status, h10-h1F collision map: the hardware's
    case K_SDT: if (off < SDT_BYTES) { s_m->sdt[off] = v; s_sdtLate = true; } break;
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

uint8_t read(uint8_t kind, uint16_t off) {
    if (!s_m) return 0;
    switch (kind) {
    case K_REG: return off < REG_BYTES ? s_m->reg[off] : 0;
    case K_SDT: return off < SDT_BYTES ? s_m->sdt[off] : 0;
    case K_PAL: return off < PAL_BYTES ? s_m->pal[off] : 0;
    case K_PAT: {
        const uint8_t bank = s_m->reg[9];
        if (off >= PAT_BANK) return 0;
        if (bank < PAT_BANKS) return s_m->pat[bank * PAT_BANK + off];
        return bank < 2 * PAT_BANKS && s_px ? s_px[(bank - PAT_BANKS) * PAT_BANK + off] : 0;
    }
    }
    return 0;
}

#if HOST_BUILD
#include <stdio.h>
void dump(uint8_t g70) {
    if (!s_m) { fprintf(stderr, "[SPR] no memory\n"); return; }
    fprintf(stderr, "[SPR] writes reg %u sdt %u pat %u pal %u\n", s_wr[0], s_wr[1], s_wr[2], s_wr[3]);
    fprintf(stderr, "[SPR] per-line: frames %u, events %u, overflows %u, versions now %u\n", s_evStat[0], s_evStat[1], s_evStat[2], s_l.n);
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
