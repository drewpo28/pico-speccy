// pico-speccy — Camputers Lynx. See Lynx.h for the model. FLASH code: the shared
// RAM-resident paths keep one test that sends a Lynx access here.

#include "Lynx.h"
#include "LynxTape.h"
#include "LynxFdc.h"
#include "speccy/core/ArchRom.h"

#if LYNX_ROM

#include <string.h>

#include "app/Config.h"
#include "app/Buffer.h"
#include "app/TryAlloc.h"
#include "app/Debug.h"
#include "app/SnapPack.h"
#include "speccy/core/MemESP.h"
#include "speccy/devices/tape/Tape.h"
#include "speccy/z80/CPU.h"
#include "speccy/z80/MemGates.h"   // g_atm_ro: bit n = writes to CPU window n do not go to its page
#include "speccy/video/Video.h"
#include "ui/LEDIndicators.h"
#include "speccy/roms/lynx/lynx_roms.h"
#include "speccy/core/RomOverlay.h"

// Video.cpp: the LED strip's first fb row, -1 when it is off (or the panel is on).
extern int led_strip_y0;

namespace Lynx {

uint8_t keys[10] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
bool    brk = false;
uint8_t joy[2] = {0xFF, 0xFF};

// ---------------------------------------------------------------------------
// The board

static bool s_128 = false, s_48 = false;    // neither = 96K
static const uint8_t* s_rom = nullptr;      // 0000-3FFF
static const uint8_t* s_romHi = nullptr;    // 4000-5FFF (the 48K: the empty socket, FF)
static uint8_t* s_romBuf = nullptr;         // 24K: the 96K / 128K flattened from overlays
static uint8_t* s_ff = nullptr;             // 16K of 0xFF: nothing drives the bus

static uint8_t s_bank = 0;                  // port 7F (48K / 96K) or 82 (128K)
static uint8_t s_ctl = 0;                   // port 80
static uint8_t s_fdc = 0;                   // port 58
static uint8_t s_dac = 0;                   // port 84, 6 bits

// RAM pages (16K). 48K: user RAM = 0; 96K / 128K: 0..3. 48K / 96K: bank 2 (blue, red)
// = VID, bank 3 (alt green, green) = VID + 1. 128K: red, blue, green, alt green from
// VID on; the expansion bank from EXP on.
static constexpr int USER = 0, VID = 4, EXP = 8;

// The page behind 8K slot s of a bank that decodes A14, A12..A0 only (the 48K's user
// RAM, video banks 2 and 3), and the offset in it.
static inline uint32_t foldOff(uint16_t a) { return ((a >> 1) & 0x2000) | (a & 0x1FFF); }

static const uint8_t* ffPage() {
    if (!s_ff) {
        s_ff = (uint8_t*)Buffer::palloc(0x4000, Buffer::NEED_POINTER | Buffer::PREFER_PSRAM);
        if (s_ff) memset(s_ff, 0xFF, 0x4000);
    }
    return s_ff ? s_ff : gb_rom_lynx_48;        // no memory for it: show ROM, still read-only
}

// lynx_roms.h: the 48K raw (0000-3FFF), the 96K an overlay over it with FF to 5FFF,
// the 128K an overlay over the 96K. Flattened in place into one 24K buffer, kept for
// the session like s_ff.
void bindRoms() {
    s_128 = Config::romSet == R_LYNX128;
    s_48  = Config::romSet == R_LYNX48;
    if (!s_48 && !s_romBuf)
        s_romBuf = (uint8_t*)Buffer::palloc(0x6000, Buffer::NEED_POINTER | Buffer::PREFER_PSRAM);
    if (s_48 || !s_romBuf) {
        if (!s_48) Debug::log("[LYNX] no 24K for the %s ROM - running the 48K ROM", s_128 ? "128K" : "96K");
        s_rom = gb_rom_lynx_48;
        s_romHi = ffPage();
        return;
    }
    memset(s_romBuf, 0xFF, 0x6000);
    memcpy(s_romBuf, gb_rom_lynx_48, 0x4000);
    rom_overlay_flatten(gb_ovl_lynx_96, s_romBuf, s_romBuf);    // in place: base == dst
    if (s_128) rom_overlay_flatten(gb_ovl_lynx_128, s_romBuf, s_romBuf);
    s_rom = s_romBuf;
    s_romHi = s_romBuf + 0x4000;
}

// What a write reaches. bit 0 user RAM, 1 the first bank, 2 the second.
static uint8_t writeSet() {
    uint8_t w = 0;
    if (s_128) {
        if (!(s_bank & 0x80)) w |= 1;
        if ((s_bank & 0x40) && (s_ctl & 0x20)) w |= 2;
        if (s_bank & 0x10) w |= 4;
    } else {
        if (!(s_bank & 0x01)) w |= 1;
        if ((s_bank & 0x02) && (s_ctl & 0x24) == 0x20) w |= 2;
        if ((s_bank & 0x04) && (s_ctl & 0x28) == 0x20) w |= 4;
    }
    return w;
}

// What a read of RAM shows (ROM is on top of it): the same bits, one of them or 0.
static uint8_t readSrc() {
    if (s_128) {
        if (s_bank & 0x02) return 2;            // ... and over the ROM too
        if (!(s_bank & 0x04)) return 1;
        return (s_bank & 0x01) ? 4 : 0;
    }
    if (!(s_bank & 0x20)) return 1;
    if (!(s_bank & 0x40)) return 0;
    return !(s_ctl & 0x04) ? 2 : !(s_ctl & 0x08) ? 4 : 0;
}

static inline bool romOn() { return s_128 ? !(s_bank & 0x0A) : !(s_bank & 0x10); }

// The page a set bit names in window w; `fold`: the bank ignores A15 and A13.
static mem_desc_t& pageOf(uint8_t src, int w, bool& fold) {
    fold = s_128 ? false : (src != 1 || s_48);
    if (src == 1) return MemESP::ram[s_48 ? USER : USER + w];
    if (s_128) return MemESP::ram[(src == 2 ? VID : EXP) + w];
    return MemESP::ram[src == 2 ? VID : VID + 1];
}

static void remap() {
    const uint8_t rd = readSrc(), wr = writeSet();
    const bool rom = romOn(), dos = rom && !s_48 && !(s_fdc & 0x10);
    uint8_t cold = 0;
    for (int w = 0; w < 4; w++) {
        bool direct = false;
        if (rd) {
            bool fold;
            uint8_t* p = pageOf(rd, w, fold).sync((uint8_t)w);
            if (fold) {                         // both slots show the same 8K
                p += (w & 1) * 0x2000;          // fold banks are pages 0, 4, 5: never accessor-mode
                MemESP::ramCurrent[w * 2] = MemESP::ramCurrent[w * 2 + 1] = p;
            } else MemESP::plugPtr16((uint8_t)w, p);
            direct = wr == rd;
        } else {
            MemESP::plugPtr16((uint8_t)w, (uint8_t*)ffPage());
        }
        auto romSlot = [&](int slot, const uint8_t* p) {
            MemESP::ramCurrent[slot] = (uint8_t*)p;
            direct = false;
        };
        if (rom && w == 0) { romSlot(0, s_rom); romSlot(1, s_rom + 0x2000); }
        if (rom && w == 1) romSlot(2, s_romHi);
        if (dos && w == 3) romSlot(7, gb_rom_lynx_dos);
        if (!direct) {
            cold |= (uint8_t)(1u << w);
            mem_desc_t::bank_dirty[w * 2] = mem_desc_t::bank_dirty[w * 2 + 1] = &mem_desc_t::dirty_sink;
        }
    }
    for (int i = 0; i < 8; i++) MemESP::ramContended[i] = false;
    g_atm_ro = cold;
}

bool memWrite(uint16_t a, uint8_t v) {
    const uint8_t wr = writeSet();
    for (uint8_t src = 1; src <= 4; src <<= 1) {
        if (!(wr & src)) continue;
        bool fold;
        mem_desc_t& m = pageOf(src, a >> 14, fold);
        m.write(fold ? (uint16_t)foldOff(a) : (uint16_t)(a & 0x3FFF), v);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Sound: the 6-bit DAC, averaged over each audio sample

static constexpr int AUD_N = 640;           // 624 samples a frame
static uint8_t* s_aud = nullptr;
static uint32_t s_audT = 0, s_audAcc = 0;
static bool s_tapeHi = false;               // the tape input as last read, for Config::lxTapeSnd

static inline bool motor() { return s_ctl & (s_128 ? 0x08 : 0x02); }

static void audioTo(uint32_t t) {
    if (t > CPU::statesInFrame) t = CPU::statesInFrame;
    const uint32_t spt = s_128 ? 192 : 128;
    // With the motor on the DAC is the tape output. The board is silent then; the option adds
    // the tape at 1/8 of the range and SAVE at 1/4 (as Jynx does).
    const uint32_t lvl = !motor() ? (uint32_t)s_dac << 2
                       : Config::lxTapeSnd ? s_dac + (s_tapeHi ? 32u : 0u) : 0;
    while (s_audT < t) {
        const uint32_t i = s_audT / spt, end = (i + 1) * spt;
        const uint32_t to = t < end ? t : end;
        s_audAcc += lvl * (to - s_audT);
        s_audT = to;
        if (to == end) {
            if (s_aud && i < (uint32_t)AUD_N) s_aud[i] = (uint8_t)(s_audAcc / spt);
            s_audAcc = 0;
        }
    }
}

const uint8_t* audio() { return s_aud; }

// ---------------------------------------------------------------------------
// 6845 and the picture. Line times are in thirds of a T (a 48K character is 16/3 T).

static uint8_t  s_reg[18];
static uint8_t  s_sel = 0;
static uint8_t  s_vcc = 0, s_ra = 0, s_adj = 0;     // character row, line in it, adjust line (0 = not adjusting)
static bool     s_vde = false;                      // rows above R6
static uint16_t s_rowMa = 0;
static uint16_t s_line = 0;                         // lines since the frame start
static uint8_t  s_field = 0;
static int32_t  s_t3 = 0, s_end3 = 0;               // this line's start and end
static uint32_t s_lineT = 0;                        // s_end3 in whole T, rounded up
static int32_t  s_intT = 0;                         // start of the last /INT pulse
static bool     s_skip = false;                     // Video > Frame skip took this frame
static bool     s_wide = false;                     // this frame: CRT aspect (Config::lxCrt)

static constexpr int32_t T_LONG_AGO = -0x100000;
static inline int32_t char3() { return s_128 ? 12 : 16; }
static inline int32_t intLen() { return s_128 ? 240 : 160; }   // 40 us

// Does CURSOR rise in this line, and where. `from`: only from this T on (a register
// written inside the line).
static void cursorLine(int32_t from) {
    if (!s_vde) return;
    const uint8_t mode = (s_reg[10] >> 5) & 3;
    if (mode == 1 || (mode >= 2 && (s_field & (mode == 2 ? 0x10 : 0x20)))) return;
    if (s_ra < (s_reg[10] & 31) || s_ra > (s_reg[11] & 31)) return;
    const uint16_t cur = (uint16_t)(((s_reg[14] & 0x3F) << 8) | s_reg[15]);
    const uint16_t hcc = (uint16_t)((cur - s_rowMa) & 0x3FFF);
    if (hcc >= s_reg[1] || hcc > s_reg[0]) return;
    const int32_t t = (s_t3 + hcc * char3() + 2) / 3;
    if (t > s_intT && t >= from) s_intT = t;
}

static void lineStart() {
    const int chars = s_reg[0] < 16 ? 48 : s_reg[0] + 1;       // not programmed yet: any sane line
    s_end3 = s_t3 + chars * char3();
    s_lineT = s_end3 > 0 ? (uint32_t)(s_end3 + 2) / 3 : 0;
    cursorLine(T_LONG_AGO);
}

static void frameStart() {
    s_vcc = s_ra = s_adj = 0;
    s_line = 0;
    s_field++;
    s_rowMa = (uint16_t)(((s_reg[12] & 0x3F) << 8) | s_reg[13]);
    s_vde = s_reg[6] != 0;
    s_skip = VIDEO::skipLate;
    if (s_skip) VIDEO::skipTaken = true;
    s_wide = Config::lxCrt;
    // 128K: always pairs (512 half pixels). 48K / 96K: pairs only for the CRT aspect,
    // which needs half-pixel steps.
    if ((s_128 || s_wide) && !s_skip) {
        uint32_t rgb[12];
        for (int i = 0; i < 12; i++) rgb[i] = VIDEO::zxRgb((uint8_t)i);
        VIDEO::samPairSync(true, rgb);
    } else if (!s_128 && !s_wide) {
        VIDEO::samPairSync(false, nullptr);
    }
}

static void lineNext() {
    s_line++;
    const uint8_t adj = s_reg[5] & 31;
    if (s_adj) {
        if (s_adj >= adj) { frameStart(); return; }
        s_adj++;
        s_ra = (s_ra + 1) & 31;
        return;
    }
    if (s_ra != (s_reg[9] & 31)) { s_ra = (s_ra + 1) & 31; return; }
    s_ra = 0;
    s_rowMa = (s_rowMa + s_reg[1]) & 0x3FFF;
    if (s_vcc == (s_reg[4] & 127)) {
        if (!adj) { frameStart(); return; }
        s_adj = 1;
    }
    s_vcc = (s_vcc + 1) & 127;
    if (s_vcc == (s_reg[6] & 127)) s_vde = false;
}

// Framebuffer: the visible 252 lines centred; a row holds pixel x at byte x ^ 2.
static constexpr int      LINES = 252;
static constexpr uint32_t BLACK4 = 0x08080808u;
static uint32_t s_nib[16];                  // 4 pixels of one plane, 0 / 1 a byte
static uint8_t  s_two[64];                  // green, red, blue pairs -> fb byte (128K)
static bool     s_twoPair = false, s_twoOk = false;

static void buildTables() {
    for (int n = 0; n < 16; n++)
        s_nib[n] = ((n >> 3) & 1) << 16 | ((n >> 2) & 1) << 24 | ((n >> 1) & 1) | (n & 1) << 8;
}

static void buildTwo(bool pair) {
    for (int i = 0; i < 64; i++) {
        const int l = ((i >> 1) & 1) | ((i >> 2) & 2) | ((i >> 3) & 4);
        const int r = (i & 1) | ((i >> 1) & 2) | ((i >> 2) & 4);
        s_two[i] = pair ? VIDEO::profi_pair_lookup[8 | l][8 | r] : (uint8_t)(8 | (l ? l : r));
    }
    s_twoPair = pair;
    s_twoOk = true;
}

static void render48(uint32_t* d, int from, int chars) {
    const uint8_t* b2 = MemESP::ram[VID].direct();
    const uint8_t* b3 = MemESP::ram[VID + 1].direct();
    if (!b2 || !b3) return;
    const uint8_t gate = Config::lxCasBlank ? s_ctl : 0;      // off: the dashes are not drawn
    const uint32_t m2 = (gate & 0x04) ? 0 : 0xFF, m3 = (gate & 0x08) ? 0 : 0xFF;
    const uint8_t* g3 = b3 + ((s_ctl & 0x10) ? 0 : 0x2000);
    const uint32_t ra = (uint32_t)(s_ra & 3) << 5;
    for (int c = from; c < chars; c++) {
        const uint32_t ma = (uint32_t)s_rowMa + c;
        const uint32_t off = ((ma << 2) & 0x1F80) | ra | (ma & 0x1F);
        const uint32_t b = b2[off] & m2, r = b2[0x2000 + off] & m2, g = g3[off] & m3;
        d[c * 2]     = BLACK4 | s_nib[b >> 4] | s_nib[r >> 4] << 1 | s_nib[g >> 4] << 2;
        d[c * 2 + 1] = BLACK4 | s_nib[b & 15] | s_nib[r & 15] << 1 | s_nib[g & 15] << 2;
    }
}

static void render128(uint32_t* d, int from, int chars) {
    const uint8_t* pr = MemESP::ram[VID].direct();
    const uint8_t* pb = MemESP::ram[VID + 1].direct();
    const uint8_t* pg = MemESP::ram[VID + ((s_ctl & 0x10) ? 3 : 2)].direct();
    if (!pr || !pb || !pg) return;
    if (!s_twoOk || s_twoPair != VIDEO::sam_pair_live) buildTwo(VIDEO::sam_pair_live);
    const uint32_t ra = (uint32_t)(s_ra & 3) << 6;
    for (int c = from; c < chars; c++) {
        const uint32_t ma = (uint32_t)s_rowMa + c;
        const uint32_t off = ((ma << 2) & 0x3F00) | ra | (ma & 0x3F);
        const uint32_t b = pb[off], r = pr[off], g = pg[off];
        auto two = [&](int sh) -> uint32_t {
            return s_two[((b >> sh) & 3) | ((r >> sh) & 3) << 2 | ((g >> sh) & 3) << 4];
        };
        d[c] = two(2) | two(0) << 8 | two(6) << 16 | two(4) << 24;
    }
}

// CRT aspect (Config::lxCrt). A PAL CRT shows the 6 MHz pixels 1.23 times as wide as a
// line is high (256 px in 42.7 of the 52 us a line shows; a sony PVM photo measured 1.24),
// so the line is stretched 5:4 in half pixels, 256 -> 320 fb bytes:
//   48K / 96K: 4 pixels a b c d -> halves a a a b b c c c d d (pairs aa ab bc cc dd);
//   128K:      8 halves a..h -> a a b c d e e f g h (pairs aa bc de ef gh).
// A fb byte is a pair (left, right) of colours 8..15 while the pair driver is live,
// otherwise one colour (the left one). Byte x of the line is at x ^ 2.
// Bit k of a nibble -> nibble k of a halfword (MSB = leftmost pixel = top nibble).
static const uint16_t kSpread[16] = {
    0x0000, 0x0001, 0x0010, 0x0011, 0x0100, 0x0101, 0x0110, 0x0111,
    0x1000, 0x1001, 0x1010, 0x1011, 0x1100, 0x1101, 0x1110, 0x1111,
};
// A plane byte -> its 8 pixels one nibble each, bit 7 in the top nibble.
static inline uint32_t spread(uint32_t v) { return (uint32_t)kSpread[v >> 4] << 16 | kSpread[v & 15]; }
// The 8 colours (8..15) of a character, the leftmost in bits 31..28.
static inline uint32_t colours(uint32_t b, uint32_t r, uint32_t g) {
    return 0x88888888u | spread(b) | spread(r) << 1 | spread(g) << 2;
}

static void render48w(uint8_t* o, int from, int chars) {
    const uint8_t* b2 = MemESP::ram[VID].direct();
    const uint8_t* b3 = MemESP::ram[VID + 1].direct();
    if (!b2 || !b3) return;
    const uint8_t gate = Config::lxCasBlank ? s_ctl : 0;
    const uint32_t m2 = (gate & 0x04) ? 0 : 0xFF, m3 = (gate & 0x08) ? 0 : 0xFF;
    const uint8_t* g3 = b3 + ((s_ctl & 0x10) ? 0 : 0x2000);
    const uint32_t ra = (uint32_t)(s_ra & 3) << 5;
    const bool live = VIDEO::sam_pair_live;
    const uint8_t* pt = &VIDEO::profi_pair_lookup[0][0];     // [l][r] = pt[l << 4 | r]
    for (int c = from; c < chars; c++) {
        const uint32_t ma = (uint32_t)s_rowMa + c;
        const uint32_t off = ((ma << 2) & 0x1F80) | ra | (ma & 0x1F);
        const uint32_t w = colours(b2[off] & m2, b2[0x2000 + off] & m2, g3[off] & m3);
        uint8_t* q = o + c * 10;
        // halves of every 4 pixels a b c d: aa ab bc cc dd
        for (int h = 0, sh = 28; h < 2; h++, sh -= 16, q += 5) {
            const uint32_t a = (w >> sh) & 15, b = (w >> (sh - 4)) & 15;
            const uint32_t cc = (w >> (sh - 8)) & 15, d = (w >> (sh - 12)) & 15;
            const int x = (int)(q - o);
            if (live) {
                o[x ^ 2]       = pt[a * 17];
                o[(x + 1) ^ 2] = pt[a << 4 | b];
                o[(x + 2) ^ 2] = pt[b << 4 | cc];
                o[(x + 3) ^ 2] = pt[cc * 17];
                o[(x + 4) ^ 2] = pt[d * 17];
            } else {
                o[x ^ 2] = o[(x + 1) ^ 2] = (uint8_t)a;
                o[(x + 2) ^ 2] = (uint8_t)b;
                o[(x + 3) ^ 2] = (uint8_t)cc;
                o[(x + 4) ^ 2] = (uint8_t)d;
            }
        }
    }
}

static void render128w(uint8_t* o, int from, int chars) {
    const uint8_t* pr = MemESP::ram[VID].direct();
    const uint8_t* pb = MemESP::ram[VID + 1].direct();
    const uint8_t* pg = MemESP::ram[VID + ((s_ctl & 0x10) ? 3 : 2)].direct();
    if (!pr || !pb || !pg) return;
    const uint32_t ra = (uint32_t)(s_ra & 3) << 6;
    const uint8_t* pt = &VIDEO::profi_pair_lookup[0][0];
    const bool live = VIDEO::sam_pair_live;
    for (int c = from; c < chars; c++) {
        const uint32_t ma = (uint32_t)s_rowMa + c;
        const uint32_t off = ((ma << 2) & 0x3F00) | ra | (ma & 0x3F);
        const uint32_t w = colours(pb[off], pr[off], pg[off]);
        const int x = c * 5;
        // halves a..h (nibbles 7..0): aa bc de ef gh
        if (live) {
            o[x ^ 2]       = pt[(w >> 28) * 17];
            o[(x + 1) ^ 2] = pt[(w >> 20) & 0xFF];
            o[(x + 2) ^ 2] = pt[(w >> 12) & 0xFF];
            o[(x + 3) ^ 2] = pt[(w >> 8) & 0xFF];
            o[(x + 4) ^ 2] = pt[w & 0xFF];
        } else {                                              // one colour a byte: the left half
            o[x ^ 2]       = (uint8_t)(w >> 28);
            o[(x + 1) ^ 2] = (uint8_t)((w >> 24) & 15);
            o[(x + 2) ^ 2] = (uint8_t)((w >> 16) & 15);
            o[(x + 3) ^ 2] = (uint8_t)((w >> 12) & 15);
            o[(x + 4) ^ 2] = (uint8_t)((w >> 4) & 15);
        }
    }
}

// The characters shown so far with the plane gates (port 80) they had: a bank is dark
// while its CAS is given to the CPU, so the ROM's text output leaves short coloured
// dashes, as on the board. The part before a gate change waits in s_part.
static uint32_t s_part[80];
static int      s_seg = 0;                  // characters rendered into it

// fb bytes a character takes
static inline int charBytes() { return s_wide ? (s_128 ? 5 : 10) : (s_128 ? 4 : 8); }

static int lineChars(int room) {
    int chars = s_reg[1] < s_reg[0] ? s_reg[1] : s_reg[0];
    const int cb = charBytes();
    return chars > room / cb ? room / cb : chars;
}

// d: the line's first byte (4-aligned); characters from s_seg to `to`.
static void renderTo(uint32_t* d, int to) {
    if (to <= s_seg) return;
    if (s_wide) { if (s_128) render128w((uint8_t*)d, s_seg, to); else render48w((uint8_t*)d, s_seg, to); }
    else if (s_128) render128(d, s_seg, to); else render48(d, s_seg, to);
    s_seg = to;
}

// Port 80 is about to change a gate inside a displayed line.
static void gateChange() {
    if (!s_vde || s_skip) return;
    int c = ((int32_t)CPU::tstates * 3 - s_t3) / char3();
    const int n = lineChars((int)sizeof(s_part));
    if (c > n) c = n;
    renderTo(s_part, c);
}

static void renderLine() {
    auto& vga = VIDEO::vga;
    const int part = s_seg;
    s_seg = 0;
    if (!vga.frameBuffer || s_skip) return;
    const int xres = (int)vga.xres, yres = (int)vga.yres;
    const int top = (yres - LINES) / 2;
    int y = s_line + top;
    // Rows above the picture (576p) are the frame's last lines, all border.
    if (y >= yres) { y -= yres; if (y >= top) return; }
    if (y < 0) return;
    uint8_t* row = vga.frameBuffer[y];
    if (!row) return;
    // Overlays drawn after EndFrame own their rects: keep those bytes.
    int cx[8][2];
    const int nc = VIDEO::rowCarves(y, cx);
    uint8_t keep[400];
    int kn = 0;
    for (int i = 0; i < nc; i++) {
        if (cx[i][0] < 0) cx[i][0] = 0;
        if (cx[i][1] > xres) cx[i][1] = xres;
        const int n = cx[i][1] - cx[i][0];
        if (n > 0 && kn + n <= (int)sizeof(keep)) { memcpy(keep + kn, row + cx[i][0], n); kn += n; }
        else cx[i][1] = cx[i][0];
    }
    const uint8_t black = VIDEO::sam_pair_live ? VIDEO::profi_pair_lookup[8][8] : 8;
    int left = ((xres - (s_wide ? 320 : 256)) / 2) & ~3;
    if (left < 0) left = 0;
    int px = 0;
    if (s_vde) {
        const int cpx = charBytes();
        int room = xres - left;
        if (room > (int)sizeof(s_part)) room = (int)sizeof(s_part);
        const int chars = lineChars(room);
        uint32_t* d = (uint32_t*)(row + left);
        s_seg = part < chars ? part : chars;
        // Whole words: a byte is at x ^ 2, the bytes past s_seg are written again below.
        memcpy(d, s_part, (s_seg * cpx + 3) & ~3);
        renderTo(d, chars);
        s_seg = 0;
        px = chars * cpx;
    }
    memset(row, black, left);
    memset(row + left + px, black, xres - left - px);
    kn = 0;
    for (int i = 0; i < nc; i++) {
        const int n = cx[i][1] - cx[i][0];
        if (n > 0) { memcpy(row + cx[i][0], keep + kn, n); kn += n; }
    }
    // The LED strip is drawn at EndFrame, but these rows are repainted during the next
    // frame: stamp the glyphs here (NEXTVID::RenderLine's rule).
    if (led_strip_y0 >= 0 && (unsigned)(y - led_strip_y0) < 8u)
        LED::stampStripRow(y - led_strip_y0, row);
}

void catchUp() {
    while (CPU::tstates >= s_lineT) {
        renderLine();
        s_t3 = s_end3;
        lineNext();
        lineStart();
    }
}

// ---------------------------------------------------------------------------
// Interrupt

bool intLine() {
    const int32_t t = (int32_t)CPU::tstates;
    return brk || (t >= s_intT && t < s_intT + intLen());
}

void intEnable() {
    if (intLine() && CPU::stFrame > CPU::tstates) CPU::stFrame = CPU::tstates ? CPU::tstates : 1;
}

uint32_t nextEventT() {
    return s_intT > (int32_t)CPU::tstates && (uint32_t)s_intT < s_lineT ? (uint32_t)s_intT : s_lineT;
}

// ---------------------------------------------------------------------------
// Ports. The access is 4 T: 3 before the data, 1 after.

static uint32_t s_keyReads = 0;             // in this frame: BASIC at its prompt scans all the time

static inline bool motorOn() { return s_ctl & (s_128 ? 0x08 : 0x02); }

static uint8_t keyRow(uint16_t a) {
    const uint8_t r = (a >> 8) & 15;
    s_keyReads++;
    return r < 10 ? keys[r] & LynxTape::inj[r] : 0xFF;
}

// The tape input, 1 = high. Fast load runs the deck without guest time: nothing to hear.
static bool tapeIn() {
    const bool e = LynxTape::ear();
    const bool hi = e && !Tape::fastLoadEnabled();
    if (hi != s_tapeHi) { audioTo(CPU::tstates); s_tapeHi = hi; }
    return e;
}

uint8_t portIn(uint16_t a) {
    CPU::tstates += 3;
    uint8_t v = 0xFF;
    const uint8_t p = (uint8_t)a;
    if (s_128) {
        if ((p & 0x46) == 0x00) v = keyRow(a);
        else if ((p & 0x46) == 0x02) v = !motorOn() || tapeIn() ? 0xFF : 0xFB;
        else if ((p & 0x7F) == 0x7A) v = joy[0];
        else if ((p & 0x7F) == 0x7B) v = joy[1];
    } else {
        if (p == 0x80) {
            v = keyRow(a);
            if (motorOn() && !tapeIn()) v &= 0xFE;
        }
        else if ((p & 0x7F) == 0x7A) v = joy[0];
        else if ((p & 0x7F) == 0x7B) v = joy[1];
    }
    if ((p & (s_128 ? 0x47 : 0xC7)) == (s_128 ? 0x07 : 0x87)) {    // 6845 data
        v = 0;
        if (s_sel >= 10 && s_sel < 16) v = s_reg[s_sel];
    }
    if ((p & 0x7C) == 0x50 && !s_48) v = LynxFdc::in(p & 3);
    CPU::tstates += 1;
    return v;
}

static void crtcWrite(uint8_t v) {
    if (s_sel >= 16) return;
    catchUp();
    s_reg[s_sel] = v;
    if (s_sel == 10 || s_sel == 11 || s_sel == 14 || s_sel == 15) cursorLine((int32_t)CPU::tstates);
}

void portOut(uint16_t a, uint8_t v) {
    CPU::tstates += 3;
    const uint8_t p = (uint8_t)a;
    if ((p & 0x7F) == 0x58) {
        if (!s_48 && s_fdc != (v & 0x1F)) { s_fdc = v & 0x1F; LynxFdc::control(s_fdc); remap(); }
    } else if ((p & 0x7C) == 0x54) {
        if (!s_48) LynxFdc::out(p & 3, v);
    } else if (!s_128 && (a & 0x207F) == 0x207F) {
        if (s_bank != v) { s_bank = v; remap(); }
    } else if (s_128 ? !(p & 0x40) : (p & 0xC0) == 0x80) {
        switch ((p >> 1) & 3) {
        case 0:
            if (s_ctl != v) {
                catchUp();
                audioTo(CPU::tstates);
                if ((s_ctl ^ v) & (s_128 ? 0x10 : 0x1C)) gateChange();
                const bool m = motorOn();
                s_ctl = v;
                remap();
                if (motorOn() != m) { s_tapeHi = false; LynxTape::motor(!m); }
            }
            break;
        case 1:
            if (s_128 && s_bank != v) { s_bank = v; remap(); }
            break;
        case 2:
            audioTo(CPU::tstates); s_dac = v & 0x3F;
            if (motorOn()) LynxTape::dac(s_dac);
            break;
        case 3:
            if (p & 1) crtcWrite(v); else s_sel = v & 31;
            break;
        }
    }
    CPU::tstates += 1;
}

// ---------------------------------------------------------------------------
// Frame, reset, snapshot

void frameEnd() {
    catchUp();
    audioTo(CPU::statesInFrame);
    s_audT = 0;
    const int32_t fr = (int32_t)CPU::statesInFrame;
    s_t3 -= fr * 3;
    s_end3 -= fr * 3;
    s_lineT = s_end3 > 0 ? (uint32_t)(s_end3 + 2) / 3 : 0;
    s_intT = s_intT > T_LONG_AGO ? s_intT - fr : T_LONG_AGO;
    LynxTape::frameEnd(s_keyReads, motorOn());
    LynxFdc::frameEnd();
    s_keyReads = 0;
}

static void ownPaging() {
    MemESP::romInUse = 0;
    MemESP::p3special = 2;          // recoverPage0() keeps out of window 0
    MemESP::pagingLock = 0;
    remap();
}

void reset() {
    if (!s_rom) bindRoms();
    LynxTape::motor(false);
    LynxFdc::reset();
    if (!s_aud) s_aud = (uint8_t*)tryCalloc(AUD_N);
    buildTables();
    s_twoOk = false;
    s_bank = s_ctl = s_fdc = s_dac = 0;
    s_audT = s_audAcc = 0;
    s_tapeHi = false;
    // The 6845 keeps its registers through a reset; its counters restart.
    s_t3 = 0;
    s_seg = 0;
    s_intT = T_LONG_AGO;
    frameStart();
    lineStart();
    ownPaging();
}

void draw(unsigned int n, bool) { CPU::tstates += n; }
void drawOpcode(bool) { CPU::tstates += 4; }

uint32_t snapSave(uint8_t* out) {
    SnapOut o(out);
    o.u8(1);
    o.u8(s_bank); o.u8(s_ctl); o.u8(s_fdc); o.u8(s_dac);
    o.raw(s_reg, sizeof(s_reg));
    o.u8(s_sel); o.u8(s_vcc); o.u8(s_ra); o.u8(s_adj); o.u8(s_vde ? 1 : 0); o.u8(s_field);
    o.u16(s_rowMa); o.u16(s_line);
    o.u32((uint32_t)s_t3); o.u32((uint32_t)s_end3); o.u32((uint32_t)s_intT);
    return o.n;
}

bool snapLoad(const uint8_t* in, uint32_t n) {
    SnapIn i(in, n);
    if (i.u8() < 1) return false;
    s_bank = i.u8(); s_ctl = i.u8(); s_fdc = i.u8(); s_dac = i.u8();
    i.raw(s_reg, sizeof(s_reg));
    s_sel = i.u8(); s_vcc = i.u8(); s_ra = i.u8(); s_adj = i.u8(); s_vde = i.u8() != 0; s_field = i.u8();
    s_rowMa = i.u16(); s_line = i.u16();
    s_t3 = (int32_t)i.u32(); s_end3 = (int32_t)i.u32(); s_intT = (int32_t)i.u32();
    if (!i.ok) { reset(); return false; }
    s_lineT = s_end3 > 0 ? (uint32_t)(s_end3 + 2) / 3 : 0;
    s_seg = 0;
    ownPaging();
    return true;
}

} // namespace Lynx

#endif // LYNX_ROM
