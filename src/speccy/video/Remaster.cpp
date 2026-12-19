// Video > Remaster on the board: five tones per ZX colour from the diagonal neighbours.
// See Remaster.h; the rule is host/host_main.cpp remasterFrame's, in source pixels.
#include "Remaster.h"
#include "speccy/video/Video.h"
#include "app/TryAlloc.h"

#include <cstdlib>
#if HOST_BUILD
#include <cstdio>
#include <cstring>
#include <ctime>
#endif

namespace Remaster {

bool g_wanted = false;

namespace {

constexpr int kDiff = 24;                       // luma step that counts as an edge
constexpr int kLight[2] = {80, 40};             // tones 0,1 (+2,+1): /256 of the way to white
constexpr int kShade[2] = {48, 96};             // tones 2,3 (-1,-2): /256 of the way to black

constexpr int kPad = 4;                         // row buffers: 4 bytes of "none" each side
constexpr int kRowBuf = 256 + 2 * kPad;
constexpr uint8_t kNone = 16;                   // a decoded pixel that is not ours

struct Tables {
    uint8_t base[256];      // palette index -> ZX colour 0..15, kNone = not ours (overlay, orange)
    uint8_t cmp[17][17];    // [c][n]: 1 n is brighter than c, 2 darker, 0 neither (or kNone)
    uint8_t tone[64];       // [ul1 | ul2 << 2 | lr1 darker << 4 | lr2 darker << 5] -> slot of colour 0, 0 = none
    // The five rows around the line, decoded to ZX colours, pixel x at [kPad + x] (the
    // framebuffer keeps it at x ^ 2). Rotated line to line: a row is decoded once as
    // "two below" and once as the line itself.
    uint8_t buf[5][kRowBuf] __attribute__((aligned(4)));
    uint8_t* u2; uint8_t* u1; uint8_t* c; uint8_t* d1; uint8_t* d2;
    int lastY;              // the line done last in this frame, -2 = none
};
Tables* s_t = nullptr;
bool s_live = false;
uint8_t s_gen = 0;

inline int luma(uint32_t c) {
    return (int)((((c >> 16) & 0xFF) * 77 + ((c >> 8) & 0xFF) * 150 + (c & 0xFF) * 29) >> 8);
}

uint32_t tone(uint32_t c, int k) {
    int r = (c >> 16) & 0xFF, g = (c >> 8) & 0xFF, b = c & 0xFF;
    if (k < 2) {
        const int f = kLight[k];
        r += (255 - r) * f >> 8; g += (255 - g) * f >> 8; b += (255 - b) * f >> 8;
    } else {
        const int f = 256 - kShade[k - 2];
        r = r * f >> 8; g = g * f >> 8; b = b * f >> 8;
    }
    return (uint32_t)(r << 16 | g << 8 | b);
}

// The 64 tone slots and the comparison table, from the live ZX palette.
void install() {
    Tables& t = *s_t;
    int L[16];
    for (int c = 0; c < 16; c++) {
        const uint32_t rgb = VIDEO::zxRgb((uint8_t)c);
        L[c] = luma(rgb);
        for (int k = 0; k < 4; k++) VIDEO::elmPaletteSet((uint8_t)(kSlot0 + 16 * k + c), tone(rgb, k));
    }
    for (int c = 0; c < 17; c++)
        for (int n = 0; n < 17; n++)
            t.cmp[c][n] = (c == kNone || n == kNone) ? 0
                        : (uint8_t)(L[n] > L[c] + kDiff ? 1 : (L[n] < L[c] - kDiff ? 2 : 0));
    for (int i = 0; i < 256; i++)
        t.base[i] = i < 16 ? (uint8_t)i
                  : (i >= kSlot0 && i < kSlot0 + 64) ? (uint8_t)((i - kSlot0) & 15) : kNone;
    for (int i = 0; i < 64; i++) {
        const int ul1 = i & 3, ul2 = (i >> 2) & 3;
        int k = 0;
        if (ul1 == 2) k += 2;                         // lit upper-left edge
        else if (ul2 == 2) k += 1;
        if (i & 16) k -= 2;                           // shaded lower-right edge
        else if (i & 32) k -= 1;
        if (ul1 == 1 || ul2 == 1) k -= 1;             // drop shadow of a brighter shape
        if (k > 2) k = 2; else if (k < -2) k = -2;
        // tone slots: +2 -> 0, +1 -> 1, -1 -> 2, -2 -> 3
        t.tone[i] = k == 0 ? 0 : (uint8_t)(kSlot0 + 16 * (k > 0 ? 2 - k : 1 - k));
    }
    t.u2 = t.buf[0]; t.u1 = t.buf[1]; t.c = t.buf[2]; t.d1 = t.buf[3]; t.d2 = t.buf[4];
    t.lastY = -2;
}

inline uint32_t ld32(const uint8_t* p) { uint32_t v; __builtin_memcpy(&v, p, 4); return v; }
inline uint32_t swap16(uint32_t v) { return (v << 16) | (v >> 16); }

// One framebuffer row (64 words, pixel x at byte x ^ 2) to ZX colours in pixel order.
// Four pixels at a time while they are plain colours or tone slots; returns the words
// that held anything but plain colours (bit w of [w >> 5]) in dirty[2].
__attribute__((always_inline)) inline void decodeRow(const Tables& t, const uint8_t* fbRow, uint8_t* dst, uint32_t* dirty) {
    static_assert(kSlot0 == 17, "the word decode knows the slots are 17..80");
    const uint32_t* s = (const uint32_t*)fbRow;
    uint32_t* d = (uint32_t*)(dst + kPad);
    uint32_t dm[2] = {0, 0};
    for (int w = 0; w < 64; w++) {
        const uint32_t v = s[w];
        if (__builtin_expect(!((v | (v + 0x70707070u)) & 0x80808080u), 1)) { d[w] = swap16(v); continue; }
        dm[w >> 5] |= 1u << (w & 31);
        const uint32_t z = v ^ 0x10101010u;           // a byte of 16, >= 81 or >= 128: not ours
        if (((v | (v + 0x2F2F2F2Fu)) & 0x80808080u) || ((z - 0x01010101u) & ~z & 0x80808080u)) {
            const uint8_t* b = (const uint8_t*)&s[w];
            d[w] = (uint32_t)t.base[b[2]] | (uint32_t)t.base[b[3]] << 8 |
                   (uint32_t)t.base[b[0]] << 16 | (uint32_t)t.base[b[1]] << 24;
        } else {
            const uint32_t ge16 = (v + 0x70707070u) & 0x80808080u;      // no byte over 80: no carries
            d[w] = swap16((v - (ge16 >> 7) * 17u) & 0x0F0F0F0Fu);
        }
    }
    if (dirty) { dirty[0] = dm[0]; dirty[1] = dm[1]; }
}

inline void noRow(uint8_t* dst) { __builtin_memset(dst, kNone, kRowBuf); }

}  // namespace

void setWanted(bool on) {
    g_wanted = on;
    if (!on) { free(s_t); s_t = nullptr; s_live = false; }
}

bool frame(bool ok, uint8_t paletteGen) {
    if (!g_wanted || !ok) { s_live = false; return false; }
    if (!s_t && !(s_t = (Tables*)tryMalloc(sizeof(Tables)))) return false;
    if (!s_live || paletteGen != s_gen) install();
    s_t->lastY = -2;
    s_gen = paletteGen;
    s_live = true;
    return true;
}

void line(uint8_t** fb, int frow, unsigned off, int y, uint8_t* row) {
    if (!s_t) return;
    Tables& t = *s_t;
    auto get = [&](uint8_t* dst, int dy) __attribute__((always_inline)) {
        // Rows outside the paper count as the pixel itself (no edge), like a missing pixel.
        if (y + dy < 0 || y + dy > 191) noRow(dst);
        else decodeRow(t, fb[frow + dy] + off * 4, dst, nullptr);
    };
    // The rows above were decoded as this frame's lines, "one below" as the last line's
    // "two below" (nothing has drawn it since): two rows to decode per line.
    if (t.lastY == y - 1) {
        uint8_t* const a = t.u2; uint8_t* const b = t.d1;
        t.u2 = t.u1; t.u1 = t.c; t.d1 = t.d2; t.c = a; t.d2 = b;
    } else {
        for (uint8_t* p : {t.u2, t.u1, t.c, t.d1, t.d2}) { p[0] = p[1] = p[2] = p[3] = kNone; __builtin_memset(p + kPad + 256, kNone, kPad); }
        get(t.u2, -2); get(t.u1, -1); get(t.d1, 1);
    }
    t.lastY = y;
    get(t.d2, 2);
    uint32_t dirty[2];
    decodeRow(t, row, t.c, dirty);
    const uint8_t* const C = t.c + kPad;
    const uint8_t* const U1 = t.u1 + kPad - 1;
    const uint8_t* const U2 = t.u2 + kPad - 2;
    const uint8_t* const D1 = t.d1 + kPad + 1;
    const uint8_t* const D2 = t.d2 + kPad + 2;
    uint32_t* r32 = (uint32_t*)row;
    for (int w = 0; w < 64; w++) {
        const int x = w * 4;
        const uint32_t cw = ld32(C + x);
        // No edge on either diagonal within two pixels for all four: nothing to tone
        // (plain background, and a checkerboard dither: its diagonals are one colour).
        const uint32_t diff = (cw ^ ld32(U1 + x)) | (cw ^ ld32(U2 + x)) | (cw ^ ld32(D1 + x)) | (cw ^ ld32(D2 + x));
        const bool plain = !((dirty[w >> 5] >> (w & 31)) & 1);
        if (!diff) {
            if (__builtin_expect(plain, 1)) continue;
            // A row not drawn since it was toned (a frame the renderer skipped): back to
            // the plain colours; with a pixel that is not ours in it, one by one below.
            if (!((cw + 0x70707070u) & 0x80808080u)) { r32[w] = swap16(cw); continue; }
        }
        for (int i = x; i < x + 4; i++) {
            const uint8_t c = C[i];
            // The same for one pixel of a word drawn this frame: it is its plain colour.
            if (c == kNone || (plain && !((diff >> ((i - x) * 8)) & 0xFF))) continue;
            const uint8_t* cm = t.cmp[c];
            const unsigned k = cm[U1[i]] | cm[U2[i]] << 2 | (cm[D1[i]] & 2) << 3 | (cm[D2[i]] & 2) << 4;
            const uint8_t s = t.tone[k];
            row[i ^ 2] = s ? (uint8_t)(s + c) : c;
        }
    }
}

#if HOST_BUILD
// PICOSPECCY_RMCHECK=1: every line is also toned by the plain per-pixel rule (the code
// before 2026-12-19) on a copy, and the two results are compared.
namespace {
struct RefT { uint8_t base[256]; int8_t cmp[16][16]; };
RefT* s_ref = nullptr;
void lineRef(uint8_t** fb, int frow, unsigned off, int y) {
    
    const uint8_t* base = s_ref->base;
    uint8_t* row = fb[frow] + off * 4;
    // Rows outside the paper count as the pixel itself (no edge), like a missing pixel.
    const uint8_t* u1 = y >= 1 ? fb[frow - 1] + off * 4 : nullptr;
    const uint8_t* u2 = y >= 2 ? fb[frow - 2] + off * 4 : nullptr;
    const uint8_t* d1 = y <= 190 ? fb[frow + 1] + off * 4 : nullptr;
    const uint8_t* d2 = y <= 189 ? fb[frow + 2] + off * 4 : nullptr;
    // Fast path: a 4-pixel word whose colour fills the same word and both words beside
    // it in all five rows has no edge within two pixels — nothing to tone (the plain
    // background; a toned row never matches, so it is always re-done).
    const uint32_t* r32 = (const uint32_t*)row;
    auto flat = [&](const uint8_t* r, int w, uint32_t v) __attribute__((always_inline)) -> bool {
        if (!r) return true;
        const uint32_t* q = (const uint32_t*)r;
        return q[w] == v && (w == 0 || q[w - 1] == v) && (w == 63 || q[w + 1] == v);
    };
    for (int x = 0; x < 256; x++) {
        if (!(x & 3)) {
            const int w = x >> 2;
            const uint32_t v = r32[w];
            if (v == (v & 0xFF) * 0x01010101u && (v & 0xFF) < 16 &&
                (w == 0 || r32[w - 1] == v) && (w == 63 || r32[w + 1] == v) &&
                flat(u1, w, v) && flat(u2, w, v) && flat(d1, w, v) && flat(d2, w, v)) {
                x += 3;
                continue;
            }
        }
        const uint8_t c = base[row[x ^ 2]];
        if (c == 0xFF) continue;
        const int8_t* cm = s_ref->cmp[c];
        auto at = [&](const uint8_t* r, int xx) __attribute__((always_inline)) -> int {
            if (!r || xx < 0 || xx > 255) return 0;
            const uint8_t n = base[r[xx ^ 2]];
            return n == 0xFF ? 0 : cm[n];
        };
        const int ul1 = at(u1, x - 1), ul2 = at(u2, x - 2);
        const int lr1 = at(d1, x + 1), lr2 = at(d2, x + 2);
        int t = 0;
        if (ul1 < 0) t += 2;                          // lit upper-left edge
        else if (ul2 < 0) t += 1;
        if (lr1 < 0) t -= 2;                          // shaded lower-right edge
        else if (lr2 < 0) t -= 1;
        if (ul1 > 0 || ul2 > 0) t -= 1;               // drop shadow of a brighter shape
        if (t > 2) t = 2; else if (t < -2) t = -2;
        // tone slots: +2 -> 0, +1 -> 1, -1 -> 2, -2 -> 3
        row[x ^ 2] = t == 0 ? c : (uint8_t)(kSlot0 + 16 * (t > 0 ? 2 - t : 1 - t) + c);
    }
}


unsigned s_chkLines = 0, s_chkBad = 0;
}  // namespace

void lineChecked(uint8_t** fb, int frow, unsigned off, int y, uint8_t* cur) {
    if (!s_t) return;
    if (!s_ref) s_ref = (RefT*)malloc(sizeof(RefT));
    for (int i = 0; i < 256; i++) s_ref->base[i] = s_t->base[i] == kNone ? 0xFF : s_t->base[i];
    for (int c = 0; c < 16; c++)
        for (int n = 0; n < 16; n++) s_ref->cmp[c][n] = (int8_t)(s_t->cmp[c][n] == 1 ? 1 : s_t->cmp[c][n] == 2 ? -1 : 0);
    static uint8_t copy[5][256 + 64];
    uint8_t* rows[5];
    for (int d = -2; d <= 2; d++) {
        rows[d + 2] = copy[d + 2];
        if (y + d >= 0 && y + d <= 191) memcpy(copy[d + 2], d ? fb[frow + d] + off * 4 : cur, 256);
    }
    static uint64_t nsRef = 0, nsNew = 0;
    auto now = [] { timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec; };
    const uint64_t t0 = now();
    lineRef(rows, 2, 0, y);
    const uint64_t t1 = now();
    line(fb, frow, off, y, cur);
    nsNew += now() - t1; nsRef += t1 - t0;
    s_chkLines++;
    if (memcmp(copy[2], cur, 256)) {
        if (s_chkBad++ < 20) {
            int x = 0; const uint8_t* r = cur;
            while (copy[2][x] == r[x]) x++;
            fprintf(stderr, "[RMCHK] line %d differs at byte %d: ref %u new %u\n", y, x, copy[2][x], r[x]);
        }
    }
    if (y == 191 && !(s_chkLines % (192 * 500))) fprintf(stderr, "[RMCHK] %u lines, %u differ; ns/line ref %u new %u\n", s_chkLines, s_chkBad, (unsigned)(nsRef / s_chkLines), (unsigned)(nsNew / s_chkLines));
}
#endif

}  // namespace Remaster
