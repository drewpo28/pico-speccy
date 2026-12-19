// Video > Remaster / De-dither / TV soft on the board: see Remaster.h. The tone rule is
// host/host_main.cpp remasterFrame's, in source pixels.
#include "Remaster.h"
#include "speccy/video/Video.h"
#include "app/TryAlloc.h"

#include <cstdlib>
#if HOST_BUILD
#include <cstdio>
#include <cstring>
#endif

namespace Remaster {

bool g_wanted = false;

namespace {

constexpr int kDiff = 24;                       // luma step that counts as an edge
constexpr int kLight[2] = {80, 40};             // tones 0,1 (+2,+1): /256 of the way to white
constexpr int kShade[2] = {48, 96};             // tones 2,3 (-1,-2): /256 of the way to black
constexpr int kPad = 4;                         // row buffers: 4 bytes of "none" each side
constexpr int kRowBuf = 256 + 2 * kPad;
constexpr uint8_t kNone = 16;                   // a decoded pixel that is not a ZX colour
constexpr int kRing = 5;                        // rows y-4 .. y: the row sent out is y-2

struct Tables {
    uint8_t cmp[17][17];    // [c][n]: 1 n is brighter than c, 2 darker, 0 neither (or kNone)
    uint8_t tone[64];       // [ul1 | ul2 << 2 | lr1 darker << 4 | lr2 darker << 5] -> slot of colour 0, 0 = none
    uint8_t mix[17][17];    // [c][n]: the slot of the two colours' mean; c itself for n == c or kNone
    // The last five lines as the renderer drew them, ZX colours in pixel order at
    // [kPad + x] (the framebuffer and the stage keep pixel x at x ^ 2).
    uint8_t buf[kRing][kRowBuf] __attribute__((aligned(4)));
    uint8_t* r[kRing];      // r[4] = the line just fed, r[2] = the one to send out
    uint8_t direct[kRing];  // that line went to its row as it was (it had other pixels)
    // De-dither: bit x of chk[i] = the 2x2 block with its corner at pixel x of r[i]
    // and r[i + 1] is a checkerboard of two ZX colours.
    uint32_t chk[kRing - 1][8];
    uint8_t out[256] __attribute__((aligned(4)));
    int lastY;              // the line fed last in this frame, -9 = none
};
Tables* s_t = nullptr;
bool s_live = false;
uint8_t s_gen = 0;
uint8_t s_mode = 0;         // kTones | kDedither | kSoft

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

// The n-th of the 120 mix slots: 81..151, then 184..232.
inline uint8_t mixSlot(int n) { return (uint8_t)(n < 71 ? kMixSlot0 + n : kMixSlot1 + (n - 71)); }

// The tone and mix slots and the tables, from the live ZX palette.
void install() {
    Tables& t = *s_t;
    int L[16];
    uint32_t rgb[16];
    for (int c = 0; c < 16; c++) {
        rgb[c] = VIDEO::zxRgb((uint8_t)c);
        L[c] = luma(rgb[c]);
        if (s_mode & kTones)
            for (int k = 0; k < 4; k++) VIDEO::elmPaletteSet((uint8_t)(kSlot0 + 16 * k + c), tone(rgb[c], k));
    }
    for (int c = 0; c < 17; c++)
        for (int n = 0; n < 17; n++)
            t.cmp[c][n] = (c == kNone || n == kNone) ? 0
                        : (uint8_t)(L[n] > L[c] + kDiff ? 1 : (L[n] < L[c] - kDiff ? 2 : 0));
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
    int n = 0;
    for (int c = 0; c < 17; c++)
        for (int o = 0; o < 17; o++) {
            if (c == kNone || o == kNone || c == o) { t.mix[c][o] = (uint8_t)c; continue; }
            if (o < c) { t.mix[c][o] = t.mix[o][c]; continue; }
            // Two colours the eye cannot tell apart (black and bright black) need no slot.
            if (rgb[c] == rgb[o]) { t.mix[c][o] = (uint8_t)c; continue; }
            const uint8_t slot = mixSlot(n++);
            t.mix[c][o] = slot;
            if (s_mode & (kDedither | kSoft)) {
                const uint32_t a = rgb[c], b = rgb[o];
                VIDEO::elmPaletteSet(slot, ((((a >> 16) & 0xFF) + ((b >> 16) & 0xFF)) / 2) << 16 |
                                           ((((a >> 8) & 0xFF) + ((b >> 8) & 0xFF)) / 2) << 8 |
                                           (((a & 0xFF) + (b & 0xFF)) / 2));
            }
        }
    for (int i = 0; i < kRing; i++) t.r[i] = t.buf[i];
    t.lastY = -9;
}

inline uint32_t ld32(const uint8_t* p) { uint32_t v; __builtin_memcpy(&v, p, 4); return v; }
inline uint32_t swap16(uint32_t v) { return (v << 16) | (v >> 16); }

inline void noRow(uint8_t* dst) { __builtin_memset(dst, kNone, kRowBuf); }

// A line as drawn (64 words, pixel x at byte x ^ 2) to pixel order. False when it holds
// anything but the 16 ZX colours: such a line is not ours to filter.
__attribute__((always_inline)) inline bool decodeRow(const uint8_t* src, uint8_t* dst) {
    const uint32_t* s = (const uint32_t*)src;
    uint32_t* d = (uint32_t*)(dst + kPad);
    uint32_t bad = 0;
    for (int w = 0; w < 64; w++) {
        const uint32_t v = s[w];
        bad |= (v | (v + 0x70707070u)) & 0x80808080u;
        d[w] = swap16(v);
    }
    return !bad;
}

// 1 per byte of v that is not zero, at bit 7; the bytes are 0..16.
inline uint32_t nz(uint32_t v) { return (v + 0x7F7F7F7Fu) & 0x80808080u; }

// chk[] of the rows a (upper) and b: pixels x, x+1 of a and of b are p q / q p, p != q,
// both ZX colours.
__attribute__((always_inline)) inline void checker(const uint8_t* a, const uint8_t* b, uint32_t* out) {
    a += kPad; b += kPad;
    for (int g = 0; g < 8; g++) {
        uint32_t bits = 0;
        for (int w = 0; w < 8; w++) {
            const int x = g * 32 + w * 4;
            const uint32_t a0 = ld32(a + x), b0 = ld32(b + x);
            // The two rows alike over these four pixels and the next: no checkerboard.
            if (a0 == b0 && a[x + 4] == b[x + 4]) continue;
            const uint32_t a1 = ld32(a + x + 1), b1 = ld32(b + x + 1);
            const uint32_t ok = ~nz(a0 ^ b1) & ~nz(a1 ^ b0) & nz(a0 ^ a1) & ~((a0 | a1) << 3) & 0x80808080u;
            bits |= ((((ok >> 7) * 0x01020408u) >> 24) & 15u) << (w * 4);
        }
        out[g] = bits;
    }
}

// 256-bit rows, bit x = pixel x.
inline void shr1(const uint32_t* v, uint32_t* o) {         // o bit x = v bit x + 1
    for (int g = 0; g < 8; g++) o[g] = (v[g] >> 1) | (g < 7 ? v[g + 1] << 31 : 0);
}
inline void orShl(uint32_t* acc, const uint32_t* v, int n) {   // acc |= v moved n pixels right
    for (int g = 0; g < 8; g++) acc[g] |= n ? (v[g] << n) | (g ? v[g - 1] >> (32 - n) : 0) : v[g];
}

// The pixels of the middle row that are in a checkerboard of at least 3x2 or 2x3.
__attribute__((always_inline)) inline void ditherMask(const Tables& t, uint32_t* m) {
    for (int g = 0; g < 8; g++) m[g] = 0;
    uint32_t h[8], s[8];
    // 3 wide, 2 tall: the row pairs (1,2) and (2,3) hold the middle row r[2].
    for (int p = 1; p <= 2; p++) {
        shr1(t.chk[p], s);
        for (int g = 0; g < 8; g++) h[g] = t.chk[p][g] & s[g];
        orShl(m, h, 0); orShl(m, h, 1); orShl(m, h, 2);
    }
    // 2 wide, 3 tall: the rows 0..2, 1..3 and 2..4.
    for (int p = 0; p <= 2; p++) {
        for (int g = 0; g < 8; g++) h[g] = t.chk[p][g] & t.chk[p + 1][g];
        orShl(m, h, 0); orShl(m, h, 1);
    }
}

// The middle row of the ring, filtered, into t.out (x ^ 2 order).
__attribute__((always_inline)) inline void emit(Tables& t) {
    const uint8_t* const C = t.r[2] + kPad;
    const uint8_t* const U1 = t.r[1] + kPad - 1;
    const uint8_t* const U2 = t.r[0] + kPad - 2;
    const uint8_t* const D1 = t.r[3] + kPad + 1;
    const uint8_t* const D2 = t.r[4] + kPad + 2;
    const bool tones = s_mode & kTones, soft = s_mode & kSoft;
    uint32_t dm[8];
    if (s_mode & kDedither) ditherMask(t, dm);
    else for (int g = 0; g < 8; g++) dm[g] = 0;
    uint32_t* o32 = (uint32_t*)t.out;
    for (int w = 0; w < 64; w++) {
        const int x = w * 4;
        const uint32_t cw = ld32(C + x);
        const unsigned mm = (dm[w >> 3] >> ((w & 7) * 4)) & 15u;
        // Tones: no edge on either diagonal within two pixels (plain background and a
        // checkerboard dither: its diagonals are one colour). Soft: the pixel on the left
        // is the same colour.
        const uint32_t dt = tones ? (cw ^ ld32(U1 + x)) | (cw ^ ld32(U2 + x)) | (cw ^ ld32(D1 + x)) | (cw ^ ld32(D2 + x)) : 0;
        const uint32_t ds = soft ? cw ^ ld32(C + x - 1) : 0;
        o32[w] = swap16(cw);
        if (!(mm | dt | ds)) continue;
        for (int i = x; i < x + 4; i++) {
            const uint8_t c = C[i];
            const unsigned sh = (unsigned)(i - x) * 8;
            uint8_t o = c;
            if ((mm >> (i - x)) & 1) {
                o = t.mix[c][C[i - 1] != c ? C[i - 1] : C[i + 1]];
            } else if ((ds >> sh) & 0xFF) {
                o = t.mix[c][C[i - 1]];
            } else if ((dt >> sh) & 0xFF) {
                const uint8_t* cm = t.cmp[c];
                const unsigned k = cm[U1[i]] | cm[U2[i]] << 2 | (cm[D1[i]] & 2) << 3 | (cm[D2[i]] & 2) << 4;
                const uint8_t s = t.tone[k];
                if (s) o = (uint8_t)(s + c);
            }
            t.out[i ^ 2] = o;
        }
    }
}

#if HOST_BUILD
// PICOSPECCY_RMCHECK=1: every row sent out is also computed pixel by pixel from the rule
// as it is written in Remaster.h, and the two are compared.
unsigned s_chkRows = 0, s_chkBad = 0;
void check(const Tables& t, int m) {
    auto px = [&](int dy, int x) -> int {          // ZX colour or kNone
        return (x < 0 || x > 255) ? kNone : t.r[2 + dy][kPad + x];
    };
    auto chk = [&](int dy, int x) -> bool {        // 2x2 checkerboard, corner at (x, row dy)
        const int a = px(dy, x), b = px(dy, x + 1), c = px(dy + 1, x), d = px(dy + 1, x + 1);
        return a != kNone && b != kNone && a != b && a == d && b == c;
    };
    auto rgbOf = [&](int c) { return VIDEO::zxRgb((uint8_t)c); };
    int L[16];
    for (int c = 0; c < 16; c++) L[c] = luma(rgbOf(c));
    auto cmp = [&](int c, int n) { return n == kNone ? 0 : L[n] > L[c] + kDiff ? 1 : L[n] < L[c] - kDiff ? -1 : 0; };
    uint8_t ref[256];
    for (int x = 0; x < 256; x++) {
        const int c = px(0, x);
        int o = c;
        bool dith = false;
        if (s_mode & kDedither) {
            for (int dy = -1; dy <= 0 && !dith; dy++)                    // 3x2 holding (x, 0)
                for (int x0 = x - 2; x0 <= x && !dith; x0++) dith = chk(dy, x0) && chk(dy, x0 + 1);
            for (int dy = -2; dy <= 0 && !dith; dy++)                    // 2x3
                for (int x0 = x - 1; x0 <= x && !dith; x0++) dith = chk(dy, x0) && chk(dy + 1, x0);
        }
        const int l = px(0, x - 1);
        if (dith) o = t.mix[c][l != c ? l : px(0, x + 1)];
        else if ((s_mode & kSoft) && l != c) o = t.mix[c][l];
        else if (s_mode & kTones) {
            const int ul1 = cmp(c, px(-1, x - 1)), ul2 = cmp(c, px(-2, x - 2));
            const int lr1 = cmp(c, px(1, x + 1)), lr2 = cmp(c, px(2, x + 2));
            int k = 0;
            if (ul1 < 0) k += 2; else if (ul2 < 0) k += 1;
            if (lr1 < 0) k -= 2; else if (lr2 < 0) k -= 1;
            if (ul1 > 0 || ul2 > 0) k -= 1;
            if (k > 2) k = 2; else if (k < -2) k = -2;
            if (k) o = kSlot0 + 16 * (k > 0 ? 2 - k : 1 - k) + c;
        }
        ref[x ^ 2] = (uint8_t)o;
    }
    s_chkRows++;
    if (memcmp(ref, t.out, 256)) {
        if (s_chkBad++ < 20) {
            int x = 0;
            while (ref[x] == t.out[x]) x++;
            fprintf(stderr, "[RMCHK] row %d differs at pixel %d: rule %u code %u\n", m, x ^ 2, ref[x], t.out[x]);
        }
    }
    if (m == 191 && !(s_chkRows % (192 * 500))) fprintf(stderr, "[RMCHK] mode %u: %u rows, %u differ\n", s_mode, s_chkRows, s_chkBad);
}
#endif

}  // namespace

void setMode(uint8_t mode) {
    if (mode == s_mode) return;
    s_mode = mode;
    g_wanted = mode != 0;
    s_live = false;                               // other slots and tables with the next frame
    if (!mode) { free(s_t); s_t = nullptr; }
}

bool frame(bool ok, uint8_t paletteGen) {
    if (!g_wanted || !ok) { s_live = false; return false; }
    if (!s_t && !(s_t = (Tables*)tryMalloc(sizeof(Tables)))) return false;
    if (!s_live || paletteGen != s_gen) install();
    s_t->lastY = -9;
    s_gen = paletteGen;
    s_live = true;
    return true;
}

const uint8_t* line(int y, const uint8_t* cur, bool* direct) {
    *direct = false;
    if (!s_t) { *direct = cur != nullptr; return nullptr; }
    Tables& t = *s_t;
    if (t.lastY != y - 1) {
        for (int i = 0; i < kRing; i++) { noRow(t.r[i]); t.direct[i] = 1; }
        __builtin_memset(t.chk, 0, sizeof t.chk);
    }
    t.lastY = y;
    // The ring moves up a row; the new one is the line just drawn (none past the paper).
    uint8_t* const top = t.r[0];
    for (int i = 0; i < kRing - 1; i++) { t.r[i] = t.r[i + 1]; t.direct[i] = t.direct[i + 1]; }
    t.r[kRing - 1] = top;
    top[0] = top[1] = top[2] = top[3] = kNone;
    __builtin_memset(top + kPad + 256, kNone, kPad);
    if (!cur) { noRow(top); t.direct[kRing - 1] = 1; }
    else if (!decodeRow(cur, top)) { noRow(top); t.direct[kRing - 1] = 1; *direct = true; }
    else t.direct[kRing - 1] = 0;
    if (s_mode & kDedither) {
        for (int i = 0; i < kRing - 2; i++) __builtin_memcpy(t.chk[i], t.chk[i + 1], sizeof t.chk[0]);
        checker(t.r[kRing - 2], t.r[kRing - 1], t.chk[kRing - 2]);
    }
    if (y < 2 || t.direct[2]) return nullptr;
    emit(t);
#if HOST_BUILD
    static const bool rmCheck = getenv("PICOSPECCY_RMCHECK") != nullptr;
    if (rmCheck) check(t, y - 2);
#endif
    return t.out;
}

}  // namespace Remaster
