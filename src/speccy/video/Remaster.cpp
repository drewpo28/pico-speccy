// Video > Remaster on the board: five tones per ZX colour from the diagonal neighbours.
// See Remaster.h; the rule is host/host_main.cpp remasterFrame's, in source pixels.
#include "Remaster.h"
#include "speccy/video/Video.h"
#include "app/TryAlloc.h"

#include <cstdlib>

namespace Remaster {

bool g_wanted = false;

namespace {

constexpr int kDiff = 24;                       // luma step that counts as an edge
constexpr int kLight[2] = {80, 40};             // tones 0,1 (+2,+1): /256 of the way to white
constexpr int kShade[2] = {48, 96};             // tones 2,3 (-1,-2): /256 of the way to black

struct Tables {
    uint8_t base[256];      // palette index -> ZX colour 0..15, 0xFF = not ours (overlay, orange)
    int8_t  cmp[16][16];    // [c][n]: +1 n is brighter than c, -1 darker, 0 neither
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
    for (int c = 0; c < 16; c++)
        for (int n = 0; n < 16; n++)
            t.cmp[c][n] = (int8_t)(L[n] > L[c] + kDiff ? 1 : (L[n] < L[c] - kDiff ? -1 : 0));
    for (int i = 0; i < 256; i++)
        t.base[i] = i < 16 ? (uint8_t)i
                  : (i >= kSlot0 && i < kSlot0 + 64) ? (uint8_t)((i - kSlot0) & 15) : 0xFF;
}

}  // namespace

void setWanted(bool on) {
    g_wanted = on;
    if (!on) { free(s_t); s_t = nullptr; s_live = false; }
}

bool frame(bool ok, uint8_t paletteGen) {
    if (!g_wanted || !ok) { s_live = false; return false; }
    if (!s_t && !(s_t = (Tables*)tryMalloc(sizeof(Tables)))) return false;
    if (!s_live || paletteGen != s_gen) install();
    s_gen = paletteGen;
    s_live = true;
    return true;
}

void line(uint8_t** fb, int frow, unsigned off, int y) {
    if (!s_t) return;
    const uint8_t* base = s_t->base;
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
        const int8_t* cm = s_t->cmp[c];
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

}  // namespace Remaster
