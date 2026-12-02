// Video > Clash fix (Declash.h). Host-tested on Manic Miner, Chuckie Egg and Treasure
// Island Dizzy (2026-12-02).
//
// Per 8x8 cell it learns a BACKGROUND (bitmap + attribute): the cell's contents once
// they stayed the same for a while. Pixels set now but not in the background are the
// cell's FOREGROUND. Foreground cells whose pixels touch form one sprite; its colour is
// the ink most of its pixels show in cells with an empty background (there the
// attribute is the sprite's), a cell whose attribute the game changed lately counting
// x8 (the game painted it for the sprite: Dizzy), and the colour this sprite had in the
// last frames x4 (one odd frame does not flip it). Then:
//  - a sprite cell in another ink gets the sprite's pixels in the sprite's ink;
//  - a cell whose attribute differs from its background's while a sprite is there gets
//    the background's pixels back in the background's ink.
//
// Learning: a cell whose pixels only went away adopts the new contents after kQuick
// frames, one that gained pixels after kSlow (a sprite standing still that long becomes
// background - the price of a generic rule). Many cells changing within kSceneWin
// frames is a new screen: everything relearns with kQuick.
#include "speccy/video/Declash.h"

#include <cstring>
#include <cstdlib>
#include "app/TryAlloc.h"

namespace Declash {
namespace {

constexpr int kCols = 32, kRows = 24, kCells = kCols * kRows;
constexpr uint16_t kQuick = 8;        // frames: first learn, pixels removed, new screen
constexpr uint16_t kSlow = 150;       // frames: pixels added to the background (3 s)
constexpr int kSceneCells = 300;      // cells changed within kSceneWin frames = new screen
constexpr uint16_t kSceneWin = 16;
constexpr int kMaxSprite = 16;        // cells: a bigger "sprite" is scenery, left alone
constexpr uint16_t kAttrRecent = 50;  // frames: an attribute the game changed lately
constexpr uint16_t kWinKeep = 6;      // frames a sprite's colour is remembered
constexpr int kMaxComps = 64;         // sprites per frame
constexpr uint8_t kNone = 0xFF;

struct Cell {
    uint8_t prev[8], bg[8];
    uint8_t prevAttr, bgAttr;
    uint8_t bgKnown, lastWin;         // lastWin: ink index, kNone = none
    uint16_t stable, changedAt, attrAt, lastWinAt;
    uint8_t fixInk, restore;          // decisions for line(): ink or kNone, 0/1
    uint8_t pad[2];
};

struct State {
    Cell cell[kCells];
    uint8_t attr[kCells];             // this frame's attributes (analysis only)
    int16_t parent[kCells];
    int8_t comp[kCells];              // compact sprite index, -1 = none
    uint8_t hasFg[kCells / 8];        // cells with foreground (flash cells left out)
    uint32_t active[kRows];           // per cell row: columns with a decision
    uint16_t votes[kMaxComps][8];
    uint16_t lastVotes[kMaxComps][16];
    uint8_t compCells[kMaxComps];
    uint8_t hasAlone[kMaxComps];
    int8_t winInk[kMaxComps];
    uint16_t frame, sceneAt;
    uint32_t fixed;
};

State* s_st = nullptr;
bool s_live = false;                  // frameEnd made decisions for line() this frame

inline const uint8_t* bmpAt(const uint8_t* scr, int y, int col) {
    return scr + (((y & 0xC0) << 5) | ((y & 7) << 8) | ((y & 0x38) << 2)) + col;
}
inline int inkIndex(uint8_t a) { return (a & 7) | ((a & 0x40) ? 8 : 0); }
inline uint8_t spread(uint8_t b) { return (uint8_t)(b | (b << 1) | (b >> 1)); }
inline uint8_t spanOf(uint8_t f) {
    if (!f) return 0;
    return (uint8_t)((0xFFu >> __builtin_clz((unsigned)f << 24)) & ~((1u << __builtin_ctz(f)) - 1));
}

// Foreground of pixel row y (0..191) in column col: set now, not in the background.
inline uint8_t fgAt(const State& s, const uint8_t* scr, int y, int col) {
    const Cell& c = s.cell[(y >> 3) * kCols + col];
    return c.bgKnown ? (uint8_t)(*bmpAt(scr, y, col) & ~c.bg[y & 7]) : 0;
}

bool anyFg(const State& s, const uint8_t* scr, int i) {
    const int y0 = (i / kCols) * 8, col = i % kCols;
    for (int r = 0; r < 8; r++) if (fgAt(s, scr, y0 + r, col)) return true;
    return false;
}

// How strongly the foreground of cell i touches that of its right (dc) or lower (dr)
// neighbour j.
int touch(const State& s, const uint8_t* scr, int i, int j, bool right) {
    const int y0 = (i / kCols) * 8, ci = i % kCols, cj = j % kCols;
    if (!right) return __builtin_popcount(fgAt(s, scr, y0 + 7, ci) & spread(fgAt(s, scr, y0 + 8, cj)));
    int n = 0;
    for (int r = 0; r < 8; r++) {
        if (!(fgAt(s, scr, y0 + r, ci) & 0x01)) continue;
        for (int k = r - 1; k <= r + 1; k++)
            if (k >= 0 && k < 8 && (fgAt(s, scr, y0 + k, cj) & 0x80)) { n++; break; }
    }
    return n;
}

int find(State& s, int x) {
    while (s.parent[x] != x) x = s.parent[x] = s.parent[s.parent[x]];
    return x;
}

}  // namespace

bool g_wanted = false;

void setWanted(bool on) {
    g_wanted = on;
    if (!on && s_st) { s_live = false; free(s_st); s_st = nullptr; }
}

uint32_t fixedCells() { return s_st ? s_st->fixed : 0; }

bool frameEnd(const uint8_t* scr, bool classic) {
    s_live = false;
    if (!g_wanted || !scr) return false;
    if (!classic) {
        // Another machine (Next, TS-Conf...): give the memory back; a classic one
        // learns again from scratch.
        if (s_st) { free(s_st); s_st = nullptr; }
        return false;
    }
    if (!s_st) {
        s_st = (State*)tryCalloc(sizeof(State));
        if (!s_st) return false;
        for (int i = 0; i < kCells; i++) s_st->cell[i].lastWin = s_st->cell[i].fixInk = kNone;
    }
    State& s = *s_st;
    const uint16_t f = ++s.frame;

    int recent = 0;
    for (int i = 0; i < kCells; i++) {
        Cell& c = s.cell[i];
        const int y0 = (i / kCols) * 8, col = i % kCols;
        uint8_t cur[8];
        for (int r = 0; r < 8; r++) cur[r] = *bmpAt(scr, y0 + r, col);
        const uint8_t a = scr[0x1800 + i];
        s.attr[i] = a;
        if (a != c.prevAttr) c.attrAt = f;
        if (memcmp(cur, c.prev, 8) || a != c.prevAttr) {
            c.changedAt = f;
            c.stable = 0;
            memcpy(c.prev, cur, 8);
            c.prevAttr = a;
        } else if (c.stable < 0xFFFF) {
            c.stable++;
        }
        if ((uint16_t)(f - c.changedAt) < kSceneWin) recent++;
    }
    // A new screen (once per window, so a room drawn over several frames resets the
    // learning once, after its first frames).
    const bool scene = recent >= kSceneCells && (uint16_t)(f - s.sceneAt) >= kSceneWin;
    if (scene) s.sceneAt = f;

    for (int i = 0; i < kCells; i++) {
        Cell& c = s.cell[i];
        if (scene) { c.bgKnown = 0; c.lastWin = kNone; }
        bool removedOnly = true;
        for (int r = 0; r < 8; r++) if (c.prev[r] & ~c.bg[r]) { removedOnly = false; break; }
        const uint16_t need = (!c.bgKnown || removedOnly) ? kQuick : kSlow;
        if (c.stable >= need) {
            memcpy(c.bg, c.prev, 8);
            c.bgAttr = c.prevAttr;
            c.bgKnown = 1;
        }
        c.fixInk = kNone;
        c.restore = 0;
    }

    // Sprites: foreground cells whose pixels touch, joined.
    uint8_t* hasFg = s.hasFg;
    memset(hasFg, 0, sizeof s.hasFg);
    for (int i = 0; i < kCells; i++) {
        s.parent[i] = (int16_t)i;
        s.comp[i] = -1;
        if (!(s.attr[i] & 0x80) && anyFg(s, scr, i)) hasFg[i >> 3] |= (uint8_t)(1 << (i & 7));
    }
    auto fg = [&](int i) { return (hasFg[i >> 3] >> (i & 7)) & 1; };
    for (int i = 0; i < kCells; i++) {
        if (!fg(i)) continue;
        const int row = i / kCols, col = i % kCols;
        if (col + 1 < kCols && fg(i + 1) && touch(s, scr, i, i + 1, true))
            s.parent[find(s, i)] = (int16_t)find(s, i + 1);
        if (row + 1 < kRows && fg(i + kCols) && touch(s, scr, i, i + kCols, false))
            s.parent[find(s, i)] = (int16_t)find(s, i + kCols);
    }
    int nComps = 0;
    for (int i = 0; i < kCells; i++) {
        if (!fg(i)) continue;
        const int root = find(s, i);
        if (s.comp[root] < 0) {
            if (nComps >= kMaxComps) continue;
            const int k = nComps++;
            s.comp[root] = (int8_t)k;
            memset(s.votes[k], 0, sizeof s.votes[k]);
            memset(s.lastVotes[k], 0, sizeof s.lastVotes[k]);
            s.compCells[k] = 0;
            s.hasAlone[k] = 0;
            s.winInk[k] = -1;
        }
        s.comp[i] = s.comp[root];
    }

    // Votes.
    for (int i = 0; i < kCells; i++) {
        const int k = s.comp[i];
        if (k < 0) continue;
        if (s.compCells[k] < 255) s.compCells[k]++;
        const Cell& c = s.cell[i];
        const int y0 = (i / kCols) * 8, row = i / kCols, col = i % kCols;
        int n = 0;
        for (int r = 0; r < 8; r++) n += __builtin_popcount(fgAt(s, scr, y0 + r, col));
        bool bgEmpty = true;
        for (int r = 0; r < 8; r++) if (c.bg[r]) { bgEmpty = false; break; }
        if (c.bgKnown && bgEmpty) {
            const int w = (uint16_t)(f - c.attrAt) < kAttrRecent ? n * 8 : n;
            s.votes[k][s.attr[i] & 7] += (uint16_t)w;
            s.hasAlone[k] = 1;
        }
        // This cell or a 4-neighbour (the sprite moved by up to a cell) remembers a colour.
        const int nb[5] = {i, col > 0 ? i - 1 : -1, col + 1 < kCols ? i + 1 : -1,
                           row > 0 ? i - kCols : -1, row + 1 < kRows ? i + kCols : -1};
        for (int j : nb) {
            if (j < 0) continue;
            const Cell& o = s.cell[j];
            if (o.lastWin != kNone && (uint16_t)(f - o.lastWinAt) <= kWinKeep) {
                s.lastVotes[k][o.lastWin & 15] += (uint16_t)n;
                s.votes[k][o.lastWin & 7] += (uint16_t)(n * 4);
                break;
            }
        }
    }
    for (int k = 0; k < nComps; k++) {
        int lb = 0;
        for (int q = 1; q < 16; q++) if (s.lastVotes[k][q] > s.lastVotes[k][lb]) lb = q;
        const bool hasLast = s.lastVotes[k][lb] != 0;
        if ((!s.hasAlone[k] && !hasLast) || s.compCells[k] > kMaxSprite) continue;
        int best = 0;
        for (int q = 1; q < 8; q++) if (s.votes[k][q] > s.votes[k][best]) best = q;
        s.winInk[k] = (int8_t)best;   // bright from a voting cell of that ink, below
        if (hasLast && (lb & 7) == best) s.winInk[k] = (int8_t)lb;
    }
    for (int i = 0; i < kCells && nComps; i++) {
        const int k = s.comp[i];
        if (k < 0 || s.winInk[k] < 0 || s.winInk[k] >= 8) continue;
        const Cell& c = s.cell[i];
        bool bgEmpty = true;
        for (int r = 0; r < 8; r++) if (c.bg[r]) { bgEmpty = false; break; }
        if (c.bgKnown && bgEmpty && (s.attr[i] & 7) == s.winInk[k]) s.winInk[k] = (int8_t)inkIndex(s.attr[i]);
    }

    // Decisions.
    uint32_t fixed = 0;
    memset(s.active, 0, sizeof s.active);
    for (int i = 0; i < kCells; i++) {
        Cell& c = s.cell[i];
        const uint8_t a = s.attr[i];
        if (a & 0x80) continue;
        const int k = s.comp[i];
        const int row = i / kCols, col = i % kCols;
        if (k >= 0 && s.winInk[k] >= 0) {
            const int ink = s.winInk[k];
            c.lastWin = (uint8_t)ink;
            c.lastWinAt = f;
            if ((ink & 7) != (a & 7) && (ink & 7) != ((a >> 3) & 7)) { c.fixInk = (uint8_t)ink; fixed++; }
        }
        // A cell with no sprite pixels of its own still belongs to the sprite's colour
        // box when a neighbour in the same attribute has some.
        bool spriteHere = k >= 0;
        if (!spriteHere) {
            const int nb[4] = {col > 0 ? i - 1 : -1, col + 1 < kCols ? i + 1 : -1,
                               row > 0 ? i - kCols : -1, row + 1 < kRows ? i + kCols : -1};
            for (int j : nb)
                if (j >= 0 && s.attr[j] == a && s.comp[j] >= 0 && s.cell[j].bgAttr != a) { spriteHere = true; break; }
        }
        if (spriteHere && c.bgKnown && !(c.bgAttr & 0x80) && (c.bgAttr & 7) != (a & 7) &&
            (c.bgAttr & 7) != ((a >> 3) & 7)) {
            bool bgAny = false;
            for (int r = 0; r < 8; r++) if (c.bg[r]) { bgAny = true; break; }
            if (bgAny) { c.restore = 1; fixed++; }
        }
        if (c.fixInk != kNone || c.restore) s.active[row] |= 1u << col;
    }
    s.fixed = fixed;
    s_live = fixed != 0;
    return s_live;
}

void line(uint8_t* row, const uint8_t* scr, int y) {
    if (!s_live || !s_st || y < 0 || y >= 192) return;
    const State& s = *s_st;
    uint32_t act = s.active[y >> 3];
    while (act) {
        const int col = __builtin_ctz(act);
        act &= act - 1;
        const int i = (y >> 3) * kCols + col;
        const Cell& c = s.cell[i];
        const uint8_t a = scr[0x1800 + i];
        if (a & 0x80) continue;
        const uint8_t own = (uint8_t)inkIndex(a);
        // The sprite's pixels: its foreground plus the background pixels it covers (an
        // OR-drawn sprite over the ledge): on this row those between its leftmost and
        // rightmost pixel; on a row where all its pixels sit on background ones (a solid
        // ledge row), the span of the sprite rows around it, up to 3 rows away.
        const uint8_t f0 = fgAt(s, scr, y, col);
        uint8_t hull = spanOf(f0);
        if (!hull) {
            uint8_t up = 0, dn = 0;
            for (int d = 1; d <= 3 && !up && y - d >= 0; d++) up = spanOf(fgAt(s, scr, y - d, col));
            for (int d = 1; d <= 3 && !dn && y + d < 192; d++) dn = spanOf(fgAt(s, scr, y + d, col));
            if (up && dn) hull = (uint8_t)(up | dn);
        }
        const uint8_t cur = *bmpAt(scr, y, col);
        const uint8_t sprite = (uint8_t)(f0 | (cur & hull));
        const uint8_t spr = c.fixInk != kNone ? sprite : 0;
        const uint8_t back = c.restore && c.bgKnown ? (uint8_t)(cur & c.bg[y & 7] & ~sprite) : 0;
        if (!(spr | back)) continue;
        const uint8_t bgInk = (uint8_t)inkIndex(c.bgAttr);
        // Only where the frame shows the cell's own ink (an OSD overlay or a beam effect
        // in the paper keeps its pixels).
        for (int b = 0; b < 8; b++) {
            const uint8_t m = (uint8_t)(0x80 >> b);
            if (!((spr | back) & m)) continue;
            uint8_t& p = row[(col * 8 + b) ^ 2];
            if (p >= 16 || (p & 7) != (own & 7)) continue;
            p = (spr & m) ? c.fixInk : bgInk;
        }
    }
}

}  // namespace Declash
