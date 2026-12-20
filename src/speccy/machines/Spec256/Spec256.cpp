// Spec256: the .256 loader and the line renderer (Spec256.h). The planes' CPU is Spec256Cpu.cpp.
#include "Spec256.h"
#if FLASH_16MB
#include "Spec256Int.h"
#include "Spec256Palette.h"
#include <string.h>
#include <stdlib.h>
#include "pico/time.h"
#if !HOST_BUILD
#include "hardware/sync.h"
#endif
#include "fatfs/ff.h"
#include "app/Buffer.h"
#include "app/Config.h"
#include "app/Debug.h"
#include "app/ESPectrum.h"
#include "speccy/core/MemESP.h"
#include "speccy/devices/sound/AySound.h"
#include "speccy/video/Video.h"
#include "speccy/z80/CPU.h"
#include "speccy/z80/z80.h"
#include "ui/OSDMain.h"

namespace Spec256 {

bool active = false;
uint64_t* g_planes[8];
bool g_monoArith = false;
bool g_check = false;
uint32_t* g_dirty = nullptr;
const ReadRules* g_rules = nullptr;
const uint64_t* g_font = nullptr;
uint8_t g_fontRom = 0;

// ── the file (SPEC256_MISTER tools/README.md, "The .256 format") ─────────────────────────
enum : uint32_t {
    BANK_BYTES = 16384u * 9,        // per address: 8 plane bytes, then the master's
    REGS_AT = 8 * BANK_BYTES,       // 28 bytes of registers, #7FFD, the 3 CFG bytes
    BG_AT   = REGS_AT + 32,         // 256 x 192 palette indices
    BG_SIZE = 256 * 192,
    BGX_AT  = BG_AT + BG_SIZE,      // 'BGX1', count, rules, default; 3 more backgrounds; rules
    GRX_AT  = BGX_AT + 8 + 3 * BG_SIZE + 8 * 64,
    RUL_AT  = GRX_AT + 4 + 768 * 8, // 'RUL1', version, flags, rule count, ZX-Poly mode; rules
    AYS_AT  = RUL_AT + 72,          // 'AYS1', selected register, R0..R15
};
enum { RUL_DOS = 1, RUL_MONO = 2 };
enum { MIX_BRIGHT = 1, MIX_UP_PAPER = 2, MIX_BK_OVER_FF = 8, MIX_PRESENT = 0x80 };

enum { SLOTS = 222, NO_SLOT = 0 };  // 0 = the ZX black, never one of ours

// One probe of a background rule: up to 4 bytes of RAM against a value (op 0 = always true).
struct BgPred { uint32_t mask, want; uint16_t off; uint8_t bank, op, n; };
struct BgRule { BgPred p[2]; uint8_t bg; };
enum { BG_NONE = 4 };               // 0..3 = a picture, 4 = none; larger = keep the one shown

struct State {
    uint8_t plain[256];             // palette index -> hardware slot, NO_SLOT = not met yet
    uint8_t mixed[16][256];         // the same averaged with an attribute colour
    uint32_t rgb[SLOTS];            // what each dealt slot shows
    int used;
    bool full;
    uint8_t up, down, flags;        // UpColorsMixed, DownColorsMixed, MIX_*
    bool dos;
    const uint8_t* bg;              // nullptr = none
    uint8_t* bgs[4];                // the game's backgrounds; nullptr = absent or blank
    uint8_t bgNow, bgDefault, bgRuleN;
    BgRule bgRules[8];
    uint32_t dirty[192];            // g_dirty
    uint8_t shown[192];             // screen bank a line was last painted from
    const uint32_t* lastDst;
    uint64_t lastUs;
    uint32_t frame;
    uint8_t flash;
    ReadRules rules;
};
static State* s_st = nullptr;

// Everything but the ZX colours (0..15), the nm:: UI block (152..167), the HSTX scanline
// grey (244) and the fill outside the framebuffer (255): ElmHgfx.cpp palSlot's set.
static uint8_t slotNo(int k) {
    k += 16;
    if (k >= 152) k += 16;
    if (k >= 244) k++;
    return (uint8_t)k;
}

// Slots are dealt as colours first appear: the games use at most ~216 of them, backgrounds
// included, but the mixed colours come on top. Past the last slot the nearest colour serves.
static uint8_t slotFor(uint32_t rgb) {
    State& s = *s_st;
    int best = 0;
    uint32_t bd = 0xFFFFFFFFu;
    for (int k = 0; k < s.used; k++) {
        if (s.rgb[k] == rgb) return slotNo(k);
        const int dr = (int)(s.rgb[k] >> 16) - (int)(rgb >> 16);
        const int dg = (int)((s.rgb[k] >> 8) & 255) - (int)((rgb >> 8) & 255);
        const int db = (int)(s.rgb[k] & 255) - (int)(rgb & 255);
        const uint32_t d = (uint32_t)(dr * dr + dg * dg + db * db);
        if (d < bd) { bd = d; best = k; }
    }
    if (s.used < SLOTS) {
        const uint8_t slot = slotNo(s.used);
        s.rgb[s.used++] = rgb;
        VIDEO::elmPaletteSet(slot, rgb);
        return slot;
    }
    if (!s.full) { s.full = true; Debug::log("[S256] palette: %d slots used up, nearest from here", SLOTS); }
    return slotNo(best);
}
static __attribute__((noinline)) uint8_t plainNew(uint8_t i) {
    return s_st->plain[i] = slotFor(kSpec256Palette[i]);
}
static __attribute__((noinline)) uint8_t mixedNew(uint8_t i, uint8_t ink) {
    const uint32_t p = kSpec256Palette[i], lvl = (ink & 8) ? 0xFF : 0xBF;
    const uint32_t r = (ink & 2) ? lvl : 0, g = (ink & 4) ? lvl : 0, b = (ink & 1) ? lvl : 0;
    return s_st->mixed[ink][i] = slotFor((((p >> 16) + r) / 2) << 16 |
                                         (((p >> 8 & 255) + g) / 2) << 8 | ((p & 255) + b) / 2);
}
S256_INLINE uint8_t plainSlot(uint8_t i) { const uint8_t s = s_st->plain[i]; return s ? s : plainNew(i); }
S256_INLINE uint8_t mixedSlot(uint8_t i, uint8_t ink) {
    const uint8_t s = s_st->mixed[ink][i];
    return s ? s : mixedNew(i, ink);
}

void paletteLost() {
    if (!s_st) return;
    for (int k = 0; k < s_st->used; k++) VIDEO::elmPaletteSet(slotNo(k), s_st->rgb[k]);
}

// Eight plane bytes -> byte b of the result = the colour index of the pixel in bit b.
S256_INLINE uint64_t transpose(uint64_t x) {
    uint64_t t = (x ^ (x >> 7)) & 0x00AA00AA00AA00AAull;  x ^= t ^ (t << 7);
    t = (x ^ (x >> 14)) & 0x0000CCCC0000CCCCull;          x ^= t ^ (t << 14);
    t = (x ^ (x >> 28)) & 0x00000000F0F0F0F0ull;          return x ^ t ^ (t << 28);
}

void repaintAll() { if (s_st) memset(s_st->dirty, 0xFF, sizeof s_st->dirty); }

S256_INLINE uint64_t zeroBytes(uint64_t v) {       // 0x80 in some byte = a zero byte is there
    return (v - 0x0101010101010101ull) & ~v & 0x8080808080808080ull;
}

// The cells in `cells` of one paper line.
S256_HOT static void renderCells(uint32_t* dst, uint32_t line, uint32_t cells) {
    const State& s = *s_st;
    const uint64_t* pl = g_planes[MemESP::videoLatch ? 7 : 5] + VIDEO::offBmp[line];
    const uint8_t* bm = VIDEO::grmem + VIDEO::offBmp[line];
    const uint8_t* at = VIDEO::grmem + VIDEO::offAtt[line];
    const uint64_t* bg = s.bg ? (const uint64_t*)(s.bg + line * 256) : nullptr;
    const bool dos = s.dos, bkOverFF = s.flags & MIX_BK_OVER_FF;
    const unsigned mixLo = 256u - s.up, mixHi = s.down;
    while (cells) {
        const int col = __builtin_ctz(cells);
        cells &= cells - 1;
        const uint8_t att = at[col], ink = att & 7, paper = (att >> 3) & 7;
        const uint8_t bright = (att & 0x40) >> 3;
        const uint64_t planes = pl[col];
        const uint64_t px = planes ? transpose(planes) : 0;
        uint64_t b = 0;                              // the background, read only where it can show
        if (bg && (zeroBytes(px) || (bkOverFF && !dos && zeroBytes(~px)))) b = bg[col];
        uint8_t v[8];
        if (dos) {
            for (int x = 0; x < 8; x++) {
                const uint8_t i = (uint8_t)(px >> (56 - 8 * x));
                v[x] = plainSlot(i == 0 ? (uint8_t)(b >> (8 * x))
                                        : i >= 0xC0 ? (uint8_t)(0xC0 | ink << 3 | (i & 7)) : i);
            }
        } else {
            const uint8_t bits = bm[col] ^ ((att & VIDEO::flashing) ? 0xFF : 0);
            const uint8_t mixInk = (uint8_t)(((s.flags & MIX_UP_PAPER) ? paper : ink) |
                                             ((s.flags & MIX_BRIGHT) ? bright : 0));
            for (int x = 0; x < 8; x++) {
                const uint8_t i = (uint8_t)(px >> (56 - 8 * x)), k = (uint8_t)(b >> (8 * x));
                if (k && (i == 0 || (i == 0xFF && bkOverFF && ink != 7))) v[x] = plainSlot(k);
                else if (i == 0xFF)                  // the Spectrum's own pixel
                    v[x] = (uint8_t)((((bits >> (7 - x)) & 1) ? ink : paper) | bright);
                else v[x] = (i >= mixLo || i < mixHi) ? mixedSlot(i, mixInk) : plainSlot(i);
            }
        }
        // Four pixels a word: pixel x is byte x ^ 2.
        dst[col * 2]     = (uint32_t)v[2] | v[3] << 8 | v[0] << 16 | (uint32_t)v[1] << 24;
        dst[col * 2 + 1] = (uint32_t)v[6] | v[7] << 8 | v[4] << 16 | (uint32_t)v[5] << 24;
    }
}

// Only what changed is painted: whole lines every frame were 27 % of core0, most of it PSRAM
// reads of planes and background (2026-12-19). The framebuffer keeps the rest, and what others
// do to it (menu, banners, a mode change) is healed by a repaint: after a frame we were not
// armed for, after a pause, and 1 line in 16 every frame whatever happens.
S256_HOT void renderLineHot(uint32_t* dst, uint32_t line) {
    State& s = *s_st;
    const uint8_t latch = MemESP::videoLatch ? 7 : 5;
    if (!g_planes[latch]) return;
    if (line == 0) {
        s.frame++;
        const uint64_t now = time_us_64();
        if (dst != s.lastDst || now - s.lastUs > 200000) repaintAll();
        s.lastDst = dst; s.lastUs = now;
        if (s.flash != VIDEO::flashing) {
            s.flash = VIDEO::flashing;
            for (int i = 0; i < 768; i++) if (VIDEO::grmem[0x1800 + i] & 0x80) markScreen(0x1800 + i);
        }
    }
    uint32_t cells = s.dirty[line];
    s.dirty[line] = 0;
    if (s.shown[line] != latch) { s.shown[line] = latch; cells = 0xFFFFFFFFu; }
#if HOST_BUILD
    // PICOSPECCY_S256DRAW=1: every line is also painted whole and compared; no healing.
    static const bool check = getenv("PICOSPECCY_S256DRAW") != nullptr;
    if (check) {
        static uint32_t painted, bad, lines;
        uint32_t full[64];
        renderCells(dst, line, cells);
        renderCells(full, line, 0xFFFFFFFFu);
        painted += __builtin_popcount(cells); lines++;
        if (memcmp(full, dst, sizeof full) && bad++ < 20) Debug::log("[S256] DRAW line %u differs, frame %u", line, s.frame);
        if (lines % (192 * 250) == 0)
            Debug::log("[S256] DRAW %u lines, %u bad, %u%% of the cells painted", lines, bad, (unsigned)((uint64_t)painted * 100 / (lines * 32ull)));
        return;
    }
#endif
    if (((line ^ s.frame) & 15) == 0) cells = 0xFFFFFFFFu;
    if (cells) renderCells(dst, line, cells);
}

// The hot section in SRAM. Too little heap = it stays in flash, as before.
void (*frame)() = frameHot;
void (*renderLine)(uint32_t*, uint32_t) = renderLineHot;
#if !HOST_BUILD
extern "C" { extern const uint8_t __s256hot_start[], __s256hot_end[]; }
static uint8_t* s_hot = nullptr;
static void hotLoad() {
    const size_t n = __s256hot_end - __s256hot_start;
    s_hot = (uint8_t*)Buffer::palloc(n, Buffer::NEED_POINTER | Buffer::HOT_SRAM);
    if (s_hot && ((uintptr_t)s_hot >> 28) != 2) { Buffer::pfree(s_hot); s_hot = nullptr; }
    if (s_hot) {
        memcpy(s_hot, __s256hot_start, n);
        __dsb(); __isb();
        const uintptr_t d = (uintptr_t)s_hot - (uintptr_t)__s256hot_start;
        frame = (void (*)())((uintptr_t)frameHot + d);
        renderLine = (void (*)(uint32_t*, uint32_t))((uintptr_t)renderLineHot + d);
    }
    Debug::log("[S256] hot code %u B at %08X%s", (unsigned)n, (unsigned)(uintptr_t)frame, s_hot ? "" : " - no SRAM for it, slow");
}
static void hotFree() {
    frame = frameHot; renderLine = renderLineHot;
    if (s_hot) Buffer::pfree(s_hot);
    s_hot = nullptr;
}
#else
static void hotLoad() {}
static void hotFree() {}
#endif

static bool bgTest(const BgPred& q) {
    if (!q.op) return true;
    const uint8_t* ram = MemESP::ram[q.bank].direct();
    if (!ram) return false;
    uint32_t v = 0;
    memcpy(&v, ram + q.off, q.n);
    v &= q.mask;
    switch (q.op) {
        case 1: return v == q.want;
        case 2: return v != q.want;
        case 3: return v < q.want;
        case 4: return v >= q.want;
    }
    return false;
}
// The first rule that hits wins (MiSTer bg_rule_hit, sampled when the picture ends).
void bgSelect() {
    State& s = *s_st;
    uint8_t want = s.bgDefault;
    for (int i = 0; i < s.bgRuleN; i++)
        if (bgTest(s.bgRules[i].p[0]) && bgTest(s.bgRules[i].p[1])) { want = s.bgRules[i].bg; break; }
    if (want > BG_NONE || want == s.bgNow) return;
#if HOST_BUILD
    Debug::log("[S256] background %d -> %d%s, frame %u", s.bgNow, want, want == BG_NONE || !s.bgs[want] ? " (none)" : "", s.frame);
#endif
    s.bgNow = want;
    const uint8_t* const bg = want == BG_NONE ? nullptr : s.bgs[want];
    if (bg == s.bg) return;
    s.bg = bg;
    repaintAll();
}

void stop() {
    active = false;
    hotFree();
    for (auto& p : g_planes) { if (p) Buffer::pfree(p); p = nullptr; }
    if (s_st) {
        for (uint8_t* p : s_st->bgs) if (p) Buffer::pfree(p);
        Buffer::pfree(s_st);
    }
    if (g_font) Buffer::pfree((void*)g_font);
    g_font = nullptr; s_st = nullptr; g_dirty = nullptr; g_rules = nullptr;
}

static bool fail(const char* msg) {
    stop();
    Debug::log("[S256] %s", msg);
    OSD::osdCenteredMsg(std::string("Spec256: ") + msg, LEVEL_ERROR, 4000);
    return false;
}

static bool readAt(FIL* f, uint32_t at, void* dst, uint32_t n) {
    UINT br = 0;
    return f_lseek(f, at) == FR_OK && f_read(f, dst, n, &br) == FR_OK && br == n;
}
static inline uint16_t w16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static bool loadBanks(FIL* f, uint8_t* buf, bool is48) {
    constexpr uint32_t CHUNK = 512;                  // addresses a read
    for (int b = 0; b < 8; b++) {
        if (is48 && b != 5 && b != 2 && b != 0) continue;
        g_planes[b] = (uint64_t*)Buffer::palloc(16384 * 8, Buffer::NEED_POINTER | Buffer::PREFER_PSRAM);
        uint8_t* ram = MemESP::ram[b].direct();
        if (!g_planes[b] || !ram) return false;
        for (uint32_t a = 0; a < 16384; a += CHUNK) {
            if (!readAt(f, b * BANK_BYTES + a * 9, buf, CHUNK * 9)) return false;
            for (uint32_t i = 0; i < CHUNK; i++) {
                uint64_t v;
                memcpy(&v, buf + i * 9, 8);
                const uint8_t m = buf[i * 9 + 8];
                g_planes[b][a + i] = g_check ? bcast(m) : v;
                ram[a + i] = m;
            }
        }
    }
    return true;
}

bool load(const std::string& path) {
    struct Work { FIL f; uint8_t buf[512 * 9]; };
    struct Guard {
        Work* w; bool open = false;
        ~Guard() { if (open) f_close(&w->f); if (w) Buffer::pfree(w); }
    } g{ (Work*)Buffer::palloc(sizeof(Work), Buffer::NEED_POINTER) };
    if (!g.w) return fail("no memory");
    FIL* const f = &g.w->f;
    uint8_t* const buf = g.w->buf;
    if (f_open(f, path.c_str(), FA_READ) != FR_OK) return fail("cannot open the file");
    g.open = true;
    const uint32_t size = (uint32_t)f_size(f);
    uint8_t h[32];
    if (size < BG_AT || !readAt(f, REGS_AT, h, sizeof h)) return fail("not a .256 file");

    const uint8_t port = h[28];
    const bool is48 = port & 0x20;                   // paging locked: a 48K game in 128K clothes
    const ArchIdx want = is48 ? A_48K : A_128K;
    if (Config::arch != want) Config::requestMachine(want, R_NONE);
    ESPectrum::resetForLoad();                       // ends a running .256 too (stop())
#if HOST_BUILD
    g_check = getenv("PICOSPECCY_S256CHECK") != nullptr;
#endif

    s_st = (State*)Buffer::palloc(sizeof(State), Buffer::NEED_POINTER);
    if (!s_st) return fail("no memory");
    memset(s_st, 0, sizeof(State));
    g_dirty = s_st->dirty;
    repaintAll();
    State& s = *s_st;
    if (!loadBanks(f, buf, is48)) return fail("no memory for the planes, or the file is cut");

    // Colour settings: the CFG's, else the core's defaults.
    const bool cfg = h[31] & MIX_PRESENT;
    s.up = cfg ? h[29] : 0x40;
    s.down = cfg ? h[30] : 0;
    s.flags = cfg ? h[31] : 0;
    uint8_t rul[72] = {}, bgx[8] = {}, grx[4] = {};
    if (size >= RUL_AT + 72) readAt(f, RUL_AT, rul, sizeof rul);
    if (size >= GRX_AT) readAt(f, BGX_AT, bgx, 8);
    if (size >= RUL_AT) readAt(f, GRX_AT, grx, 4);
    const bool rulOk = !memcmp(rul, "RUL1", 4) && rul[4] == 1;
    const bool bgxOk = !memcmp(bgx, "BGX1", 4);
    s.dos = rulOk && (rul[5] & RUL_DOS);
    g_monoArith = rulOk && (rul[5] & RUL_MONO) && !g_check;

    unsigned masterOps = 0;
    for (int i = 0; rulOk && i < rul[6] && i < 8; i++) {
        const uint8_t* q = rul + 8 + i * 8;          // first page, last, opcode, mask, flags, XOR
        if (!(q[4] & 1)) continue;
        if (q[4] & 4) { masterOps++; continue; }
        s.rules.rule[s.rules.n++] = { q[0], q[1], q[2], q[3], (uint8_t)((q[4] >> 1) & 1), q[5] };
    }
    if (g_check) { s.rules.n = 1; s.rules.rule[0] = { 0x40, 0xFF, 0, 0, 0, 0 }; }   // every read a ruled one
    if (s.rules.n) g_rules = &s.rules;

    // Backgrounds: B00 after the registers, up to three more and the scene rules in BGX1.
    // Blank ones are files' padding or "no background": no memory for them, nothing to read.
    for (int k = 0; k < (bgxOk ? 4 : 1); k++) {
        const uint32_t at = k ? BGX_AT + 8 + (k - 1) * BG_SIZE : BG_AT;
        if (size < at + BG_SIZE) break;
        s.bgs[k] = (uint8_t*)Buffer::palloc(BG_SIZE, Buffer::NEED_POINTER | Buffer::PREFER_PSRAM);
        if (!s.bgs[k]) return fail("no memory");
        bool blank = true;
        for (uint32_t i = 0; i < BG_SIZE; i += 4096) {
            if (!readAt(f, at + i, buf, 4096)) return fail("read error");
            memcpy(s.bgs[k] + i, buf, 4096);
            for (int b = 0; blank && b < 4096; b++) blank = !buf[b];
        }
        if (blank) { Buffer::pfree(s.bgs[k]); s.bgs[k] = nullptr; }
    }
    s.bg = s.bgs[0];
    if (bgxOk && size >= GRX_AT) {
        s.bgDefault = bgx[6];
        s.bgRuleN = bgx[5] < 8 ? bgx[5] : 8;
        if (!readAt(f, GRX_AT - 8 * 64, buf, 8 * 64)) return fail("read error");
        for (int i = 0; i < s.bgRuleN; i++) {
            const uint8_t* q = buf + i * 64;
            s.bgRules[i].bg = q[0];
            for (int k = 0; k < 2; k++) {            // 17-bit RAM address, op and width, mask, value
                const uint8_t* e = q + 2 + k * 16;
                BgPred& p = s.bgRules[i].p[k];
                p.off = w16(e) & 0x3FFF;
                p.bank = (uint8_t)((e[1] >> 6) | (e[2] & 1) << 2);
                p.op = e[3] >> 4;
                p.n = e[3] & 15;
                if (p.n > 4) p.n = 4;
                if (p.off + p.n > 0x4000) p.n = (uint8_t)(0x4000 - p.off);
                memcpy(&p.mask, e + 4, 4);
                memcpy(&p.want, e + 8, 4);
                p.want &= p.mask;
            }
        }
    }

    const bool font = !memcmp(grx, "GRX1", 4) && !g_check;
    if (font) {
        uint64_t* w = (uint64_t*)Buffer::palloc(768 * 8, Buffer::NEED_POINTER | Buffer::PREFER_PSRAM);
        if (!w) return fail("no memory");
        g_font = w;
        g_fontRom = is48 ? 0 : 1;
        for (int i = 0; i < 2; i++) {
            if (!readAt(f, GRX_AT + 4 + i * 3072, buf, 3072)) return fail("read error");
            memcpy((uint8_t*)w + i * 3072, buf, 3072);
        }
    }

    // Registers, in the order of the core's load port.
    Z80::setRegAF((uint16_t)(h[1] << 8 | h[0]));
    Z80::setRegAFx((uint16_t)(h[3] << 8 | h[2]));
    Z80::setRegI(h[4]); Z80::setRegR(h[5]);
    Z80::setRegSP(w16(h + 6)); Z80::setRegPC(w16(h + 8));
    Z80::setRegBC(w16(h + 10)); Z80::setRegDE(w16(h + 12)); Z80::setRegHL(w16(h + 14));
    Z80::setRegIX(w16(h + 16));
    Z80::setRegBCx(w16(h + 18)); Z80::setRegDEx(w16(h + 20)); Z80::setRegHLx(w16(h + 22));
    Z80::setRegIY(w16(h + 24));
    Z80::setIM((Z80::IntMode)(h[26] & 3));
    Z80::setIFF1(h[26] & 4); Z80::setIFF2(h[26] & 8);
    VIDEO::borderColor = h[27] & 7;
    VIDEO::brd = VIDEO::border32[VIDEO::borderColor];

    // Paging. The format was made for a machine whose only ROM is the 48K one.
    MemESP::page0ram = 0;
    MemESP::pagingLock = is48 ? 1 : 0;
    MemESP::bankLatch = is48 ? 0 : port & 7;
    MemESP::videoLatch = is48 ? 0 : (port >> 3) & 1;
    MemESP::romLatch = MemESP::romInUse = is48 ? 0 : 1;
    MemESP::recoverPage0();
    MemESP::plug16(3, MemESP::ram[MemESP::bankLatch].sync(3), !is48 && (MemESP::bankLatch & 1));
    VIDEO::grmem = MemESP::ram[MemESP::videoLatch ? 7 : 5].direct();

    uint8_t ay[21];
    if (size >= AYS_AT + sizeof ay && readAt(f, AYS_AT, ay, sizeof ay) && !memcmp(ay, "AYS1", 4) && chips[0]) {
        for (int i = 0; i < 16; i++) { chips[0]->selectRegister(i); chips[0]->setRegisterData(ay[5 + i]); }
        chips[0]->selectRegister(ay[4] & 15);
    }

    hotLoad();
    cpuReset();
    bgSelect();
    active = true;
    Debug::log("[S256] %s: %s, %s render, %s arithmetic, mix %u/%u flags %02X, background %d of %d, %d scene rules, ROM font %d, read windows %d%s",
               path.c_str(), is48 ? "48K" : "128K", s.dos ? "DOS" : "EmuZWin",
               g_monoArith ? "mono" : "plane", s.up, s.down, s.flags, s.bgNow, bgxOk ? bgx[4] : 1, s.bgRuleN, font, s.rules.n,
               g_check ? ", SELF-CHECK" : "");
    if (VIDEO::gigascreen_enabled || Config::timex_video)
        OSD::notify(VIDEO::gigascreen_enabled ? " Spec256: turn Gigascreen off for the colours "
                                              : " Spec256: Timex video on, colours may be missing ", LEVEL_INFO, 4000);
    if (rulOk && (masterOps || rul[7] || (rul[5] & 0x30)))
        Debug::log("[S256] not done: master opcodes %u, flags %02X, ZX-Poly %u", masterOps, rul[5], rul[7]);
    return true;
}

} // namespace Spec256
#endif // FLASH_16MB
