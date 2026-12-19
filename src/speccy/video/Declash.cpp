// Video > Clash fix (Declash.h). Host-tested on Manic Miner, Chuckie Egg, Treasure Island
// Dizzy (2026-12-02), The Addams Family and Action Force 2 (2026-12-18).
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
// A sprite drawn with a mask (it clears background pixels too) is painted by the pixels
// that changed against the background, not by a hull; scenery animated in place (a flame, a
// conveyor) is no sprite; see docs/notes/video-hdmi-vga.md, declash15.
//
// Learning: a cell whose pixels only went away adopts the new contents after kQuick
// frames, one that gained pixels after kSlow (a sprite standing still that long becomes
// background - the price of a generic rule). Many cells changing within kSceneWin
// frames is a new screen: everything relearns with kQuick.
#include "speccy/video/Declash.h"

#include <cstring>
#include <cstdlib>
#include "app/TryAlloc.h"
#if HOST_BUILD
#include <cstdio>
#include <ctime>
extern uint32_t host_presented;
#endif
// DECLASH_TRACE (cmake/trace.cmake): the shape matcher, one short line when its result
// changes ([DCM]) and one per shape learnt ([DCL]). The host prints them under
// PICOSPECCY_DCM=1.
#ifndef DECLASH_TRACE
#define DECLASH_TRACE 0
#endif
#if DECLASH_TRACE
#include "app/Debug.h"
#define DCM_LOG(...) Debug::log(__VA_ARGS__)
#define DCM_ON 1
#elif HOST_BUILD
#define DCM_LOG(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)
#define DCM_ON (getenv("PICOSPECCY_DCM") != nullptr)
#else
#define DCM_LOG(...) ((void)0)
#define DCM_ON 0
#endif

namespace Declash {
namespace {

constexpr int kCols = 32, kRows = 24, kCells = kCols * kRows;
constexpr uint16_t kQuick = 8;        // frames: first learn, pixels removed, new screen
constexpr uint16_t kNewCell = 5;      // frames: a cell the new screen drew, sprites about
constexpr uint16_t kSlow = 150;       // frames: pixels added to the background (3 s)
constexpr int kSceneCells = 300;      // cells changed within kSceneWin frames = new screen
constexpr uint16_t kSceneWin = 16;
constexpr int kBusyCells = 24;        // cells changed in one frame: a screen still being drawn
constexpr int kBusyWin = 96;          //   ... and different cells changed within kQuick frames
constexpr uint16_t kSettleMax = 200;  // frames: the longest a new screen counts as being drawn
constexpr uint16_t kHeroKeep = 1500;  // frames: the main sprite's colour outlives a new screen
                                      //   or a long rest (30 s)
constexpr uint8_t kHeroMoves = 3;     // frames the hero candidate's box must move in
constexpr uint16_t kHoldWin = 3;      // frames a sprite cell keeps its ink while the game has
                                      //   the sprite erased (erase and draw in different frames)
constexpr int kColReach = 12;         // rows: a sprite pixel column searched up and down
constexpr int kMaxSprite = 16;        // cells: a bigger "sprite" is scenery, left alone
constexpr uint16_t kAttrRecent = 50;  // frames: an attribute the game changed lately
constexpr uint16_t kWinKeep = 6;      // frames a sprite's colour is remembered
constexpr int kMaxComps = 64;         // sprites per frame
constexpr uint8_t kNone = 0xFF;
constexpr uint8_t kWeak = 0x20;       // lastWin flag: a colour taken from the scenery's ink
constexpr uint8_t kPaint = 0x40;      // lastWin flag: a colour the game painted a cell of the sprite in
constexpr uint8_t kAuto = 0x10;       // lastWin flag: white given to a sprite the game never paints
constexpr uint8_t kAutoInk = 15;      // that white
constexpr int kShapes = 48;           // sprite shapes remembered (animation frames)
constexpr int kShapeMax = 32;         // pixels: the biggest shape, both ways
constexpr int kMatches = 4;           // sprites per frame drawn from a remembered shape
constexpr int kMems = 64;             // cells whose sprite colour is kept by content
constexpr int kSearchMin = 16;        // fewest foreground pixels a sprite searched for has
constexpr int kColGap = 3;            // rows: colSpan() looks this far up and down
constexpr uint8_t kFgAgeMax = 250;    // Cell::fgAge: +2 a frame with foreground, -1 without
constexpr uint8_t kMoveAge = 60;      // a sprite with a cell younger than this moves; one whose
                                      //   cells are all older is animated in place (a torch flame)

// A sprite's pixels as seen on empty background: bit 31 = its leftmost pixel.
struct Shape {
    uint8_t w, h, ink, pad;           // ink: the sprite's, shapes of one sprite share it
    uint16_t seen;                    // frame it was last seen or matched, 0 = empty
    uint32_t row[kShapeMax];
};
// A remembered shape found on the screen at pixel (x, y): the sprite's whole body where
// an OR-drawn sprite crosses solid scenery (Willy's head in the ledge's solid rows).
struct Match {
    int16_t x, y;
    uint8_t h, ok, bad, pad;          // ok: line() checked it on the live screen, 1 fits, 2 not;
    uint32_t fit;                     //   bad = rows that did not, fit = bit r: row r fits
    uint32_t row[kShapeMax];
};
constexpr int kMatchBad = 4;          // a match may have 1/kMatchBad of its rows off the live screen

struct Cell {
    uint8_t prev[8], bg[8];
    uint8_t prevAttr, bgAttr;
    uint8_t bgKnown, lastWin;         // lastWin: ink index | kWeak (from the scenery's ink), kNone = none
    uint16_t stable, changedAt, attrAt, lastWinAt;
    uint8_t fixInk, restore;          // decisions for line(): ink or kNone, 0/1
    uint8_t quick;                    // changed while a new screen was being drawn, not learnt since
    uint8_t pad;                      // its slot in State::mem + 1, 0 = none
    uint16_t oldHash;                 // bmpHash of the background this one replaced, 0 = none
    uint8_t fgAge;                    // how long the cell has had foreground (kFgAgeMax)
    uint8_t masked;                   // line(): its sprite clears pixels too (drawn with a mask or XOR)
};

struct Mem {
    uint16_t cell, at;
    uint32_t hash;
    uint8_t ink, pad[3];
};

struct State {
    Cell cell[kCells];
    uint8_t attr[kCells];             // this frame's attributes (analysis only)
    int16_t parent[kCells];
    int8_t comp[kCells];              // compact sprite index, -1 = none
    uint8_t hasFg[kCells / 8];        // cells with foreground (flash cells left out)
    uint32_t active[kRows];           // per cell row: columns with a decision
    uint32_t inSprite[kRows];         // per cell row: active, or a cell of a decided sprite
    uint16_t votes[kMaxComps][8];
    uint16_t lastVotes[kMaxComps][16];
    uint16_t bgVotes[kMaxComps][8];   // the ink of the cells the sprite shares with scenery
    uint16_t weakVotes[kMaxComps][8]; // a scenery-derived colour remembered around
    uint8_t compCells[kMaxComps];
    uint8_t hasAlone[kMaxComps];
    int8_t winInk[kMaxComps];
    uint8_t winWeak[kMaxComps];       // winInk came from the scenery's ink
    uint8_t painted[kMaxComps];       // a cell of it holds a colour of its own (see the votes)
    uint8_t paintMem[kMaxComps];      // a colour remembered about it was painted once
    uint8_t autoMem[kMaxComps];       // the white of a never-painted sprite is remembered about it
    uint16_t compPix[kMaxComps];
    int16_t box[kMaxComps][4];        // shapes(): foreground box x0, y0, x1, y1
    uint8_t boxBg[kMaxComps];         // shapes(): a cell of it has background pixels
    uint8_t compNew[kMaxComps];       // cells no sprite coloured lately: the sprite moves
    uint8_t compMove[kMaxComps];      // most of its pixels are in cells that got foreground lately
    uint16_t compYoung[kMaxComps];    //   (Cell::fgAge): those pixels
    uint16_t compClr[kMaxComps];      // background pixels it cleared
    uint8_t compWasM[kMaxComps];      // a cell of it was a masked sprite's lately
    uint32_t body[kRows];             // per cell row: cells of a decided sprite (no halo)
    uint8_t att[kCells / 8];          // cells joined to a sprite for the pixels it cleared
    uint16_t frame, sceneAt, busyAt;
    uint32_t fixed;
    bool settling;
    Shape shape[kShapes];
    uint8_t nMatch, nPrev;
    Match prev[kMatches];             // last frame's, for a frame that finds none

    Match match[kMatches];
    // The biggest sprite with a colour lately (the player, mostly): a sprite on a new
    // screen with nothing to vote yet (it entered over the scenery) takes its colour.
    uint8_t heroInk;
    uint8_t heroAuto;                 // heroInk is the white of a never-painted sprite
    uint16_t heroPix, heroAt;
    int16_t heroBox[4];               // the last candidate's box: the hero must move (an
    uint8_t heroMoves;                //   animated title skull or score stays put)
    // Sprite colours by cell content: a screen restored whole (a password box or a
    // menu closed, Dizzy 7) gets them back where a cell is exactly as it was.
    Mem mem[kMems];
};

State* s_st = nullptr;
bool s_live = false;                  // frameEnd made decisions for line() this frame

inline const uint8_t* bmpAt(const uint8_t* scr, int y, int col) {
    return scr + (((y & 0xC0) << 5) | ((y & 7) << 8) | ((y & 0x38) << 2)) + col;
}
inline int inkIndex(uint8_t a) { return (a & 7) | ((a & 0x40) ? 8 : 0); }
inline uint8_t spread(uint8_t b) { return (uint8_t)(b | (b << 1) | (b >> 1)); }
// The cell remembers a sprite's colour: given lately, or the cell has not changed since
// (a sprite resting, baked into the background, keeps its colour for when it moves on).
inline bool winValid(const Cell& c, uint16_t f) {
    return c.lastWin != kNone &&
           ((uint16_t)(f - c.lastWinAt) <= kWinKeep || (int16_t)(c.changedAt - c.lastWinAt) <= 0);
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

// Empty cell i shows the ink of a scenery cell around it (8-neighbours with background
// pixels, the same ink, not the paper).
bool sceneryInk(const State& s, int i) {
    const uint8_t a = s.attr[i];
    if ((a & 7) == ((a >> 3) & 7)) return false;
    const int row = i / kCols, col = i % kCols;
    for (int dr = -1; dr <= 1; dr++) {
        for (int dc = -1; dc <= 1; dc++) {
            const int r2 = row + dr, c2 = col + dc;
            if ((!dr && !dc) || r2 < 0 || r2 >= kRows || c2 < 0 || c2 >= kCols) continue;
            const int j = r2 * kCols + c2;
            const Cell& o = s.cell[j];
            if (!o.bgKnown || (o.bgAttr & 7) != (a & 7) || (s.attr[j] & 7) != (a & 7)) continue;
            for (int r = 0; r < 8; r++) if (o.bg[r]) return true;
        }
    }
    return false;
}

// 32 pixels of row y from pixel x (may start left of the screen): the screen, or the
// foreground of the cells whose sprite is k (k < 0: the screen).
uint32_t bits32(const State& s, const uint8_t* scr, int y, int x, int k) {
    uint64_t v = 0;
    const int c0 = x >> 3;                       // arithmetic shift: x < 0 -> -1
    for (int c = c0; c <= c0 + 4; c++) {
        uint8_t b = 0;
        if (c >= 0 && c < kCols) {
            if (k < 0) b = *bmpAt(scr, y, c);
            else if (s.comp[(y >> 3) * kCols + c] == k) b = fgAt(s, scr, y, c);
        }
        v = (v << 8) | b;
    }
    // v holds 40 pixels from c0 * 8, the first at bit 39.
    return (uint32_t)(v >> (8 - (x - c0 * 8)));
}

// 32 pixels of the learnt background of row y from pixel x (unknown cells: none).
uint32_t bgBits32(const State& s, int y, int x) {
    uint64_t v = 0;
    const int c0 = x >> 3;
    for (int c = c0; c <= c0 + 4; c++) {
        uint8_t b = 0;
        if (c >= 0 && c < kCols) {
            const Cell& cl = s.cell[(y >> 3) * kCols + c];
            if (cl.bgKnown) b = cl.bg[y & 7];
        }
        v = (v << 8) | b;
    }
    return (uint32_t)(v >> (8 - (x - c0 * 8)));
}

int find(State& s, int x) {
    while (s.parent[x] != x) x = s.parent[x] = s.parent[s.parent[x]];
    return x;
}

inline uint32_t rev32(uint32_t v) {
    v = ((v >> 1) & 0x55555555u) | ((v & 0x55555555u) << 1);
    v = ((v >> 2) & 0x33333333u) | ((v & 0x33333333u) << 2);
    v = ((v >> 4) & 0x0F0F0F0Fu) | ((v & 0x0F0F0F0Fu) << 4);
    return __builtin_bswap32(v);
}

// Keep shape t: refresh it when known, else in the place of the one unseen longest.
void remember(State& s, const Shape& t) {
    int slot = -1;
    uint16_t oldest = 0;
    for (int q = 0; q < kShapes; q++) {
        Shape& o = s.shape[q];
        if (o.seen && o.ink == t.ink && o.w == t.w && o.h == t.h && !memcmp(o.row, t.row, t.h * 4)) {
            o.seen = t.seen;
            return;
        }
        const uint16_t age = o.seen ? (uint16_t)(s.frame - o.seen) : 0xFFFF;
        if (slot < 0 || age > oldest) { slot = q; oldest = age; }
    }
    s.shape[slot] = t;
    if (DCM_ON) DCM_LOG("[DCL] f=%u slot %d ink %d %dx%d", s.frame, slot, t.ink, t.w, t.h);
}

#if DECLASH_TRACE || HOST_BUILD
// [DCM] once per change: f = frame, sh = shapes known, pk = last frame's matches as
// line() checked them (1 fits, 2 not, 0 unchecked), ns = sprites searched this frame,
// m = matches, then the first searched sprite: box, ink, clean (learnt) and the result.
struct DcmStat { int sh, ns, m, srchK, pix, x0, y0, w, h, ink, best, bx, by, stale; uint8_t pk[kMatches], pb[kMatches]; } s_dcm;
void dcmFlush(const State& s) {
    static DcmStat last;
    static uint16_t lastAt;
    // The board logs a change of outcome, not of place (a walking sprite moves every frame).
    const bool same = s_dcm.sh == last.sh && s_dcm.ns == last.ns && s_dcm.m == last.m && s_dcm.ink == last.ink &&
        (s_dcm.best >= 0) == (last.best >= 0) && s_dcm.stale == last.stale && !memcmp(s_dcm.pk, last.pk, sizeof last.pk) &&
        !memcmp(s_dcm.pb, last.pb, sizeof last.pb);
    if (same && (uint16_t)(s.frame - lastAt) < 250) return;
    last = s_dcm; lastAt = s.frame;
    DCM_LOG("[DCM] f=%u sh=%d pk=%d:%d,%d:%d,%d:%d,%d:%d ns=%d m=%d k%d %d,%d %dx%d i%d p%d -> %s %d,%d%s", s.frame, s_dcm.sh,
            s_dcm.pk[0], s_dcm.pb[0], s_dcm.pk[1], s_dcm.pb[1], s_dcm.pk[2], s_dcm.pb[2], s_dcm.pk[3], s_dcm.pb[3],
            s_dcm.ns, s_dcm.m, s_dcm.srchK, s_dcm.x0, s_dcm.y0,
            s_dcm.w, s_dcm.h, s_dcm.ink, s_dcm.pix, s_dcm.best >= 0 ? "match" : "none", s_dcm.bx, s_dcm.by, s_dcm.stale ? " stale" : "");
}
#define DCM_STAT(x) (x)
#else
#define DCM_STAT(x) ((void)0)
#endif

// 16 bits of a cell's bitmap, never 0.
uint16_t bmpHash(const uint8_t* b) {
    uint32_t h = 2166136261u;
    for (int r = 0; r < 8; r++) h = (h ^ b[r]) * 16777619u;
    h ^= h >> 16;
    return (uint16_t)h ? (uint16_t)h : 1;
}

uint32_t cellHash(const Cell& c) {
    uint32_t h = 2166136261u;
    for (int r = 0; r < 8; r++) h = (h ^ c.prev[r]) * 16777619u;
    return (h ^ c.prevAttr) * 16777619u;
}

// Cell i was given ink this frame: remember it with the cell's content (its slot in
// Cell::pad, 1-based; a new one takes the slot unused longest).
void memRecord(State& s, int i, uint8_t ink) {
    Cell& c = s.cell[i];
    int q = c.pad - 1;
    if (q < 0 || s.mem[q].cell != i) {
        q = 0;
        for (int j = 1; j < kMems; j++)
            if ((uint16_t)(s.frame - s.mem[j].at) > (uint16_t)(s.frame - s.mem[q].at)) q = j;
        if (s.mem[q].ink != kNone && s.cell[s.mem[q].cell].pad == q + 1) s.cell[s.mem[q].cell].pad = 0;
        c.pad = (uint8_t)(q + 1);
    }
    Mem& m = s.mem[q];
    m.cell = (uint16_t)i; m.at = s.frame; m.ink = ink; m.hash = cellHash(c);
}

// A new screen just settled: cells exactly as they were when a sprite in them had a
// colour get it back, as if just decided (the votes of the next frame carry it on).
void memRestore(State& s) {
    for (int q = 0; q < kMems; q++) {
        const Mem& m = s.mem[q];
        if (m.ink == kNone || (uint16_t)(s.frame - m.at) >= kHeroKeep) continue;
        Cell& c = s.cell[m.cell];
        if (cellHash(c) != m.hash) continue;
        c.lastWin = m.ink;
        c.lastWinAt = s.frame;
#if HOST_BUILD
        if (getenv("PICOSPECCY_DCLOG")) {
            fprintf(stderr, "  memRestore cell %d,%d ink=%d recorded f=%u attr=%02x bg=", m.cell % kCols, m.cell / kCols, m.ink, m.at, c.prevAttr);
            for (int r = 0; r < 8; r++) fprintf(stderr, "%02x", c.prev[r]);
            fprintf(stderr, "\n");
        }
#endif
    }
}

// Sprite shapes: a coloured moving sprite on empty background has its shape remembered
// (its animation frames), tagged with its ink; one crossing scenery is matched against
// the shapes of its ink (every shape pixel set on the screen, every foreground pixel of
// the sprite in the shape) and the match is what line() paints in its ink.
#if HOST_BUILD
unsigned g_nSearch, g_nCand, g_nScr, g_nComp;
#define DCNT(x) (x)
#else
#define DCNT(x) ((void)0)
#endif
// Every sprite's foreground box in one pass over the cells.
void boxes(State& s, const uint8_t* scr, int nComps) {
    for (int k = 0; k < nComps; k++) {
        s.box[k][0] = 256; s.box[k][1] = 192; s.box[k][2] = -1; s.box[k][3] = -1;
        s.boxBg[k] = 0;
    }
    for (int i = 0; i < kCells; i++) {
        const int k = s.comp[i];
        if (k < 0 || s.compCells[k] > kMaxSprite) continue;
        const Cell& c = s.cell[i];
        const int col = i % kCols, cy = (i / kCols) * 8, cx = col * 8;
        int16_t* b = s.box[k];
        for (int r = 0; r < 8; r++) {
            if (c.bg[r]) s.boxBg[k] = 1;
            const uint8_t fb = fgAt(s, scr, cy + r, col);
            if (!fb) continue;
            if (cy + r < b[1]) b[1] = (int16_t)(cy + r);
            if (cy + r > b[3]) b[3] = (int16_t)(cy + r);
            const int l = cx + __builtin_clz((unsigned)fb << 24), rr = cx + 7 - __builtin_ctz(fb);
            if (l < b[0]) b[0] = (int16_t)l;
            if (rr > b[2]) b[2] = (int16_t)rr;
        }
    }
}

void shapes(State& s, const uint8_t* scr, int nComps) {
    memcpy(s.prev, s.match, sizeof s.match);
    s.nPrev = s.nMatch;
    s.nMatch = 0;
    const uint16_t f = s.frame;
#if DECLASH_TRACE || HOST_BUILD
    memset(&s_dcm, 0, sizeof s_dcm);
    s_dcm.srchK = s_dcm.best = -1; s_dcm.ink = -1;
    for (int q = 0; q < kMatches; q++) { s_dcm.pk[q] = q < s.nPrev ? s.prev[q].ok : 9; s_dcm.pb[q] = q < s.nPrev ? s.prev[q].bad : 0; }
    for (int q = 0; q < kShapes; q++) s_dcm.sh += s.shape[q].seen != 0;
#endif
    for (int k = 0; k < nComps; k++) {
        if (s.winInk[k] < 0 || s.compCells[k] > kMaxSprite) continue;
        DCNT(g_nComp++);
        const uint8_t ink = (uint8_t)s.winInk[k];
        const int x0 = s.box[k][0], y0 = s.box[k][1], x1 = s.box[k][2], y1 = s.box[k][3];
        bool clean = !s.boxBg[k];
        if (x1 < 0) continue;
        const int fw = x1 - x0 + 1, fh = y1 - y0 + 1;
        if (fw > kShapeMax || fh > kShapeMax) continue;
        // Known exactly when no background pixel inside its box is set: then every set
        // pixel there is the sprite's (scenery in the cells around does not matter).
        if (!clean) {
            const uint32_t wm = fw >= 32 ? 0xFFFFFFFFu : ~(0xFFFFFFFFu >> fw);
            clean = true;
            for (int y = y0; y <= y1 && clean; y++)
                if (bits32(s, scr, y, x0, -1) & bgBits32(s, y, x0) & wm) clean = false;
            // and nothing set right around the box: the sprite could go on there,
            // hidden in the scenery (Willy's head in the ledge's solid rows).
            const uint32_t ring = fw >= 30 ? 0xFFFFFFFFu : ~(0xFFFFFFFFu >> (fw + 2));
            if (clean && y0 > 0 && (bits32(s, scr, y0 - 1, x0 - 1, -1) & ring)) clean = false;
            if (clean && y1 < 191 && (bits32(s, scr, y1 + 1, x0 - 1, -1) & ring)) clean = false;
            const uint32_t sides = 0x80000000u | (0x80000000u >> (fw + 1));
            for (int y = y0; y <= y1 && clean; y++)
                if (bits32(s, scr, y, x0 - 1, -1) & sides) clean = false;
        }
        if (clean) {
            // Small flashing items (keys) would push the sprites' frames out. Animations
            // in place count: the lives shown as the walking hero (Manic Miner).
            if (fh < 8 || s.compPix[k] < 24) continue;
            Shape t;
            t.w = (uint8_t)fw; t.h = (uint8_t)fh; t.ink = ink; t.pad = 0; t.seen = f ? f : 1;
            const uint32_t wmask = fw >= 32 ? 0xFFFFFFFFu : ~(0xFFFFFFFFu >> fw);
            for (int r = 0; r < fh; r++) t.row[r] = bits32(s, scr, y0 + r, x0, k) & wmask;
            remember(s, t);
            // Its mirror too: games draw the walk the other way as the mirror image, and
            // the sprite may never cross empty background facing that way (Willy walking
            // back under the ledge).
            Shape mt = t;
            for (int r = 0; r < fh; r++) mt.row[r] = rev32(t.row[r]) << (32 - fw);
            remember(s, mt);
            continue;
        }
        // Too few pixels to be a sprite worth a search (a conveyor's animated bits, 19 of
        // them a frame in Manic Miner, cost most of the time and never matched).
        if (s.nMatch >= kMatches || s.compPix[k] < kSearchMin) continue;
        DCNT(g_nSearch++);
        int best = -1, bestPix = 0, bx = 0, by = 0;
        // The sprite's foreground, read once (bit 31 = pixel x0). Its first pixel (top
        // row, leftmost) must be a shape pixel, so the only placements worth testing are
        // one per set pixel of the shape: tens, not the ~1000 of every offset. Each is
        // checked on the foreground first (registers only), on the screen last.
        uint32_t fg[kShapeMax];
        for (int r = 0; r < fh; r++) fg[r] = bits32(s, scr, y0 + r, x0, k);
        const int ax = __builtin_clz(fg[0]);
        // Its own colour first, then any: the frame may have been seen only in another
        // colour (the lives at the bottom); the fit is exact, so a stranger rarely fits.
        for (int pass = 0; pass < 2 && best < 0; pass++)
        for (int q = 0; q < kShapes; q++) {
            const Shape& t = s.shape[q];
            if (!t.seen || (t.ink == ink) != (pass == 0) || t.w < fw || t.h < fh) continue;
            int pix = 0;
            for (int r = 0; r < t.h; r++) pix += __builtin_popcount(t.row[r]);
            if (pix < s.compPix[k] || pix <= bestPix) continue;
            bool found = false;
            for (int ty = 0; ty + fh <= t.h && !found; ty++) {
                const int dy = y0 - ty;
                if (dy < 0 || dy + t.h > 192) continue;
                uint32_t cand = t.row[ty];
                while (cand && !found) {
                    const int tx = __builtin_clz(cand);
                    cand &= ~(0x80000000u >> tx);
                    const int sh = tx - ax;               // shape bit of pixel x0
                    if (sh < 0 || sh + fw > t.w) continue;
                    const int dx = x0 - sh;
                    if (dx < 0 || dx + t.w > 256) continue;
                    bool ok = true;
                    DCNT(g_nCand++);
                    for (int r = 0; r < fh && ok; r++)
                        if (fg[r] & ~(t.row[ty + r] << sh)) ok = false;
                    for (int r = 0; r < t.h && ok; r++) {
                        DCNT(g_nScr++);
                        if (t.row[r] & ~bits32(s, scr, dy + r, dx, -1)) ok = false;
                    }
                    if (ok) { found = true; best = q; bestPix = pix; bx = dx; by = dy; }
                }
            }
        }
#if HOST_BUILD
        if (getenv("PICOSPECCY_DCSHAPE")) {
            int nsh = 0;
            for (int q = 0; q < kShapes; q++) nsh += s.shape[q].seen != 0;
            fprintf(stderr, "[DCS] f=%u k%d ink=%d fg=%d,%d %dx%d shapes=%d -> %s %d,%d |", s.frame, k, ink, x0, y0, fw, fh, nsh,
                    best < 0 ? "none" : "match", bx, by);
            for (int q = 0; q < kShapes; q++) if (s.shape[q].seen) fprintf(stderr, " %d:%dx%d", s.shape[q].ink, s.shape[q].w, s.shape[q].h);
            fprintf(stderr, "\n");
        }
#endif
#if DECLASH_TRACE || HOST_BUILD
        s_dcm.ns++;
        if (s.compPix[k] > s_dcm.pix) {    // the biggest sprite searched: the hero, mostly
            s_dcm.srchK = k; s_dcm.pix = s.compPix[k]; s_dcm.x0 = x0; s_dcm.y0 = y0; s_dcm.w = fw; s_dcm.h = fh;
            s_dcm.ink = ink; s_dcm.best = best; s_dcm.bx = bx; s_dcm.by = by; s_dcm.stale = 0;
        }
#endif
        if (best < 0) {
            // The game may have drawn a frame whose shape is not known yet, or caught
            // between two: last frame's match over this sprite, if it still fits (line()
            // checks it on the screen it draws).
            for (int q = 0; q < s.nPrev; q++) {
                const Match& o = s.prev[q];
                if (o.x <= x1 && o.x + 32 > x0 && o.y <= y1 && o.y + o.h > y0) {
                    s.match[s.nMatch] = o;
                    s.match[s.nMatch++].ok = 0;
                    DCM_STAT(s_dcm.stale = s_dcm.srchK == k ? 1 : s_dcm.stale);
                    break;
                }
            }
            continue;
        }
        Match& m = s.match[s.nMatch++];
        Shape& t = s.shape[best];
        t.seen = f ? f : 1;
        m.x = (int16_t)bx; m.y = (int16_t)by; m.h = t.h; m.ok = 0;
        memcpy(m.row, t.row, t.h * 4);
    }
#if DECLASH_TRACE || HOST_BUILD
    s_dcm.m = s.nMatch;
    if (DCM_ON) dcmFlush(s);
#endif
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
        s_st->heroInk = kNone;
        for (int q = 0; q < kMems; q++) s_st->mem[q].ink = kNone;
    }
    State& s = *s_st;
    const uint16_t f = ++s.frame;
#if HOST_BUILD
    // PICOSPECCY_DCLAG=1: analyse last frame's screen while line() draws this one, the
    // board's worst case (its decisions are a frame old against the beam; a game that
    // copies its buffer across the frame end shows the beam a moved sprite).
    static const bool dLag = getenv("PICOSPECCY_DCLAG") != nullptr;
    static uint8_t* lag = nullptr;
    if (dLag) {
        if (!lag) { lag = (uint8_t*)malloc(6912 * 2); memcpy(lag + 6912, scr, 6912); }
        memcpy(lag, lag + 6912, 6912);     // last frame's screen
        memcpy(lag + 6912, scr, 6912);     // this one, for the next call
        scr = lag;
    }
#endif

    int recent = 0, now = 0, recent8 = 0;
    for (int i = 0; i < kCells; i++) {
        Cell& c = s.cell[i];
        const int y0 = (i / kCols) * 8, col = i % kCols;
        uint8_t cur[8];
        for (int r = 0; r < 8; r++) cur[r] = *bmpAt(scr, y0 + r, col);
        const uint8_t a = scr[0x1800 + i];
        s.attr[i] = a;
        if (a != c.prevAttr) c.attrAt = f;
        if (memcmp(cur, c.prev, 8) || a != c.prevAttr) {
            // A colour kept through a rest starts its kWinKeep now.
            if (winValid(c, f)) c.lastWinAt = f;
            c.changedAt = f;
            c.stable = 0;
            memcpy(c.prev, cur, 8);
            c.prevAttr = a;
        } else if (c.stable < 0xFFFF) {
            c.stable++;
        }
        // Changes since the last new screen only: the drawing that made it must not
        // make another one kSceneWin frames later.
        const uint16_t age = (uint16_t)(f - c.changedAt);
        if (age < kSceneWin && age < (uint16_t)(f - s.sceneAt)) recent++;
        if (age < kQuick) recent8++;
        if (c.changedAt == f) now++;
    }
    // A new screen: many cells changed lately, some of them in this very frame (not the
    // tail of the drawing that made the last one).
    const bool scene = recent >= kSceneCells && now >= kBusyCells && (uint16_t)(f - s.sceneAt) >= kSceneWin;
    if (scene) s.sceneAt = f;
    // Still being drawn: many cells changed this frame AND many different ones in the
    // last kQuick frames. Sprites alone touch the same few cells again and again (three
    // of them in The Addams Family: 24-38 a frame, 25-62 in 8 frames; a room drawn over
    // ~15 frames in Treasure Island Dizzy: 20-60 a frame, 160-500 in 8).
    if (now >= kBusyCells && recent8 >= kBusyWin) s.busyAt = f;
    // A screen drawn over many frames (a room, a title): until the drawing stops for
    // kQuick frames every cell learns quickly (else the parts drawn after the reset
    // count as pixels added, kSlow, and all of the scenery is "sprites"), and nothing
    // is decided or repainted.
    const uint16_t sinceScene = (uint16_t)(f - s.sceneAt);
    const bool wasSettling = s.settling;
    s.settling =s.sceneAt && sinceScene < kSettleMax &&
                 (sinceScene < kQuick || (uint16_t)(f - s.busyAt) < kQuick);

    for (int i = 0; i < kCells; i++) {
        Cell& c = s.cell[i];
        const int col = i % kCols;
        if (scene) { c.bgKnown = 0; c.lastWin = kNone; c.oldHash = 0; }
        // Drawn with the new screen: learns quickly until it has, and its new attribute
        // is not "painted lately". Until then its background is what stayed set in every
        // frame since (a bush stays, Dizzy walking over it does not).
        if (s.settling) {
            if (c.stable == 0) {
                c.quick = 1;
                memcpy(c.bg, c.prev, 8);
                c.bgAttr = c.prevAttr;
                c.bgKnown = 1;
            }
            c.attrAt = (uint16_t)(f - kAttrRecent);
        } else if (c.quick) {
            for (int r = 0; r < 8; r++) c.bg[r] &= c.prev[r];
        }
        bool removedOnly = true;
        for (int r = 0; r < 8; r++) if (c.prev[r] & ~c.bg[r]) { removedOnly = false; break; }
        // Back to the background this one replaced (a sprite that stood still was learnt,
        // now it left): known at once. A masked sprite leaves ADDED pixels behind - the
        // scenery it had cleared - and those would be "sprite" for kSlow frames (Action
        // Force 2: white streaks of wall behind the hero). One way only: the pose that was
        // learnt is not kept, the sprite may stand there again.
        if (c.bgKnown && c.oldHash && !c.quick && memcmp(c.prev, c.bg, 8) && bmpHash(c.prev) == c.oldHash) {
            memcpy(c.bg, c.prev, 8);
            c.bgAttr = c.prevAttr;
            c.oldHash = 0;
            removedOnly = true;
        }
        // Pixels that only went away are learnt quickly, but not under a sprite: one drawn
        // with a mask only clears pixels in some of its cells, and standing still for
        // kQuick frames made it background there.
        const bool wasBody = (s.body[i / kCols] >> col) & 1;
        const uint16_t need = c.quick ? kNewCell : !c.bgKnown ? kQuick : (removedOnly && !wasBody) ? kQuick : kSlow;
        if (c.stable >= need) {
            if (c.bgKnown && !c.quick && memcmp(c.bg, c.prev, 8)) c.oldHash = bmpHash(c.bg);
            memcpy(c.bg, c.prev, 8);
            c.bgAttr = c.prevAttr;
            c.bgKnown = 1;
            c.quick = 0;
        }
        c.fixInk = kNone;
        c.restore = 0;
    }
    if (wasSettling && !s.settling) memRestore(s);

    // Sprites: foreground cells whose pixels touch, joined.
    uint8_t* hasFg = s.hasFg;
    memset(hasFg, 0, sizeof s.hasFg);
    for (int i = 0; i < kCells; i++) {
        s.parent[i] = (int16_t)i;
        s.comp[i] = -1;
        Cell& c = s.cell[i];
        const bool f1 = !(s.attr[i] & 0x80) && anyFg(s, scr, i);
        if (f1) hasFg[i >> 3] |= (uint8_t)(1 << (i & 7));
        // A new screen starts with what it shows as old: only cells entered later are young.
        if (s.settling) c.fgAge = f1 ? kFgAgeMax : 0;
        else if (f1) c.fgAge = (uint8_t)(c.fgAge + 2 > kFgAgeMax ? kFgAgeMax : c.fgAge + 2);
        else if (c.fgAge) c.fgAge--;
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
            memset(s.bgVotes[k], 0, sizeof s.bgVotes[k]);
            memset(s.weakVotes[k], 0, sizeof s.weakVotes[k]);
            s.compCells[k] = 0;
            s.compPix[k] = 0;
            s.compNew[k] = 0;
            s.compMove[k] = 0;
            s.compYoung[k] = 0;
            s.compClr[k] = 0;
            s.compWasM[k] = 0;
            s.hasAlone[k] = 0;
            s.painted[k] = s.paintMem[k] = s.autoMem[k] = 0;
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
        s.compPix[k] = (uint16_t)(s.compPix[k] + n);
        if (!winValid(c, f)) s.compNew[k] = 1;
        else if (c.masked) s.compWasM[k] = 1;
        if (c.fgAge < kMoveAge) s.compYoung[k] = (uint16_t)(s.compYoung[k] + n);
        bool bgEmpty = true;
        for (int r = 0; r < 8; r++) if (c.bg[r]) { bgEmpty = false; break; }
        if (c.bgKnown && bgEmpty) {
            // An empty cell in the ink of the scenery next to it (the red around a tree
            // trunk) says little about the sprite: a quarter.
            const bool recent = (uint16_t)(f - c.attrAt) < kAttrRecent;
            const bool scenery = !recent && sceneryInk(s, i);
            int w = recent ? n * 8 : scenery ? n / 4 : n;
            s.votes[k][s.attr[i] & 7] += (uint16_t)w;
            // The sprite's own colour: painted lately, or an empty cell in a colour the
            // scenery around does not have (Harry's yellow between green platforms).
            if (!scenery) s.painted[k] = 1;
            s.hasAlone[k] = 1;
        } else if (c.bgKnown) {
            // Shared with the scenery: the scenery's ink, the sprite's too when it has no
            // other colour anywhere (a game that never paints for its sprites: The Addams
            // Family, where Gomez starts in the white cells and walks into the green).
            s.bgVotes[k][s.attr[i] & 7] += (uint16_t)n;
            // ... unless the game just painted the cell in an ink the scenery there does
            // not have: painted for the sprite (a message box drawn over the wall).
            if ((uint16_t)(f - c.attrAt) < kAttrRecent && (s.attr[i] & 7) != (c.bgAttr & 7)) {
                s.votes[k][s.attr[i] & 7] += (uint16_t)(n * 8);
                s.painted[k] = 1;
                s.hasAlone[k] = 1;
            }
        }
        // This cell or a 4-neighbour (the sprite moved by up to a cell) remembers a colour.
        const int nb[5] = {i, col > 0 ? i - 1 : -1, col + 1 < kCols ? i + 1 : -1,
                           row > 0 ? i - kCols : -1, row + 1 < kRows ? i + kCols : -1};
        for (int j : nb) {
            if (j < 0) continue;
            // A neighbour's colour only for a cell the sprite just moved into: something
            // animated in place beside a sprite's path (a torch flame) is not that sprite.
            if (j != i && c.fgAge >= kMoveAge) break;
            const Cell& o = s.cell[j];
            if (winValid(o, f)) {
                if (o.lastWin & kWeak) s.weakVotes[k][o.lastWin & 7] += (uint16_t)n;
                else {
                    s.lastVotes[k][o.lastWin & 15] += (uint16_t)n;
                    s.votes[k][o.lastWin & 7] += (uint16_t)(n * 4);
                    if (o.lastWin & kPaint) s.paintMem[k] = 1;
                    if (o.lastWin & kAuto) s.autoMem[k] = 1;
                }
                break;
            }
        }
    }
    for (int k = 0; k < nComps; k++) s.compMove[k] = s.compYoung[k] * 2 >= s.compPix[k];
    for (int k = 0; k < nComps && !s.settling; k++) {
        int lb = 0;
        for (int q = 1; q < 16; q++) if (s.lastVotes[k][q] > s.lastVotes[k][lb]) lb = q;
        const bool hasLast = s.lastVotes[k][lb] != 0;
        if ((!s.hasAlone[k] && !hasLast) || s.compCells[k] > kMaxSprite) continue;
        int best = 0;
        for (int q = 1; q < 8; q++) if (s.votes[k][q] > s.votes[k][best]) best = q;
        // A first colour needs real evidence: a few pixels in an empty cell (Dizzy's toe
        // in the red around a trunk, right after a new screen) would then be kept by the
        // colour memory for good. Wait, or take the hero's colour below.
        if (!hasLast && s.votes[k][best] < 4 && s.votes[k][best] * 4 < s.compPix[k]) continue;
        s.winInk[k] = (int8_t)best;   // bright from a voting cell of that ink, below
        if (hasLast && (lb & 7) == best) s.winInk[k] = (int8_t)lb;
    }
    // A sprite the game never paints a cell for has no colour of its own: the empty
    // cells it crosses only say what the region's attribute is - the scenery's own ink
    // (The Addams Family: Gomez green in the garden, white in the hall, red in the
    // cellar). Such a sprite, once it moves into cells nobody coloured, is white for
    // good, and the white is remembered as such (kAuto), so a rest does not hand it
    // back to the region.
    for (int k = 0; k < nComps && !s.settling; k++) {
        if (s.winInk[k] < 0 || s.painted[k] || s.paintMem[k] || s.compCells[k] > kMaxSprite) continue;
        // ... and only one that moves: a flame or a gauge animated in place keeps the
        // colours the game gave it (Action Force 2: the torch and the panel went white).
        if ((s.compNew[k] && s.compMove[k]) || s.autoMem[k]) s.winInk[k] = (int8_t)kAutoInk;
    }
#if HOST_BUILD
    static const char* dlog = getenv("PICOSPECCY_DCLOG");
    if (dlog) {
        static const int dFrom = atoi(dlog);
        if (f >= dFrom) {
            static const char* dcell = getenv("PICOSPECCY_DCCELL");   // "col,row" traced
            if (dcell) {
                const int tc = atoi(dcell), tr = atoi(strchr(dcell, ',') ? strchr(dcell, ',') + 1 : "0");
                for (int dc = 0; dc < 2; dc++) {
                    const Cell& c = s.cell[tr * kCols + tc + dc];
                    fprintf(stderr, "  cell%d,%d chg=%u st=%u known=%d quick=%d fix=%d win=%d comp=%d bg=", tc + dc, tr, c.changedAt, c.stable,
                            c.bgKnown, c.quick, c.fixInk, c.lastWin, s.comp[tr * kCols + tc + dc]);
                    for (int r = 0; r < 8; r++) fprintf(stderr, "%02x", c.bg[r]);
                    fprintf(stderr, " cur=");
                    for (int r = 0; r < 8; r++) fprintf(stderr, "%02x", c.prev[r]);
                    fprintf(stderr, "\n");
                }
            }
            fprintf(stderr, "[DC] f=%u p=%u scene=%d recent=%d now=%d r8=%d settle=%d comps=%d\n", f, host_presented, (int)scene, recent, now, recent8, (int)s.settling, nComps);
            for (int k = 0; k < nComps; k++) {
                if (s.compCells[k] < 2) continue;
                int c0 = -1;
                for (int i = 0; i < kCells; i++) if (s.comp[i] == k) { c0 = i; break; }
                fprintf(stderr, "  k%d cells=%d at=%d,%d alone=%d win=%d v=", k, s.compCells[k],
                        c0 % kCols, c0 / kCols, s.hasAlone[k], s.winInk[k]);
                for (int q = 0; q < 8; q++) fprintf(stderr, "%u ", s.votes[k][q]);
                fprintf(stderr, " last=");
                for (int q = 0; q < 16; q++) if (s.lastVotes[k][q]) fprintf(stderr, "%d:%u ", q, s.lastVotes[k][q]);
                fprintf(stderr, " weak=");
                for (int q = 0; q < 8; q++) if (s.weakVotes[k][q]) fprintf(stderr, "%d:%u ", q, s.weakVotes[k][q]);
                fprintf(stderr, " bg=");
                for (int q = 0; q < 8; q++) if (s.bgVotes[k][q]) fprintf(stderr, "%d:%u ", q, s.bgVotes[k][q]);
                fprintf(stderr, "\n");
            }
        }
    }
#endif
    for (int i = 0; i < kCells && nComps; i++) {
        const int k = s.comp[i];
        if (k < 0 || s.winInk[k] < 0 || s.winInk[k] >= 8) continue;
        const Cell& c = s.cell[i];
        bool bgEmpty = true;
        for (int r = 0; r < 8; r++) if (c.bg[r]) { bgEmpty = false; break; }
        if (c.bgKnown && bgEmpty && (s.attr[i] & 7) == s.winInk[k]) s.winInk[k] = (int8_t)inkIndex(s.attr[i]);
    }

    // The main sprite's colour across a new screen: a sprite with no colour yet (no
    // empty cell to stand in, no colour remembered nearby - it entered over the scenery)
    // that is about the size of the last biggest moving coloured sprite takes its colour.
    // One per frame, and only while no coloured sprite of that size is about.
    if (!s.settling && nComps) boxes(s, scr, nComps);
    if (!s.settling && nComps) {
        const bool heroFresh = s.heroInk != kNone && (uint16_t)(f - s.heroAt) < kHeroKeep;
        auto heroSized = [&](int k) {
            return s.compCells[k] <= kMaxSprite && s.compPix[k] * 4 >= s.heroPix && s.compPix[k] <= s.heroPix * 3;
        };
        int big = -1, cand = -1;
        bool sizedDecided = false;
        for (int k = 0; k < nComps; k++) {
            if (s.winInk[k] >= 0) {
                if (heroFresh && heroSized(k)) sizedDecided = true;
                // Only a sprite that moves (an animated logo, the water or the score
                // change in place) can be the hero.
                if (s.compCells[k] <= kMaxSprite && s.compNew[k] && (big < 0 || s.compPix[k] > s.compPix[big])) big = k;
            } else if (heroFresh && heroSized(k)) {
                const int d = abs((int)s.compPix[k] - (int)s.heroPix);
                if (cand < 0 || d < abs((int)s.compPix[cand] - (int)s.heroPix)) cand = k;
            }
        }
        // A never-painted hero (white by the rule): every uncoloured sprite of its size is
        // white too, whatever coloured sprite is about (Addams: Gomez took the cellar wall's
        // red while a red-painted 124 px sprite was on the screen; the skeletons likewise).
        if (heroFresh && s.heroAuto) {
            for (int k = 0; k < nComps; k++)
                if (s.winInk[k] < 0 && heroSized(k) && (s.compMove[k] || k == cand)) s.winInk[k] = (int8_t)kAutoInk;
        } else if (cand >= 0 && !sizedDecided) {
            s.winInk[cand] = (int8_t)s.heroInk;
#if HOST_BUILD
            if (dlog) fprintf(stderr, "  hero -> k%d ink=%d pix=%u (hero pix=%u)\n", cand, s.heroInk, s.compPix[cand], s.heroPix);
#endif
        }
        if (big >= 0 && s.compPix[big] >= 16) {
            // Only once it has been seen walking: its box, in the place of the last
            // candidate's, with another corner (the animated skull on the Addams Family
            // title stays put and made Gomez green).
            const int16_t* b = s.box[big];
            const bool same = b[0] <= s.heroBox[2] && b[2] >= s.heroBox[0] && b[1] <= s.heroBox[3] && b[3] >= s.heroBox[1];
            const bool moved = same && (b[0] != s.heroBox[0] || b[1] != s.heroBox[1]);
            s.heroMoves = !same ? 0 : moved ? (uint8_t)(s.heroMoves < 8 ? s.heroMoves + 1 : 8) : (uint8_t)(s.heroMoves ? s.heroMoves - 1 : 0);
            memcpy(s.heroBox, b, sizeof s.heroBox);
            if (s.heroMoves >= kHeroMoves) {
                s.heroInk = (uint8_t)s.winInk[big];
                s.heroAuto = s.winInk[big] == kAutoInk && !s.painted[big] && !s.paintMem[big];
                s.heroPix = s.compPix[big];
                s.heroAt = f;
            }
        }
    }
    // No colour anywhere else: the ink of the scenery cells the sprite is in, or the one
    // such colour it had lately (x4). A weak colour: it never outranks a vote, a real
    // memory or the hero, and only a sprite-sized component takes one (Dizzy 7: the
    // one-cell fragments of Dizzy drawn with a new room took the ground's yellow and the
    // next frame's Dizzy borrowed it from them).
    memset(s.winWeak, 0, sizeof s.winWeak);
    for (int k = 0; k < nComps && !s.settling; k++) {
        if (s.winInk[k] >= 0 || s.compCells[k] > kMaxSprite || s.compCells[k] < 2 || s.compPix[k] < kSearchMin) continue;
        int best = -1, bv = 0;
        for (int q = 0; q < 8; q++) {
            const int v = s.bgVotes[k][q] + s.weakVotes[k][q] * 4;
            if (v > bv) { best = q; bv = v; }
        }
        if (best < 0) continue;
        s.winInk[k] = (int8_t)best;
        s.winWeak[k] = 1;
        for (int i = 0; i < kCells; i++)
            if (s.comp[i] == k && (s.attr[i] & 7) == best && (s.attr[i] & 0x40)) { s.winInk[k] = (int8_t)(best | 8); break; }
    }

#if DECLASH_TRACE || HOST_BUILD
    // [DCH] on a change: the biggest sprite's colour and the evidence behind it.
    if (DCM_ON) {
        static int lastWin = -2, lastBig = -2, lastSettle = -1, lastHero = -1;
        static uint16_t lastAt;
        int big = -1;
        for (int k = 0; k < nComps; k++)
            if (s.compCells[k] <= kMaxSprite && s.compPix[k] >= kSearchMin && (big < 0 || s.compPix[k] > s.compPix[big])) big = k;
        const int win = big < 0 ? -2 : s.winInk[big] | (s.winWeak[big] ? 0x20 : 0);
        if (win != lastWin || (big < 0) != (lastBig < 0) || (int)s.settling != lastSettle || s.heroInk != lastHero ||
            (uint16_t)(f - lastAt) >= 250) {
            lastWin = win; lastBig = big; lastSettle = s.settling; lastHero = s.heroInk; lastAt = f;
            if (big < 0) {
                DCM_LOG("[DCH] f=%u no sprite settle=%d now=%d r8=%d hero=%d", f, (int)s.settling, now, recent8, s.heroInk);
            } else {
                int c0 = 0, lb = 0, bb = 0;
                for (int i = 0; i < kCells; i++) if (s.comp[i] == big) { c0 = i; break; }
                for (int q = 1; q < 16; q++) if (s.lastVotes[big][q] > s.lastVotes[big][lb]) lb = q;
                for (int q = 1; q < 8; q++) if (s.bgVotes[big][q] > s.bgVotes[big][bb]) bb = q;
                DCM_LOG("[DCH] f=%u k%d %d,%d cells=%d pix=%d win=%d%s v=%u,%u,%u,%u,%u,%u,%u,%u last=%d:%u bg=%d:%u new=%d alone=%d settle=%d now=%d r8=%d hero=%d",
                        f, big, c0 % kCols, c0 / kCols, s.compCells[big], s.compPix[big], s.winInk[big], s.winWeak[big] ? "w" : "",
                        s.votes[big][0], s.votes[big][1], s.votes[big][2], s.votes[big][3], s.votes[big][4], s.votes[big][5],
                        s.votes[big][6], s.votes[big][7], lb, s.lastVotes[big][lb], bb, s.bgVotes[big][bb], s.compNew[big],
                        s.hasAlone[big], (int)s.settling, now, recent8, s.heroInk);
            }
        }
    }
#endif
    // A sprite drawn with a mask (or XOR) also CLEARS background pixels; cells where it only
    // cleared some have no foreground and are in no sprite. Joined here, after the colours
    // are settled (they must not vote): two rings of cells around a decided sprite.
    memset(s.att, 0, sizeof s.att);
    for (int pass = 0; pass < 2 && nComps && !s.settling; pass++) {
        for (int i = 0; i < kCells; i++) {
            s.parent[i] = -1;
            const Cell& c = s.cell[i];
            if (s.comp[i] >= 0 || (s.attr[i] & 0x80) || !c.bgKnown || !memcmp(c.prev, c.bg, 8)) continue;
            const int row = i / kCols, col = i % kCols;
            const int nb[4] = {col > 0 ? i - 1 : -1, col + 1 < kCols ? i + 1 : -1,
                               row > 0 ? i - kCols : -1, row + 1 < kRows ? i + kCols : -1};
            for (int j : nb) {
                if (j < 0) continue;
                const int k = s.comp[j];
                if (k >= 0 && s.winInk[k] >= 0 && s.compCells[k] <= kMaxSprite) { s.parent[i] = (int16_t)k; break; }
            }
        }
        for (int i = 0; i < kCells; i++)
            if (s.parent[i] >= 0) { s.comp[i] = (int8_t)s.parent[i]; s.att[i >> 3] |= (uint8_t)(1 << (i & 7)); }
    }
    for (int i = 0; i < kCells && nComps; i++) {
        const int k = s.comp[i];
        if (k < 0) continue;
        const Cell& c = s.cell[i];
        int n = 0;
        for (int r = 0; r < 8; r++) n += __builtin_popcount(c.bg[r] & ~c.prev[r]);
        s.compClr[k] = (uint16_t)(s.compClr[k] + n);
    }
    // Masked: it clears half as many pixels as it sets; once known, an eighth keeps it
    // (over thin scenery there is little to clear). A sprite that was learnt with a new
    // screen and walks off clears pixels too, for a few frames: the first test is strict.
    auto maskedComp = [&](int k) {
        return s.compClr[k] >= 8 && s.compClr[k] * (s.compWasM[k] ? 8 : 2) >= s.compPix[k];
    };
#if HOST_BUILD
    if (dlog && f >= atoi(dlog))
        for (int k = 0; k < nComps; k++)
            if (s.winInk[k] >= 0 && s.compCells[k] >= 2)
                fprintf(stderr, "  k%d clr=%u pix=%u move=%d young=%u\n", k, s.compClr[k], s.compPix[k], s.compMove[k], s.compYoung[k]);
#endif
    // Decisions.
    uint32_t fixed = 0;
    memset(s.active, 0, sizeof s.active);
    memset(s.body, 0, sizeof s.body);
    for (int i = 0; i < kCells; i++) {
        Cell& c = s.cell[i];
        const uint8_t a = s.attr[i];
        if (a & 0x80) continue;
        const int k = s.comp[i];
        const int row = i / kCols, col = i % kCols;
        // Scenery animated in place that a moving sprite touches (one component for a
        // moment) does not take its colour: a cell that has had foreground for long and no
        // colour of its own, in a sprite with fresh cells (a torch flame under the
        // crosshair, Action Force 2; the conveyor under Willy, Manic Miner).
        const bool foreign = k >= 0 && s.winInk[k] >= 0 && s.compYoung[k] && c.fgAge >= kMoveAge &&
                             !winValid(c, f) && !((s.att[i >> 3] >> (i & 7)) & 1);
        if (k >= 0 && s.winInk[k] >= 0 && !foreign) {
            const int ink = s.winInk[k];
            c.lastWin = (uint8_t)(ink | (s.winWeak[k] ? kWeak
                                   : ((s.painted[k] || s.paintMem[k]) ? kPaint : ink == kAutoInk ? kAuto : 0)));
            c.lastWinAt = f;
            if (!s.winWeak[k] && !((s.att[i >> 3] >> (i & 7)) & 1)) memRecord(s, i, (uint8_t)ink);
            c.masked = maskedComp(k);
            s.body[row] |= 1u << col;
            // Kept even where the attribute is the sprite's own now: line() compares
            // with the attribute it draws with, and a game may repaint the cell every
            // frame (Chuckie Egg: Harry's and the ladder's colours by turns on a ladder).
            c.fixInk = (uint8_t)ink;
            if ((ink & 7) != (a & 7) && (ink & 7) != ((a >> 3) & 7)) fixed++;
        } else if (k < 0 && c.lastWin != kNone && (uint16_t)(f - c.lastWinAt) <= kHoldWin) {
            // The sprite was here a moment ago: the game erases it in one frame and draws
            // it in a later one, so this frame end may have caught it away. line() paints
            // only the pixels the frame shows as foreground.
            c.fixInk = (uint8_t)(c.lastWin & 15);
        }
        // A cell with no sprite pixels of its own still belongs to the sprite's colour
        // box when a neighbour in the same attribute has some.
        // So does a cell the sprite just left (the game repaints the attribute later), and
        // one next to a sprite cell in the same attribute - whatever that cell's own
        // background colour was (Chuckie Egg: the empty cells beside the ladder are in
        // Harry's yellow already, so the ladder cell he left stayed yellow).
        bool spriteHere = k >= 0 || (c.lastWin != kNone && (uint16_t)(f - c.lastWinAt) <= kHoldWin);
        if (!spriteHere) {
            const int nb[4] = {col > 0 ? i - 1 : -1, col + 1 < kCols ? i + 1 : -1,
                               row > 0 ? i - kCols : -1, row + 1 < kRows ? i + kCols : -1};
            for (int j : nb)
                if (j >= 0 && s.attr[j] == a && s.comp[j] >= 0) { spriteHere = true; break; }
        }
        // Whether the attribute line() draws with hides the background is its call.
        if (spriteHere && c.bgKnown && !(c.bgAttr & 0x80)) {
            // ... while the background is still there: a cell the game drew anew (a message
            // box over the wall, Action Force 2) is not a sprite over scenery, and the few
            // pixels it shares with what was there are its own.
            int bgN = 0, kept = 0;
            for (int r = 0; r < 8; r++) {
                bgN += __builtin_popcount(c.bg[r]);
                kept += __builtin_popcount(c.bg[r] & c.prev[r]);
            }
            if (bgN && kept * 4 >= bgN * 3) { c.restore = 1; fixed++; }
        }
        if (c.fixInk != kNone || c.restore) s.active[row] |= 1u << col;
    }
    // Halo: an empty cell next to a sprite cell takes the sprite's ink too, so a sprite
    // stepping into it is right in the frame it does (decisions are a frame late).
    for (int i = 0; i < kCells; i++) {
        const int k = s.comp[i];
        if (k < 0 || s.winInk[k] < 0) continue;
        const int ink = s.winInk[k];
        const int row = i / kCols, col = i % kCols;
        for (int dr = -1; dr <= 1; dr++) {
            for (int dc = -1; dc <= 1; dc++) {
                const int r2 = row + dr, c2 = col + dc;
                if (r2 < 0 || r2 >= kRows || c2 < 0 || c2 >= kCols) continue;
                const int j = r2 * kCols + c2;
                Cell& o = s.cell[j];
                const uint8_t a = s.attr[j];
                if (s.comp[j] >= 0 || o.fixInk != kNone || (a & 0x80) || !o.bgKnown) continue;
                o.fixInk = (uint8_t)ink;
                o.masked = maskedComp(k);
                s.active[r2] |= 1u << c2;
            }
        }
    }
#if HOST_BUILD
    static const bool dTime = getenv("PICOSPECCY_DCTIME") != nullptr;
    static double tSum = 0, tMax = 0;
    struct timespec t0, t1;
    if (dTime) clock_gettime(CLOCK_MONOTONIC, &t0);
#endif
    if (!s.settling) shapes(s, scr, nComps); else s.nMatch = 0;
#if HOST_BUILD
    if (dTime) {
        clock_gettime(CLOCK_MONOTONIC, &t1);
        const double us = (t1.tv_sec - t0.tv_sec) * 1e6 + (t1.tv_nsec - t0.tv_nsec) / 1e3;
        tSum += us; if (us > tMax) tMax = us;
        if ((s.frame % 250) == 0) { fprintf(stderr, "[DCT] f=%u shapes avg %.1f us max %.1f us comp %u search %u cand %u scr %u\n", s.frame, tSum / 250, tMax, g_nComp, g_nSearch, g_nCand, g_nScr); tSum = tMax = 0; g_nComp = g_nSearch = g_nCand = g_nScr = 0; }
    }
#endif
    s.fixed = fixed;
    uint32_t any = 0;
    for (int r = 0; r < kRows; r++) { any |= s.active[r]; s.inSprite[r] = s.active[r]; }
    for (int i = 0; i < kCells; i++)
        if (s.comp[i] >= 0 && s.winInk[s.comp[i]] >= 0) s.inSprite[i / kCols] |= 1u << (i % kCols);
    s_live = any != 0 && !s.settling;
    return s_live;
}

namespace {
inline bool cellActive(const State& s, int row, int col) {
    return row >= 0 && row < kRows && col >= 0 && col < kCols && ((s.inSprite[row] >> col) & 1);
}

// Pixels of row y in column col with a sprite pixel left and right of them on the row,
// within the sprite's cells next to this one (up to 2 columns away).
// The same for a sprite that clears pixels too: the CHANGED pixels (set or cleared against
// the background) of the row, through the sprite's cells next to this one. The mask's edge
// is the sprite's edge, to the pixel.
uint8_t rowSpan(const State& s, const uint8_t* scr, int y, int col) {
    const int row = y >> 3;
    int lo = col, hi = col;
    while (lo > col - 2 && cellActive(s, row, lo - 1)) lo--;
    while (hi < col + 2 && cellActive(s, row, hi + 1)) hi++;
    uint64_t v = 0, set = 0, add = 0;     // changed, set now, set now and not in the background
    for (int c = lo; c <= hi; c++) {
        const Cell& cl = s.cell[row * kCols + c];
        if (!cl.bgKnown) continue;
        const uint8_t cur = *bmpAt(scr, y, c), bg = cl.bg[y & 7];
        const int sh = 8 * (col + 2 - c);
        v |= (uint64_t)(uint8_t)(cur ^ bg) << sh;
        set |= (uint64_t)cur << sh;
        add |= (uint64_t)(uint8_t)(cur & ~bg) << sh;
    }
    // Not the whole span: the changed pixels and the gaps of up to 3 between them. Under
    // a mask the scenery is cleared or replaced, so a longer unchanged run is scenery
    // outside the mask (the gate's bars between a skeleton's legs and its staff, The
    // Addams Family), a short one is a sprite pixel that fell on a scenery pixel (the
    // dithered wall of Action Force 2).
    const uint64_t near = ((v >> 1) | (v >> 2) | (v >> 3) | (v >> 4)) & ((v << 1) | (v << 2) | (v << 3) | (v << 4));
    // ... and a solid body: an unbroken run of set pixels with the sprite's own pixels on
    // both sides of it is the sprite all through, however long (Dizzy's white body over
    // the palm trunk, Treasure Island Dizzy: the trunk showed red through him). Scenery
    // beside a mask is parted from the sprite by the mask's cleared edge.
    uint64_t l = add, r = add, ml = set, mr = set;
    for (int d = 1; d <= 8; d <<= 1) {
        l |= (l << d) & ml;
        r |= (r >> d) & mr;
        ml &= ml << d;
        mr &= mr >> d;
    }
    return (uint8_t)((v | near | l | r) >> 16);
}

// ... and down the column: pixels with a changed pixel within kColGap rows above and below,
// through the sprite's cells. A thin strip of scenery the body covers whole (a leaf across
// Dizzy's cheek) has no changed pixel on its row for longer than rowSpan() bridges.
uint8_t colSpan(const State& s, const uint8_t* scr, int y, int col) {
    uint8_t up = 0, dn = 0;
    for (int d = 1; d <= kColGap; d++) {
        const int yy = y - d;
        if (yy < 0 || ((yy & 7) == 7 && !cellActive(s, yy >> 3, col))) break;
        const Cell& cl = s.cell[(yy >> 3) * kCols + col];
        if (!cl.bgKnown) break;
        up |= (uint8_t)(*bmpAt(scr, yy, col) ^ cl.bg[yy & 7]);
    }
    if (!up) return 0;
    for (int d = 1; d <= kColGap; d++) {
        const int yy = y + d;
        if (yy >= 192 || ((yy & 7) == 0 && !cellActive(s, yy >> 3, col))) break;
        const Cell& cl = s.cell[(yy >> 3) * kCols + col];
        if (!cl.bgKnown) break;
        dn |= (uint8_t)(*bmpAt(scr, yy, col) ^ cl.bg[yy & 7]);
    }
    return (uint8_t)(up & dn);
}

uint8_t rowHull(const State& s, const uint8_t* scr, int y, int col, uint8_t f0) {
    const int row = y >> 3;
    bool L = false, R = false;
    for (int d = 1; d <= 2 && !L && cellActive(s, row, col - d); d++) L = fgAt(s, scr, y, col - d) != 0;
    for (int d = 1; d <= 2 && !R && cellActive(s, row, col + d); d++) R = fgAt(s, scr, y, col + d) != 0;
    if (!f0) return (L && R) ? 0xFF : 0;
    const uint8_t left = L ? 0xFF : (uint8_t)(0xFFu >> __builtin_clz((unsigned)f0 << 24));  // up to the leftmost
    const uint8_t right = R ? 0xFF : (uint8_t)~((1u << __builtin_ctz(f0)) - 1);             // from the rightmost
    return (uint8_t)(left & right);
}

// Pixels of row y in column col with a sprite pixel above and below in their pixel
// column, up to kColReach rows away, through the sprite's cells only.
uint8_t colHull(const State& s, const uint8_t* scr, int y, int col) {
    uint8_t up = 0, dn = 0;
    for (int d = 1; d <= kColReach; d++) {
        const int yy = y - d;
        if (yy < 0 || ((yy & 7) == 7 && !cellActive(s, yy >> 3, col))) break;
        up |= fgAt(s, scr, yy, col);
    }
    if (!up) return 0;
    for (int d = 1; d <= kColReach; d++) {
        const int yy = y + d;
        if (yy >= 192 || ((yy & 7) == 0 && !cellActive(s, yy >> 3, col))) break;
        dn |= fgAt(s, scr, yy, col);
    }
    return (uint8_t)(up & dn);
}
}  // namespace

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
        // Against the attribute of this very line (the decisions are a frame old): the
        // sprite's ink where the cell is not in it, the background's where it is.
        const bool doSpr = c.fixInk != kNone && (c.fixInk & 7) != (a & 7) && (c.fixInk & 7) != ((a >> 3) & 7);
        const bool doBack = c.restore && c.bgKnown && (c.bgAttr & 7) != (a & 7) && (c.bgAttr & 7) != ((a >> 3) & 7);
        if (!doSpr && !doBack) continue;
        // The sprite's pixels: its foreground plus the background pixels it covers (an
        // OR-drawn sprite over a tree trunk or a ledge): those with a sprite pixel on both
        // sides on this row, or above and below in this pixel column - across the cells
        // of the sprite, not just this one (Dizzy's edge over the trunk).
        const uint8_t f0 = fgAt(s, scr, y, col);
        // A masked sprite's row span is exact; the column hull would take the scenery
        // between its parts (the wall around the hero, Action Force 2).
        const uint8_t hull = c.masked ? (uint8_t)(rowSpan(s, scr, y, col) | colSpan(s, scr, y, col))
                                      : (uint8_t)(rowHull(s, scr, y, col, f0) | colHull(s, scr, y, col));
        const uint8_t cur = *bmpAt(scr, y, col);
        // A remembered shape found here: its pixels are the sprite's, and the gaps inside
        // it (Willy's eye over the ledge) show the paper, as with the sprite in front.
        uint8_t shape = 0, span = 0;
        bool exact = false;               // a fitting shape row covers this cell
        for (int q = 0; q < s.nMatch; q++) {
            Match& m = s_st->match[q];
            const int r = y - m.y, sh = col * 8 - m.x;
            if (r < 0 || r >= m.h || sh <= -8 || sh >= 32 || !m.row[r]) continue;
            // Found at the last frame end: the game may have moved the sprite since. Use
            // it only if every pixel of it is on the screen being drawn.
            // Row by row: a row the game has not drawn yet (or has erased already) at the
            // beam's moment does not spoil the rest, up to a quarter of them (Willy's head
            // blinked on the board: a row off every ~10th frame, the shape dropped whole).
            if (!m.ok) {
                m.fit = 0; m.bad = 0;
                for (int rr = 0; rr < m.h; rr++) {
                    if (m.row[rr] & ~bits32(s, scr, m.y + rr, m.x, -1)) m.bad++;
                    else m.fit |= 1u << rr;
                }
                m.ok = m.bad * kMatchBad <= m.h ? 1 : 2;
            }
            if (m.ok != 1 || !((m.fit >> r) & 1)) continue;
            exact = true;
            const uint32_t sr = m.row[r];
            const uint32_t sp = (0xFFFFFFFFu >> __builtin_clz(sr)) & ~((1u << __builtin_ctz(sr)) - 1);
            shape |= (uint8_t)((((uint64_t)sr) << 8) >> (32 - sh));
            span |= (uint8_t)((((uint64_t)sp) << 8) >> (32 - sh));
        }
        const uint8_t hole = (uint8_t)(span & ~shape & ~f0);
        // The shape is the sprite to the pixel: no hull guess beside it (the gate's bars
        // under a skeleton, The Addams Family).
        const uint8_t sprite = (uint8_t)(f0 | (cur & (exact ? shape : (uint8_t)((hull & ~hole) | shape))));
        const uint8_t spr = doSpr ? sprite : 0;
        const uint8_t gap = doSpr ? (uint8_t)(cur & hole) : 0;
        const uint8_t back = doBack ? (uint8_t)(cur & c.bg[y & 7] & ~sprite & ~gap) : 0;
        if (!(spr | back | gap)) continue;
        const uint8_t bgInk = (uint8_t)inkIndex(c.bgAttr);
        const uint8_t paper = (uint8_t)(((a >> 3) & 7) | ((a & 0x40) ? 8 : 0));
        // Only where the frame shows the cell's own ink (an OSD overlay or a beam effect
        // in the paper keeps its pixels).
        for (int b = 0; b < 8; b++) {
            const uint8_t m = (uint8_t)(0x80 >> b);
            if (!((spr | back | gap) & m)) continue;
            uint8_t& p = row[(col * 8 + b) ^ 2];
            if (p >= 16 || (p & 7) != (own & 7)) continue;
            p = (spr & m) ? c.fixInk : (gap & m) ? paper : bgInk;
        }
    }
}

}  // namespace Declash
