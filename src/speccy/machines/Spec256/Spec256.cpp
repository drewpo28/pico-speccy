// Spec256: the .256 loader and the line renderer (Spec256.h). The planes' CPU is Spec256Cpu.cpp.
#include "Spec256.h"
#if FLASH_16MB
#include "Spec256Int.h"
#include "Spec256Palette.h"
#include <string.h>
#include <stdlib.h>
#include <strings.h>
#include "pico/time.h"
#if !HOST_BUILD
#include "hardware/sync.h"
#endif
#include "fatfs/ff.h"
#include "app/Buffer.h"
#include "app/Config.h"
#include "app/Debug.h"
#include "app/ESPectrum.h"
#include "app/SnapPack.h"
#include "speccy/core/MemESP.h"
#include "speccy/core/PssIo.h"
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
const uint64_t* g_rom[2];
uint16_t g_romFrom = 0x4000;
bool g_romHoles = false;

// ── two files, one extension ─────────────────────────────────────────────────────────────
// MiSTer: SPEC256_MISTER tools/README.md, "The .256 format".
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
// Karabas Go: karabas-go-tools spec256/README.md, "The .256 file"; the core's docs/SIMD.md section 7
// and video/vga_spec256.vhd for the meaning.
enum : uint32_t {
    K_PLANES_AT = 49152,            // after the RAM of banks 5, 2, 0; theirs, 128 KB each
    K_REGS_AT = K_PLANES_AT * 9,    // the same 28 bytes
    K_EXT_AT = K_REGS_AT + 28,      // 'K256', version, K_*, mixing, backgrounds ...; absent in old files
    K_PAL_AT = K_EXT_AT + 16,       // 256 x RGB
    K_CFG_RULES_AT = K_PAL_AT + 768,// 16 x background, address, value
    K_TAIL_AT = K_CFG_RULES_AT + 64,// ROM 1 planes, ROM 0 planes, backgrounds, 128K block, rules, windows
    K_X128_SIZE = 8 + 5 * 147456,
    ROM_PLANES = 16384 * 8,
};
enum { K_ROM1 = 1, K_PAPER0_INKFF = 2, K_HIDE_SAME = 4, K_BK_OVER_FF = 8, K_ROM0 = 16, K_128 = 32, K_RULES = 64, K_WINDOWS = 128 };
enum { RUL_DOS = 1, RUL_MONO = 2 };
enum { MIX_BRIGHT = 1, MIX_UP_PAPER = 2, MIX_BK_OVER_FF = 8, MIX_PRESENT = 0x80 };

enum { SLOTS = 222, NO_SLOT = 0 };  // 0 = the ZX black, never one of ours

// Scene rules: probes of RAM, and for each rule a picture and the set of probes it needs.
struct BgPred { uint32_t mask, want; uint16_t off; uint8_t bank, op, n; };   // op 0 = always true
struct BgRule { uint16_t need; uint8_t bg; };
enum { BG_MAX = 16, BG_TOP_BANK = 8, BG_HOLD = 0xFD, BG_NONE = 0xFE, BG_KEEP = 0xFF };

struct State {
    uint8_t plain[256];             // palette index -> hardware slot, NO_SLOT = not met yet
    uint8_t mixed[16][256];         // the same averaged with an attribute colour
    uint32_t rgb[SLOTS];            // what each dealt slot shows
    int used;
    bool full;
    uint8_t up, down, flags;        // UpColorsMixed, DownColorsMixed, MIX_*
    bool dos;
    bool poly, paper0, hideSame;    // the Karabas core's drawing (ZX-Poly's rules), Paper00InkFF, HideSameInkPaper
    uint32_t* pal;                  // the file's own palette; nullptr = the standard one
    uint8_t mixedZx[16][16];        // two attribute colours averaged
    const uint8_t* bg;              // nullptr = none
    uint8_t* bgs[BG_MAX];           // the game's backgrounds; nullptr = absent or blank
    uint8_t bgNow, bgDefault, bgRuleN;
    BgPred bgPreds[16];
    BgRule bgRules[16];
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
static uint32_t rgbOf(uint8_t i) { return s_st->pal ? s_st->pal[i] : kSpec256Palette[i]; }
static uint32_t rgbZx(uint8_t c) {                   // as the attribute colours mix: BF / FF a channel
    const uint32_t lvl = (c & 8) ? 0xFF : 0xBF;
    return (((c & 2) ? lvl : 0) << 16) | (((c & 4) ? lvl : 0) << 8) | ((c & 1) ? lvl : 0);
}
static uint32_t rgbMean(uint32_t a, uint32_t b) { return (a & b) + (((a ^ b) & 0xFEFEFE) >> 1); }
static __attribute__((noinline)) uint8_t plainNew(uint8_t i) {
    return s_st->plain[i] = slotFor(rgbOf(i));
}
static __attribute__((noinline)) uint8_t mixedNew(uint8_t i, uint8_t ink) {
    return s_st->mixed[ink][i] = slotFor(rgbMean(rgbOf(i), rgbZx(ink)));
}
static __attribute__((noinline)) uint8_t mixedZxNew(uint8_t a, uint8_t b) {
    return s_st->mixedZx[a][b] = slotFor(rgbMean(rgbZx(a), rgbZx(b)));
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

// The same by the rules of the Karabas Go core (video/vga_spec256.vhd, Auto mode), which are ZX-Poly's:
// colour 0 / 0xFF may mean the PAPER / INK of the attribute, a cell with INK = PAPER hides what is drawn
// in it, mixing is with the Spectrum's own pixel. Its DOS games are drawn by renderCells.
S256_HOT static void renderCellsPoly(uint32_t* dst, uint32_t line, uint32_t cells) {
    const State& s = *s_st;
    const uint64_t* pl = g_planes[MemESP::videoLatch ? 7 : 5] + VIDEO::offBmp[line];
    const uint8_t* bm = VIDEO::grmem + VIDEO::offBmp[line];
    const uint8_t* at = VIDEO::grmem + VIDEO::offAtt[line];
    const uint64_t* bg = s.bg ? (const uint64_t*)(s.bg + line * 256) : nullptr;
    const bool p00 = s.paper0, bkOverFF = s.flags & MIX_BK_OVER_FF;
    const unsigned mixLo = 256u - s.up, mixHi = s.down;
    while (cells) {
        const int col = __builtin_ctz(cells);
        cells &= cells - 1;
        const uint8_t att = at[col], bright = (att & 0x40) >> 3;
        const bool inv = att & VIDEO::flashing, hide = s.hideSame && (att & 7) == ((att >> 3) & 7);
        const uint8_t c0 = (att & 7) | bright, c1 = ((att >> 3) & 7) | bright;
        const uint8_t ink = inv ? c1 : c0, paper = inv ? c0 : c1;
        const uint64_t planes = pl[col], px = planes ? transpose(planes) : 0;
        const uint8_t bits = bm[col];
        const bool bgAll = bg && (inv || hide);      // everything but Paper00InkFF's two colours
        const bool bgFF = bg && !p00 && bkOverFF && (att & 7) != 7;
        uint64_t b = 0;
        if (bgAll || (bg && !p00 && (zeroBytes(px) || (bgFF && zeroBytes(~px))))) b = bg[col];
        uint8_t v[8];
        for (int x = 0; x < 8; x++) {
            const uint8_t i = (uint8_t)(px >> (56 - 8 * x));
            const uint8_t own = ((bits >> (7 - x)) & 1) ? ink : paper;
            const bool mix = i >= mixLo || i < mixHi;
            int zx = -1;                             // an attribute colour instead of the palette's
            if (p00 && i == 0) zx = paper;
            else if (p00 && i == 0xFF) zx = ink;
            else if (bgAll || (bg && !p00 && i == 0) || (bgFF && i == 0xFF)) {
                v[x] = plainSlot((uint8_t)(b >> (8 * x)));
                continue;
            }
            if (hide && !bg) zx = ink;
            if (zx < 0) v[x] = mix ? mixedSlot(i, own) : plainSlot(i);
            else if (!mix || zx == own) v[x] = (uint8_t)zx;
            else { const uint8_t m = s.mixedZx[zx][own]; v[x] = m ? m : mixedZxNew((uint8_t)zx, own); }
        }
        dst[col * 2]     = (uint32_t)v[2] | v[3] << 8 | v[0] << 16 | (uint32_t)v[1] << 24;
        dst[col * 2 + 1] = (uint32_t)v[6] | v[7] << 8 | v[4] << 16 | (uint32_t)v[5] << 24;
    }
}
S256_INLINE void paint(uint32_t* dst, uint32_t line, uint32_t cells) {
    if (s_st->poly) renderCellsPoly(dst, line, cells); else renderCells(dst, line, cells);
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
        paint(dst, line, cells);
        paint(full, line, 0xFFFFFFFFu);
        painted += __builtin_popcount(cells); lines++;
        if (memcmp(full, dst, sizeof full) && bad++ < 20) Debug::log("[S256] DRAW line %u differs, frame %u", line, s.frame);
        if (lines % (192 * 250) == 0)
            Debug::log("[S256] DRAW %u lines, %u bad, %u%% of the cells painted", lines, bad, (unsigned)((uint64_t)painted * 100 / (lines * 32ull)));
        return;
    }
#endif
    if (((line ^ s.frame) & 15) == 0) cells = 0xFFFFFFFFu;
    if (cells) paint(dst, line, cells);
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
    const uint8_t* ram = MemESP::ram[q.bank == BG_TOP_BANK ? MemESP::bankLatch & 7 : q.bank].direct();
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
// Timex modes and ULA+ are not for these games (48K / 128K programs of their time), but a stray
// OUT can switch one on (Mad Mix 2 does): the picture turns to garbage, and ULA+ writes its palette over
// our slots. Dropped here, ahead of VIDEO::EndFrame, which is where either takes effect.
void dropModes() {
    if (VIDEO::timex_mode) {
#if HOST_BUILD
        Debug::log("[S256] Timex mode %d dropped, port FF = %02X", VIDEO::timex_mode, VIDEO::timex_port_ff);
#endif
        VIDEO::timex_mode = 0;
        VIDEO::timexHiresRequest(false);
    }
    if (VIDEO::ulaplus_enabled) {
#if HOST_BUILD
        Debug::log("[S256] ULA+ dropped");
#endif
        VIDEO::ulaplus_enabled = VIDEO::ulaplus_palette_dirty = VIDEO::ulaplus_alubytes_dirty = false;
        VIDEO::updateBorderBrd();
        VIDEO::brdChange = true;
    }
}

// The first rule that hits wins (MiSTer bg_rule_hit, sampled when the picture ends; Karabas bg_rules.vhd).
void bgSelect() {
    State& s = *s_st;
    uint8_t want = s.bgDefault;
    if (s.bgRuleN) {
        uint32_t holds = 0;
        for (int i = 0; i < 16; i++) if (bgTest(s.bgPreds[i])) holds |= 1u << i;
        for (int i = 0; i < s.bgRuleN; i++)
            if (s.bgRules[i].bg != BG_KEEP && !(s.bgRules[i].need & ~holds)) { want = s.bgRules[i].bg; break; }
    }
    // BG_KEEP in a rule is "no rule"; a rule that keeps the picture has BG_HOLD
    if (want == BG_KEEP || want == BG_HOLD || want == s.bgNow) return;
#if HOST_BUILD
    Debug::log("[S256] background %d -> %d%s, frame %u", s.bgNow, want, want >= BG_MAX || !s.bgs[want] ? " (none)" : "", s.frame);
#endif
    s.bgNow = want;
    const uint8_t* const bg = want >= BG_MAX ? nullptr : s.bgs[want];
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
        if (s_st->pal) Buffer::pfree(s_st->pal);
        Buffer::pfree(s_st);
    }
    for (auto& p : g_rom) { if (p) Buffer::pfree((void*)p); p = nullptr; }
    g_romFrom = 0x4000; g_romHoles = false;
    s_st = nullptr; g_dirty = nullptr; g_rules = nullptr;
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

static void* psram(uint32_t n) { return Buffer::palloc(n, Buffer::NEED_POINTER | Buffer::PREFER_PSRAM); }

// The loaders return what went wrong, nullptr = all well. `buf` is the caller's WORK bytes.
enum { WORK = 512 * 9 };
static const char* const ERR_MEM = "no memory";
static const char* const ERR_READ = "read error, or the file is cut";

static const char* readInto(FIL* f, uint8_t* buf, uint32_t at, uint8_t* dst, uint32_t n) {
    while (n) {                                      // by way of SRAM: no SD read straight into PSRAM
        const uint32_t k = n < 4096 ? n : 4096;
        if (!readAt(f, at, buf, k)) return ERR_READ;
        memcpy(dst, buf, k);
        at += k; dst += k; n -= k;
    }
    return nullptr;
}
static const char* loadBackground(FIL* f, uint8_t* buf, int no, uint32_t at) {
    uint8_t*& bg = s_st->bgs[no];
    if (!(bg = (uint8_t*)psram(BG_SIZE))) return ERR_MEM;
    return readInto(f, buf, at, bg, BG_SIZE);
}

static const char* loadMister(FIL* f, uint8_t* buf, uint32_t size, const uint8_t* h, bool is48) {
    State& s = *s_st;
    constexpr uint32_t CHUNK = 512;                  // addresses a read
    for (int b = 0; b < 8; b++) {
        if (is48 && b != 5 && b != 2 && b != 0) continue;
        g_planes[b] = (uint64_t*)psram(16384 * 8);
        uint8_t* ram = MemESP::ram[b].direct();
        if (!g_planes[b] || !ram) return ERR_MEM;
        for (uint32_t a = 0; a < 16384; a += CHUNK) {
            if (!readAt(f, b * BANK_BYTES + a * 9, buf, CHUNK * 9)) return ERR_READ;
            for (uint32_t i = 0; i < CHUNK; i++) {
                memcpy(&g_planes[b][a + i], buf + i * 9, 8);
                ram[a + i] = buf[i * 9 + 8];
            }
        }
    }

    // Colour settings: the CFG's, else the core's defaults.
    const bool cfg = h[31] & MIX_PRESENT;
    s.up = cfg ? h[29] : 0x40;
    s.down = cfg ? h[30] : 0;
    s.flags = cfg ? h[31] : 0;
    uint8_t rul[72] = {}, bgx[8] = {}, grx[4] = {}, ay[21];
    if (size >= RUL_AT + 72) readAt(f, RUL_AT, rul, sizeof rul);
    if (size >= GRX_AT) readAt(f, BGX_AT, bgx, 8);
    if (size >= RUL_AT) readAt(f, GRX_AT, grx, 4);
    const bool rulOk = !memcmp(rul, "RUL1", 4) && rul[4] == 1;
    const bool bgxOk = !memcmp(bgx, "BGX1", 4);
    s.dos = rulOk && (rul[5] & RUL_DOS);
    g_monoArith = rulOk && (rul[5] & RUL_MONO);

    unsigned masterOps = 0;
    for (int i = 0; rulOk && i < rul[6] && i < 8; i++) {
        const uint8_t* q = rul + 8 + i * 8;          // first page, last, opcode, mask, flags, XOR
        if (!(q[4] & 1)) continue;
        if (q[4] & 4) { masterOps++; continue; }
        s.rules.rule[s.rules.n++] = { q[0], q[1], q[2], q[3], (uint8_t)((q[4] >> 1) & 1), q[5] };
    }
    if (rulOk && (masterOps || rul[7] || (rul[5] & 0x30)))
        Debug::log("[S256] not done: master opcodes %u, flags %02X, ZX-Poly %u", masterOps, rul[5], rul[7]);

    // Backgrounds: B00 after the registers, up to three more and the scene rules in BGX1.
    // Blank ones are files' padding or "no background": no memory for them, nothing to read.
    for (int k = 0; k < (bgxOk ? 4 : 1); k++) {
        const uint32_t at = k ? BGX_AT + 8 + (k - 1) * BG_SIZE : BG_AT;
        if (size < at + BG_SIZE) break;
        if (const char* e = loadBackground(f, buf, k, at)) return e;
        const uint32_t* w = (const uint32_t*)s.bgs[k];
        uint32_t i = 0;
        while (i < BG_SIZE / 4 && !w[i]) i++;
        if (i == BG_SIZE / 4) { Buffer::pfree(s.bgs[k]); s.bgs[k] = nullptr; }
    }
    auto bgNo = [](uint8_t n) -> uint8_t { return n < 4 ? n : n == 4 ? BG_NONE : BG_HOLD; };
    if (bgxOk && size >= GRX_AT) {
        s.bgDefault = bgNo(bgx[6]);
        s.bgRuleN = bgx[5] < 8 ? bgx[5] : 8;
        if (!readAt(f, GRX_AT - 8 * 64, buf, 8 * 64)) return ERR_READ;
        for (int i = 0; i < s.bgRuleN; i++) {
            const uint8_t* q = buf + i * 64;
            s.bgRules[i] = { (uint16_t)(3u << (i * 2)), bgNo(q[0]) };
            for (int k = 0; k < 2; k++) {            // 17-bit RAM address, op and width, mask, value
                const uint8_t* e = q + 2 + k * 16;
                BgPred& p = s.bgPreds[i * 2 + k];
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

    if (!memcmp(grx, "GRX1", 4)) {
        uint64_t* w = (uint64_t*)psram(768 * 8);
        if (!w) return ERR_MEM;
        g_rom[is48 ? 0 : 1] = w;
        g_romFrom = 0x3D00;
        if (const char* e = readInto(f, buf, GRX_AT + 4, (uint8_t*)w, 768 * 8)) return e;
    }
    if (size >= AYS_AT + sizeof ay && readAt(f, AYS_AT, ay, sizeof ay) && !memcmp(ay, "AYS1", 4) && chips[0]) {
        for (int i = 0; i < 16; i++) { chips[0]->selectRegister(i); chips[0]->setRegisterData(ay[5 + i]); }
        chips[0]->selectRegister(ay[4] & 15);
    }
    return nullptr;
}

// `x` = the 16 bytes of the extension's header, zeros for a file without one.
static const char* loadKarabas(FIL* f, uint8_t* buf, const uint8_t* x, uint32_t x128At) {
    State& s = *s_st;
    const bool ext = x[0], is48 = !x128At;
    const uint8_t fl = ext ? x[5] : K_PAPER0_INKFF | K_HIDE_SAME;
    auto bank = [&](int b, uint32_t ramAt, uint32_t planesAt) -> const char* {
        uint8_t* ram = MemESP::ram[b].direct();
        g_planes[b] = (uint64_t*)psram(16384 * 8);
        if (!g_planes[b] || !ram) return ERR_MEM;
        const char* e = readInto(f, buf, ramAt, ram, 16384);
        return e ? e : readInto(f, buf, planesAt, (uint8_t*)g_planes[b], 16384 * 8);
    };
    static const uint8_t first[3] = { 5, 2, 0 }, rest[5] = { 1, 3, 4, 6, 7 };
    for (int i = 0; i < 3; i++)
        if (const char* e = bank(first[i], i * 16384u, K_PLANES_AT + i * 131072u)) return e;
    for (int i = 0; !is48 && i < 5; i++)
        if (const char* e = bank(rest[i], x128At + 8 + i * 147456u, x128At + 8 + i * 147456u + 16384)) return e;

    s.poly = true;
    s.paper0 = fl & K_PAPER0_INKFF;
    s.hideSame = fl & K_HIDE_SAME;
    s.flags = (fl & K_BK_OVER_FF) ? MIX_BK_OVER_FF : 0;
    s.up = ext ? x[6] : 0x40;
    s.down = x[7];
    s.rules.noIndex = true;
    s.bgDefault = BG_KEEP;
    s.bgNow = BG_NONE;
    if (!ext) return nullptr;
    memcpy(s.rules.table, x + 13, 3);

    if (!(s.pal = (uint32_t*)psram(256 * 4))) return ERR_MEM;
    if (!readAt(f, K_PAL_AT, buf, 768 + 64)) return ERR_READ;
    for (int i = 0; i < 256; i++) s.pal[i] = (uint32_t)buf[i * 3] << 16 | buf[i * 3 + 1] << 8 | buf[i * 3 + 2];

    auto pred = [&](int n, const uint8_t* a, uint8_t mask, uint8_t want, bool less) {
        const uint16_t at = w16(a);
        BgPred& p = s.bgPreds[n];
        p = { mask, want, (uint16_t)(at & 0x3FFF),
              (uint8_t)(at < 0x8000 ? 5 : at < 0xC000 ? 2 : BG_TOP_BANK), (uint8_t)(less ? 3 : 1), 1 };
        if (at < 0x4000) p.op = 5;                   // not RAM: never holds
    };
    uint8_t start = x[10] == 0xFF ? (uint8_t)BG_NONE : x[10];
    s.bgRuleN = 16;
    for (int i = 0; i < 16; i++) {                   // the rules of a .CFG: one byte = a value
        const uint8_t* q = buf + 768 + i * 4;
        pred(i, q + 1, 0xFF, q[3], false);
        s.bgRules[i] = { (uint16_t)(1u << i), q[0] };
    }

    uint32_t at = K_TAIL_AT;
    if ((fl & K_ROM1)) {
        g_romFrom = 0; g_romHoles = true;
        for (int i = 0; i < ((fl & K_ROM0) ? 2 : 1); i++, at += ROM_PLANES) {
            const int no = is48 ? i : 1 - i;         // ROM 1 first; a 48K machine has only that one
            if (is48 && i) continue;
            uint64_t* w = (uint64_t*)psram(ROM_PLANES);
            if (!w) return ERR_MEM;
            g_rom[no] = w;
            if (const char* e = readInto(f, buf, at, (uint8_t*)w, ROM_PLANES)) return e;
        }
    }
    for (int i = 0; i < x[8]; i++, at += BG_SIZE) {
        if (i >= BG_MAX) continue;
        if (const char* e = loadBackground(f, buf, i, at)) return e;
    }
    if (!is48) at += K_X128_SIZE;
    if (fl & K_RULES) {
        if (!readAt(f, at, buf, 160)) return ERR_READ;
        s.dos = buf[0] & 1;
        g_monoArith = buf[0] & 2;
        s.poly = !s.dos;
        s.bgDefault = buf[1];
        for (int i = 0; i < 16; i++) {
            const uint8_t* c = buf + 4 + i * 4;
            pred(i, c, c[2], c[3], (w16(buf + 68) >> i) & 1);
            s.bgRules[i] = { w16(buf + 73 + i * 4), buf[72 + i * 4] };
        }
        start = buf[153];
        at += 160;
    }
    if (fl & K_WINDOWS) {
        if (!readAt(f, at, buf, 64)) return ERR_READ;
        s.rules.n = buf[0] < 8 ? buf[0] : 8;
        for (int i = 0; i < s.rules.n; i++) {
            const uint8_t* q = buf + 8 + i * 6;
            s.rules.rule[i] = { q[0], q[1], q[2], q[3], (uint8_t)(q[4] & 1), q[5] };
        }
    }
    s.bgNow = start;
    return nullptr;
}

// ── a game as its author left it: NAME.SNA + .GFX, .GF0-.GF7, .GFA, .GFB, .CFG, .PAL, .B00-.B15 ──
// What the converter of Karabas Go makes of these files (spec256/README.md, spec256.py), done at load
// time: the same colours, the same knowledge about single games.
struct DosTest { uint16_t at; uint8_t n, op; uint32_t want, mask; };       // op as BgPred's; n = 0: always true
struct DosRule { uint8_t routine, bg; DosTest t[2]; };
static const DosRule kDosRules[] = {                 // SPEC256.EXE's background routines
    { 1, 1, {{ 0xCC02, 1, 1, 3, 0xFF }} },
    { 2, 1, {{ 0xCC1C, 2, 1, 0, 0xFFFF }} },
    { 3, 2, {{ 0xCBF4, 1, 3, 8, 0xFF }} },
    { 3, 0, {{ 0xCBF4, 1, 3, 20, 0xFF }} },
    { 4, 1, {{ 0x5800, 1, 1, 7, 0xFF }} },
    { 5, 1, {{ 0x5800, 1, 1, 7, 0xFF }} },
    { 5, 0, {{ 0xBEB2, 1, 3, 5, 0xFF }} },
    { 6, 2, {{ 0x5802, 1, 1, 0x47, 0xFF }} },
    { 6, BG_HOLD, {{ 0x5AE0, 1, 1, 7, 7 }} },
    { 6, 1, {{ 0x5AE0, 1, 1, 0x46, 0xFF }} },
    { 7, BG_NONE, {{ 0x4000, 4, 1, 0, ~0u }, { 0x4020, 4, 1, 0xF87CC007, ~0u }} },
    { 7, 3, {{ 0x4000, 4, 1, 0, ~0u }, { 0x4010, 2, 1, 0x4040, 0xFFFF }} },
    { 7, 0, {{ 0x4000, 4, 1, 0, ~0u }, { 0x4040, 2, 1, 0x02FF, 0xFFFF }} },
    { 7, BG_NONE, {{ 0x4000, 4, 1, 0, ~0u }} },
    { 7, 2, {{ 0x4000, 4, 1, 0xFC000000, ~0u }} },
};
static const struct { const char* name; uint8_t routine, bg; } kDosGames[] = {
    { "SABREW", 0, 0 }, { "JETPAC", 0, 0 }, { "PROFANAT", 0, 0 }, { "SOLOMONS", 0, 0 }, { "CYBERNOI", 0, 0 },
    { "PHANTIS1", 1, 0 }, { "ARMYMOV1", 2, 0 }, { "ARMYMOV2", 3, 1 }, { "GAMEOV1", 4, 0 }, { "GAMEOV2", 5, 1 },
    { "UNDERW", 6, 0 }, { "KNLORE", 7, 1 },
};
// Read windows: first page, last, opcode, mask, negate, XOR.
static const struct { const char* name; uint8_t q[6]; } kSetWindows[] = {
    { "KNLORE", { 0xF1, 0xF1 } }, { "KNLORE", { 0xF2, 0xFF, 0xA6, 0xFF, 1 } },
    { "SABREW", { 0xF0, 0xFF } }, { "UNDERW", { 0xF0, 0xFF } }, { "BUBBLER256", { 0xF9, 0xFF } },
    { "HEADOVERHEELS", { 0xB9, 0xB9 } }, { "HEADOVERHEELS", { 0x40, 0xFF, 0x0A, 0xEF } },
    { "SCOOBYDOO256", { 0xFC, 0xFC } }, { "SCOOBYDOO256", { 0x40, 0xFF, 0x0A, 0xEF } },
    { "MADMIX2FIM", { 0x5B, 0x5B } },
};
static const char* const kPalette00FF[] = { "BOOTY", "CYBERNOID_II256", "EAGLESNS", "RENE256" };

static std::string baseOf(const std::string& path) { return path.substr(0, path.size() - 4); }
// Opens a file and gives its size; 0 = not there or empty, and then it is closed.
static uint32_t openSide(FIL* f, const std::string& base, const char* ext) {
    FRESULT e = f_open(f, (base + ext).c_str(), FA_READ);
#if HOST_BUILD                                       // a file system that minds the case
    if (e != FR_OK) {
        std::string low = ext;
        for (char& c : low) if (c >= 'A' && c <= 'Z') c += 32;
        e = f_open(f, (base + low).c_str(), FA_READ);
    }
#endif
    if (e != FR_OK) return 0;
    const uint32_t n = (uint32_t)f_size(f);
    if (!n) f_close(f);
    return n;
}

// A state of EmuZWin (karabas-go-tools spec256/EZX.md): RAM, registers and chunks, the colours among them.
enum : uint32_t {
    Z_RAM = 4 + 2 * 16384,          // after 'Emuz' and the two ROMs: banks 0..7
    Z_LOCK = Z_RAM + 8 * 16384,     // 1 = a 48K machine
    Z_REGS = Z_LOCK + 1,            // AF BC DE HL IX IY AF' BC' DE' HL' PC SP I R . IFF1 IFF2 . IM ....
    Z_PAGES = Z_REGS + 35,          // ROM (2 = TR-DOS, 3 = IF1), bank at C000, screen 7, border
    Z_AY = Z_REGS + 43,             // #FFFD, 16 registers
    Z_CHUNKS = Z_AY + 17 + 4 + 30,  // name, length, data
    Z_BLOCK = 512 * 1024,           // what a packed block unpacks to at most
};
static inline uint32_t w32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

// UCL NRV2E with an 8-bit bit buffer (n2e_d.c). Gives the bytes written, 0 = broken data.
static uint32_t nrv2e(const uint8_t* in, const uint8_t* const inEnd, uint8_t* const out, uint32_t cap) {
    uint32_t bb = 0, off = 1, o = 0;
    bool cut = false;
    auto byte = [&]() -> uint32_t { if (in < inEnd) return *in++; cut = true; return 0; };
    auto bit = [&]() -> uint32_t {
        bb = (bb & 0x7F) ? bb * 2 : byte() * 2 + 1;
        return (bb >> 8) & 1;
    };
    for (;;) {
        while (bit()) {
            if (cut || o >= cap) return 0;
            out[o++] = (uint8_t)byte();
        }
        uint32_t m = 1, len;
        for (;;) {
            m = m * 2 + bit();
            if (cut || m > 0x2000000) return 0;
            if (bit()) break;
            m = (m - 1) * 2 + bit();
        }
        if (m == 2) len = bit();
        else {
            m = (m - 3) * 256 + byte();
            if (m == 0xFFFFFFFF) return cut || in != inEnd ? 0 : o;
            len = ~m & 1;
            off = (m >> 1) + 1;
        }
        if (len) len = 1 + bit();
        else if (bit()) len = 3 + bit();
        else {
            len = 1;
            do {
                len = len * 2 + bit();
                if (cut || len > cap) return 0;
            } while (!bit());
            len += 3;
        }
        len += (off > 0x500) + 1;
        if (cut || off > o || len > cap - o) return 0;
        for (; len; len--, o++) out[o] = out[o - off];
    }
}
// The whole state in one block (the caller frees it), n = its size. nullptr with a reason in `why`.
static uint8_t* readEzx(FIL* f, uint8_t* buf, uint32_t size, uint32_t& n, const char*& why) {
    why = "not an EmuZWin state";
    if (size < 8 || !readAt(f, 0, buf, 4)) return nullptr;
    const bool plain = !memcmp(buf, "Emuz", 4);
    if ((!plain && memcmp(buf, "EZX", 3)) || size > 8 * Z_BLOCK) return nullptr;
    uint8_t* const in = (uint8_t*)psram(size);
    if (!in) { why = ERR_MEM; return nullptr; }
    uint8_t* d = nullptr;
    if (const char* e = readInto(f, buf, 0, in, size)) why = e;
    else if (plain) { d = in; n = size; }
    else {
        uint32_t blocks = 0, at = 3;
        while (at + 4 <= size && w32(in + at) <= size - at - 4) { at += 4 + w32(in + at); blocks++; }
        if (at == size && blocks && blocks <= 8) {
            if (!(d = (uint8_t*)psram(blocks * Z_BLOCK))) why = ERR_MEM;
            n = 0;
            for (at = 3; d && at < size; at += 4 + w32(in + at)) {
                const uint8_t* q = in + at + 4;
                const uint32_t k = nrv2e(q, q + w32(in + at), d + n, Z_BLOCK);
                if (!k) { Buffer::pfree(d); d = nullptr; }
                n += k;
            }
        }
    }
    if (d != in) Buffer::pfree(in);
    if (d && (n < Z_CHUNKS || memcmp(d, "Emuz", 4))) { Buffer::pfree(d); d = nullptr; }
    if (d && d[Z_PAGES] > 1) { why = "the state was saved in TR-DOS or IF1"; Buffer::pfree(d); d = nullptr; }
    return d;
}

struct Set {                                         // the files of one game, or a state with the same in it
    FIL* f; uint8_t* buf;
    std::string base;                                // the path without the extension
    const uint8_t* ez; uint32_t ezN;                 // the unpacked state, nullptr = files
    const char* name = nullptr;
    uint8_t top = 0;                                 // the bank at C000
    const uint8_t* part = nullptr; uint32_t partN = 0;   // what open() found in the state

    bool is(const char* n) const {                   // no case, no spaces
        const char* a = name;
        for (;; a++, n++) {
            while (*a == ' ') a++;
            if ((*a >= 'a' && *a <= 'z' ? *a - 32 : *a) != *n) return false;
            if (!*n) return true;
        }
    }
    uint64_t& planes(uint16_t a) const { return g_planes[a < 0x8000 ? 5 : a < 0xC000 ? 2 : top][a & 0x3FFF]; }
    uint8_t& ram(uint16_t a) const { return MemESP::ram[a < 0x8000 ? 5 : a < 0xC000 ? 2 : top].direct()[a & 0x3FFF]; }

    // The data of a chunk that follow its number (which < 0: no number, or the lowest there is).
    bool chunk(const char* id, int numBytes, int which) {
        int best = 0x10000;
        part = nullptr;
        for (uint32_t at = Z_CHUNKS; at + 8 <= ezN; ) {
            const uint32_t n = w32(ez + at + 4);
            const uint8_t* q = ez + at + 8;
            if (n > ezN - at - 8) break;             // cut
            at += 8 + n;
            if (memcmp(q - 8, id, 4) || n <= (uint32_t)numBytes) continue;
            const int no = !numBytes ? 0 : numBytes == 1 ? q[0] : w16(q);
            if (which >= 0 ? no != which : no >= best) continue;
            best = no; part = q + numBytes; partN = n - numBytes;
        }
        return part;
    }
    uint32_t open(const char* ext) {                 // 0 = none, and nothing to close
        if (!ez) return openSide(f, base, ext);
        bool ok = false;
        if (!strcmp(ext, ".CFG")) ok = chunk("GFXC", 0, -1);
        else if (!strcmp(ext, ".PAL")) ok = chunk("GFXP", 2, -1);
        else if (!strcmp(ext, ".GFA")) ok = chunk("GFXM", 1, 16);
        else if (!strcmp(ext, ".GFB")) ok = chunk("GFXM", 1, 17);
        else if (!memcmp(ext, ".GF", 3)) ok = chunk("GFXM", 1, bankOf(ext[3] - '0'));
        else if (ext[1] == 'B' && chunk("GFXB", 2, (ext[2] - '0') * 10 + ext[3] - '0') && partN > 4) {
            const uint32_t px = (uint32_t)w16(part) * w16(part + 2);
            part += 4; partN -= 4;
            ok = px <= partN && (w16(part - 4) == 320 || w16(part - 4) == 256);
            partN = px;
        }
        return ok ? partN : 0;
    }
    // A 48K state may have been saved with another bank than 0 at C000.
    int bankOf(int b) const { return !b && ez[Z_LOCK] ? ez[Z_PAGES + 1] & 7 : b; }
    bool read(uint32_t at, void* dst, uint32_t n) const {
        if (!ez) return readAt(f, at, dst, n);
        if (at > partN || n > partN - at) return false;
        memcpy(dst, part + at, n);
        return true;
    }
    void close() { if (!ez) f_close(f); }
};
// GFX bytes (byte k = the colour of the pixel in bit k) into planes. Says whether there was any colour.
static const char* readColours(const Set& t, uint32_t at, uint64_t* dst, bool* any = nullptr) {
    uint64_t* const w = (uint64_t*)t.buf;
    uint64_t all = 0;
    for (int a = 0; a < 16384; a += 512, at += 4096) {
        if (!t.read(at, w, 4096)) return ERR_READ;
        for (int i = 0; i < 512; i++) { all |= w[i]; dst[a + i] = transpose(w[i]); }
    }
    if (any) *any = all != 0;
    return nullptr;
}
static const char* loadRomColours(const Set& t, int no) {
    uint64_t* w = (uint64_t*)psram(ROM_PLANES);
    bool any = false;
    const char* e = w ? readColours(t, 0, w, &any) : ERR_MEM;
    if (e || !any) { if (w) Buffer::pfree(w); return e; }
    g_rom[no] = w;
    g_romFrom = 0; g_romHoles = true;
    return nullptr;
}
// Colour 7 on PAPER pixels becomes 0: Bruce Lee's background shows there.
static void clearPaper7(uint64_t* pl, const uint8_t* mem) {
    for (int i = 0; i < 16384; i++) {
        if (!pl[i] || pl[i] == bcast(mem[i])) continue;
        uint64_t c = transpose(pl[i]);
        for (int k = 0; k < 8; k++)
            if (((c >> (8 * k)) & 255) == 7 && !((mem[i] >> k) & 1)) c &= ~(0xFFull << (8 * k));
        pl[i] = transpose(c);
    }
}
static void fixGame(const Set& t, bool is48) {
    static const uint8_t wrap[] = { 0xCB, 0x16, 0xCB, 0x0E, 0xCB, 0x1E, 0xCB, 0x06 };
    auto plain = [&](uint16_t a, int n) { for (; n--; a++) t.planes(a) = bcast(t.ram(a)); };
    if (t.is("CYBERNOID_II256")) {                   // RL (HL) / RRC (HL) for JR NC / SET 7,(HL): each plane's own Carry
        for (int i = 0; i < 8; i++) t.ram((uint16_t)((i < 4 ? 0x80C8 : 0x8136 - 4) + i)) = wrap[i];
        plain(0x80C8, 4); plain(0x8136, 4);
    } else if (t.is("MADMIX2FIM")) {                 // coloured entries of its mirror table
        plain(0x5B1C, 4); plain(0x5B3C, 2);
    } else if (t.is("JETPAC")) {                     // the rocket takes the INK: C0 + brightness
        for (uint32_t a = 0x7C65; a <= 0x7E08; a++) {
            uint64_t& w = t.planes((uint16_t)a);
            uint64_t c = transpose(w), v = 0;
            for (int k = 0; k < 64; k += 8) {
                const uint8_t i = (uint8_t)(c >> k);
                if (!i) continue;
                const uint32_t p = rgbOf(i);
                uint32_t y = (7 * (299 * (p >> 16 & 255) + 587 * (p >> 8 & 255) + 114 * (p & 255)) + 127500) / 255000;
                v |= (uint64_t)(0xC0 | (y < 1 ? 1 : y > 7 ? 7 : y)) << k;
            }
            w = transpose(v);
        }
    } else if (t.is("BRUCELEE256")) {
        for (int b = 0; b < 8; b++) if (g_planes[b]) clearPaper7(g_planes[b], MemESP::ram[b].direct());
        const int no = is48 ? 0 : 1;                 // the 48K ROM
        if (g_rom[no]) clearPaper7((uint64_t*)g_rom[no], MemESP::rom[no].direct());
    }
}
static void addRule(int bg, int from, int n) {       // bg while the probes from .. from + n - 1 hold
    State& s = *s_st;
    s.bgRules[s.bgRuleN++] = { (uint16_t)(((1u << n) - 1) << from), (uint8_t)bg };
}
static void setProbe(int no, const DosTest& q) {
    s_st->bgPreds[no] = { q.mask, q.want, (uint16_t)(q.at & 0x3FFF),
                          (uint8_t)(q.at < 0x8000 ? 5 : q.at < 0xC000 ? 2 : BG_TOP_BANK), q.op, q.n };
}
// "key=value" lines and "NN: address=VVh" scene rules. Gives Paper00InkFF, -1 = not said.
static int readCfg(const Set& t, uint32_t n) {
    State& s = *s_st;
    if (n > 4095) n = 4095;
    if (!t.read(0, t.buf, n)) return -1;
    t.buf[n] = 0;
    int paper0 = -1;
    for (char* p = (char*)t.buf; *p; ) {
        char* const line = p;
        while (*p && *p != '\n') p++;
        if (*p) *p++ = 0;
        char* eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        auto key = [&](const char* k) { const char* q = strstr(line, k); return q && !q[strlen(k)]; };
        if (char* colon = strchr(line, ':')) {
            char* e;
            uint32_t v = strtoul(eq + 1, &e, 16);
            if (*e != 'h' && *e != 'H') v = strtoul(eq + 1, nullptr, 10);
            const uint32_t bg = strtoul(line, nullptr, 10), at = strtoul(colon + 1, nullptr, 10);
            if (s.bgRuleN >= 16 || bg >= BG_MAX || at < 0x4000 || at > 0xFFFF) continue;
            setProbe(s.bgRuleN, { (uint16_t)at, 1, 1, v & 255, 0xFF });
            addRule(bg, s.bgRuleN, 1);
            continue;
        }
        const int v = atoi(eq + 1);
        if (key("Paper00InkFF")) paper0 = v != 0;
        else if (key("HideSameInkPaper")) s.hideSame = v;
        else if (key("BkOverFF")) s.flags = v ? MIX_BK_OVER_FF : 0;
        else if (key("UpColorsMixed")) s.up = (uint8_t)v;
        else if (key("DownColorsMixed")) s.down = (uint8_t)v;
    }
    return paper0;
}

// `sna` is the open snapshot, of `size` bytes; h gets the registers in the order of the .256 files.
static const char* loadSet(Set& t, FIL* sna, uint32_t size, uint8_t* h, uint8_t& port, bool is48) {
    State& s = *s_st;
    if (const uint8_t* z = t.ez) {
        static const uint8_t order[] = { 0, 1, 12, 13, 24, 25, 22, 23, 20, 21, 2, 3, 4, 5, 6, 7, 8, 9, 14, 15, 16, 17, 18, 19, 10, 11 };
        const uint8_t* q = z + Z_REGS;
        for (int i = 0; i < 26; i++) h[i] = q[order[i]];
        h[26] = (q[30] & 3) | (q[27] ? 4 : 0) | (q[28] ? 8 : 0);
        h[27] = z[Z_PAGES + 3];
        if (!is48) port = (z[Z_PAGES + 1] & 7) | (z[Z_PAGES + 2] ? 8 : 0) | (z[Z_PAGES] ? 0x10 : 0);
        if (chips[0]) {
            for (int i = 0; i < 16; i++) { chips[0]->selectRegister(i); chips[0]->setRegisterData(z[Z_AY + 1 + i]); }
            chips[0]->selectRegister(z[Z_AY] & 15);
        }
    } else {
        uint8_t q[27], x[4] = {};
        if (!readAt(sna, 0, q, 27)) return ERR_READ;
        if (!is48 && !readAt(sna, 49179, x, 4)) return ERR_READ;
        if (x[3]) return "the snapshot was made in TR-DOS";
        static const uint8_t order[] = { 21, 22, 7, 8, 0, 20, 23, 24, 0, 0, 13, 14, 11, 12, 9, 10, 17, 18, 5, 6, 3, 4, 1, 2, 15, 16 };
        for (int i = 0; i < 26; i++) h[i] = q[order[i]];
        h[8] = is48 ? 0x72 : x[0];                       // 48K: the PC is on the stack
        h[9] = is48 ? 0 : x[1];
        h[26] = (q[25] & 3) | ((q[19] & 4) ? (is48 ? 8 : 12) : 0);
        h[27] = q[26];
        if (!is48) port = x[2];
    }
    t.top = is48 ? 0 : port & 7;

    const uint8_t first[3] = { 5, 2, t.top };
    uint32_t at = 49183;
    for (int b = 0; b < 8; b++) {
        const bool paged = b == 5 || b == 2 || b == t.top;
        if (is48 && !paged) continue;
        uint8_t* const ram = MemESP::ram[b].direct();
        g_planes[b] = (uint64_t*)psram(16384 * 8);
        if (!g_planes[b] || !ram) return ERR_MEM;
        if (t.ez) memcpy(ram, t.ez + Z_RAM + t.bankOf(b) * 16384u, 16384);
        else if (!paged) {
            if (const char* e = readInto(sna, t.buf, at, ram, 16384)) return e;
            at += 16384;
        }
    }
    uint8_t have = 0;
    uint32_t n = 0;
    if (!t.ez && !(n = t.open(".GFX"))) return ERR_READ;
    const char* e = nullptr;
    for (int i = 0; n && i < 3 && !e; i++) {
        const int b = first[i];
        if (have >> b & 1) continue;                 // 128K with bank 5 or 2 at C000: its first part
        have |= 1 << b;
        e = readInto(sna, t.buf, 27 + i * 16384u, MemESP::ram[b].direct(), 16384);
        if (!e) e = readColours(t, i * 131072u, g_planes[b]);
    }
    if (n) t.close();
    for (int b = 0; b < 8 && !e; b++) {
        if (!g_planes[b] || (is48 && !t.ez)) continue;
        const char ext[] = { '.', 'G', 'F', (char)('0' + b), 0 };
        if ((n = t.open(ext))) {
            if (n >= 131072) { e = readColours(t, 0, g_planes[b]); have |= 1 << b; }
            t.close();
        }
        if (!(have >> b & 1)) for (int i = 0; i < 16384; i++) g_planes[b][i] = bcast(MemESP::ram[b].direct()[i]);
    }
    if (e) return e;

    // The ROMs. The packs of Spec256 DOS call the 48K one's file ROM0.GFX; an empty .GFB means "none".
    const int rom48 = is48 ? 0 : 1;
    n = t.open(".GFB");
    if (!n && !t.ez) {
        FILINFO fi;
        bool none = f_stat((t.base + ".GFB").c_str(), &fi) != FR_OK;
#if HOST_BUILD
        none = none && f_stat((t.base + ".gfb").c_str(), &fi) != FR_OK;
#endif
        if (none) n = openSide(t.f, t.base.substr(0, t.base.rfind('/') + 1) + "ROM0", ".GFX");
    }
    if (n) { if (n >= ROM_PLANES) e = loadRomColours(t, rom48); t.close(); }
    if (!e && !is48 && (n = t.open(".GFA"))) {
        if (n >= ROM_PLANES) e = loadRomColours(t, 0);
        t.close();
    }
    if (e) return e;

    if ((n = t.open(".PAL"))) {       // 768 bytes, or 768 numbers as text
        s.pal = (uint32_t*)psram(256 * 4);
        if (!s.pal) e = ERR_MEM;
        else {
            const uint32_t k = n < 4607 ? n : 4607;
            if (!t.read(0, t.buf, k)) e = ERR_READ;
            t.buf[k] = 0;
            char* p = (char*)t.buf;
            for (int i = 0; i < 768; i++) {
                const uint32_t v = n == 768 ? t.buf[i] : strtoul(p, &p, 10) & 255;
                s.pal[i / 3] = (i % 3 ? s.pal[i / 3] << 8 : 0) | v;
            }
        }
        t.close();
    }

    s.poly = s.hideSame = true;
    s.up = 64;
    s.bgDefault = BG_KEEP;
    s.bgNow = BG_NONE;
    s.rules.noIndex = true;
    for (int i = BG_MAX - 1; i >= 0 && !e; i--) {    // 320 x 200; the paper shows x 32.., y 4..
        const char ext[] = { '.', 'B', (char)('0' + i / 10), (char)('0' + i % 10), 0 };
        if (!(n = t.open(ext))) continue;
        if (n == 64000 || n == BG_SIZE) {
            const int wide = n == BG_SIZE ? 256 : 320, left = (wide - 256) / 2, up = n == BG_SIZE ? 0 : 4;
            uint8_t* const bg = s.bgs[i] = (uint8_t*)psram(BG_SIZE);
            if (!bg) e = ERR_MEM;
            for (int y = 0; y < 192 && !e; y += 12) {   // twelve lines a read
                if (!t.read((y + up) * wide, t.buf, 12 * wide)) e = ERR_READ;
                else for (int k = 0; k < 12; k++) memcpy(bg + (y + k) * 256, t.buf + k * wide + left, 256);
            }
            s.bgNow = (uint8_t)i;                    // the first one is shown until a rule holds
        }
        t.close();
    }
    if (e) return e;

    const int dosNo = [&] {
        for (int i = 0; is48 && i < (int)(sizeof kDosGames / sizeof *kDosGames); i++) if (t.is(kDosGames[i].name)) return i;
        return -1;
    }();
    s.paper0 = s.bgNow == BG_NONE;
    for (const char* k : kPalette00FF) if (t.is(k)) s.paper0 = false;
    if (dosNo >= 0) {                                // the program's own drawing, arithmetic and scenes
        s.dos = g_monoArith = true;
        s.poly = false;
        auto shown = [&](uint8_t b) -> uint8_t { return b >= BG_MAX || s.bgs[b] ? b : (uint8_t)BG_NONE; };
        s.bgDefault = shown(kDosGames[dosNo].bg);
        int probes = 0;
        for (const DosRule& k : kDosRules) {
            if (!kDosGames[dosNo].routine || k.routine != kDosGames[dosNo].routine) continue;
            const int m = k.t[1].n ? 2 : 1;
            for (int i = 0; i < m; i++) setProbe(probes + i, k.t[i]);
            addRule(shown(k.bg), probes, m);
            probes += m;
        }
    } else if ((n = t.open(".CFG"))) {
        const int p0 = readCfg(t, n);
        if (p0 >= 0) s.paper0 = p0;
        t.close();
    }

    fixGame(t, is48);
    for (const auto& w : kSetWindows) if (t.is(w.name))
        s.rules.rule[s.rules.n++] = { w.q[0], w.q[1], w.q[2], w.q[3], w.q[4], w.q[5] };
    int tables = 0;                                  // tables of mirrored bytes, a page each
    for (int page = 0x40; page < 0x100 && tables < 3; page++)
        for (int b = 0; b < 8; b++) {
            if (page < 0x80 ? b != 5 : page < 0xC0 ? b != 2 : is48 && b) continue;
            const uint8_t* m = MemESP::ram[b].direct() + ((page & 0x3F) << 8);
            int i = 0;
            while (i < 256 && m[i] == (uint8_t)((((i * 0x0802u & 0x22110u) | (i * 0x8020u & 0x88440u)) * 0x10101u) >> 16)) i++;
            if (i == 256) { s.rules.table[tables++] = (uint8_t)page; break; }
        }
    return nullptr;
}

bool hasColours(const std::string& path) {
    if (path.size() < 5) return false;
    FIL* f = (FIL*)Buffer::palloc(sizeof(FIL), Buffer::NEED_POINTER);
    if (!f) return false;
    const uint32_t n = openSide(f, baseOf(path), ".GFX");
    if (n) f_close(f);
    Buffer::pfree(f);
    return n == 393216;
}

// F1 in the file browser: what is in a .256 / .ezx, or beside a .SNA.
void describe(const std::string& path, std::string& info, int& lines) {
    struct Work { FIL f; alignas(8) uint8_t buf[WORK]; };
    struct Guard {
        Work* w; bool open = false; uint8_t* ez = nullptr;
        ~Guard() { if (open) f_close(&w->f); if (ez) Buffer::pfree(ez); if (w) Buffer::pfree(w); }
    } g{ (Work*)Buffer::palloc(sizeof(Work), Buffer::NEED_POINTER) };
    if (!g.w) return;
    FIL* const f = &g.w->f;
    uint8_t* const buf = g.w->buf;
    char line[64];
    auto add = [&] { info += line; info += '\n'; lines++; };
#define S256_LINE(...) (snprintf(line, sizeof line, __VA_ARGS__), add())
    auto title = [&](bool is48) { info.insert(info.find('\n'), is48 ? " Spec256 48K" : " Spec256 128K"); };
    auto regs = [&](unsigned pc, unsigned sp, const uint8_t* h) {    // h = IM + IFF, border
        S256_LINE("PC:%04X SP:%04X IM:%d Brd:%d", pc & 0xFFFF, sp & 0xFFFF, h[0] & 3, h[1] & 7);
    };
    auto contents = [&](int bgs, int rules, int roms, int windows) {
        if (bgs) S256_LINE("Backgrounds: %d, scene rules: %d", bgs, rules);
        else S256_LINE("No backgrounds");
        if (roms) S256_LINE("Coloured ROM font");
        if (windows) S256_LINE("Read windows: %d", windows);
    };
    const char* const ext = path.size() > 4 ? path.c_str() + path.size() - 4 : "";
    const bool sna = !strcasecmp(ext, ".sna");

    if (sna || !strcasecmp(ext, ".ezx")) {
        Set t{ f, buf, baseOf(path), nullptr, 0 };
        if (sna) S256_LINE("Spec256 colours beside it (.GFX)");
        else {
            if (f_open(f, path.c_str(), FA_READ) != FR_OK) return;
            g.open = true;
            uint32_t n = 0;
            const char* why;
            g.ez = readEzx(f, buf, (uint32_t)f_size(f), n, why);
            if (!g.ez) { S256_LINE("Error: %s", why); return; }
            f_close(f); g.open = false;
            t.ez = g.ez; t.ezN = n;
            title(g.ez[Z_LOCK]);
            S256_LINE("EmuZWin state");
            const uint8_t* q = g.ez + Z_REGS;
            const uint8_t h[2] = { q[30], g.ez[Z_PAGES + 3] };
            regs(w16(q + 20), w16(q + 22), h);
        }
        int bgs = 0, roms = 0, rules = 0, banks = 0;
        for (int i = 0; i < BG_MAX; i++) {
            const char b[] = { '.', 'B', (char)('0' + i / 10), (char)('0' + i % 10), 0 };
            if (t.open(b)) { bgs++; t.close(); }
        }
        for (const char* r : { ".GFA", ".GFB" }) if (t.open(r)) { roms++; t.close(); }
        for (int i = 0; t.ez && i < 8; i++) banks += t.chunk("GFXM", 1, i);
        if (uint32_t n = t.open(".CFG")) {
            if (n > WORK - 1) n = WORK - 1;
            if (t.read(0, buf, n)) for (uint32_t i = 0; i < n; i++) rules += buf[i] == ':';
            t.close();
        }
        if (t.ez) S256_LINE(banks ? "Coloured RAM banks: %d" : "No colours in it", banks);
        contents(bgs, rules, roms, 0);
        if (t.open(".PAL")) { S256_LINE("Its own palette"); t.close(); }
        return;
    }

    if (f_open(f, path.c_str(), FA_READ) != FR_OK) return;
    g.open = true;
    const uint32_t size = (uint32_t)f_size(f);
    uint8_t h[32], x[16];
    const bool ka = size >= K_TAIL_AT && readAt(f, K_EXT_AT, x, 16) && !memcmp(x, "K256", 4);
    if (ka || size == K_EXT_AT) {
        if (!readAt(f, K_REGS_AT, h, 28)) return;
        const int fl = ka ? x[5] : 0;
        const bool is48 = !(fl & K_128);
        title(is48);
        S256_LINE("Format: Karabas Go%s", ka ? "" : ", no extension");
        unsigned pc = w16(h + 8), sp = w16(h + 6);
        if (is48 && pc == 0x0072 && sp >= 0x4000 && sp < 0xFFFF && readAt(f, sp - 0x4000, buf, 2)) { pc = w16(buf); sp += 2; }
        regs(pc, sp, h + 26);
        int rules = ka ? x[9] : 0, windows = 0;
        bool dos = false;
        uint32_t at = K_TAIL_AT + ((fl & K_ROM1) ? ROM_PLANES : 0) + ((fl & K_ROM0) ? ROM_PLANES : 0)
                    + (ka ? x[8] : 0) * (uint32_t)BG_SIZE + (is48 ? 0 : K_X128_SIZE);
        if ((fl & K_RULES) && readAt(f, at, buf, 160)) {
            dos = buf[0] & 1;
            rules = 0;
            for (int i = 0; i < 16; i++) rules += buf[72 + i * 4] != BG_KEEP;
            at += 160;
        }
        if ((fl & K_WINDOWS) && readAt(f, at, buf, 1)) windows = buf[0];
        S256_LINE("Drawing: %s", dos ? "Spec256 DOS" : "ZX-Poly");
        contents(ka ? x[8] : 0, rules, fl & K_ROM1, windows);
        return;
    }
    if (size < BG_AT || !readAt(f, REGS_AT, h, 32)) { S256_LINE("Error: not a .256 file"); return; }
    title(h[28] & 0x20);
    S256_LINE("Format: MiSTer");
    unsigned pc = w16(h + 8), sp = w16(h + 6);
    if (pc == 0x0072 && sp >= 0x4000 && sp < 0xFFFF) {   // a RETN of the ROM: the real one is on the stack
        auto at = [](unsigned a) { return (a < 0x8000 ? 5 : a < 0xC000 ? 2 : 0) * BANK_BYTES + (a & 0x3FFF) * 9 + 8; };
        if (readAt(f, at(sp), buf, 1) && readAt(f, at(sp + 1), buf + 1, 1)) { pc = w16(buf); sp += 2; }
    }
    regs(pc, sp, h + 26);
    int bgs = 0, rules = 0, windows = 0;
    bool dos = false;
    const bool bgx = size >= GRX_AT && readAt(f, BGX_AT, buf, 8) && !memcmp(buf, "BGX1", 4);
    if (bgx) rules = buf[5];
    for (int k = 0; k < (bgx ? 4 : 1); k++) {        // a blank picture = none
        const uint32_t at = k ? BGX_AT + 8 + (k - 1) * BG_SIZE : BG_AT;
        bool any = false;
        for (uint32_t i = 0; i < BG_SIZE && !any && readAt(f, at + i, buf, 4096); i += 4096)
            for (int j = 0; j < 4096 && !any; j++) any = buf[j];
        bgs += any;
    }
    const bool grx = size >= RUL_AT && readAt(f, GRX_AT, buf, 4) && !memcmp(buf, "GRX1", 4);
    if (size >= RUL_AT + 72 && readAt(f, RUL_AT, buf, 8) && !memcmp(buf, "RUL1", 4)) { dos = buf[5] & RUL_DOS; windows = buf[6]; }
    S256_LINE("Drawing: %s", dos ? "Spec256 DOS" : "EmuZWin");
    contents(bgs, rules, grx, windows);
#undef S256_LINE
}

bool load(const std::string& path) {
    enum Format { MISTER, KARABAS, KARABAS_OLD, FILES, EZX } fmt;
    struct Work { FIL f, side; alignas(8) uint8_t buf[WORK]; };
    struct Guard {
        Work* w; bool open = false; uint8_t* ez = nullptr;
        ~Guard() { if (open) f_close(&w->f); if (ez) Buffer::pfree(ez); if (w) Buffer::pfree(w); }
    } g{ (Work*)Buffer::palloc(sizeof(Work), Buffer::NEED_POINTER) };
    if (!g.w) return fail(ERR_MEM);
    FIL* const f = &g.w->f;
    uint8_t* const buf = g.w->buf;
    if (f_open(f, path.c_str(), FA_READ) != FR_OK) return fail("cannot open the file");
    g.open = true;
    const uint32_t size = (uint32_t)f_size(f);

    // The two .256: the Karabas extension has a magic, its old files an exact size.
    uint8_t h[32] = {}, x[16] = {};
    uint32_t x128At = 0, ezN = 0;
    uint8_t port = 0x30;
    const char* const ext = path.size() > 4 ? path.c_str() + path.size() - 4 : "";
    if (!strcasecmp(ext, ".ezx")) {
        const char* why;
        if (!(g.ez = readEzx(f, buf, size, ezN, why))) return fail(why);
        fmt = EZX;
    } else if (!strcasecmp(ext, ".sna")) {
        if (size != 49179 && size != 131103 && size != 147487) return fail("not a snapshot");
        fmt = FILES;
    } else if (size >= K_TAIL_AT && readAt(f, K_EXT_AT, x, 16) && !memcmp(x, "K256", 4)) fmt = KARABAS;
    else { memset(x, 0, sizeof x); fmt = size == K_EXT_AT ? KARABAS_OLD : MISTER; }
    if (fmt == MISTER) {
        if (size < BG_AT || !readAt(f, REGS_AT, h, 32)) return fail("not a .256 file");
        port = (h[28] & ~0x10) | 0x10;               // made for a machine whose only ROM is the 48K one
    } else if (fmt != FILES && fmt != EZX) {
        if (!readAt(f, K_REGS_AT, h, 28)) return fail(ERR_READ);
        if (fmt == KARABAS && (x[4] < 1 || x[4] > 2)) return fail("the file needs a newer firmware");
        if (fmt == KARABAS && (x[5] & K_128)) {
            x128At = K_TAIL_AT + ((x[5] & K_ROM1) ? ROM_PLANES : 0) + ((x[5] & K_ROM1) && (x[5] & K_ROM0) ? ROM_PLANES : 0)
                   + x[8] * (uint32_t)BG_SIZE;
            if (!readAt(f, x128At, &port, 1)) return fail(ERR_READ);
        }
    }
    const bool is48 = fmt == MISTER ? port & 0x20 : fmt == FILES ? size == 49179
                    : fmt == EZX ? g.ez[Z_LOCK] : !x128At;   // MiSTer: a 48K game is a locked 128K

    const ArchIdx want = is48 ? A_48K : A_128K;
    if (Config::arch != want) Config::requestMachine(want, R_NONE);
    ESPectrum::resetForLoad();                       // ends a running .256 too (stop())
#if HOST_BUILD
    g_check = getenv("PICOSPECCY_S256CHECK") != nullptr;
#endif

    s_st = (State*)Buffer::palloc(sizeof(State), Buffer::NEED_POINTER);
    if (!s_st) return fail(ERR_MEM);
    memset(s_st, 0, sizeof(State));
    g_dirty = s_st->dirty;
    repaintAll();
    State& s = *s_st;
    g_monoArith = false;
    const char* err;
    if (fmt == FILES || fmt == EZX) {
        Set t{ &g.w->side, buf, baseOf(path), g.ez, ezN };
        t.name = t.base.c_str() + t.base.rfind('/') + 1;
        err = loadSet(t, f, size, h, port, is48);
    } else err = fmt == MISTER ? loadMister(f, buf, size, h, is48) : loadKarabas(f, buf, x, x128At);
    if (err) return fail(err);
    s.bg = s.bgNow < BG_MAX ? s.bgs[s.bgNow] : nullptr;
#if HOST_BUILD
    if (getenv("PICOSPECCY_S256HASH")) {             // the same game from two kinds of file must give the same lines
        auto hash = [](const void* p, size_t n) {
            uint32_t v = 2166136261u;
            for (const uint8_t* q = (const uint8_t*)p; p && n--; q++) v = (v ^ *q) * 16777619u;
            return p ? v : 0;
        };
        for (int b = 0; b < 8; b++) if (g_planes[b])
            Debug::log("[S256H] bank %d: %08X %08X", b, hash(MemESP::ram[b].direct(), 16384), hash(g_planes[b], 131072));
        if (g_romHoles) Debug::log("[S256H] rom: %08X %08X", hash(g_rom[0], ROM_PLANES), hash(g_rom[1], ROM_PLANES));
        for (int i = 0; i < BG_MAX; i++) if (s.bgs[i]) Debug::log("[S256H] bg %d: %08X", i, hash(s.bgs[i], BG_SIZE));
        uint32_t pal[256];
        for (int i = 0; i < 256; i++) pal[i] = rgbOf((uint8_t)i) & 0xFFFFFF;
        Debug::log("[S256H] regs %08X port %02X pal %08X", hash(h, 28), port, hash(pal, sizeof pal));
        Debug::log("[S256H] draw %d%d%d%d mono %d up %d down %d flags %02X, windows %d %08X, tables %02X%02X%02X", s.dos, s.poly,
                   s.paper0 && !s.dos, s.hideSame && !s.dos, g_monoArith, s.up, s.down, s.dos ? 0 : s.flags, s.rules.n,
                   hash(s.rules.rule, s.rules.n * sizeof s.rules.rule[0]), s.rules.table[0], s.rules.table[1], s.rules.table[2]);
        Debug::log("[S256H] scene %d default %d", s.bgNow, s.bgDefault);
    }
#endif
    if (g_check) {                                   // the planes = copies of the master, nothing coloured
        g_monoArith = false;
        for (auto& p : g_rom) { if (p) Buffer::pfree((void*)p); p = nullptr; }
        for (int b = 0; b < 8; b++) if (g_planes[b])
            for (int i = 0; i < 16384; i++) g_planes[b][i] = bcast(MemESP::ram[b].direct()[i]);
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

    MemESP::page0ram = 0;
    MemESP::pagingLock = (port >> 5) & 1;
    MemESP::bankLatch = is48 ? 0 : port & 7;
    MemESP::videoLatch = is48 ? 0 : (port >> 3) & 1;
    MemESP::romLatch = MemESP::romInUse = is48 ? 0 : (port >> 4) & 1;
    MemESP::recoverPage0();
    MemESP::plug16(3, MemESP::ram[MemESP::bankLatch].sync(3), !is48 && (MemESP::bankLatch & 1));
    VIDEO::grmem = MemESP::ram[MemESP::videoLatch ? 7 : 5].direct();

    // A 48K snapshot of the Karabas converter starts at a RETN of the ROM, which takes the PC off the
    // stack. Done here: the ROM may be another one.
    if (fmt != MISTER && fmt != EZX && is48 && w16(h + 8) == 0x0072) {
        const uint16_t sp = w16(h + 6);
        Z80::setRegPC((uint16_t)(MemESP::readbyte(sp) | MemESP::readbyte((uint16_t)(sp + 1)) << 8));
        Z80::setRegSP((uint16_t)(sp + 2));
        Z80::setIFF1(h[26] & 8);
    }

    if (g_check) { s.rules = ReadRules{}; s.rules.n = 1; s.rules.rule[0] = { 0x40, 0xFF, 0, 0, 0, 0 }; }  // every read a ruled one
    g_rules = s.rules.n || s.rules.table[0] ? &s.rules : nullptr;

    hotLoad();
    cpuReset();
    bgSelect();
    active = true;
    int bgN = 0;
    for (const uint8_t* p : s.bgs) bgN += p != nullptr;
    Debug::log("[S256] %s: %s file, %s, %s render, %s arithmetic, mix %u/%u flags %02X, background %d of %d, %d scene rules, ROM colours %d, read windows %d, mirror tables %02X %02X %02X%s",
               path.c_str(), fmt == MISTER ? "MiSTer" : fmt == FILES ? "SNA + GFX" : fmt == EZX ? "EZX" : "Karabas", is48 ? "48K" : "128K",
               s.dos ? "DOS" : s.poly ? "ZX-Poly" : "EmuZWin", g_monoArith ? "mono" : "plane", s.up, s.down, s.flags,
               s.bgNow, bgN, s.bgRuleN, (g_rom[0] != nullptr) + (g_rom[1] != nullptr), s.rules.n,
               s.rules.table[0], s.rules.table[1], s.rules.table[2], g_check ? ", SELF-CHECK" : "");
    return true;
}

// ── .pss ─────────────────────────────────────────────────────────────────────────────────
// PS2S: the drawing settings, scene rules, read windows, the planes' registers, the palette.
// PS2P: u8 bank, its planes. PS2B: u8 number, a background. PS2R: u8 ROM, its colours.
// The hardware slots are not kept: they are dealt again as colours appear.
enum { SNAP_VER = 1, SNAP_FIXED = 18 + 16 * 13 + 16 * 3 + 5 + 8 * 6 + CPU_REGS * 8, SNAP_BUF = 4096 };
enum { SN_DOS = 1, SN_POLY = 2, SN_PAPER0 = 4, SN_HIDE = 8, SN_MONO = 16, SN_HOLES = 32, SN_PAL = 64 };
static uint32_t romBytes() { return (0x4000u - g_romFrom) * 8; }

#if HOST_BUILD
// PICOSPECCY_S256HASH=1: a game saved and the same one loaded must give the same line.
static void snapHash(const char* when) {
    if (!getenv("PICOSPECCY_S256HASH")) return;
    uint32_t v = 2166136261u;
    auto add = [&](const void* p, size_t n) { for (const uint8_t* q = (const uint8_t*)p; p && n--; q++) v = (v ^ *q) * 16777619u; };
    auto cut = [&]() { const uint32_t x = v; v = 2166136261u; return x; };
    const State& s = *s_st;
    for (const uint64_t* p : g_planes) add(p, 16384 * 8);
    const uint32_t planes = cut();
    uint64_t regs[CPU_REGS];
    cpuRegs(regs, false);
    add(regs, sizeof regs);
    const uint32_t cpu = cut();
    for (const uint8_t* p : s.bgs) add(p, BG_SIZE);
    const uint32_t bgs = cut();
    for (const uint64_t* p : g_rom) add(p, romBytes());
    const uint32_t rom = cut();
    for (int i = 0; i < 256; i++) { const uint32_t c = rgbOf((uint8_t)i); add(&c, 4); }
    for (const BgPred& q : s.bgPreds) { add(&q.mask, 4); add(&q.want, 4); add(&q.off, 2); add(&q.bank, 1); add(&q.op, 1); add(&q.n, 1); }
    for (const BgRule& q : s.bgRules) { add(&q.need, 2); add(&q.bg, 1); }
    add(s.rules.table, 3); add(s.rules.rule, sizeof s.rules.rule);
    const uint8_t k[] = { s.up, s.down, s.flags, s.dos, s.poly, s.paper0, s.hideSame, s.bgNow, s.bgDefault, s.bgRuleN,
                          (uint8_t)s.rules.n, s.rules.noIndex, g_monoArith, g_romHoles, g_rules != nullptr, s.bg != nullptr };
    add(k, sizeof k);
    Debug::log("[S256H] %s: planes %08X cpu %08X backgrounds %08X rom %08X settings %08X, PC %04X T %u", when, planes, cpu, bgs, rom,
               cut(), Z80::getRegPC(), (unsigned)CPU::tstates);
}
#else
static void snapHash(const char*) {}
#endif

static void snapPut(Pss::W& w, uint8_t* buf, const char* id, int no, const void* src, uint32_t n) {
    w.begin(id); w.u8((uint8_t)no);
    for (const uint8_t* p = (const uint8_t*)src; n && w.ok; ) {     // by way of SRAM, as readInto
        const uint32_t k = n < SNAP_BUF ? n : SNAP_BUF;
        memcpy(buf, p, k);
        w.raw(buf, k);
        p += k; n -= k;
    }
    w.end();
}

void snapSave(Pss::W& w) {
    if (!active || !w.ok) return;
    uint8_t* const buf = (uint8_t*)Buffer::palloc(SNAP_BUF, Buffer::NEED_POINTER);
    if (!buf) { w.ok = false; return; }              // a save without the colours would look like a good one
    const State& s = *s_st;
    uint8_t planes = 0, roms = 0;
    uint16_t bgs = 0;
    for (int i = 0; i < 8; i++) if (g_planes[i]) planes |= 1 << i;
    for (int i = 0; i < 2; i++) if (g_rom[i]) roms |= 1 << i;
    for (int i = 0; i < BG_MAX; i++) if (s.bgs[i]) bgs |= 1 << i;
    uint64_t regs[CPU_REGS];
    cpuRegs(regs, false);

    SnapOut o(buf);
    o.u8(SNAP_VER);
    o.u8((s.dos ? SN_DOS : 0) | (s.poly ? SN_POLY : 0) | (s.paper0 ? SN_PAPER0 : 0) | (s.hideSame ? SN_HIDE : 0) |
         (g_monoArith ? SN_MONO : 0) | (g_romHoles ? SN_HOLES : 0) | (s.pal ? SN_PAL : 0));
    o.u8(s.up); o.u8(s.down); o.u8(s.flags);
    o.u8(s.bgNow); o.u8(s.bgDefault); o.u8(s.bgRuleN);
    o.u8(planes); o.u8(roms); o.u16(bgs); o.u16(g_romFrom); o.u32(0);
    for (const BgPred& q : s.bgPreds) { o.u32(q.mask); o.u32(q.want); o.u16(q.off); o.u8(q.bank); o.u8(q.op); o.u8(q.n); }
    for (const BgRule& q : s.bgRules) { o.u16(q.need); o.u8(q.bg); }
    o.u8((uint8_t)s.rules.n); o.raw(s.rules.table, 3); o.u8(s.rules.noIndex);
    for (const auto& q : s.rules.rule) { o.u8(q.lo); o.u8(q.hi); o.u8(q.op); o.u8(q.mask); o.u8(q.neg); o.u8(q.xorv); }
    for (uint64_t v : regs) o.u64(v);
    if (s.pal) for (int i = 0; i < 256; i++) o.u32(s.pal[i]);
    w.begin("PS2S"); w.raw(buf, o.n); w.end();

    for (int i = 0; i < 8; i++) if (g_planes[i]) snapPut(w, buf, "PS2P", i, g_planes[i], 16384 * 8);
    for (int i = 0; i < BG_MAX; i++) if (s.bgs[i]) snapPut(w, buf, "PS2B", i, s.bgs[i], BG_SIZE);
    for (int i = 0; i < 2; i++) if (g_rom[i]) snapPut(w, buf, "PS2R", i, g_rom[i], romBytes());
    Buffer::pfree(buf);
    snapHash("saved");
}

// Between the first block and snapLoadEnd. Blocks of one kind come in any order after PS2S.
struct SnapLoad { uint64_t regs[CPU_REGS]; uint16_t bgs; uint8_t planes, roms; };   // what is still to come
static SnapLoad* s_snap = nullptr;
static const char* s_snapErr = nullptr;
static const char* const ERR_SNAP = "the colours are damaged";

static const char* snapState(Pss::R& r, uint8_t* buf, uint32_t size) {
    if (s_st || size < SNAP_FIXED || size > SNAP_BUF) return ERR_SNAP;
    r.raw(buf, size);
    if (!r.ok) return ERR_READ;
    SnapIn in(buf, size);
    if (in.u8() != SNAP_VER) return "the colours need a newer firmware";
    s_st = (State*)Buffer::palloc(sizeof(State), Buffer::NEED_POINTER);
    s_snap = (SnapLoad*)Buffer::palloc(sizeof(SnapLoad), Buffer::NEED_POINTER);
    if (!s_st || !s_snap) return ERR_MEM;
    memset(s_st, 0, sizeof(State));
    g_dirty = s_st->dirty;
    State& s = *s_st;
    const uint8_t f = in.u8();
    s.dos = f & SN_DOS; s.poly = f & SN_POLY; s.paper0 = f & SN_PAPER0; s.hideSame = f & SN_HIDE;
    g_monoArith = f & SN_MONO; g_romHoles = f & SN_HOLES;
    s.up = in.u8(); s.down = in.u8(); s.flags = in.u8();
    s.bgNow = in.u8(); s.bgDefault = in.u8(); s.bgRuleN = in.u8();
    s_snap->planes = in.u8(); s_snap->roms = in.u8(); s_snap->bgs = in.u16(); g_romFrom = in.u16(); in.u32();
    for (BgPred& q : s.bgPreds) {
        q.mask = in.u32(); q.want = in.u32(); q.off = in.u16(); q.bank = in.u8(); q.op = in.u8(); q.n = in.u8();
        if (q.bank > BG_TOP_BANK || q.n > 4 || q.off + q.n > 16384) return ERR_SNAP;
    }
    for (BgRule& q : s.bgRules) { q.need = in.u16(); q.bg = in.u8(); }
    s.rules.n = in.u8(); in.raw(s.rules.table, 3); s.rules.noIndex = in.u8();
    for (auto& q : s.rules.rule) { q.lo = in.u8(); q.hi = in.u8(); q.op = in.u8(); q.mask = in.u8(); q.neg = in.u8(); q.xorv = in.u8(); }
    for (uint64_t& v : s_snap->regs) v = in.u64();
    const uint8_t need = Z80Ops::is48 ? 0x25 : 0xFF;  // the banks the machine can page in
    if (s.bgRuleN > 16 || s.rules.n > 8 || g_romFrom > 0x4000 || s_snap->roms > 3 || (s_snap->planes & need) != need) return ERR_SNAP;
    if (f & SN_PAL) {
        if (!(s.pal = (uint32_t*)psram(1024))) return ERR_MEM;
        for (int i = 0; i < 256; i++) s.pal[i] = in.u32();
    }
    return in.ok ? nullptr : ERR_SNAP;
}

static const char* snapArea(Pss::R& r, uint8_t* buf, char kind, uint32_t size) {
    if (!s_st || !s_snap || !size--) return ERR_SNAP;
    const uint8_t no = r.u8();
    uint32_t want;
    if (kind == 'P')      { if (no > 7      || !(s_snap->planes >> no & 1)) return ERR_SNAP; want = 16384 * 8; }
    else if (kind == 'B') { if (no >= BG_MAX || !(s_snap->bgs >> no & 1))   return ERR_SNAP; want = BG_SIZE; }
    else                  { if (no > 1      || !(s_snap->roms >> no & 1))   return ERR_SNAP; want = romBytes(); }
    if (size != want) return ERR_SNAP;
    uint8_t* p = (uint8_t*)psram(want);
    if (!p) return ERR_MEM;
    if (kind == 'P')      { g_planes[no] = (uint64_t*)p;    s_snap->planes &= ~(1 << no); }   // stop() frees them
    else if (kind == 'B') { s_st->bgs[no] = p;              s_snap->bgs &= ~(1 << no); }
    else                  { g_rom[no] = (const uint64_t*)p; s_snap->roms &= ~(1 << no); }
    while (want && r.ok) {
        const uint32_t k = want < SNAP_BUF ? want : SNAP_BUF;
        r.raw(buf, k);
        memcpy(p, buf, k);
        p += k; want -= k;
    }
    return r.ok ? nullptr : ERR_READ;
}

void snapLoad(Pss::R& r, const char id[4], uint32_t size) {
    if (s_snapErr) return;                           // the first failure is the one to report
    uint8_t* const buf = (uint8_t*)Buffer::palloc(SNAP_BUF, Buffer::NEED_POINTER);
    s_snapErr = !buf ? ERR_MEM : id[3] == 'S' ? snapState(r, buf, size) : snapArea(r, buf, id[3], size);
    if (buf) Buffer::pfree(buf);
}

const char* snapLoadEnd() {
    const char* err = s_snapErr;
    if (!err && (!s_st || !s_snap || s_snap->planes || s_snap->bgs || s_snap->roms)) err = ERR_SNAP;
    if (!err) {
        State& s = *s_st;
        s.bg = s.bgNow < BG_MAX ? s.bgs[s.bgNow] : nullptr;
        g_rules = s.rules.n || s.rules.table[0] ? &s.rules : nullptr;
        cpuRegs(s_snap->regs, true);
#if HOST_BUILD
        g_check = getenv("PICOSPECCY_S256CHECK") != nullptr;   // of use if the save was made under it too
#endif
        repaintAll();
        hotLoad();
        active = true;
        snapHash("loaded");
    }
    if (s_snap) Buffer::pfree(s_snap);
    s_snap = nullptr; s_snapErr = nullptr;
    if (err) stop();                                 // the game goes on in its ZX colours
    return err;
}

} // namespace Spec256
#endif // FLASH_16MB
