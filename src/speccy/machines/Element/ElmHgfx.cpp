// HGFX renderer and planar engine: see ElmHgfx.h. Flash. core0 only queues what the guest
// writes and core1 runs the engine and draws the frame, the way the TS-Conf and Next
// renderers split the work; nothing reads the pixels back but the chunky windows, which
// take the direct path (docs/element-zx-plan.md).
#include "speccy/devices/gs/GS.h"
#include "speccy/machines/Element/ElmHgfx.h"
#include "app/CodeOverlay.h"
#include "speccy/machines/Element/Element.h"
#include "speccy/machines/Element/ElmTail.h"
#include "speccy/machines/Element/ElmSprite.h"
#include <string.h>
#include <stdlib.h>
#include <algorithm>

#include "app/Buffer.h"
#include "app/Debug.h"
#include "app/TryAlloc.h"
#include "speccy/core/MemESP.h"
#include "app/ESPectrum.h"
#include "speccy/video/Video.h"
#if !HOST_BUILD
#include <hardware/xip_cache.h>   // the core1 queue through the uncached alias (ensure)
#include <hardware/sync.h>        // __dsb: the blit rows through the non-allocating alias (psramRow8)
#endif
#include "speccy/z80/CPU.h"
#if HOST_BUILD
extern volatile bool host_slot_guard;   // host_video.cpp: PICOSPECCY_SLOTWATCH
#endif
#if ELM_PALW
extern "C" {
extern volatile uint32_t g_palw_own[8];
extern volatile uint32_t g_palw_n;
typedef struct { uint8_t slot; uint32_t was, c, ra; } palw_ev_t;
extern palw_ev_t g_palw_ev[16];
uint32_t hdmi_palw_rgb(uint8_t i);
int hdmi_palw_verify(uint8_t i);
}
extern uint32_t g_palw_rgb[256], g_palw_c[256];
#endif

volatile bool g_elm_c1_live;
size_t getFreeHeap(void);
extern "C" size_t getLargestAllocatable(void);   // OSDMain.cpp (host: host_stubs)

#if PERF_HIST
void pcprof_dump();
#endif
#if PERF_TRACE
extern volatile uint32_t g_elm_batch[4];   // Z80_JLS.cpp elmLdirBatch / elmInirBatch: PERF counts
extern uint32_t g_elm_loop_n, g_elm_gen_n;   // Z80_JLS.cpp: Z80::exec_nocheck_elm entries, shared-loop instructions
extern uint32_t g_elm_ed_hist[256], g_elm_in_hist[256];   // Z80_JLS.cpp: ED second bytes the loop handed to the shared decoders, IN r,(C) ports
extern uint32_t g_elm_dd_hist[512], g_elm_ddcb_hist[256], g_elm_slow_hist[256];   // Z80_JLS.cpp: DD/FD second bytes (FD +256), DDCB op bytes, nx_slow first bytes
// " xx:n" for the k biggest of h[0..n), counts a frame; clears what it printed. FD entries print as 1xx.
static int histTop(char* line, int pos, int cap, uint32_t* h, int n, int k) {
    for (int j = 0; j < k && pos < cap - 14; j++) {
        int best = -1; uint32_t bv = 0;
        for (int i = 0; i < n; i++) if (h[i] > bv) { bv = h[i]; best = i; }
        if (best < 0) break;
        pos += snprintf(line + pos, cap - pos, best > 255 ? " F%02X:%u" : " %02X:%u", best & 255, (unsigned)(bv / 60));
        h[best] = 0;
    }
    return pos;
}
namespace Elm { extern uint32_t g_elm_kw[2], g_elm_ps[2], g_elm_idle[2]; }
extern volatile uint32_t g_c1_loop_us[3];   // main.cpp render_core (PERF_TRACE): core1 us in sd_async_pump / GS::pump / Hgfx::core1Pump
#if HOST_BUILD && PERF_TRACE
volatile uint32_t g_c1_loop_us[3];          // the host has no render_core: stays 0
#endif   // Element.cpp: key-wait skips / passes, SoundDMA poll skips / passes
namespace Elm { extern uint32_t g_elm_io_cnt[8], g_elm_io_us[5], g_elm_fd_why[8], g_elm_fd_kind[8], g_elm_fd_src[8]; }   // Element.cpp: DMA / FastDMA bytes and core0 us a window
#endif

namespace Hgfx {

uint8_t mode, g20;
static uint8_t s_e20;               // g20 as the engine has reached it in the queue (core1)
bool rgbOrder, radastan;
uint8_t radBank, radPad, keyColour;
uint16_t radOffset;
const uint8_t* keyTop;
const uint8_t* keyBottom;
const uint8_t* hrxcTable;
uint8_t giga, gigaAuto;
const uint8_t* gigaOther;

// ZX and HRC: black has no bright, so key 0 takes colour 8 too (and back). HRXC: the
// key is one index of the 32, "determined by a colour index, not by a colour content"
// (Reference); the ZX rule there made 0, 8 and 24 transparent under key 16 (HRXCIMGS).
static inline bool keyIs(uint8_t c) {
    return c == keyColour || (mode != 2 && !(keyColour & 7) && !(c & 7));
}
// keyIs for the 32 indices a pair cell can carry (INK 0-15, PAPER 0-15 or 16-31), one bit
// each, built by renderFrame once a frame: pairRowFast (RAM window) called keyIs out of line
// in FLASH through a veneer, twice a KeyLayer cell - ~90 % of the time the NeoGS starved
// beside the pair draw was inside pairRowFast / keyIs (hw 2026-11-20, core1 gap profile).
static uint32_t s_keyMask;

static uint8_t* s_buf;              // 128K, PSRAM
// Buffer 1 in SRAM (h1Manage, at()): the half's offsets [s_h1Base - BUF1, +s_h1Size) live
// in s_h1 (the arena), everything else in s_buf. The range STARTS at #0000, the picture
// (48 KB), and runs as far as the arena goes (up to H1_END, the farthest a window of
// PF2026 reaches). A chunky window across its end is a SPLIT window (chunkyRead): the
// guest's reads of it go byte by byte through Elm::g_elm_split (CPU.cpp gsDmaPeek8,
// Elm::busRead), its writes went through at() anyway. PF2026 slides its two windows over
// the whole buffer (OffsetY 0..168 in steps of 4, ~13 mappings a frame, bench census
// 2026-11-16), so no edge inside the buffer is ever safe and the old rule - the half goes
// back to PSRAM on the first window across an edge - needed all 58 KB in ONE piece,
// which the eLeMeNt's heap does not have (the largest piece is the 56 KB overlay region,
// hw 2026-11-16, and 49 KB on a plain build). A split window needs the generic read
// path: below #4000 (level-1 fastmem serves #4000+ only) it always is; a window at
// #4000+ across the edge still sends the half back.
// H1_MIN: the hw's largest piece was 49 132 B against the picture's 49 152 (DVp2w, PERF
// without HIST, 2026-11-16): the arena takes what there is, whole rows, and the last rows
// of the picture stay in PSRAM. The row blocks (sramPromote) want the full 48 KB and fall
// back to their own mallocs with a smaller arena.
enum { H1_END = 0xE800, H1_MIN = 24 * 1024 };   // 40 -> 24 KB 2026-11-18: hw missed a 40 380 B largest piece by 580 B twice; the arena takes what there is (rows from the top)
static uint8_t* s_h1;
static uint32_t s_h1Base, s_h1Size;  // absolute offset of s_h1[0] in the 128 KB space, length
static uint8_t s_h1Edge;             // demotions by a window across an edge; 3 = this program does not fit
static uint8_t s_h1Retry;
static bool s_h1Stale;               // a window was mapped into it and it went back: remap again
static void h1Off(bool keep, const char* why = "");
void pairPushPoll();
extern volatile bool g_pairPushNow;
// ONE SRAM block for the whole eLeMeNt session (arenaEnsure, at Elm::reset while the heap
// is still whole): buffer 1's half in direct mode (s_h1) or the row blocks of either
// buffer otherwise (sramPromote), never both. Taken at the moment of need it was not
// there any more: 60 KB free when PF2026 ran against 72 KB wanted (hw 2026-11-16).
static uint8_t* s_arena;
// ...or, a third user, the HRC Gigascreen mix's frame before (gigaArenaManage): its first
// s_gigaArenaRows rows live in the arena, the rest in s_buf. 0 = not in the arena.
static uint16_t s_gigaArenaRows;
static bool s_sramArena;             // the row blocks are slices of s_arena (not freed one by one)
static uint16_t s_sramOwn;           // ...except these (bit = s_sram index): the heap's, past the arena
// HGFX 1 is two 49152-byte buffers and COPY walks them every frame: while the heap has
// room they live in SRAM (the XIP port was the limit, core0's guest pages share it).
// Each is six blocks of 32 rows: 136 KB are free on this machine, but in regions and
// between small blocks, and neither 49 nor 24 KB in one piece got through on hardware.
// Off for the chunky windows, whose pointers assume the PSRAM layout.
enum { SRAM_SHIFT = 5, SRAM_ROWS = 1 << SRAM_SHIFT, SRAM_BLOCK = SRAM_ROWS * 256, SRAM_PER = HEIGHT / SRAM_ROWS,
       SRAM_N = SRAM_PER * 2, SRAM_KEEP = 16384 };
static uint8_t* s_sram[SRAM_N];     // buffer * SRAM_PER + y / SRAM_ROWS
static bool s_sramOn[2];
// Only what needs it pays, and at most ONE buffer (48 KB): a buffer moves when core1
// keeps falling behind, the one that costs more PSRAM transactions first. HGFXAGON
// copies a whole screen a frame: with both buffers in PSRAM that is ~30k line fills and
// write-backs = ~18 ms of core1, so 50 FPS needs the destination in SRAM; the source
// reads it then still takes from PSRAM are a third of that.
enum { SRAM_MAX = 1 };
static volatile uint32_t s_use[2];  // PSRAM transactions a buffer would cost: writes x2
static uint8_t s_lagFrames, s_lagWindow;
static uint32_t s_waitedUs;         // this frame's wait for core1 (frameEnd)
static uint8_t s_sramRetry;         // half-second windows before a refused move is tried again
// Dirty units: one bit per 256 bytes of the 128 KB space, set by every store the engine
// makes (core0 in direct mode, core1 otherwise), taken and cleared by the draw at its
// start. A row whose units are clean since the last draw is still in the framebuffer
// as drawn, so the draw skips it: Another World changes its picture every third frame,
// a sprite game touches a few rows, and a whole 256x192 draw was 14-20 ms of core1
// (hw 2026-11-16). A mark lost to the race between a core0 `|=` and the draw's
// exchange cannot happen (the exchange returns the old word, the `|=` writes old |
// bit after it); a mark set during the draw is drawn now and again next time.
// A draw is FULL (every row) when anything the mapping depends on moved: s_fullDraw
// (mode, palette, repaint, reset), the draw key (shown buffer, feature, g20), the ZX
// layer under index 0 (its writes are not tracked), or every tenth partial draw, so
// whatever painted over the framebuffer (a toast's carve) is gone within ten.
static volatile uint32_t s_dirty[BUF_SIZE / 256 / 32];
static volatile bool s_fullDraw = true;
static uint32_t s_drawKey = ~0u;
static uint8_t s_partialDraws;
static uint32_t s_drawnBytes;       // of the last draw: the buffer's PSRAM cost (s_use)
static void dirtyAll() { for (uint32_t i = 0; i < BUF_SIZE / 256 / 32; i++) s_dirty[i] = ~0u; }
// The hot path sits in the Z80 DMA window: always loaded on this machine.
#define ELM_HOT __attribute__((section(".time_critical.dmaloop"), noinline))
// The helpers of that path are forced inline: at -Os GCC left e16 / rowOf / zxRow / put8
// as functions in FLASH, reached from the RAM code through veneers, several per guest
// byte (objdump of the 2026-11-05 build), on the XIP port the PSRAM buffers share.
#define ELM_INL static inline __attribute__((always_inline))
// The row renderers of the draw (hamLine, outDirect, outPair, the map loops): FLASH for
// now. In the window they cost 1.5 KB of .dmaovl, and .dmaovl already reaches below
// __ftovl_win_start, so every byte there lowers the pre-apply heap ceiling of EVERY
// machine: a warm reboot with the USB stack's hole mid-heap put the boot framebuffer in
// 8 chunks with 3 KB left and Config::load panicked (hw 2026-11-17, three reboots in a
// row). Their own window at the .nxovl addresses (the plan's "Next and eLeMeNt resident
// mutually exclusive") is the place for them, not .dmaovl.
#define ELM_ROW
// s_dirty above. The RAM callers mark ONE unit, the one holding the row's first byte (a
// row store) or the byte itself (chunkyWrite): the draw tests every unit of a row's byte
// range, which always holds the row's first unit, so one bit per row is enough and the
// window pays a handful of bytes per site (a two-unit mark was 50 B a site, .dmaovl
// overflowed). The flash callers (chunkyWriteRun, up to a whole run) mark the range.
ELM_INL void dirtyMark(uint32_t a) {
    const uint32_t u = a >> 8;
    s_dirty[(u >> 5) & (BUF_SIZE / 256 / 32 - 1)] |= 1u << (u & 31);
}
static void dirtyMarkRun(uint32_t a, uint32_t n) {
    for (uint32_t u = a >> 8, ue = (a + n - 1) >> 8; u <= ue; u++) s_dirty[(u >> 5) & (BUF_SIZE / 256 / 32 - 1)] |= 1u << (u & 31);
}
static uint8_t* s_col;              // the colour table, PSRAM
// The slots paletteProgram deals (PAL_K, palSlot below). On VGA and on HDMI every index
// is a colour (hdmi_palette_slot_writable): sync, preambles and the Data Islands are
// command words on the HSTX TMDS back-end and, since the counted converter of
// 2026-12-18 (hdmi_conv_prog.h), control-page slots on the PIO one, which kept them in
// palette entries until then (168 slots, kSlots; the TV / TFT display builds still do).
// So 54 more are free: 184..243 and 245..254. Still out: 0..15 (the ZX colours),
// 152..167 (the nm:: UI block), 244 (the HSTX scanline grey) and 255 (the fill outside
// the framebuffer). HAM's picture palette stays on 168 (HAM_K: 222 was tried 2026-12-18
// and bought 1-3 % of picture error, see hamProgram); the fallback cube grew from 6x7x4
// to 6x9x4 (CUBE_*). Both go through palSlot.
#if defined(VGA_HDMI) || HOST_BUILD
enum { PAL_K = 222 };
enum { CUBE_R = 6, CUBE_G = 9, CUBE_B = 4 };
#else
enum { PAL_K = 168 };
enum { CUBE_R = 6, CUBE_G = 7, CUBE_B = 4 };
#endif
enum { HAM_K = 168, CUBE_N = CUBE_R * CUBE_G * CUBE_B };
static_assert(CUBE_N <= PAL_K, "the cube lives on palSlot's slots");
static struct Hot {                 // read per pixel: heap
    uint8_t map[256], pidx[256], zxp[16], line[720], line2[720], slots[720];
    uint32_t pal[16], nib[16];      // nib: a nibble of pixel bits as a byte mask, left pixel low
    // core0 scratch for frameSetup / pairPalette: as locals they were 4 KB on top of the
    // pair driver's 2 KB, past the 8 KB core0 stack (HGFX 2 hung the board, 2026-11-01).
    uint32_t rgb[256], hist[256], h[256];
    // paletteProgram: which of the 168 slots an index holds (0xFF none), the colour each
    // slot was given, and which indices sit on a nearest colour rather than their own.
    uint32_t slotCol[PAL_K];
    uint8_t mapK[256], approx[256], claim[PAL_K];
    // HRXC's own pair table (pairLutUpdate): the pairs the last frame drew, counted.
    uint16_t cnt[256];
    uint8_t lut[256];
    bool lutOn;
    uint8_t sprMap[256];            // the slot of each sprite colour (spriteMap)
    uint8_t sprK[256];              // ... the slot it owns (0xFF: shares one or sits on the nearest)
    uint32_t colRgb[64];            // HAM: the table's first 64 colours as RGB, taken per frame (s_col is PSRAM)
}* s_hot;
static uint8_t palSlot(int k);
static uint8_t s_cube[CUBE_N];
// HAM8 colours (owner's choice 2, 2026-11-02): a median-cut palette of the picture on
// the HAM_K slots plus a light 4x4 ordered dither; the fixed CUBE_R x G x B cube with a strong
// 2x2 dither stays as the fallback. The histogram (RGB 4:4:4 bins, every fourth row)
// is taken on core0 twice a second; the bin -> slot table fills on core1 as bins turn
// up (0xFF = not yet), so a new palette costs no full nearest-colour pass.
// HAM_MAX_MSE on the level-split median cut (2026-11-22): photos (HGFXHAM8) 29..146,
// HAMCOLOR's gradient 335..422 (the sort cut gave 34..166 and 447..537, threshold 300).
// On 222 slots (2026-12-18, host): photos 14..102, HAMCOLOR 210..319 (it crossed the old 230
// on one frame in twelve and flipped to the palette and back), so the threshold follows HAM_K.
// HAM_DITHER 10 -> 5 the same day: at 10 the grain doubled the per-pixel error and bought
// no tone (model: 245 / 74 at 10, 142 / 74 at 0; with the true-colour slot means 132 / 43 at 5).
enum { HAM_BINS = 4096, HAM_DITHER = 5, HAM_MAX_MSE = HAM_K >= 222 ? 160 : 230, HAM_STICK = 3 * 16 * 16 };   // a slot keeps its colour within 16 levels a channel
static struct Ham {
    uint8_t lut[HAM_BINS];
    uint32_t rgb[HAM_K];                // the colour of each slot
    uint8_t n;                          // slots in use, 0 = the cube
}* s_ham;
static volatile bool s_hamCubeLut;      // lut holds the cube tables (hamCubeLutBuild), n = 0
struct HamBox { uint16_t lo, hi; uint32_t w; uint8_t mn[3], mx[3]; uint8_t axis; uint32_t score; };   // score/axis: fit's best cut
static uint16_t* s_hamTmp;              // counts + bin order, then the boxes: PSRAM
static uint8_t s_hamHold;
static uint8_t s_hamLate;               // frames the due re-check has waited for slack (frameSetup)
static bool s_hamCubeOn;                // the slots hold the cube
static bool s_pair, s_zxPair, s_palValid, s_pairWant2;
// HRXC: the pairs of the last frame by TABLE INDEX (64 x 64, the bottom screen's are
// +32), heap, only while mode 2 is up. See pairLutUpdate.
static uint16_t* s_cnt2;
static uint8_t s_pairHold;
static uint8_t s_scroll[8];         // h18..h1F, the display scroll (scrollReg)
static uint8_t s_scrollL[8];        // ... as the frame being drawn has it (displayLatch)
// What the display reads outside the queue, taken at the frame end that posts the draw
// (the drawing core is idle): the scroll and the sprite table of THIS frame.
static void displayLatch();
// The shown buffer of a program that draws through the chunky window (WOLF2026: two
// buffers, draws the hidden one, flips VP bit 0, starts on the other at once). Its bytes
// land in the buffer as the Z80 stores them, not through the queue, so the buffer the
// display reads must follow the register the same way: with the flip waiting in the queue
// behind Q_DRAW (which itself waits for the beam, up to 25 ms) the draw read the OLD
// buffer while the program was already clearing it - every second column of the floor
// band in the lower rows, one frame in ten (hw video 2026-12-30, wolf4; before the strided
// FastDMA path core0 was too slow to get that far). liveShown(): Elm's VP store with a
// chunky window mapped; renderFrame reads it per row and changes buffer mid-draw, as the
// hardware's display does.
static volatile uint8_t s_liveShown;    // bit 0 the buffer, bit 7 live
void liveShown(bool on, uint8_t vp) {
#if HOST_BUILD
    static int was = -1;
    if (was != (int)on) { was = on; Debug::log("[ELM] live shown buffer %s (vp %02X)", on ? "on" : "off", vp); }
#endif
    s_liveShown = on ? (uint8_t)(0x80 | (vp & 1)) : 0;
}
static uint8_t s_r[REG_COUNT];      // as the guest wrote them, core0
static uint8_t s_e[REG_COUNT];      // as the engine has reached them in the queue
static inline int16_t s16(uint8_t r) { return (int16_t)(s_r[r] | (s_r[r + 1] << 8)); }
ELM_INL int16_t e16(uint8_t r) { return (int16_t)(s_e[r] | (s_e[r + 1] << 8)); }
// The core1 queue: core0 writes s_qw, core1 s_qr, both free-running. In PSRAM, one
// frame of a heavy demo is ~8000 entries. Bits 31..29 kind, the rest as below.
// The queue lives in SRAM, 4 K entries = 16 KB of heap (2026-11-22). In uncached PSRAM the
// store itself stalled core0 (HAMCOLOR: cpu 21.2 -> 18.3 ms, realFPS 41.9 -> 48.8, core1's
// engine 9.0 -> 5.8 ms, hw elmham5p). Sized by [HGFX] qdepth (hw elmq1p / elmq2p): only
// HAMCOLOR goes deep - a whole frame piles up while core1 holds Q_DRAW for the beam - and
// 4 K fills ~12 times a minute for ~1.5 ms each with realFPS still at the 48.8 ceiling, the
// same as 8 K; PF2026 / LIMSHOWM stay at 1, HGFXAGON at 1.5-2.9 K. PSRAM if the heap says no.
// ELM_Q_SRAM=0 (CMake) puts it back in PSRAM for an A/B; ELM_Q_LOG2 sets the size.
#ifndef ELM_Q_SRAM
#define ELM_Q_SRAM 1
#endif
#ifndef ELM_Q_LOG2                       // the queue's size, 2^n entries
#define ELM_Q_LOG2 (ELM_Q_SRAM ? 12 : 14)
#endif
enum : uint32_t { Q_N = 1u << ELM_Q_LOG2, Q_VRAM = 0u << 29, Q_REG = 1u << 29, Q_CMD = 2u << 29, Q_DRAW = 3u << 29, Q_RUN = 4u << 29,
                 Q_BYTES = 5u << 29, Q_SNAP = 6u << 29,
                 Q_BROWS = 1u << 25,    // with Q_BYTES: FastDMA rows (writeVramRows / execRowsQ)
                 Q_REG2 = 7u << 29 };   // two register writes: r1 << 8 | v1 in bits 0-12, r2 << 8 | v2 in bits 13-25 (writeRegFast)
static uint32_t* s_q;
static volatile uint32_t s_qw, s_qr, s_drawPosted, s_drawDone;
static bool s_direct;               // chunky windows are mapped: the engine stays on core0
// Consecutive COPY writes are one queue entry: HGFXAGON's 7800 a frame are ~200 runs.
// Two words: the run, then the offset the Z80 read from — HE2025 replicates a 2-byte
// pattern along a row with an overlapping LDIR (read at HL, write at HL+2), and the
// ROM's scroll copies a line up the same way; the pixels come from the READ's position.
static uint16_t s_runOff, s_runLen, s_runSrc;
// Consecutive plain writes (INK / ATTR) are one entry too: a header (offset, count,
// the read flag) and the bytes four to a word. FDMATEST blits 12 sprites a frame as 72
// FastDMA transfers of 288 bytes, 6 a row: 20.7k single entries overflowed the 16k
// queue every frame and core1 redid the row geometry per byte.
enum { BRUN_MAX = 32 };
static uint32_t s_bData[BRUN_MAX / 4];
static uint16_t s_bOff;
static uint8_t s_bLen;
static bool s_bRead;
static bool s_live, s_palDirty, s_palAll;
static bool s_slotsForeign = true;       // the video palette was written past slotCol (see spriteMap)
// Anything the picture depends on was written since the last frame was posted. A frame
// with nothing new is not drawn again where the picture is HGFX alone (no ZX layer under
// it, no HAM, no pair frame): Another World shows a new picture every third frame and
// the draw of 360x288 from PSRAM is most of a frame of core1. Every tenth frame is drawn
// anyway (a toast's carve going away, a video mode change).
static bool s_fbDirty = true;
static uint8_t s_cleanRun;
uint64_t g_busyUntil;                 // ElmHgfx.h: status() inline in the eLeMeNt loop
// The current mode's geometry: pixels, bits per pixel, the second buffer.
static int s_w = WIDTH, s_h = HEIGHT, s_stride = WIDTH, s_bpp = 8;
ELM_INL void dirtyRow(uint32_t rowA) { dirtyMark(rowA); }   // the row at rowA: its first unit
// The pair frame's staged palette (pairPalette, mode 2): core1 pushes it at the start of
// the draw it belongs to (pairPendApply), which the Q_DRAW gate starts only with the beam
// below the picture or in blanking (beamBelowPicture).
static uint32_t s_pairPendPal[16];
static volatile bool s_pairPendValid;
static bool s_superseding;               // frameEnd is replacing an unstarted draw: no late push of its palette (s_c0Hold)
static bool s_pairPendFull;
static inline bool beamBelowPicture() {
    const int beam = VIDEO::displayBeamRow();
    return beam < 0 || beam >= VIDEO::screenTopRows() + s_h;
}
// core1 cannot push it (hdmi_set_profi_ds80_mode keeps ~1 KB of locals, core1's stack is
// 2 KB: SIGBUS stackOvf on the first refresh, hw 2026-11-16 18:18): it raises
// g_pairPushNow at the draw's start and core0's line tick (VIDEO::tsDrawTick ->
// pairPushPoll) pushes within a line, the beam still below the picture. Pushed in
// core0 context only: frameSetup takes a push still due before it stages the next.
volatile bool g_pairPushNow;
#if PERF_TRACE
static uint32_t s_pPushPoll, s_pPushLate, s_pPushBeamMin = 999, s_pPushBeamMax, s_pPushCap;   // pushes: at the draw's start / late (frameSetup), beam row at the push
#endif
// core0 holds the beam watch: core1 only says it is at the gate (g_pairPushNow) and spins;
// core0, polling in every idle loop, pushes the palette the moment the beam is below the
// picture and releases core1 (g_pairPushNow = false). With core1 watching the beam and
// core0 pushing on a flag, the push landed 0.1-0.6 ms late and, on a core1 busy with the
// NeoGS, the 25 ms cap fired: "beam 1..240" at the push in a fade (hw 2026-11-16 19:25).
static volatile bool s_pairGo;           // core0 -> core1: the staged palette is in, draw now
void pairPushPoll() {
    if (!g_pairPushNow) return;
    if (!s_pairPendValid) { g_pairPushNow = false; s_pairGo = true; return; }
    if (!beamBelowPicture()) return;
    __sync_synchronize();
#if PERF_TRACE
    { const int b = VIDEO::displayBeamRow(); s_pPushPoll++;
      if (b >= 0) { if ((uint32_t)b < s_pPushBeamMin) s_pPushBeamMin = (uint32_t)b; if ((uint32_t)b > s_pPushBeamMax) s_pPushBeamMax = (uint32_t)b; } }
#endif
    s_pair = VIDEO::samPairSync(true, s_pairPendPal, s_pairPendFull ? s_pairPendPal + 12 : nullptr);
    s_pairPendValid = false;
    __sync_synchronize();
    s_pairGo = true;                     // core1 draws now
    g_pairPushNow = false;
}
// The hardware palette is APPEND-ONLY within a scene: a slot that pixels on screen refer
// to is never recoloured, a new colour takes a slot no drawn pixel uses. Any switch of a
// live slot recolours the frame on screen until the redraw, and no timing of that write
// can be made safe with one framebuffer: at once (noise, 1-2 frames), at any draw start
// (a draw from the top border is overtaken by the beam), at a draw start with the beam
// below the picture (the SD reads riding in core1's draw let the beam catch it) - all
// tried on PF2026, owner's recordings 2026-11-16. Which slots are live comes free from
// the LUT: it is filled lazily, bin by bin, by the pixels core1 draws, so the slots it
// holds are the slots on screen since it was last cleared. A colour with no near slot
// goes to a slot the LUT does not hold; with none left, to the nearest live slot (the
// one visible change, at a scene change).
static uint8_t s_hamSlotK[256];          // hardware slot -> HAM index k, 0xFF none
static void hamLiveSlots(bool* live) {    // live[k]: a drawn pixel maps to slot k
    for (int k = 0; k < HAM_K; k++) live[k] = false;
    const uint8_t* lut = s_ham->lut;
    for (int b = 0; b < HAM_BINS; b++) { const uint8_t k = s_hamSlotK[lut[b]]; if (k != 0xFF) live[k] = true; }
}
static uint32_t s_b1 = BUF1;
static void sramOff(bool keep);
// DISPLAY_MODE (h20, with g_zxi_020 bit 6): the mode the DISPLAY reads the memory by,
// HGFX 03-09; drawing, windows and interrupts stay on g_zxi_001's. d_*: the display's
// geometry, the engine's own (s_w ...) unless h20 says otherwise. Changed at the frame
// end with the drawing core drained (dispRefresh); "from the next line" needs the Copper.
static uint8_t s_h20, s_dm;
static int d_w = WIDTH, d_h = HEIGHT, d_stride = WIDTH, d_bpp = 8;
static uint32_t d_b1 = BUF1;
struct Geo { uint16_t w, h; uint8_t bpp; bool two; };
static const Geo kGeo[10] = {
    { 256, 192, 8, true },  { 256, 192, 8, true },  { 256, 192, 8, true },
    { 256, 192, 8, true },                         // 3 HGFX 1
    { 512, 192, 8, false },                        // 4 HGFX 2
    { 512, 384, 4, false },                        // 5 HGFX 3
    { 720, 546, 2, false },                        // 6 HGFX 4
    { 720, 576, 2, false },                        // 7 HGFX 5
    { 360, 288, 4, true },                         // 8 HGFX 6
    { 360, 288, 8, false },                        // 9 HGFX 7
};
static inline uint8_t dispWant() {
#if HOST_BUILD
    // Bench: PICOSPECCY_ELM_DISPMODE=<3-9> shows any HGFX program through another display mode.
    static int force = -1;
    if (force < 0) { const char* e = getenv("PICOSPECCY_ELM_DISPMODE"); force = e ? atoi(e) : 0; }
    if (force >= 3 && force <= 9 && mode >= 3) return (uint8_t)force;
#endif
    return mode >= 3 && (g20 & 0x40) && s_h20 >= 3 && s_h20 <= 9 ? s_h20 : mode;
}
static void dispSet(uint8_t m) {
    const Geo& g = kGeo[m < 10 ? m : 0];
    d_w = g.w; d_h = g.h; d_bpp = g.bpp; d_stride = g.w * g.bpp / 8; d_b1 = g.two ? BUF1 : 0;
    s_dm = m;
}
static inline const uint8_t* dispBuf(int n) { return s_buf + (n ? d_b1 : 0); }
static inline uint8_t pxGetD(const uint8_t* row, int x) {
    if (d_bpp == 8) return row[x];
    if (d_bpp == 4) return (row[x >> 1] >> (x & 1 ? 0 : 4)) & 15;
    return (row[x >> 2] >> (6 - (x & 3) * 2)) & 3;
}

// 6144 bytes in every mode (HGFX-4EN: "enough for half of the HiRes screen only ... we
// help ourselves with an offset"). Sized by the mode it covered #4000-#9FFF in HGFX 3,
// and SHRTEXT's stack, code and text buffer drew as dots.
int vramPages() { return 6144 / 256; }

void setMode(uint8_t m) {
    s_fbDirty = true;
    drain();
    sramOff(true);
    const bool h1Was = s_h1 != nullptr;
    h1Off(false, "setMode");               // the mode clears the buffers below anyway
    s_h1Edge = 0;
    // Selecting a mode clears both buffers. The Reference does not say so; SAM2HGFX
    // is the evidence: it re-selects HGFX 1 before every picture and draws only
    // planes 0-3 (PlanarMask 0F), and its intro text in planes 2-7 is gone on the
    // owner's screenshots (2026-11-02). Every other program selects the mode once,
    // before it draws.
    if (m && s_buf) memset(s_buf, 0, BUF_SIZE);
    s_fullDraw = true; dirtyAll();
    mode = m;
    const Geo& g = kGeo[m < 10 ? m : 0];
    s_w = g.w; s_h = g.h; s_bpp = g.bpp;
    s_stride = g.w * g.bpp / 8;
    s_b1 = g.two ? BUF1 : 0;
    dispSet(dispWant());
    if (h1Was) Elm::remap();          // a window may have pointed into the freed SRAM half
}

// A pixel of a packed row: the high bits are the left pixel.
static inline uint8_t pxGet(const uint8_t* row, int x) {
    if (s_bpp == 8) return row[x];
    if (s_bpp == 4) return (row[x >> 1] >> (x & 1 ? 0 : 4)) & 15;
    return (row[x >> 2] >> (6 - (x & 3) * 2)) & 3;
}
static inline void pxPlanar(uint8_t* row, int x, uint8_t v, uint8_t m) {
    if (s_bpp == 8) { row[x] = planar(row[x], v, m); return; }
    if (s_bpp == 4) {
        const int sh = x & 1 ? 0 : 4;
        row[x >> 1] = planar(row[x >> 1], (uint8_t)(v << sh), (uint8_t)((m & 15) << sh));
    } else {
        const int sh = 6 - (x & 3) * 2;
        row[x >> 2] = planar(row[x >> 2], (uint8_t)(v << sh), (uint8_t)((m & 3) << sh));
    }
}

// Buffer 1's picture in SRAM (mode 3 under chunky windows, h1Manage): PF2026 rewrites
// ~19 KB of it a frame through FastDMA and core1 draws it, both against PSRAM (memcpy
// 8.5 % of core0, draw 15-20 ms; hw 2026-11-16). The 48 KB at absolute offsets
// [s_h1Base, +s_h1Size) live in s_h1 then, everything else stays in s_buf; every access
// to the 128 KB space goes through at(), so the two never disagree. bufN() stays the
// plain PSRAM base: its callers are the other modes, and a mode change returns the half.
ELM_INL uint8_t* at(uint32_t a) {
    if (s_h1 && a - s_h1Base < s_h1Size) return s_h1 + (a - s_h1Base);
    return s_buf + a;
}
ELM_INL uint8_t* bufN(int n) { return s_buf + (n ? s_b1 : 0); }
ELM_INL uint32_t rowAbs(int n, int y) { return (n ? s_b1 : 0) + (uint32_t)y * s_stride; }   // offset in the 128 KB space
ELM_INL uint8_t* rowOf(int n, int y) {
    if (s_sramOn[n]) return s_sram[n * SRAM_PER + (y >> SRAM_SHIFT)] + (y & (SRAM_ROWS - 1)) * 256;
    return at(rowAbs(n, y));
}
ELM_INL uint32_t dstOff() { return ((s_r[REG_VP] >> 1) & 1) ? s_b1 : 0; }
ELM_INL uint32_t srcOff() { return ((s_r[REG_VP] >> 2) & 1) ? s_b1 : 0; }
static inline uint8_t* dstBuf() { return bufN((s_r[REG_VP] >> 1) & 1); }
static inline uint8_t* srcBuf() { return bufN((s_r[REG_VP] >> 2) & 1); }
ELM_INL int dstE() { return (s_e[REG_VP] >> 1) & 1; }
ELM_INL int srcE() { return (s_e[REG_VP] >> 2) & 1; }
static inline uint64_t now() { return CPU::global_tstates + CPU::tstates; }

bool hotEnsure() {
    if (!s_hot) {
        s_hot = (Hot*)Elm::tailAlloc(sizeof(Hot));   // per pixel: SRAM, the pages57 tail first
        if (s_hot) { memset(s_hot->mapK, 0xFF, sizeof s_hot->mapK); memset(s_hot->sprK, 0xFF, sizeof s_hot->sprK); memset(s_hot->claim, 0, sizeof s_hot->claim); memset(s_hot->cnt, 0, sizeof s_hot->cnt); s_hot->lutOn = false; }
        if (s_hot) for (int n = 0; n < 16; n++)
            s_hot->nib[n] = ((n & 8) ? 0xFFu : 0) | ((n & 4) ? 0xFF00u : 0) | ((n & 2) ? 0xFF0000u : 0) | ((n & 1) ? 0xFF000000u : 0);
    }
    return s_hot != nullptr;
}

bool ensure() {
    hotEnsure();
    if (!s_buf) {
        s_buf = (uint8_t*)Buffer::palloc(BUF_SIZE + COLOURS, Buffer::NEED_POINTER | Buffer::PREFER_PSRAM);
        if (s_buf) { memset(s_buf, 0, BUF_SIZE + COLOURS); s_col = s_buf + BUF_SIZE; }
        else Debug::log("[ELM] no memory for the HGFX buffers");
    }
    if (s_buf && !s_q) {
#if ELM_Q_SRAM
        s_q = (uint32_t*)tryMalloc(Q_N * sizeof(uint32_t));
        Debug::log("[ELM] core1 queue: %u entries in %s", (unsigned)Q_N, s_q ? "SRAM" : "PSRAM (no heap)");
        if (!s_q)
#endif
        s_q = (uint32_t*)Buffer::palloc(Q_N * sizeof(uint32_t), Buffer::NEED_POINTER | Buffer::PREFER_PSRAM);
#if !HOST_BUILD
        // The queue in PSRAM goes through the uncached, non-allocating alias on BOTH cores:
        // a cached store was a write-allocate line fill every other word (HAMCOLOR: 18 500
        // entries a frame, the store + dmb ~20 % of core0, hw PERF_HIST 2026-11-22; the
        // same cost as tsconf.md's DMA through XIP). Both sides uncached = no stale line to
        // invalidate; the range is cleaned + dropped from the cache once, before the switch.
        const uintptr_t p = (uintptr_t)s_q;
        if (p >= XIP_BASE && p < XIP_END) {
            const uintptr_t lo = (p - XIP_BASE) & ~(uintptr_t)7, n = ((p - XIP_BASE + Q_N * sizeof(uint32_t) + 7) & ~(uintptr_t)7) - lo;
            xip_cache_clean_range(lo, n);
            xip_cache_invalidate_range(lo, n);
            s_q = (uint32_t*)(p + (XIP_NOCACHE_NOALLOC_BASE - XIP_BASE));
        }
#endif
    }
    return s_buf && s_hot;
}

ELM_INL bool queued() { return s_q && !s_direct && g_elm_c1_live; }

// Everything queued has run and the last frame is on screen. Bounded: core1 never waits
// for core0, so only a dead core1 ends here.
ELM_INL void pushRaw(uint32_t e);
void drain();

// In and out of SRAM: the pixels travel. Only with the queue empty.
static void sramOff(bool keep) {
    if (!s_sramOn[0] && !s_sramOn[1]) return;
    drain();
    for (int n = 0; n < 2; n++) {
        if (!s_sramOn[n]) continue;
        s_sramOn[n] = false;
        for (int i = 0; i < SRAM_PER; i++) {
            uint8_t*& b = s_sram[n * SRAM_PER + i];
            uint8_t* home = s_buf + n * (uint32_t)BUF1 + i * (uint32_t)SRAM_BLOCK;
            if (b == home) { b = nullptr; continue; }   // a block that stayed in PSRAM by pointer
            if (keep) memcpy(home, b, SRAM_BLOCK);
            if (!s_sramArena || (s_sramOwn & (1u << (n * SRAM_PER + i)))) free(b);
            b = nullptr;
        }
        Debug::log("[ELM] HGFX buffer %d back to the heap, free %u", n, (unsigned)getFreeHeap());
    }
    s_sramArena = false;
    s_sramOwn = 0;
}
// Back to PSRAM (keep = the SRAM bytes are the live ones). core1 may be drawing from it.
static void h1Off(bool keep, const char* why) {
    if (!s_h1) return;
    drain();
    if (keep) memcpy(s_buf + s_h1Base, s_h1, s_h1Size);
    s_h1 = nullptr;                       // the arena stays for the next time
    s_h1Retry = 50;                       // a second before another try (a window across the edge)
    Debug::log("[ELM] HGFX buffer %d back to PSRAM (%s), heap free %u", s_h1Base ? 1 : 0, why, (unsigned)getFreeHeap());
}
// Into the arena only where the row-block promotion (sramPromote) cannot work: chunky
// windows mapped (direct), mode 3. Called once a frame from frameEnd.
// WHICH buffer's half (s_h1Pref, decided on every half-second window in frameEnd): the
// one core1 draws from while core0 keeps finding core1 still drawing (s_c1Limits) - with
// the other half in SRAM the draw read 48 KB of PSRAM a frame and the frame could not be
// shorter than it (PF2026, split2 hw 2026-11-16: buffer 1 in SRAM, NO gain); otherwise
// the buffer with the most PSRAM traffic (s_use: stores x2, the draw's reads x1), and
// it moves only when the other one has twice the traffic, at most every 5 s.
static uint32_t s_arenaSize;
static int8_t s_h1Pref = -1;          // -1: not decided yet (the shown buffer then)
static int8_t s_h1Cand = -1;          // the last window's answer, and how many windows in a row gave it
static uint8_t s_h1CandRun;
static bool s_c1Limits;               // last window: core1 was still drawing on half the frames or more
static uint8_t s_h1Hold;              // frames before the half may change buffers again
static volatile uint32_t s_drawUse[2];   // bytes the draw read from each buffer this window
// The arena LENT to the NeoGS page cache while nothing here uses it (GS::shLend, 2026-11-20):
// in the pair frame (LIMSHOWM's HRXC) and plain ZX screens its 57 KB sat idle while the card
// ran short of core1 time beside the draw. Lent after ARENA_LEND_IDLE frames with no half and
// no row blocks in it; asked back the moment one of them wants it (arenaForUs: that user
// tries again next frame, the card's cached pages go home first), then not lent again for
// ARENA_LEND_HOLD frames.
enum { ARENA_LEND_IDLE = 50, ARENA_LEND_HOLD = 250 };
static uint16_t s_arenaIdle, s_arenaHold;
static bool s_arenaLentLog;
static bool arenaForUs() {
    if (!GS::shLent()) {
        if (s_arenaLentLog) { s_arenaLentLog = false; Debug::log("[ELM] HGFX arena back from the NeoGS cache"); }
        return true;
    }
    GS::shReclaim();
    s_arenaIdle = 0; s_arenaHold = ARENA_LEND_HOLD;
    return false;
}
#ifndef ELM_ARENA_LEND
#define ELM_ARENA_LEND 1
#endif
static void arenaLendTick() {
    if (!ELM_ARENA_LEND || !s_arena || !GS::enabled) return;
    if (s_h1 || s_sramOn[0] || s_sramOn[1] || s_gigaArenaRows) { s_arenaIdle = 0; return; }
    if (s_arenaHold) { s_arenaHold--; return; }
    if (GS::shLent()) return;
    if (s_arenaLentLog) { s_arenaLentLog = false; Debug::log("[ELM] HGFX arena back from the NeoGS cache"); }
    if (++s_arenaIdle < ARENA_LEND_IDLE) return;
    s_arenaIdle = 0;
    GS::shLend(s_arena, s_arenaSize);
    if (GS::shLent()) { s_arenaLentLog = true; Debug::log("[ELM] HGFX arena lent to the NeoGS page cache (%u B)", (unsigned)s_arenaSize); }
}
static void h1Manage() {
    const bool want = s_direct && mode == 3 && s_dm == mode && s_buf && s_b1 == BUF1 && s_bpp == 8 && s_w == WIDTH && s_h == HEIGHT &&
                      s_stride == WIDTH && !s_sramOn[0] && !s_sramOn[1];
    if (!want) { if (s_h1) { h1Off(true, s_direct ? "mode" : "windows gone"); Elm::remap(); } return; }
    const int n = s_h1Pref >= 0 ? s_h1Pref : (s_r[REG_VP] & 1);
    if (s_h1) {
        if (s_h1Hold) { s_h1Hold--; return; }
        if ((s_h1Base ? 1 : 0) == n) return;
        h1Off(true, n ? "buffer 1 needs it" : "buffer 0 needs it");
        s_h1Retry = 0; s_h1Hold = 250;
        Elm::remap();
    }
    if (s_h1Retry) { s_h1Retry--; return; }
    if (!s_arena) return;                 // no arena this session: the half stays in PSRAM
    if (!arenaForUs()) return;            // lent to the NeoGS cache: back by a later frame
    // Windows across the arena's edges three times: this program's windows reach past what
    // the arena covers (PF2026 maps from #0000 and down to #E800 = 58 KB; the hw arena is the
    // 56 KB overlay region). Each round trip is a drain + a copy + a remap: stop, until the
    // mode or the machine changes.
    if (s_h1Edge >= 3) {
        if (s_h1Edge == 3) { s_h1Edge = 4; Debug::log("[ELM] HGFX buffer 1: windows reach past the arena, stays in PSRAM"); }
        return;
    }
    s_h1Size = s_arenaSize < H1_END ? s_arenaSize : H1_END;
    // Buffer 1 is the one the chunky windows map (8 KB slots): a window across the half's
    // end sends the half back to PSRAM (chunkyRead), three of those and it stays there
    // (s_h1Edge). With the end on a slot boundary no window can straddle it; the rows
    // past it take the PSRAM path (chunkyWriteRun), which is what the whole buffer did.
    if (n) s_h1Size &= ~0x1FFFu;
    s_h1Base = n ? BUF1 : 0;              // the picture first; the tail only as far as the arena goes
    drain();                              // core1 draws from the PSRAM copy until here
    memcpy(s_arena, s_buf + s_h1Base, s_h1Size);
    s_h1 = s_arena;
    Elm::remap();                         // the mapped windows re-read their pointers (chunkyRead)
    Debug::log("[ELM] HGFX buffer %d #%04X..#%04X in SRAM (the arena)", n, (unsigned)(s_h1Base - (n ? BUF1 : 0)), (unsigned)(s_h1Base - (n ? BUF1 : 0) + s_h1Size));
}
static void sramPromote() {
    if (s_direct || s_h1 || s_gigaArenaRows || s_dm != mode || !s_buf || s_bpp != 8 || s_w != WIDTH || s_h != HEIGHT || !s_b1) return;
    if (s_sramRetry) { s_sramRetry--; return; }
    if ((int)s_sramOn[0] + (int)s_sramOn[1] >= SRAM_MAX) return;
    const int n = s_sramOn[0] ? 1 : s_sramOn[1] ? 0 : s_use[1] > s_use[0];
    if (s_sramOn[n]) return;
    const size_t free0 = getFreeHeap();
    uint8_t** b = s_sram + n * SRAM_PER;
    // The arena holds as many whole blocks as it has (the Next region's usable 49 088 B
    // never fit all six: 49 152; hw 2026-11-18, HGFXAGON at PSRAM speed with a 48 896 B
    // arena beside it). The blocks past it keep their PSRAM bytes by pointer: at() and
    // the engine never know the difference, sramOff copies nothing back for them.
    if (s_arena && s_arenaSize >= SRAM_BLOCK && !arenaForUs()) return;   // lent to the NeoGS cache: next window
    if (s_arena && s_arenaSize >= SRAM_BLOCK) {
        const int inArena = (int)(s_arenaSize / SRAM_BLOCK) < SRAM_PER ? (int)(s_arenaSize / SRAM_BLOCK) : SRAM_PER;
        int heapN = 0;
        drain();
        for (int i = 0; i < SRAM_PER; i++) {
            uint8_t* src = s_buf + n * (uint32_t)BUF1 + i * (uint32_t)SRAM_BLOCK;
            if (i < inArena) { b[i] = s_arena + i * (uint32_t)SRAM_BLOCK; memcpy(b[i], src, SRAM_BLOCK); }
            // Past the arena: a heap block where the heap can spare it (the pages57 tail
            // took the machine's tables off it, elm-sram-plan item 1), else PSRAM by pointer.
            else if (getFreeHeap() >= SRAM_BLOCK + SRAM_KEEP && (b[i] = (uint8_t*)tryMalloc(SRAM_BLOCK)) != nullptr) {
                memcpy(b[i], src, SRAM_BLOCK);
                s_sramOwn |= (uint16_t)(1u << (n * SRAM_PER + i));
                heapN++;
            } else b[i] = src;
        }
        s_sramArena = true;
        s_sramOn[n] = true;
        Debug::log("[ELM] HGFX buffer %d in SRAM (the arena): %d of %d blocks + %d from the heap, heap free %u", n, inArena, SRAM_PER,
                   heapN, (unsigned)getFreeHeap());
        return;
    }
    int got = 0;
    while (got < SRAM_PER && getFreeHeap() >= SRAM_BLOCK + SRAM_KEEP &&
           (b[got] = (uint8_t*)tryMalloc(SRAM_BLOCK)) != nullptr) got++;
    if (got < SRAM_PER) {
        for (int i = 0; i < got; i++) { free(b[i]); b[i] = nullptr; }
        s_sramRetry = 20;                   // the heap may have room in ten seconds
    } else {
        drain();
        for (int i = 0; i < SRAM_PER; i++)
            memcpy(b[i], s_buf + n * (uint32_t)BUF1 + i * (uint32_t)SRAM_BLOCK, SRAM_BLOCK);
        s_sramOn[n] = true;
    }
    Debug::log("[ELM] HGFX buffer %d %s: %d of %d blocks, heap free %u -> %u", n, got == SRAM_PER ? "in SRAM" : "stays in PSRAM",
               got, SRAM_PER, (unsigned)free0, (unsigned)getFreeHeap());
}

// The arena: the largest free piece up to H1_END bytes, at least H1_MIN (a buffer's six row
// blocks), leaving ARENA_KEEP of heap.
enum { ARENA_KEEP = 12 * 1024 };
static_assert(H1_END >= SRAM_PER * SRAM_BLOCK, "the arena holds a buffer's row blocks too");
// The early claim (ESPectrum::setup, right after the framebuffer, eLeMeNt boots only):
// the Next region is whole then - 51 KB, buffer 0 and HGFXAGON's six row blocks fit.
// Claimed at Elm::reset it came after the audio / ZiFi / tape allocations had nibbled
// it to 40 KB (hw 2026-11-18: arena missed by 580 B, HGFXAGON 32 FPS on PSRAM).
void arenaClaimEarly() {
    if (s_arena) return;
    const size_t f = getFreeHeap(), big = getLargestAllocatable();
    uint32_t want = H1_END;
    if (big < want + 64) want = big > 64 ? (uint32_t)((big - 64) & ~0xFFu) : 0;
    if (f < want + ARENA_KEEP) want = f > ARENA_KEEP ? (uint32_t)((f - ARENA_KEEP) & ~0xFFu) : 0;
    if (want < H1_MIN) { Debug::log("[ELM] HGFX SRAM arena not taken early: heap free %u, largest %u", (unsigned)f, (unsigned)big); return; }
    s_arena = (uint8_t*)tryMalloc(want);
    s_arenaSize = s_arena ? want : 0;
    Debug::log("[ELM] HGFX SRAM arena %s early (%u B; heap free %u, largest %u before)", s_arena ? "taken" : "refused",
               (unsigned)want, (unsigned)f, (unsigned)big);
}
void arenaEnsure() {
    if (s_arena) { ensure(); return; }   // claimed early: the tables still want their SRAM
    if (!ensure()) return;               // the per-pixel tables first: they want SRAM too
    const size_t f = getFreeHeap(), big = getLargestAllocatable();
    uint32_t want = H1_END;
    if (big < want + 64) want = big > 64 ? (uint32_t)((big - 64) & ~0xFFu) : 0;   // a malloc header, whole rows
    if (f < want + ARENA_KEEP) want = f > ARENA_KEEP ? (uint32_t)((f - ARENA_KEEP) & ~0xFFu) : 0;
#if HOST_BUILD
    // Bench: the hw heap's shape (PICOSPECCY_ELM_ARENA=57088 = the 56 KB overlay region).
    if (const char* e = getenv("PICOSPECCY_ELM_ARENA")) { const uint32_t cap = (uint32_t)atoi(e) & ~0xFFu; if (cap < want) want = cap; }
#endif
    if (want < H1_MIN) {
        Debug::log("[ELM] HGFX SRAM arena not taken: heap free %u, largest %u", (unsigned)f, (unsigned)big);
        return;
    }
    s_arena = (uint8_t*)tryMalloc(want);
    s_arenaSize = s_arena ? want : 0;
    Debug::log("[ELM] HGFX SRAM arena %s (%u B; heap free %u, largest %u before)", s_arena ? "taken" : "refused",
               (unsigned)want, (unsigned)f, (unsigned)big);
}
static void gsAhead(bool on);
void arenaFree() {
    gsAhead(false);
    if (!s_arena) return;
    if (GS::shLent()) {                   // core1 copies the card's pages home, then lets go
        GS::shReclaim();
        const uint64_t t0 = time_us_64();
        while (GS::shLent() && time_us_64() - t0 < 200000) {}
        if (GS::shLent()) {               // core1 never answered: losing 57 KB beats freeing what it uses
            Debug::log("[ELM] HGFX arena still lent to the NeoGS cache: kept, not freed");
            s_arena = nullptr; s_arenaSize = 0;
            return;
        }
    }
    sramOff(true);
    h1Off(true, "machine change");
    if (s_gigaArenaRows) { drain(); s_gigaArenaRows = 0; }   // the mix's last draw may still read it
    free(s_arena); s_arena = nullptr;
}
static inline void runFlush();
static void runFlushHot();
// The last frame's Q_DRAW: where it sits in the queue (frameEnd). Everything before it is
// engine work; nothing pushed after it while s_qw is still s_drawQw.
static uint32_t s_drawAt, s_drawQw;
// The NeoGS shares core1 with the draw (GS::pump between rows, rowPump): a 14-20 ms pair
// draw leaves it a third of its rate for that long, and with its default 2 ms backlog
// and 3.4 ms ring that was a sample hold every few ms (hw 2026-11-16, LIMSHOWM). Let the
// card run ELM_GS_AHEAD_MS ahead while the engine is on core1 (GS::setAhead).
enum { ELM_GS_AHEAD_MS = 24 };
static void gsAhead(bool on) {
    if (GS::enabled) GS::setAhead(on ? ELM_GS_AHEAD_MS : 0);   // setAhead lives in the GS overlay
}
static void drainWait(bool engineOnly) {
    if (!g_elm_c1_live) return;
    runFlush();
    const uint64_t t0 = time_us_64();
    for (;;) {
        const uint32_t qr = s_qr, qw = s_qw;
        if (qr == qw && s_drawDone == s_drawPosted) return;
        if (g_pairPushNow | g_cowRelease) c0Poll();   // core1 just started a draw that waits for its palette
        // Only the frame's draw left (waiting for the beam, or drawing): the engine's
        // queued work is done.
        if (engineOnly && qw == s_drawQw && (int32_t)(qr - s_drawAt) >= 0) return;
        if (time_us_64() - t0 > 200000) {
            Debug::log("[ELM] core1 queue stuck, back to core0");
            g_elm_c1_live = false;
            gsAhead(false);
            s_qr = s_qw; s_drawDone = s_drawPosted;
            return;
        }
    }
}
void drain() { drainWait(false); }

#if PERF_TRACE
static uint32_t s_pWaitUs, s_pPush, s_pDrop;          // core0
// The queue's depth right after a push (sizing the queue, 2026-11-22): the window's max, the
// session's max, and the frames whose max passed 1/2/4/8 K entries.
static uint32_t s_pQMax, s_pQMaxAll, s_pQFr, s_pQOver[4];
static uint32_t s_pQFullUs, s_pQFullN;  // core0 waiting on a FULL queue (wait= also holds the draw wait)
static uint32_t s_pPidxChg, s_pPalChg, s_pFullFlip, s_pLutPush;   // the pair frame: what moved per 60 frames
static uint32_t s_pLutFree, s_pLutLost, s_pLutLostPx;             // the last re-deal: free slots, drawn pairs dropped, their pixels
static uint32_t s_pDealH[8], s_pDealHb[8];                         // HRXC deal: the weights of indices 0..7 (top) and 32..39 (bottom) of the last frame
static uint8_t  s_pDealN, s_pDealSlots, s_pDealOwned;              // ...n, slots, indices that own a slot
static uint32_t s_pLutPal[16];                                     // ...and the 16 pair colours it dealt for
static volatile uint32_t s_pDrawUs, s_pDraws, s_pExecUs, s_pExecN, s_pCmdUs, s_pSkips, s_pRows;   // core1
static volatile uint32_t s_pDrMin = ~0u, s_pDrMax;   // core1: the dirty rows' range in the shown buffer this window
#endif

#if PERF_TRACE
ELM_INL void qDepth() { const uint32_t d = s_qw - s_qr; if (d > s_pQFr) s_pQFr = d; }
ELM_INL void qWait(uint32_t need) {
    if (Q_N - (s_qw - s_qr) >= need) return;
    const uint32_t t0 = time_us_32();
    while (Q_N - (s_qw - s_qr) < need) { }
    const uint32_t dt = time_us_32() - t0;
    s_pWaitUs += dt; s_pQFullUs += dt; s_pQFullN++;
}
#endif
ELM_INL void pushRaw(uint32_t e) {
#if PERF_TRACE
    s_pPush++;
    qWait(1);
#endif
    while (s_qw - s_qr >= Q_N) { }
    s_q[s_qw & (Q_N - 1)] = e;
    __sync_synchronize();
    s_qw = s_qw + 1;
#if PERF_TRACE
    qDepth();
#endif
}
// A two-word entry lands whole: core1 sees s_qw move once.
ELM_INL void pushRaw2(uint32_t e, uint32_t e2) {
#if PERF_TRACE
    s_pPush++;
    qWait(2);
#endif
    while (s_qw - s_qr >= Q_N - 1) { }
    s_q[s_qw & (Q_N - 1)] = e;
    s_q[(s_qw + 1) & (Q_N - 1)] = e2;
    __sync_synchronize();
    s_qw = s_qw + 2;
#if PERF_TRACE
    qDepth();
#endif
}
// A whole byte run lands at once, like the two-word entry.
ELM_INL void pushBytes() {
    const uint32_t n = s_bLen, words = (n + 3) >> 2;
    s_bLen = 0;
    const uint8_t* b = (const uint8_t*)s_bData;
    if (n == 1) { pushRaw(Q_VRAM | s_bOff | (uint32_t)b[0] << 16 | (s_bRead ? 1u << 24 : 0)); return; }
#if PERF_TRACE
    s_pPush++;
    qWait(words + 1);
#endif
    while (Q_N - (s_qw - s_qr) < words + 1) { }
    s_q[s_qw & (Q_N - 1)] = Q_BYTES | s_bOff | (n - 1) << 16 | (s_bRead ? 1u << 24 : 0);
    for (uint32_t w = 0; w < words; w++) s_q[(s_qw + 1 + w) & (Q_N - 1)] = s_bData[w];
    __sync_synchronize();
    s_qw = s_qw + words + 1;
#if PERF_TRACE
    qDepth();
#endif
}
// writeRegFast holds one register write back so the next one shares its queue word
// (HAMCOLOR: INDEX + OX + one VRAM byte a pixel, 3 words -> 2). Older than any run: the
// runs are flushed before it is taken, and a new run flushes it first (runFlush).
static uint32_t s_rpE;                  // r << 8 | v
static uint8_t s_rpN;
// .elmovl, not .dmaovl: the paired register write grew it and .dmaovl must not grow (2026-11-22).
ELM_OVL_CODE static void runFlushHot() {
    if (s_rpN) { s_rpN = 0; pushRaw(Q_REG | s_rpE); }
    if (s_runLen) { pushRaw2(Q_RUN | s_runOff | (uint32_t)s_runLen << 16, s_runSrc); s_runLen = 0; }
    if (s_bLen) pushBytes();
}
ELM_INL void runFlush() { if (s_runLen | s_bLen | s_rpN) runFlushHot(); }
ELM_INL void byteAppend(uint16_t off, uint8_t v, bool wasRead) {
    if (s_bLen && s_bLen < BRUN_MAX && off == (uint16_t)(s_bOff + s_bLen) && wasRead == s_bRead) {
        ((uint8_t*)s_bData)[s_bLen++] = v;
        return;
    }
    runFlush();
    s_bOff = off; s_bRead = wasRead; s_bLen = 1;
    ((uint8_t*)s_bData)[0] = v;
}
static inline void push(uint32_t e) { runFlush(); pushRaw(e); }

void reset() {
    const bool was = s_live;
    s_fbDirty = true;
    memset(s_scroll, 0, sizeof s_scroll);
    s_liveShown = 0;
    drain();
    // The planes a program does not touch must not show the last program's picture
    // (HGFXAGON after Tetris).
    sramOff(false);
    h1Off(false, "reset"); s_h1Retry = 0; s_h1Edge = 0; s_h1Pref = s_h1Cand = -1; s_h1CandRun = 0; s_h1Hold = 0; s_c1Limits = false;
    s_drawUse[0] = s_drawUse[1] = 0;
    s_sramRetry = 0; s_lagFrames = s_lagWindow = 0;
    s_hamCubeLut = false;
    free(s_ham); s_ham = nullptr;          // 4.8 KB of heap only while a program uses HAM
    s_hamHold = 0; s_hamLate = 0; s_hamCubeOn = false;
    if (s_buf) memset(s_buf, 0, BUF_SIZE);
    s_fullDraw = true; dirtyAll();
    mode = 0; g20 = 0; s_e20 = 0; rgbOrder = false; s_h20 = 0; dispSet(0);
    memset(s_r, 0, sizeof(s_r));
    s_r[REG_MASK] = 0xFF;
    memcpy(s_e, s_r, sizeof(s_e));
    g_busyUntil = 0;
    s_slotsForeign = true;
    if (was) { s_live = false; VIDEO::paper_hold = false; VIDEO::applyPalette(); }
}

void loadState(const uint8_t* regs, const uint8_t* colours) {
    if (!s_buf) return;
    drain();
    memcpy(s_r, regs, REG_COUNT);
    memcpy(s_e, regs, REG_COUNT); s_e20 = g20;
    memset(s_scroll, 0, sizeof s_scroll);
    memcpy(s_col, colours, COLOURS);
    s_palDirty = true; s_fbDirty = true; s_fullDraw = true;
}

static inline bool inWindow(int x, int y) {
    if (!(s_e[REG_VP] & 8)) return true;
    const int wx = e16(REG_WX), wy = e16(REG_WY), ww = e16(REG_WW), wh = e16(REG_WH);
    // A window off the screen limits nothing: HGFXSPRI sets the bit with such values
    // every second frame and would blink (a guess, the Reference does not say).
    if (ww <= 0 || wh <= 0 || wx >= s_w || wy >= s_h || wx + ww <= 0 || wy + wh <= 0) return true;
    return x >= wx && y >= wy && x < wx + ww && y < wy + wh;
}

ELM_INL uint32_t rd32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
ELM_INL void wr32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }

#if !HOST_BUILD
// A blit row into the PSRAM buffer WITHOUT the write-allocate. A cached 8-byte store into
// PSRAM is a line fill (a QMI read of the 8 bytes about to be overwritten) and, later, the
// dirty line's write-back: ~0.9 us a row, 2 400 rows a frame on PF2026 = 2.2 ms of core0
// (hw PERF 2026-11-24, the [HGFX] io/fr chunkyWriteRun figure). The store goes through the
// non-allocating alias instead (the HGFX queue and the Gigascreen prev-FB already do): one
// QMI write, no fill, nothing left dirty. Coherence with the cached readers (core1's draw,
// the COPY's source reads, chunkyWrite per byte): the line(s) are CLEANED first - a dirty
// neighbour byte of a half-covered line would otherwise be dropped - and INVALIDATED after,
// so the next cached read fetches the row from PSRAM. The maintenance ops are the SDK's
// (xip_cache.c), inlined: one byte store to the maintenance alias per line and op.
// Unaligned rows (x not a multiple of 4) keep the cached path: the QMI window takes word
// accesses, and a split store is not worth a special case the demos do not hit.
static inline bool bufInPsram(const void* p) {
    const uintptr_t a = (uintptr_t)p;
    return a >= XIP_BASE + 0x01000000u && a < XIP_NOCACHE_NOALLOC_BASE;
}
static inline void xipLineOp(uintptr_t off, uintptr_t op) { *(io_wo_8*)(XIP_MAINTENANCE_BASE + off + op) = 0; }
static inline void psramRow8(uint8_t* d, uint32_t w0, uint32_t w1) {
    const uintptr_t off = (uintptr_t)d - XIP_BASE;
    const uintptr_t l0 = off & ~(uintptr_t)7, l1 = (off + 7) & ~(uintptr_t)7;
    xipLineOp(l0, 3); if (l1 != l0) xipLineOp(l1, 3);          // clean by address
    __dsb();
    uint8_t* u = d + (XIP_NOCACHE_NOALLOC_BASE - XIP_BASE);
    *(volatile uint32_t*)u = w0; *(volatile uint32_t*)(u + 4) = w1;
    xipLineOp(l0, 2); if (l1 != l0) xipLineOp(l1, 2);          // invalidate by address
    __dsb();
}
// A COPY run's destination the same way (execRun, m == 0xFF, d word-aligned, px a
// multiple of 8): clean the lines it covers, the words through the alias, drop the lines.
// PF2026's car part copies ~7 KB a frame from buffer 1 into the shown buffer 0 - with
// the arena on buffer 1 that destination is PSRAM, 1.9 ms of core0 a frame as cached
// stores (hw 2026-11-24, split/fr vram), the fill and the write-back of every line.
static inline void psramCopyRun(uint8_t* d, const uint8_t* q, int px) {
    const uintptr_t off = (uintptr_t)d - XIP_BASE;
    const uintptr_t l0 = off & ~(uintptr_t)7, l1 = (off + (uintptr_t)px - 1) & ~(uintptr_t)7;
    for (uintptr_t l = l0; l <= l1; l += 8) xipLineOp(l, 3);     // clean by address
    __dsb();
    volatile uint32_t* u = (volatile uint32_t*)(d + (XIP_NOCACHE_NOALLOC_BASE - XIP_BASE));
    for (int i = 0; i < px; i += 4) *u++ = rd32(q + i);
    for (uintptr_t l = l0; l <= l1; l += 8) xipLineOp(l, 2);     // invalidate by address
    __dsb();
}
#if PERF_TRACE
static uint32_t s_pNcRows, s_pNcChk, s_pNcBad, s_pNcCopy;   // rows / bytes through the alias; every 64th row read back cached and compared
#endif
#endif


// The 8 pixels of a write at once, 8 bits per pixel, all on screen, no window.
ELM_INL void put8(uint8_t* d, uint32_t lo, uint32_t hi, uint32_t bl, uint32_t bh, uint8_t m) {
    const uint32_t m8 = m * 0x01010101u, ml = bl & m8, mh = bh & m8;
    if (ml == ~0u) wr32(d, lo); else if (ml) wr32(d, (rd32(d) & ~ml) | (lo & ml));
    if (mh == ~0u) wr32(d + 4, hi); else if (mh) wr32(d + 4, (rd32(d + 4) & ~mh) | (hi & mh));
}

ELM_HOT static void execVram(uint16_t off, uint8_t v, bool wasRead, uint16_t src) {
    if (!s_buf) return;
    // Bytes per line follow the mode's width (Nether Earth steps 64 in HGFX 2), and
    // only HGFX 1 has the ZX layout.
    const int bpl = s_w / 8;
    const bool linear = (s_e20 & 1) || s_w != WIDTH;
    const int row = linear ? off / bpl : zxRow(off);
    const int col = (off % bpl) * 8;
    const int y = row + e16(REG_OY);
    if (y < 0 || y >= s_h) return;
    int x = col + e16(REG_OX);
    uint8_t* d = rowOf(dstE(), y);
    dirtyRow(rowAbs(dstE(), y));
    const uint8_t m = s_e[REG_MASK], pm = s_e[REG_MODE];
    const bool fast = s_bpp == 8 && x >= 0 && x + 8 <= s_w && !(s_e[REG_VP] & 8);
    if (fast) s_use[dstE()] = s_use[dstE()] + 16;
    // COPY moves the 8 pixels the Z80's read latched: from the READ's position plus the
    // source offsets (the wiki, register 01). A write that follows no read draws like ATTR.
    if (pm == 1 && wasRead) {
        if (src == 0xFFFF) src = off;
        const int srow = linear ? src / bpl : zxRow(src);
        const int sy = srow + e16(REG_SY);
        if (sy < 0 || sy >= s_h) return;
        int sx = (src % bpl) * 8 + e16(REG_SX);
        const uint8_t* s = rowOf(srcE(), sy);
        if (fast && sx >= 0 && sx + 8 <= s_w) {
            put8(d + x, rd32(s + sx), rd32(s + sx + 4), ~0u, ~0u, m);
            return;
        }
        // A source pixel past either end of the line reads 0: Nether Earth's title scroller
        // (COPY with source X +3) clears its right edge that way; skipping the pixel left the
        // bits the INK column had set there, and the scroll smeared them over the whole band.
        for (int i = 0; i < 8; i++, x++, sx++) {
            if (x < 0 || x >= s_w || !inWindow(x, y)) continue;
            pxPlanar(d, x, sx >= 0 && sx < s_w ? pxGet(s, sx) : 0, m);
        }
        return;
    }
    const uint8_t ink = s_e[REG_INDEX], paper = s_e[REG_PAPER];
    if (fast) {
        const uint32_t bl = s_hot->nib[v >> 4], bh = s_hot->nib[v & 15];
        const uint32_t i8 = ink * 0x01010101u;
        if (pm == 0) { put8(d + x, i8, i8, bl, bh, m); return; }
        const uint32_t p8 = paper * 0x01010101u;
        put8(d + x, (i8 & bl) | (p8 & ~bl), (i8 & bh) | (p8 & ~bh), ~0u, ~0u, m);
        return;
    }
    for (int i = 0; i < 8; i++, x++, v <<= 1) {
        if (x < 0 || x >= s_w) continue;
        const bool on = v & 0x80;
        if (!on && pm == 0) continue;
        if (!inWindow(x, y)) continue;
        pxPlanar(d, x, on ? ink : paper, m);
    }
}

#if PERF_TRACE
static volatile uint32_t s_pRuns, s_pRunBytes;         // core1
#endif

// execBytes' clip window (VP bit 3) as x0, x1, y0, y1, narrowed from the screen; inWindow's
// rules. Flash, like execBytesEdge: .dmaovl is full and both run once per run / edge row.
static __attribute__((noinline)) void clipRect(int* c) {
    const int wx = e16(REG_WX), wy = e16(REG_WY), ww = e16(REG_WW), wh = e16(REG_WH);
    if (ww <= 0 || wh <= 0 || wx >= s_w || wy >= s_h || wx + ww <= 0 || wy + wh <= 0) return;   // limits nothing
    if (wx > c[0]) c[0] = wx;
    if (wx + ww < c[1]) c[1] = wx + ww;
    if (wy > c[2]) c[2] = wy;
    if (wy + wh < c[3]) c[3] = wy + wh;
}
// One row chunk of execBytes across a clip edge (y inside the window, 8 bpp, no COPY):
// a byte wholly inside takes put8, one across the edge execVram, one outside nothing.
static __attribute__((noinline)) void execBytesEdge(uint16_t off, const uint8_t* p, uint32_t c, int y, int x,
                                                    int cx0, int cx1, bool wasRead) {
    const uint8_t pm = s_e[REG_MODE], m = s_e[REG_MASK];
    const uint32_t i8 = s_e[REG_INDEX] * 0x01010101u, p8 = s_e[REG_PAPER] * 0x01010101u;
    const uint32_t* nib = s_hot->nib;
    uint8_t* row = rowOf(dstE(), y);
    dirtyRow(rowAbs(dstE(), y));
    for (uint32_t i = 0; i < c; i++) {
        const int bx = x + (int)i * 8;
        if (bx + 8 <= cx0 || bx >= cx1) continue;
        if (bx < cx0 || bx + 8 > cx1) { execVram((uint16_t)(off + i), p[i], wasRead, 0xFFFF); continue; }
        uint8_t* d = row + bx;
        const uint32_t bl = nib[p[i] >> 4], bh = nib[p[i] & 15];
        if (pm == 0) { if (p[i]) put8(d, i8, i8, bl, bh, m); }
        else put8(d, (i8 & bl) | (p8 & ~bl), (i8 & bh) | (p8 & ~bh), ~0u, ~0u, m);
    }
}

// A run of plain writes: the row, the masks and the colours once per row chunk, then
// two word stores a byte.
ELM_HOT static void execBytes(uint16_t off, const uint8_t* p, uint32_t n, bool wasRead) {
    if (!s_buf) return;
    const uint8_t pm = s_e[REG_MODE];
    if (s_bpp != 8 || (pm == 1 && wasRead)) {
        for (uint32_t i = 0; i < n; i++) execVram((uint16_t)(off + i), p[i], wasRead, 0xFFFF);
        return;
    }
    // The clip window (VP bit 3, inWindow) once per run instead of per pixel: NETHER draws
    // its map through it, ~24 KB a work frame that went byte by byte through execVram and
    // pixel by pixel through inWindow (hw PERF 2026-11-28: runs 3/fr, c1 engine ~37 ms
    // over the work frame). A byte wholly inside takes put8, one across an edge execVram.
    int clip[4] = { 0, s_w, 0, s_h };
    if (s_e[REG_VP] & 8) clipRect(clip);
    const int cx0 = clip[0], cx1 = clip[1], cy0 = clip[2], cy1 = clip[3];
#if PERF_TRACE
    s_pRuns = s_pRuns + 1; s_pRunBytes = s_pRunBytes + n;
#endif
    const int bpl = s_w / 8;
    const bool linear = (s_e20 & 1) || s_w != WIDTH;
    const uint8_t m = s_e[REG_MASK];
    const uint32_t i8 = s_e[REG_INDEX] * 0x01010101u, p8 = s_e[REG_PAPER] * 0x01010101u;
    const uint32_t* nib = s_hot->nib;
    while (n) {
        const uint32_t col = off % (uint32_t)bpl, room = (uint32_t)bpl - col, c = n < room ? n : room;
        const int row = linear ? off / bpl : zxRow(off);
        const int y = row + e16(REG_OY), x = (int)col * 8 + e16(REG_OX);
        if (y < cy0 || y >= cy1) {                     // the whole row outside: execVram draws none of it
            if (y >= 0 && y < s_h) dirtyRow(rowAbs(dstE(), y));
        } else if (x < cx0 || x + (int)c * 8 > cx1) {  // across a window edge: byte by byte (flash)
            execBytesEdge(off, p, c, y, x, cx0, cx1, wasRead);
        } else if (x >= 0 && x + (int)c * 8 <= s_w) {
            s_use[dstE()] = s_use[dstE()] + 16 * c;
            dirtyRow(rowAbs(dstE(), y));
            uint8_t* d = rowOf(dstE(), y) + x;
            if (pm == 0) {
                for (uint32_t i = 0; i < c; i++, d += 8) {
                    const uint8_t v = p[i];
                    if (v) put8(d, i8, i8, nib[v >> 4], nib[v & 15], m);
                }
            } else {
                for (uint32_t i = 0; i < c; i++, d += 8) {
                    const uint32_t bl = nib[p[i] >> 4], bh = nib[p[i] & 15];
                    put8(d, (i8 & bl) | (p8 & ~bl), (i8 & bh) | (p8 & ~bh), ~0u, ~0u, m);
                }
            }
        } else for (uint32_t i = 0; i < c; i++) execVram((uint16_t)(off + i), p[i], wasRead, 0xFFFF);
        off = (uint16_t)(off + c); p += c; n -= c;
    }
}

// A run of COPY writes: n bytes from off, a row at a time. In the ZX layout too: the
// 32 bytes of an aligned group share the row (zxRow keeps bits 5+), so the per-byte
// path, 7800 iterations a frame on HGFXAGON, was 9 ms of core1 for the same bytes.
__attribute__((optimize("no-tree-loop-distribute-patterns"))) ELM_HOT static void execRun(uint16_t off, uint32_t n, uint16_t src) {
    const int bpl = s_w / 8;
    const bool linear = (s_e20 & 1) || s_w != WIDTH;
#if PERF_TRACE
    s_pRuns = s_pRuns + 1; s_pRunBytes = s_pRunBytes + n;
#endif
    while (n) {
        // A chunk stays inside one row at both ends. An overlapping copy (HE2025: the
        // source two bytes behind the destination) is right word by word, forward, as
        // the chip does it 8 pixels at a time: a step is never shorter than 8 bytes here.
        const uint32_t room = (uint32_t)(bpl - off % bpl), sroom = (uint32_t)(bpl - src % bpl);
        const uint32_t c = n < room ? (n < sroom ? n : sroom) : (room < sroom ? room : sroom);
        const int row = linear ? off / bpl : zxRow(off), srow = linear ? src / bpl : zxRow(src);
        const int col = (off % bpl) * 8, y = row + e16(REG_OY), sy = srow + e16(REG_SY);
        int x = col + e16(REG_OX), sx = (src % bpl) * 8 + e16(REG_SX);
        const int px = (int)c * 8;
        if (s_bpp == 8 && !(s_e[REG_VP] & 8) && y >= 0 && y < s_h && sy >= 0 && sy < s_h &&
            x >= 0 && x + px <= s_w && sx >= 0 && sx + px <= s_w) {
            s_use[dstE()] = s_use[dstE()] + px * 2;    // a write = the fill and the write-back
            s_use[srcE()] = s_use[srcE()] + px;
            dirtyRow(rowAbs(dstE(), y));
            uint8_t* d = rowOf(dstE(), y) + x;
            const uint8_t* q = rowOf(srcE(), sy) + sx;
            const uint8_t m = s_e[REG_MASK];
            if (m == 0xFF) {
#if !HOST_BUILD
                // Not for an overlapping copy (HE2025: the source two bytes behind the
                // destination replicates): the reads of q would hit lines the alias wrote
                // under the cache, stale until the invalidate at the run's end.
                if (bufInPsram(d) && !((uintptr_t)d & 3) && (q + px <= d || d + px <= q)) {
                    psramCopyRun(d, q, px);
#if PERF_TRACE
                    s_pNcCopy += (uint32_t)px;
#endif
                } else
#endif
                for (int i = 0; i < px; i += 4) wr32(d + i, rd32(q + i));
            }
            else {
                const uint32_t m8 = m * 0x01010101u;
                for (int i = 0; i < px; i += 4)
                    wr32(d + i, (rd32(d + i) & ~m8) | (rd32(q + i) & m8));
            }
        } else for (uint32_t i = 0; i < c; i++) execVram((uint16_t)(off + i), 0, true, (uint16_t)(src + i));
        off = (uint16_t)(off + c); src = (uint16_t)(src + c); n -= c;
    }
}

ELM_HOT void writeVram(uint16_t off, uint8_t v, bool wasRead, uint16_t src) {
    s_fbDirty = true;
    if (src == 0xFFFF) src = off;
    if (queued()) {
        if (wasRead && s_r[REG_MODE] == 1) {        // the byte does not matter, COPY takes the cache
            if (s_runLen && s_runLen < 0x1FFF && off == (uint16_t)(s_runOff + s_runLen) &&
                src == (uint16_t)(s_runSrc + s_runLen)) { s_runLen++; return; }
            runFlush();
            s_runOff = off; s_runSrc = src; s_runLen = 1;
            return;
        }
        byteAppend(off, v, wasRead);
    } else execVram(off, v, wasRead, src);
}

#if HOST_BUILD
// Bench self-check (PICOSPECCY_ELM_CHECK) of the direct runs below: the run against the
// per-byte path on the same buffer.
template <class Fast, class Slow> static void directChk(Fast fast, Slow slow, const char* what, uint16_t off, uint32_t n) {
    static const bool check = getenv("PICOSPECCY_ELM_CHECK") != nullptr;
    if (!check) { fast(); return; }
    static uint8_t* snap; static uint32_t chk, bad;
    if (!snap) snap = (uint8_t*)malloc(0x40000);
    const int cn = dstE(); const size_t rb = (size_t)s_stride;
    uint8_t* after = snap + 0x20000;
    for (int y = 0; y < s_h; y++) memcpy(snap + y * rb, rowOf(cn, y), rb);
    fast();
    for (int y = 0; y < s_h; y++) { memcpy(after + y * rb, rowOf(cn, y), rb); memcpy(rowOf(cn, y), snap + y * rb, rb); }
    slow();
    bool same = true;
    for (int y = 0; y < s_h && same; y++) same = !memcmp(after + y * rb, rowOf(cn, y), rb);
    chk++;
    if (!same && bad++ < 20) Debug::log("[ELMCHK] direct %s MISMATCH off=%04X n=%u pm=%u m=%02X", what, (unsigned)off, (unsigned)n, s_e[REG_MODE], s_e[REG_MASK]);
    if (!(chk & 0x3FF)) Debug::log("[ELMCHK] direct %u runs checked, %u bad", (unsigned)chk, (unsigned)bad);
}
#define ELM_DIRECT(what, off, n, fast, slow) directChk([&] { fast; }, [&] { slow; }, what, off, n)
#else
#define ELM_DIRECT(what, off, n, fast, slow) fast
#endif

// core0: n COPY writes in a row (Z80 DMA inside the window), the same as n writeVram
// calls with wasRead and the mode on COPY. Engine on core0 (chunky windows mapped,
// PF2026): one execRun, a row at a time - it was execVram per byte, ~3 KB a frame of
// the car part at 0.8 us a byte (hw 2026-11-19, `split/fr vram` 2.4 ms).
void copyRun(uint16_t off, uint16_t src, uint32_t n) {
    s_fbDirty = true;
    if (!queued()) {
        if (!s_buf) return;
        ELM_DIRECT("copy", off, n, execRun(off, n, src),
                   for (uint32_t i = 0; i < n; i++) execVram((uint16_t)(off + i), 0, true, (uint16_t)(src + i)));
        return;
    }
    while (n) {
        if (!(s_runLen && s_runLen < 0x1FFF && off == (uint16_t)(s_runOff + s_runLen) && src == (uint16_t)(s_runSrc + s_runLen))) {
            runFlush();
            s_runOff = off; s_runSrc = src;
        }
        const uint32_t c = n < 0x1FFFu - s_runLen ? n : 0x1FFFu - s_runLen;
        s_runLen = (uint16_t)(s_runLen + c);
        off = (uint16_t)(off + c); src = (uint16_t)(src + c); n -= c;
    }
}

// core0: n plain bytes in a row of the window (FastDMA), never a COPY. Flash: its one
// caller (fdmaRun) is flash, and the window had no room for its 200 B (2026-11-17).
void writeVramRun(uint16_t off, const uint8_t* p, uint32_t n) {
    s_fbDirty = true;
    if (queued()) {
        // byteAppend a span at a time (NETHER: ~6 000 rows of 4 bytes a work frame, hw 2026-11-28).
        while (n) {
            if (!(s_bLen && s_bLen < BRUN_MAX && off == (uint16_t)(s_bOff + s_bLen) && !s_bRead)) {
                runFlush();
                s_bOff = off; s_bRead = false; s_bLen = 0;
            }
            uint32_t c = BRUN_MAX - s_bLen;
            if (c > n) c = n;
            memcpy((uint8_t*)s_bData + s_bLen, p, c);
            s_bLen = (uint8_t)(s_bLen + c);
            off = (uint16_t)(off + c); p += c; n -= c;
        }
    }
    else if (s_buf) ELM_DIRECT("bytes", off, n, execBytes(off, p, n, false),
                               for (uint32_t i = 0; i < n; i++) execVram((uint16_t)(off + i), p[i], false, 0xFFFF));
}

// core0: nr rows of rowLen plain bytes packed at p, row k at off + k * stride (FastDMA,
// fdmaVramRows): ONE queue entry - Q_BYTES | Q_BROWS | off | (rowLen - 1) << 16, then
// nr | stride << 16, then the bytes - instead of a Q_BYTES of 2 words per row. NETHER:
// ~190 transfers of 18-40 rows a work frame (2026-11-28). Anything else row by row.
void writeVramRows(uint16_t off, uint32_t stride, const uint8_t* p, uint32_t rowLen, uint32_t nr, uint32_t pstride) {
    const uint32_t len = rowLen * nr;
    if (!queued() || !rowLen || rowLen > BRUN_MAX || len > 0x400 || nr > 0xFFFF || stride > 0xFFFF) {
        for (uint32_t k = 0; k < nr; k++, off = (uint16_t)(off + stride), p += pstride) writeVramRun(off, p, rowLen);
        return;
    }
    s_fbDirty = true;
    runFlush();
    const uint32_t words = (len + 3) >> 2;
#if PERF_TRACE
    s_pPush++;
    qWait(words + 2);
#endif
    while (Q_N - (s_qw - s_qr) < words + 2) { }
    const uint32_t w0 = s_qw;
    s_q[w0 & (Q_N - 1)] = Q_BYTES | Q_BROWS | off | (rowLen - 1) << 16;
    s_q[(w0 + 1) & (Q_N - 1)] = nr | stride << 16;
    // The rows packed four bytes to a word, a byte at a time (3-4 byte rows: no memcpy calls).
    uint32_t w = w0 + 2, acc = 0, sh = 0;
    for (uint32_t k = 0; k < nr; k++, p += pstride)
        for (uint32_t i = 0; i < rowLen; i++) {
            acc |= (uint32_t)p[i] << sh;
            if ((sh += 8) == 32) { s_q[w++ & (Q_N - 1)] = acc; acc = 0; sh = 0; }
        }
    if (sh) s_q[w & (Q_N - 1)] = acc;
    __sync_synchronize();
    s_qw = w0 + words + 2;
#if PERF_TRACE
    qDepth();
#endif
}

// The whole-buffer commands: instant here, busy for their documented time.
static void execCmd(uint8_t c) {
    if (!s_buf || (c != 1 && c != 2)) return;
    const uint8_t m = s_e[REG_MASK];
    const int dn = dstE(), sn = srcE();
    const uint32_t m8 = m * 0x01010101u;         // every stride is a multiple of 4
    if (c == 1 && (dn == sn || !s_b1)) return;
    s_use[dn] = s_use[dn] + (uint32_t)s_stride * s_h * 2;
    if (c == 1) s_use[sn] = s_use[sn] + (uint32_t)s_stride * s_h;
    dirtyAll();
    for (int y = 0; y < s_h; y++) {
        uint8_t* d = rowOf(dn, y);
        if (c == 1) {
            const uint8_t* q = rowOf(sn, y);
            if (m == 0xFF) memcpy(d, q, (size_t)s_stride);
            else for (int i = 0; i < s_stride; i += 4) wr32(d + i, (rd32(d + i) & ~m8) | (rd32(q + i) & m8));
        } else if (m == 0xFF) memset(d, 0, (size_t)s_stride);
        // A word that is clear already is not stored: its PSRAM line stays clean and
        // costs no write-back (a sprite demo clears a mostly black screen every frame).
        else for (int i = 0; i < s_stride; i += 4) {
            const uint32_t w = rd32(d + i);
            if (w & m8) wr32(d + i, w & ~m8);
        }
    }
}

// g_zxi_020 travels the queue like a register: HE2025 flips its layout bit (ZX / linear
// rows) between drawing phases thousands of times a run, and core1 executing the
// previous phase's writes under the new layout put 8-pixel dashes on wrong rows.
void setG20(uint8_t v) {
    s_fbDirty = true;
    g20 = v;
    if (queued()) push(Q_REG | (uint32_t)REG_COUNT << 8 | v); else s_e20 = v;
}

// h18..h1F, the display scroll (Reference, "HGFX scroll and display mode"): SCROLL_X / _Y
// and the scroll area W x H (0 = the whole mode), words. Read by the display: the area's
// pixel (x, y) comes from ((x + SCROLL_X) mod W, (y + SCROLL_Y) mod H), what is outside
// stays. Not queued (nothing draws by them); renderFrame takes them once a frame. SCION
// scrolls its playfield this way. 8 bpp modes only. h20 = DISPLAY_MODE (dispRefresh).
static void scrollReg(uint8_t r, uint8_t v) {
    if (r == 0x20) { if (s_h20 != v) { s_h20 = v; s_fbDirty = true; } return; }
    if (r < 0x18 || r > 0x1F || s_scroll[r - 0x18] == v) return;
    s_scroll[r - 0x18] = v;
    s_fbDirty = true; s_fullDraw = true;
}
// One row of the shown picture through the scroll: own = the row itself, src = the row
// the area reads, sx the X shift, w the area's width in bytes (8 bpp).
static const uint8_t* scrollLine(const uint8_t* own, const uint8_t* src, int sx, int w, uint8_t* out) {
    memcpy(out, src + sx, (size_t)(w - sx));
    if (sx) memcpy(out + w - sx, src, (size_t)sx);
    if (w < d_w) memcpy(out + w, own + w, (size_t)(d_w - w));
    return out;
}

void writeReg(uint8_t r, uint8_t v) {
    if (r >= REG_COUNT) { scrollReg(r, v); return; }
    s_fbDirty = true;
    s_r[r] = v;
    if (r == REG_CMD && (v == 1 || v == 2))
        g_busyUntil = now() + ((uint64_t)(v == 1 ? 6144 : 3500) << ESPectrum::multiplicator);
    if (queued()) {
        push(Q_REG | (uint32_t)r << 8 | v);
        if (r == REG_CMD) push(Q_CMD | v);
    } else {
        s_e[r] = v;
        if (r == REG_CMD) execCmd(v);
    }
}

// writeReg for a register without side effects, in RAM: the eLeMeNt loop's store to the
// register page (Z80_JLS.cpp elmPoke8Slow; PLANETOS ~1 880 a frame of OX / OY / INDEX).
// The caller keeps CMD (busy time, execCmd) and VP / MODE / OY (remap, the read hook) out.
ELM_OVL_CODE void writeRegFast(uint8_t r, uint8_t v) {
    if (r >= REG_COUNT) { scrollReg(r, v); return; }
    s_fbDirty = true;
    s_r[r] = v;
    if (queued()) {                      // push() spelled out: GCC kept push in flash (a veneer from here, planet8)
        const uint32_t rv = (uint32_t)r << 8 | v;
        if (s_rpN) { s_rpN = 0; pushRaw(Q_REG2 | s_rpE | rv << 13); }
        else { runFlush(); s_rpE = rv; s_rpN = 1; }
    }
    else s_e[r] = v;
}

// Direct mode outlives the window by DIRECT_HOLD frames. PF2026 maps its chunky window
// ~9 times a second; each time ~30 register writes, 16 byte runs and 2 COPY runs sat
// behind the frame's Q_DRAW (bench census), so the move to core0 waited out the beam
// (core1Pump holds Q_DRAW up to 25 ms) and the ~14 ms draw: 7-8 % of core0 (hw PERF_HIST
// 2026-11-16). Its engine work is ~0.7 ms a frame, cheaper on core0 than the waits.
enum { DIRECT_HOLD = 50 };
static bool s_directWant;
static uint8_t s_directHold;
void direct(bool on, bool now) {
    s_directWant = on;
    if (!on) {
        if (now) { s_direct = false; s_directHold = 0; }
        return;                              // frameEnd ends the hold
    }
    s_directHold = DIRECT_HOLD;
    if (s_direct) return;
    // The engine moves to core0: what core1 still holds of it runs first, or a later
    // chunky store lands under an earlier queued one. The frame's draw only reads the
    // buffers, and in direct mode it runs beside core0's stores anyway: not waited for.
    // sramOff drains in full when it has blocks to move.
    drainWait(true);
    sramOff(true);
    s_direct = true;
}

uint8_t reg(uint8_t r) { return r < REG_COUNT ? s_r[r] : 0; }

void writeColour(uint16_t off, uint8_t v) {
    if (s_col && off < COLOURS && s_col[off] != v) { s_col[off] = v; s_palDirty = true; }
}

uint8_t status() { return now() < g_busyUntil ? 1 : 0; }

static inline uint32_t chunkyAbs(uint32_t off) {
    return srcOff() + ((off + (uint32_t)(uint16_t)s16(REG_OY) * s_stride) & (BUF_SIZE - 1));
}
uint8_t* chunkyRead(uint32_t off, bool lowSlot, bool* split) {
    sramOff(true);
    *split = false;
    if (!s_buf) return nullptr;
    const uint32_t a = chunkyAbs(off);
    if (s_h1) {
        // The guest reads the window as one raw 8 KB run: wholly inside the SRAM half or
        // wholly outside it. Across the edge: a split window (its reads go through
        // chunkyReadByte) where the generic read path serves the slot, else the half
        // goes back to PSRAM and Elm::remap maps every slot again (an earlier slot of
        // this pass may point in).
        const uint32_t r = a - s_h1Base;
        const bool in = r < s_h1Size, across = in ? r + 0x2000u > s_h1Size : (a < s_h1Base && a + 0x2000u > s_h1Base);
        if (across) {
            if (lowSlot) { *split = true; return in ? s_h1 + r : s_buf + a; }   // the raw pointer serves a fetch only
            h1Off(true, in ? "window across the end" : "window across the start"); s_h1Stale = true; s_h1Edge++;
        } else if (in) return s_h1 + r;
    }
    return s_buf + a;
}
// A byte of a split window (Elm::splitRead), and a run of the window for the FastDMA.
uint8_t chunkyReadByte(uint32_t off) { return s_buf ? *at(chunkyAbs(off)) : 0xFF; }
void chunkyReadRun(uint32_t off, uint8_t* p, uint32_t n) {
    if (!s_buf) { memset(p, 0xFF, n); return; }
    uint32_t o = (off + (uint32_t)(uint16_t)s16(REG_OY) * s_stride) & (BUF_SIZE - 1);
    const uint32_t base = srcOff();
    while (n) {
        uint32_t c = n < BUF_SIZE - o ? n : BUF_SIZE - o;
        const uint32_t a = base + o;
        if (s_h1) {
            if (a < s_h1Base) { if (c > s_h1Base - a) c = s_h1Base - a; }
            else if (a - s_h1Base < s_h1Size && c > s_h1Base + s_h1Size - a) c = s_h1Base + s_h1Size - a;
        }
        memcpy(p, at(a), c);
        p += c; n -= c; o = (o + c) & (BUF_SIZE - 1);
    }
}
bool chunkyStale() { const bool v = s_h1Stale; s_h1Stale = false; return v; }

// Out of the flash: a Z80 loop that stores a pixel at a time (HGFXZOOM's rotating fox,
// LD (HL),A per pixel) came here through two flash calls a byte.
ELM_HOT void chunkyWrite(uint32_t off, uint8_t v) {
    if (!s_buf) return;
    s_fbDirty = true;
    if ((s_r[REG_VP] & 0x10) && !v) return;
    const uint32_t a = dstOff() + ((off + (uint32_t)(uint16_t)s16(REG_OY) * s_stride) & (BUF_SIZE - 1));
    uint8_t* d = at(a);
    *d = planar(*d, v, s_r[REG_MASK]);
    dirtyMark(a);                         // s_use: the runs count, a byte store is not worth the RAM bytes
}

// Flash again since chunkyWriteRows (2026-11-19): PF2026's blits go there; this takes the
// other runs and a blit row across the wrap / the SRAM half's edge.
void chunkyWriteRun(uint32_t off, const uint8_t* p, uint32_t n) {
    if (!s_buf) return;
    s_fbDirty = true;
    const uint8_t m = s_r[REG_MASK];
    const bool skip0 = s_r[REG_VP] & 0x10;
    uint32_t o = (off + (uint32_t)(uint16_t)s16(REG_OY) * s_stride) & (BUF_SIZE - 1);
    const uint32_t base = dstOff();
    while (n) {
        uint32_t c = n < BUF_SIZE - o ? n : BUF_SIZE - o;             // the buffer wraps
        const uint32_t a = base + o;
        if (s_h1) {                                                   // a piece stays on one side of the SRAM half's edges
            if (a < s_h1Base) { if (c > s_h1Base - a) c = s_h1Base - a; }
            else if (a - s_h1Base < s_h1Size && c > s_h1Base + s_h1Size - a) c = s_h1Base + s_h1Size - a;
        }
        uint8_t* d = at(a);
        if (m == 0xFF && !skip0) memcpy(d, p, c);   // word stores into the PSRAM buffer (a byte loop was slower, hw 2026-11-16)
        else for (uint32_t i = 0; i < c; i++) { if (skip0 && !p[i]) continue; d[i] = planar(d[i], p[i], m); }
        s_use[(s_r[REG_VP] >> 1) & 1] = s_use[(s_r[REG_VP] >> 1) & 1] + 2 * c;   // the fill and the write-back
        dirtyMarkRun(a, c);
        p += c; n -= c; o = (o + c) & (BUF_SIZE - 1);
    }
}

// The FastDMA's strided transfer inside the chunky window (Elm::fdmaRun): n bytes, `step`
// apart, a fill (sOff < 0, the byte fv) or a copy from the window offset sOff with the same
// step, in ascending order as the per-byte path stores them. WOLF2026 clears its view with
// fills of 4096 bytes at step 2 and doubles the pixels with copies even -> odd column,
// 12 transfers of 4096 single-byte pieces a game frame: fdmaRun + the per-byte bus path
// were ~40 % of core0 on hw (PC profile 2026-12-30). false = not taken (the wrap or an
// edge of the SRAM half inside a span): the caller's piece loop does it.
bool chunkyStride(uint32_t dOff, int32_t sOff, uint8_t fv, uint32_t step, uint32_t n) {
    if (!s_buf || !n || !step) return false;
    const uint32_t oy = (uint32_t)(uint16_t)s16(REG_OY) * s_stride, span = (n - 1) * step + 1;
    const uint32_t od = (dOff + oy) & (BUF_SIZE - 1), os = ((uint32_t)sOff + oy) & (BUF_SIZE - 1);
    if (od + span > BUF_SIZE || (sOff >= 0 && os + span > BUF_SIZE)) return false;
    const uint32_t ad = dstOff() + od, as = srcOff() + os;
    if (at(ad) + (span - 1) != at(ad + span - 1)) return false;
    if (sOff >= 0 && at(as) + (span - 1) != at(as + span - 1)) return false;
    const uint8_t m = s_r[REG_MASK];
    const bool skip0 = s_r[REG_VP] & 0x10;
    uint8_t* d = at(ad);
    s_fbDirty = true;
    if (sOff < 0) {
        if (!(skip0 && !fv)) {
            if (m == 0xFF) for (uint32_t i = 0; i < n; i++, d += step) *d = fv;
            else for (uint32_t i = 0; i < n; i++, d += step) *d = planar(*d, fv, m);
        }
    } else {
        const uint8_t* q = at(as);
        if (m == 0xFF && !skip0) for (uint32_t i = 0; i < n; i++, d += step, q += step) *d = *q;
        else for (uint32_t i = 0; i < n; i++, d += step, q += step) { const uint8_t v = *q; if (skip0 && !v) continue; *d = planar(*d, v, m); }
    }
    s_use[(s_r[REG_VP] >> 1) & 1] = s_use[(s_r[REG_VP] >> 1) & 1] + 2 * n;
    dirtyMarkRun(ad, span);
    return true;
}

// The FastDMA blit (Elm::fdmaRun): n rows of len bytes (len <= 256), row r at the window
// offset offs[r], the source rows back to back. PF2026 sends ~600 8x4 blocks a frame; the
// piece loop + chunkyWriteRun paid their setup per 8-byte row, ~2.1 us a row on 2 400 rows
// (hw 2026-11-18). Here the mask, OffsetY, the buffer and the SRAM half are taken once,
// an 8-byte row is two word copies (no flash memcpy call), the dirty mark is the row's
// units. A row across the buffer's wrap or an SRAM-half edge goes to chunkyWriteRun.
ELM_OVL_CODE void chunkyWriteRows(const uint32_t* offs, const uint8_t* p, uint32_t len, uint32_t n) {
    if (!s_buf || !n) return;
    s_fbDirty = true;
    const uint8_t m = s_r[REG_MASK];
    const bool skip0 = s_r[REG_VP] & 0x10;
    const bool whole = m == 0xFF && !skip0;
    const uint32_t oy = (uint32_t)(uint16_t)s16(REG_OY) * s_stride;
    const uint32_t base = dstOff();
    uint8_t* const h1 = s_h1;
    const uint32_t h1b = s_h1Base, h1n = s_h1Size;
    uint32_t done = 0;
    for (uint32_t r = 0; r < n; r++, p += len) {
        const uint32_t o = (offs[r] + oy) & (BUF_SIZE - 1);
        const uint32_t a = base + o;
        uint8_t* d;
        if (o + len > BUF_SIZE) d = nullptr;
        else if (!h1) d = s_buf + a;
        else if (a - h1b < h1n) d = a + len - h1b <= h1n ? h1 + (a - h1b) : nullptr;
        else d = (a < h1b && a + len > h1b) ? nullptr : s_buf + a;
        if (!d) { chunkyWriteRun(offs[r], p, len); continue; }
        if (whole) {
            if (len == 8) {
                uint32_t w0, w1;
                __builtin_memcpy(&w0, p, 4); __builtin_memcpy(&w1, p + 4, 4);
#if !HOST_BUILD
                // The ROW's address, not the buffer's: a row inside the SRAM half (h1) is a
                // plain store, and the maintenance op on an SRAM address is a bus fault
                // (hw 2026-11-24, fdma2: the half had just moved to buffer 1, BFAR =
                // XIP_MAINTENANCE_BASE + the SRAM row).
                if (bufInPsram(d) && !((uintptr_t)d & 3)) {
                    psramRow8(d, w0, w1);
#if PERF_TRACE
                    s_pNcRows++;
                    if (!(s_pNcRows & 63)) {   // the coherence check: the cached view must show the row
                        uint32_t r0, r1; __builtin_memcpy(&r0, d, 4); __builtin_memcpy(&r1, d + 4, 4);
                        s_pNcChk++; if (r0 != w0 || r1 != w1) s_pNcBad++;
                    }
#endif
                } else
#endif
                { __builtin_memcpy(d, &w0, 4); __builtin_memcpy(d + 4, &w1, 4); }
            } else memcpy(d, p, len);
        } else {
            for (uint32_t i = 0; i < len; i++) { if (skip0 && !p[i]) continue; d[i] = planar(d[i], p[i], m); }
        }
        dirtyMark(a);
        if (((a & 0xFF) + len) > 0x100) dirtyMark(a + len - 1);
        done += len;
    }
    // Scattered 8-byte stores: ~0.8 us each in PSRAM (a line fill + write-back, or the
    // alias write + its maintenance), ~100 ns a byte against the draw's ~35 ns a byte of
    // sequential reads on core1 - and core0 is the core that is short. x8, not x2, so the
    // arena goes to the blits' buffer when core1 is not the limit (PF2026 at 378 MHz, hw
    // 2026-11-24: h1=0 throughout, rows 2.0 ms of core0 a frame, core1 at half its budget).
    s_use[(s_r[REG_VP] >> 1) & 1] = s_use[(s_r[REG_VP] >> 1) & 1] + 8 * done;
}
#if HOST_BUILD
// Bench check (PICOSPECCY_ELM_BLITCHK): every byte of a whole-mask blit where chunkyWrite's
// per-byte formula puts it. Returns the mismatches.
uint32_t chunkyRowsCheck(const uint32_t* offs, const uint8_t* p, uint32_t len, uint32_t n) {
    if (!s_buf || s_r[REG_MASK] != 0xFF || (s_r[REG_VP] & 0x10)) return 0;
    uint32_t bad = 0;
    for (uint32_t r = 0; r < n; r++)
        for (uint32_t k = 0; k < len; k++) {
            const uint32_t a = dstOff() + ((offs[r] + k + (uint32_t)(uint16_t)s16(REG_OY) * s_stride) & (BUF_SIZE - 1));
            if (*at(a) != p[r * len + k]) bad++;
        }
    return bad;
}
#endif

// Hardware slots: 0..15 stay the ZX colours (the layer under index 0), the UI block
// and the HDMI Data Island words are out, the rest takes the table's colours.
static uint8_t kSlots(int i) { return (uint8_t)(i < 136 ? 16 + i : i < 152 ? 168 + i - 136 : 200 + i - 152); }
// paletteProgram's, HAM's and the cube's slots: kSlots' 168 first, then PAL_K's rest.
static uint8_t palSlot(int k) {
    if (k < 168) return kSlots(k);
    k -= 168;
    return (uint8_t)(k < 16 ? 184 + k : k < 44 ? 216 + k - 16 : 245 + k - 44);
}
static_assert(PAL_K == 168 || PAL_K == 168 + 16 + 28 + 10, "palSlot covers 184..199, 216..243, 245..254");

static inline uint32_t tableRgb(const uint8_t* c) {
    return rgbOrder ? ((uint32_t)c[0] << 16 | c[1] << 8 | c[2]) : ((uint32_t)c[2] << 16 | c[1] << 8 | c[0]);
}
static inline uint32_t dist(uint32_t a, uint32_t b) {
    const int dr = (int)(a >> 16) - (int)(b >> 16), dg = (int)((a >> 8) & 255) - (int)((b >> 8) & 255),
              db = (int)(a & 255) - (int)(b & 255);
    return (uint32_t)(dr * dr + dg * dg + db * db);
}

// The 256 indices on 168 slots. An index keeps its slot while it can: a colour change is
// written into that slot, so the picture already in the framebuffer takes the new colour
// at once, as on the real HGFX, where the table is applied at display time. Handing the
// slots out again in the order the colours first appear (the old rule) renumbered them
// on every step of a fade: core1 draws the next frame later, and until then the old
// pixels showed under the new numbers (Nether Earth's title fade, "negative" frames).
// all: the slots were rewritten under us (cube, pair frame, applyPalette).
// More colours than slots (Nether Earth's menu: 256): the sticky rule below handed the
// slots out by index and by history, so which ~90 indices fell on a nearest colour
// depended on what was shown before - the same menu came with orange or olive text and
// a planet with or without its greens (owner 2026-12-04, after a 48K -> eLeMeNt path).
// Then the slots go by what the picture shows (paletteOverflow): the colours with the
// most pixels get their own, an index that already had a slot keeps it on a near tie
// (and takes its new colour in place, the fade rule), the rest go to the nearest. Re-run
// twice a second while over (frameSetup), as the picture is drawn after its palette.
static bool s_palOver;
static uint8_t s_palRecheck;
static inline bool indexedBorder();
// Pixels per table index of the shown picture, sampled (every 8th row, every 3rd pixel).
static void paletteHist(uint32_t* hist) {
    memset(hist, 0, 256 * sizeof(uint32_t));
    if (s_buf) {
        const uint8_t* buf = dispBuf(s_r[REG_VP] & 1);
        for (int y = 0; y < d_h; y += 8) {
            const uint8_t* row = buf + (uint32_t)y * d_stride;
            for (int x = 0; x < d_w; x += 3) hist[pxGetD(row, x)]++;
        }
    }
    if (indexedBorder()) hist[VIDEO::borderColor & 7] += 2000;   // a third of the area
}
// rep[i]: the first index of i's colour. Fills claim / mapK / approx through take.
template <class Take>
static void paletteOverflow(const uint8_t* rep, Take take) {
    Hot* H = s_hot;
    const uint32_t* rgb = H->rgb;
    uint32_t* w = H->h;                      // per colour (at its rep): the score
    uint32_t* ord = H->hist;                 // the histogram, then the colours in score order
    paletteHist(ord);
    memset(w, 0, 256 * sizeof(uint32_t));
    for (int i = 0; i < 256; i++) w[rep[i]] += ord[i];
    // The slot each colour had (one of its indices' own slot), preferring one that holds
    // the colour already (no write).
    uint8_t slot[256];
    memset(slot, 0xFF, sizeof slot);
    for (int i = 0; i < 256; i++) {
        const uint8_t k = H->mapK[i], r = rep[i];
        if (k == 0xFF || H->approx[i]) continue;
        if (slot[r] == 0xFF || (H->slotCol[k] == rgb[r] && H->slotCol[slot[r]] != rgb[r])) slot[r] = k;
    }
    // A held colour counts double (+4 samples): a near tie does not move it, so a picture
    // that changes a little does not trade slots (and redraw) twice a second.
    int n = 0;
    for (int r = 0; r < 256; r++) {
        if (rep[r] != r) continue;
        if (slot[r] != 0xFF) w[r] = w[r] * 2 + 4;
        int j = n++;                         // insertion: score down, index up
        while (j > 0 && w[ord[j - 1]] < w[r]) { ord[j] = ord[j - 1]; j--; }
        ord[j] = (uint32_t)r;
    }
    const int keep = n < PAL_K ? n : PAL_K;
    memset(H->claim, 0, sizeof H->claim);
    for (int m = keep; m < n; m++) slot[ord[m]] = 0xFF;      // out: to the nearest
    for (int m = 0; m < keep; m++) {
        const uint8_t r = (uint8_t)ord[m], k = slot[r];
        if (k != 0xFF && !H->claim[k]) take(k, rgb[r]);
        else slot[r] = 0xFE;                 // in, needs a free slot
    }
    int freeK = 0;
    for (int m = 0; m < keep; m++) {
        const uint8_t r = (uint8_t)ord[m];
        if (slot[r] != 0xFE) continue;
        while (H->claim[freeK]) freeK++;     // keep <= PAL_K colours on PAL_K slots: always one
        take(freeK, rgb[r]);
        slot[r] = (uint8_t)freeK;
    }
    for (int i = 0; i < 256; i++) {
        const uint8_t r = rep[i];
        if (r != i) { H->mapK[i] = H->mapK[r]; H->approx[i] = H->approx[r]; continue; }
        if (slot[i] != 0xFF) { H->mapK[i] = slot[i]; H->approx[i] = 0; continue; }
        uint32_t best = ~0u; int hit = 0;
        for (int k = 0; k < PAL_K; k++) {
            if (!H->claim[k]) continue;
            const uint32_t d = dist(H->slotCol[k], rgb[i]);
            if (d < best) { best = d; hit = k; }
        }
        H->mapK[i] = (uint8_t)hit; H->approx[i] = 1;
    }
}

// The sprites' own palette (ElmSprite, 256 colours) on the slots the picture left: a
// colour the picture has shares its slot, the next ones take free slots, the rest go to
// the nearest. After every paletteProgram and after a write into the sprite palette.
// Returns true when a sprite colour moved to another slot.
// A colour that owns a slot KEEPS it and changes in place: the slots are what the screen
// shows now, the framebuffer is a frame or two behind, and a deal that hands slots out in
// table order moved every colour after the one that changed - SCION cycles its turret
// colours, and the playfield's shadow edges showed the turret green until the redraw
// caught up (hw 2026-12-30, 40 FPS).
static uint32_t s_sprPalGen = ~0u;
// s_slotsForeign: slotCol is a cache of what the video palette holds, and only paletteProgram / spriteMap
// keep it. Anybody else who writes the slots (VIDEO::applyPalette at a reset or on leaving
// the extra video, the pair palette, HAM, the cube, Radastan) sets this, and the next deal
// forgets the cache. Without it spriteMap's `own` skipped the write of every colour the
// sprites had before: after F11 the same game got the ZX palette's colours in its sprite
// slots - SCION's playfield is sprites (owner on hw 2026-12-30).
static bool spriteMap() {
    Hot* H = s_hot;
    const uint8_t* sp = ElmSprite::palette();
    s_sprPalGen = ElmSprite::palGen();
    if (!sp || !H) return false;
    bool moved = false;
    for (int k = 0; k < PAL_K; k++) if (H->claim[k] == 2) H->claim[k] = 0;
    auto own = [&](int k, uint32_t c) {
        H->claim[k] = 2;
        if (H->slotCol[k] != c) { H->slotCol[k] = c; VIDEO::elmPaletteSet(palSlot(k), c); }
    };
    for (int i = 0; i < 256; i++) {          // the owners first: nobody takes their slots
        const uint8_t k = H->sprK[i];
        if (k == 0xFF) continue;
        if (H->claim[k]) H->sprK[i] = 0xFF;  // the picture took it
        else own(k, tableRgb(sp + i * 3));
    }
    int freeK = 0;
    for (int i = 0; i < 256; i++) {
        int hit = H->sprK[i] == 0xFF ? -1 : H->sprK[i];
        if (hit < 0) {
            const uint32_t c = tableRgb(sp + i * 3);
            uint32_t best = ~0u;
            for (int k = 0; k < PAL_K; k++) {
                if (!H->claim[k]) continue;
                const uint32_t d = dist(H->slotCol[k], c);
                if (d < best) { best = d; hit = k; if (!d) break; }
            }
            if (best) {
                while (freeK < PAL_K && H->claim[freeK]) freeK++;
                if (freeK < PAL_K) { hit = freeK; own(hit, c); H->sprK[i] = (uint8_t)hit; }
            }
        }
        const uint8_t sl = hit < 0 ? 0 : palSlot(hit);
        if (H->sprMap[i] != sl) { H->sprMap[i] = sl; moved = true; }
    }
    return moved;
}

// Returns true when an index moved to another slot (the framebuffer needs a full draw).
static bool paletteProgram(bool all) {
    Hot* H = s_hot;
    uint32_t* rgb = H->rgb;
    for (int i = 0; i < 256; i++) rgb[i] = tableRgb(s_col + i * 3);
    uint32_t before = 2166136261u;
    for (int i = 0; i < 256; i++) before = (before ^ H->map[i]) * 16777619u;
    auto take = [&](int k, uint32_t c) {
        H->claim[k] = 1;
        if (all || H->slotCol[k] != c) { H->slotCol[k] = c; VIDEO::elmPaletteSet(palSlot(k), c); }
    };
    uint8_t rep[256];
    int colours = 0;
    for (int i = 0; i < 256; i++) {
        int j = 0;
        while (j < i && rgb[j] != rgb[i]) j++;
        rep[i] = (uint8_t)j;
        colours += j == i;
    }
    s_palOver = colours > PAL_K;
    if (s_palOver) paletteOverflow(rep, take);
    else {
    // The sprites' own slots (claim 2) stay theirs while the picture has free ones.
    for (int k = 0; k < PAL_K; k++) if (H->claim[k] != 2) H->claim[k] = 0;
    // An index on its own colour keeps the slot; a second index on that slot shares it if
    // the colours still match, otherwise it moves.
    for (int i = 0; i < 256; i++) {
        const uint8_t k = H->mapK[i];
        if (k == 0xFF || H->approx[i]) { H->mapK[i] = 0xFF; continue; }
        if (!H->claim[k]) take(k, rgb[i]);
        else if (H->claim[k] == 2 || H->slotCol[k] != rgb[i]) H->mapK[i] = 0xFF;
    }
    int freeK = 0;
    bool folded = false, stole = false;
    for (int i = 0; i < 256; i++) {
        if (H->mapK[i] != 0xFF) { H->approx[i] = 0; continue; }
        int hit = -1;
        for (int k = 0; k < PAL_K && hit < 0; k++) if (H->claim[k] == 1 && H->slotCol[k] == rgb[i]) hit = k;
        if (hit < 0) {
            while (freeK < PAL_K && H->claim[freeK]) freeK++;
            if (freeK == PAL_K && !stole) {      // none left: the sprites give theirs back
                stole = true;
                for (int k = 0; k < PAL_K; k++) if (H->claim[k] == 2) H->claim[k] = 0;
                freeK = 0;
                while (freeK < PAL_K && H->claim[freeK]) freeK++;
            }
            // Out of slots: the sticky rule keeps a slot for every index that once had a
            // colour of its own, also after a fade brought them to the same colour, and
            // nothing gave those back (Tetris: 152 colours, up to 126 doubles; the text
            // and block colours 192..255 then sat on the nearest grey until a reset).
            // Fold the doubles once, then look again.
            if (freeK == PAL_K && !folded) {
                folded = true;
                for (int k = 1; k < PAL_K; k++) {
                    if (!H->claim[k]) continue;
                    int j = 0;
                    while (j < k && !(H->claim[j] && H->slotCol[j] == H->slotCol[k])) j++;
                    if (j == k) continue;
                    for (int m = 0; m < 256; m++) if (H->mapK[m] == k) H->mapK[m] = (uint8_t)j;
                    H->claim[k] = 0;
                }
                freeK = 0;
                while (freeK < PAL_K && H->claim[freeK]) freeK++;
            }
            if (freeK < PAL_K) { hit = freeK; take(hit, rgb[i]); }
        }
        H->approx[i] = 0;
        if (hit < 0) {                   // more colours than slots: the nearest
            uint32_t best = ~0u;
            for (int k = 0; k < PAL_K; k++) {
                if (!H->claim[k]) continue;
                const uint32_t d = dist(H->slotCol[k], rgb[i]);
                if (d < best) { best = d; hit = k; }
            }
            H->approx[i] = 1;
        }
        H->mapK[i] = (uint8_t)hit;
    }
    }
#if HOST_BUILD
    if (getenv("PICOSPECCY_ELMPAL")) {
        int cl = 0, ap = 0, dup = 0;
        for (int k = 0; k < PAL_K; k++) { if (!H->claim[k]) continue; cl++; for (int j = 0; j < k; j++) if (H->claim[j] && H->slotCol[j] == H->slotCol[k]) { dup++; break; } }
        for (int i = 0; i < 256; i++) ap += H->approx[i];
        static int s_cl = -1, s_ap = -1, s_dup = -1;
        if (cl != s_cl || ap != s_ap || dup != s_dup) { s_cl = cl; s_ap = ap; s_dup = dup; Debug::log("[ELMPAL] slots %d dup %d approx %d", cl, dup, ap); }
    }
#endif
    for (int i = 0; i < 256; i++) H->map[i] = palSlot(H->mapK[i]);
#if ELM_PALW
    { uint32_t own[8] = {};
      for (int k = 0; k < PAL_K; k++) if (H->claim[k]) { const uint8_t sl = palSlot(k); own[sl >> 5] |= 1u << (sl & 31); }
      for (int w = 0; w < 8; w++) g_palw_own[w] = own[w]; }
#endif
#if HOST_BUILD
    if (getenv("PICOSPECCY_PALDUMP")) {
        static int s_n;
        if (++s_n % 50 == 0) {
            int cl = 0, ap = 0; for (int k = 0; k < PAL_K; k++) cl += H->claim[k]; for (int i = 0; i < 256; i++) ap += H->approx[i];
            fprintf(stderr, "[PALDUMP] call %d claimed %d approx %d\n", s_n, cl, ap);
            for (int i = 0; i < 256; i++) fprintf(stderr, "[PALDUMP] %3d %06X k%3d slot%3d %06X%s\n", i, (unsigned)rgb[i], H->mapK[i], H->map[i], (unsigned)H->slotCol[H->mapK[i]], H->approx[i] ? " APPROX" : "");
        }
    }
#endif
    uint32_t after = 2166136261u;
    for (int i = 0; i < 256; i++) after = (after ^ H->map[i]) * 16777619u;
    return after != before;
}

// The ZX layer of one row, colours 0..15.
ELM_ROW static void zxLine(const uint8_t* scr, int y, uint8_t* out) {
    const uint32_t b = ((y & 0xC0) << 5) | ((y & 7) << 8) | ((y & 0x38) << 2);
    const uint8_t* attr = scr + 0x1800 + (y >> 3) * 32;
    const bool flash = VIDEO::flashing != 0;
    for (int c = 0; c < 32; c++) {
        const uint8_t a = attr[c];
        uint8_t bits = scr[b + c];
        if (flash && (a & 0x80)) bits = (uint8_t)~bits;
        const uint8_t br = (a & 0x40) ? 8 : 0;
        const uint32_t i8 = ((a & 7) | br) * 0x01010101u, p8 = (((a >> 3) & 7) | br) * 0x01010101u;
        const uint32_t bl = s_hot->nib[bits >> 4], bh = s_hot->nib[bits & 15];
        wr32(out, (i8 & bl) | (p8 & ~bl));
        wr32(out + 4, (i8 & bh) | (p8 & ~bh));
        out += 8;
    }
}

// HRC / HRXC: 64 bytes a line, one attribute per 8x4. HRC gives ZX colours 0..15; HRXC
// the 16 INK (0..15) and 16 PAPER (16..31) of its table.
static void hrLine(const uint8_t* scr, int y, bool indexed, uint8_t* out) {
    const uint8_t* bm = scr + (uint32_t)y * 64;
    const uint8_t* at = scr + 0x3000 + (y >> 2) * 64;
    const bool flash = VIDEO::flashing != 0;
    for (int c = 0; c < 64; c++) {
        const uint8_t a = at[c];
        uint8_t bits = bm[c], ink, pap;
        if (indexed) { ink = a & 15; pap = (uint8_t)(16 | (a >> 4)); }
        else {
            if (flash && (a & 0x80)) bits = (uint8_t)~bits;
            const uint8_t br = (a & 0x40) ? 8 : 0;
            ink = (a & 7) | br; pap = ((a >> 3) & 7) | br;
        }
        for (int i = 0; i < 8; i++, bits <<= 1) *out++ = (bits & 0x80) ? ink : pap;
    }
}

// The pair frame has 16 colours, four of them the ZX 12..15. `hist` picks the other
// twelve, `rgbOf` maps every source index to the nearest.
static void pairLutUpdate();
// The picture rows of the framebuffer in one slot: the pair driver reads the bytes as
// pairs the moment it is switched on, and the ZX palette the moment it is off, so the
// frame between the switch and core1's first redraw showed the old bytes through the
// wrong table (LIMSHOWM between pictures: a green block, then coloured blocks; owner's
// recording 2026-11-16 17:14). Black in the table about to be live instead.
static volatile bool s_pairStale = true;   // the pair FB no longer holds the last draw (cleared, repainted over)
static void pairFbClear(uint8_t slot) {
    const int xres = VIDEO::vga.xres, x0 = (xres - WIDTH) / 2, y0 = VIDEO::screenTopRows();
    for (int y = 0; y < HEIGHT; y++) memset(VIDEO::vga.frameBuffer[y0 + y] + x0, slot, WIDTH);
    s_pairStale = true; s_fullDraw = true;
}
static void pairOff() {
    s_pairPendValid = false; g_pairPushNow = false;
    if (!s_pair) return;
    drain();
    pairFbClear(0);
    s_pair = false; VIDEO::samPairSync(false, nullptr);
}
static void pairPalette(const uint32_t* hist, const uint32_t* rgbOf, int n) {
    uint32_t pal[16]; uint32_t* h = s_hot->h;
    memcpy(h, hist, n * sizeof(uint32_t));
    bool full = false;
    const bool had = s_pair;
    if (mode == 2) {
        // HRXC: a slot belongs to a TABLE INDEX for as long as the index is in use. A fade
        // changes the colours every frame, never the pixels: the slot keeps its index and
        // takes the new colour, the pixels drawn through it are that index's, nothing on
        // screen changes slot. Dealing slots by colour (frequency order, then nearest-to-
        // last-frame) moved indices between slots as the fading colours crossed and
        // folded, and the frame already on screen showed those pixels through the new
        // owner's colour for a frame: speckles all over LIMSHOWM's fades (owner's
        // recordings 2026-11-16 17:14 / 17:27). Indices beyond the slots map to the nearest
        // slot colour, no slot moves for them. The 12 / 16 question is sticky too (the
        // count crossing 12 mid-fade sent slots 12-15 back to the ZX brights).
        static uint8_t s_slotIdx[16];      // slot -> table index, 0xFF free
        static bool s_pairFull;
        // The palette and the bytes drawn through it must reach the screen TOGETHER (the
        // Kolbass rule, tsconf.md): pushed at once from here, a pixel whose index moved to
        // another slot showed through its OLD slot - now owned by an index a fade-in had
        // brightened - until the 18 ms redraw reached it (speckles over the dark picture,
        // hw 2026-11-16; the counters: 60-136 pidx moves in a fade-in's first 60 frames);
        // pushed a frame late it broke the fade-out instead. So the palette is staged and
        // core1 pushes it right before the draw it belongs to, a draw that starts with
        // the beam below the picture (core1Pump's gate) and, a cell at a time
        // (pairRowFast), finishes well inside the beam's lead.
        if (!had) { memset(s_slotIdx, 0xFF, sizeof s_slotIdx); s_pairFull = false; s_pairPendValid = false; g_pairPushNow = false; }
        else if (s_pairPendValid && !s_superseding) {   // still due (nobody took it): now, before the next is staged (superseding: it never shows)
#if PERF_TRACE
            s_pPushLate++;
#endif
            pairPushPoll();
        }
        // The same colour under two indices is ONE owner (KeyLayer: the bottom screen's
        // table is usually the top one's, so every colour came twice and sixteen slots
        // held eight colours; LIMSHOWM's lamp at 28 MHz, host + hw 2026-11-17). The
        // later index folds into the earlier: its pixels map to that slot exactly below.
        for (int j = 1; j < n; j++) if (h[j]) for (int i = 0; i < j; i++) if (rgbOf[i] == rgbOf[j]) { h[i] += h[j]; h[j] = 0; break; }
        int m = 0;
        for (int k = 0; k < n; k++) if (h[k]) m++;
        full = m > 12 || (had && s_pairFull);
        s_pairFull = full;
        const int slots = full ? 16 : 12;
        for (int i = 0; i < 16; i++) {
            if (i >= slots) { s_slotIdx[i] = 0xFF; pal[i] = VIDEO::zxRgb((uint8_t)i); continue; }
            const uint8_t k = s_slotIdx[i];
            if (k != 0xFF && k < n && h[k]) pal[i] = rgbOf[k];                 // the owner, its colour of this frame
            else { if (k != 0xFF) s_slotIdx[i] = 0xFF; pal[i] = had ? s_hot->pal[i] : 0; }   // free: keeps its colour
        }
        // New indices into free slots by VISIBILITY, not weight: weight x the distance to
        // the nearest colour already owned (+ a floor of 16 levels a channel). Heaviest-
        // first gave a picture that arrives whole in one frame (28 MHz) its sixteen slots
        // to the dark bulk and mapped a 40-cell yellow filament to a grey; at 3.5 MHz the
        // same picture arrived over many frames and the small bright indices happened to
        // claim slots first. With every slot owned, the least visible owner yields to a
        // candidate twice as visible, one eviction a frame (a fade scales every colour
        // alike, so the ranking - and the slots - hold through it).
        enum { D_FLOOR = 3 * 16 * 16 };
        bool owned[64];
        for (int k = 0; k < n; k++) owned[k] = false;
        for (int i = 0; i < slots; i++) if (s_slotIdx[i] != 0xFF) owned[s_slotIdx[i]] = true;
        const auto dOwned = [&](uint32_t c, int except) {    // distance to the nearest owned colour (slot `except` left out)
            uint32_t bd = ~0u;
            for (int i = 0; i < slots; i++) if (i != except && s_slotIdx[i] != 0xFF) { const uint32_t d = dist(pal[i], c); if (d < bd) bd = d; }
            return bd == ~0u ? (uint32_t)D_FLOOR * 64 : bd;
        };
        bool evicted = false;
        for (;;) {
            int best = -1; uint64_t bs = 0;
            for (int k = 0; k < n; k++) if (h[k] && !owned[k]) {
                const uint64_t sc = (uint64_t)h[k] * (dOwned(rgbOf[k], -1) + D_FLOOR);
                if (best < 0 || sc > bs) { bs = sc; best = k; }
            }
            if (best < 0) break;
            int fs = -1; uint32_t bd = ~0u;
            for (int i = 0; i < slots; i++) if (s_slotIdx[i] == 0xFF) { const uint32_t d = dist(pal[i], rgbOf[best]); if (d < bd) { bd = d; fs = i; } }
            if (fs < 0) {                                                       // every slot owned: the least visible owner?
                if (evicted) break;
                int w = -1; uint64_t ws = 0;
                for (int i = 0; i < slots; i++) {
                    const uint8_t k = s_slotIdx[i];
                    if (k == 0xFF) continue;
                    const uint64_t sc = (uint64_t)h[k] * (dOwned(pal[i], i) + D_FLOOR);
                    if (w < 0 || sc < ws) { ws = sc; w = i; }
                }
                if (w < 0 || bs < ws * 2) break;                                 // the rest map to the nearest
                owned[s_slotIdx[w]] = false; s_slotIdx[w] = 0xFF; evicted = true; fs = w;
            }
            s_slotIdx[fs] = (uint8_t)best; pal[fs] = rgbOf[best]; owned[best] = true;
        }
        memcpy(s_hot->pal, pal, sizeof(pal));
#if PERF_TRACE
        { for (int k = 0; k < 8; k++) { s_pDealH[k] = k < n ? h[k] : 0; s_pDealHb[k] = 32 + k < n ? h[32 + k] : 0; }
          s_pDealN = (uint8_t)n; s_pDealSlots = (uint8_t)slots; int o = 0;
          for (int i = 0; i < slots; i++) if (s_slotIdx[i] != 0xFF) o++;
          s_pDealOwned = (uint8_t)o; }
#endif
        // An index without a slot (the pictures have up to 32 colours on 16 slots) maps to
        // the nearest slot colour - with hysteresis: it keeps last frame's slot unless a
        // new one is clearly nearer. A fade-in from black separates the colours by coarse
        // 3-bit steps and the nearest choice flipped on near-ties: 136 pidx changes in 60
        // frames, 21 pair-LUT re-deals, speckles (hw counters 2026-11-16 17:44); the
        // fade-out, the same colours converging, had 0.
        for (int k = 0; k < n; k++) {
            uint32_t bd = ~0u; int b = 0;
            for (int i = 0; i < 16; i++) { const uint32_t d = dist(pal[i], rgbOf[k]); if (d < bd) { bd = d; b = i; } }
            if (had && s_hot->pidx[k] < 16) {
                const uint32_t dk = dist(pal[s_hot->pidx[k]], rgbOf[k]);
                if (dk <= bd * 2 + 3 * 12 * 12) b = s_hot->pidx[k];
            }
            s_hot->pidx[k] = (uint8_t)b;
        }
        for (int i = 0; i < slots; i++) if (s_slotIdx[i] != 0xFF) s_hot->pidx[s_slotIdx[i]] = (uint8_t)i;   // the owner wins over an equal colour
#if PERF_TRACE
        { static uint8_t pp[64]; static uint32_t pq[16]; static bool pf;
          for (int k = 0; k < n && k < 64; k++) { if (pp[k] != s_hot->pidx[k]) s_pPidxChg++; pp[k] = s_hot->pidx[k]; }
          for (int i = 0; i < 16; i++) { if (pq[i] != pal[i]) s_pPalChg++; pq[i] = pal[i]; }
          if (pf != full) s_pFullFlip++; pf = full; }
#endif
        pairLutUpdate();                 // with the new slots; the driver gets both with the palette
        if (!had) {                      // the first frame: nothing on screen to keep consistent
            drain(); pairFbClear(VIDEO::profi_pair_lookup[0][0]);   // black pair until core1 draws
            s_pair = VIDEO::samPairSync(true, pal, full ? pal + 12 : nullptr);
        } else {                         // staged: core1 pushes it right before the draw it belongs to (pairPendApply)
            memcpy(s_pairPendPal, pal, sizeof pal); s_pairPendFull = full;
            __sync_synchronize();
            s_pairPendValid = true;
        }
        return;
    }
    // A small table (HRXC: 32 entries, WOWDEMO uses 16 a picture) with more than twelve
    // colours in use: the twelve most frequent ones dropped whole hues, and the nearest
    // left for skin and hair were the ZX bright white and yellow (owner 2026-11-14).
    // Merge instead: the colour that costs least (its weight x the distance to the
    // nearest one staying, the four ZX ones included) goes, its weight to the neighbour.
    // HRXC (owner 2026-11-14): all sixteen pair colours are the picture's when it uses
    // more than twelve; the ZX 12..15 the overlays count on come back with a calmer one.
    const int room = mode == 2 ? 16 : 12;
    if (n <= 64) {
        // The same colour under several indices is one colour (HRXC: INK and PAPER
        // halves, two screens): without this the merge below ran every frame. Not HRC:
        // its pair index IS the ZX index, and black 0 / 8 folded moved the rest.
        if (mode != 1) for (int k = 1; k < n; k++) {
            if (!h[k]) continue;
            for (int j = 0; j < k; j++) if (h[j] && rgbOf[j] == rgbOf[k]) { h[j] += h[k]; h[k] = 0; break; }
        }
        int used = 0;
        for (int k = 0; k < n; k++) if (h[k]) used++;
        while (used > room) {
            int drop = -1, into = -1; uint64_t cost = ~0ull;
            for (int k = 0; k < n; k++) {
                if (!h[k]) continue;
                uint32_t bd = ~0u; int b = -1;
                for (int j = 0; j < n; j++) {
                    if (j == k || !h[j]) continue;
                    const uint32_t d = dist(rgbOf[j], rgbOf[k]);
                    if (d < bd) { bd = d; b = j; }
                }
                if (room == 12) for (int z = 12; z < 16; z++) {
                    const uint32_t d = dist(VIDEO::zxRgb((uint8_t)z), rgbOf[k]);
                    if (d < bd) { bd = d; b = -1; }
                }
                const uint64_t c = (uint64_t)bd * h[k];
                if (c < cost) { cost = c; drop = k; into = b; }
            }
            if (drop < 0) break;
            if (into >= 0) h[into] += h[drop];
            h[drop] = 0;
            used--;
        }
    }
    if (mode == 1) {                     // HRC: the ZX colours, pair index = ZX index
        for (int i = 0; i < 12; i++) {
            int best = 0;
            for (int k = 1; k < n; k++) if (h[k] > h[best]) best = k;
            pal[i] = rgbOf[best];
            h[best] = 0;
        }
        for (int i = 12; i < 16; i++) pal[i] = VIDEO::zxRgb((uint8_t)i);
    } else {
        // The colours that stay, the heaviest first, then each into the slot whose
        // colour of the previous frame is nearest. The palette is pushed before the
        // new pixels are drawn, so for a moment the old picture is shown through it:
        // in frequency order every picture of a video renumbered the slots and that
        // moment was a flash of wrong colours (owner on the host, 2026-11-14).
        uint32_t want[16]; int m = 0;
        for (; m < room; m++) {
            int best = -1;
            for (int k = 0; k < n; k++) if (h[k] && (best < 0 || h[k] > h[best])) best = k;
            if (best < 0) break;
            want[m] = rgbOf[best];
            h[best] = 0;
        }
        // Sticky while the pair frame is up: a fade folds colours into each other, the
        // count crosses 12 and slots 12-15 went back to the ZX bright white / yellow /
        // cyan / magenta under pixels still drawn through them - core1's 18 ms redraw
        // against the beam showed them as flashes in LIMSHOWM's fades (hw 2026-11-16).
        static bool s_pairFull;
        const bool had = s_pair;
        if (!had) s_pairFull = false;
        full = m > 12 || (had && s_pairFull);
        s_pairFull = full;
        const int slots = full ? 16 : 12;
        for (int i = 0; i < 16; i++) pal[i] = had && i < slots ? s_hot->pal[i] : i < 12 ? 0 : VIDEO::zxRgb((uint8_t)i);
        uint16_t usedS = 0, usedC = 0;
        for (int a = 0; a < m; a++) {
            uint32_t bd = ~0u; int bs = 0, bc = 0;
            for (int c = 0; c < m; c++) {
                if (usedC & (1u << c)) continue;
                for (int sl = 0; sl < slots; sl++) {
                    if (usedS & (1u << sl)) continue;
                    const uint32_t d = had ? dist(s_hot->pal[sl], want[c]) : (uint32_t)(sl != c);
                    if (d < bd) { bd = d; bs = sl; bc = c; }
                }
            }
            usedS |= (uint16_t)(1u << bs); usedC |= (uint16_t)(1u << bc);
            pal[bs] = want[bc];
        }
    }
    memcpy(s_hot->pal, pal, sizeof(pal));
    for (int k = 0; k < n; k++) {
        uint32_t bd = ~0u; int b = 0;
        for (int i = 0; i < 16; i++) { const uint32_t d = dist(pal[i], rgbOf[k]); if (d < bd) { bd = d; b = i; } }
        s_hot->pidx[k] = (uint8_t)b;
    }
    if (mode == 2) pairLutUpdate();      // with the new slots, before the driver gets both
    if (!s_pair) { drain(); pairFbClear(VIDEO::profi_pair_lookup[0][0]); }   // black pair until core1 draws
    s_pair = VIDEO::samPairSync(true, pal, full ? pal + 12 : nullptr);
}

// g_zxi_020 bit 1: the border shows HGFX colour index 0..7 (the #FE value) instead of
// the ZX colour. HGFX 4/5 fill the frame and have no border; the 4-colour pair frames
// know only their own indices.
static inline bool indexedBorder() { return s_live && s_hot && mode >= 3 && (g20 & 2); }

uint8_t pairBorder(uint8_t zx) {
    if (!s_hot) return zx;
    if (indexedBorder() && !s_zxPair) return s_hot->pidx[(zx & 7) & (s_dm >= 6 && s_dm <= 7 ? 3 : 7)];
    if (!s_zxPair) return s_hot->zxp[zx & 15];
    return zx & 15;
}

int borderSlot(uint8_t zx) {
    return indexedBorder() && !s_pair ? s_hot->map[zx & 7] : -1;
}

// The border word follows the palette: a colour change of index 0..7 moves no slot,
// but a full reprogram or a pair switch can. force: the extra video just ended, and a
// pair frame (HRC) left brd on a pair-table entry (a brown border after HRC).
static void borderFollow(bool force = false) {
    static bool s_was;
    const bool on = indexedBorder();
    if (!on && !s_was && !force) return;
    s_was = on;
    const uint32_t old = VIDEO::brd;
    if (!on && VIDEO::ulaplus_enabled) VIDEO::ulaPlusUpdateBorder(); else VIDEO::updateBorderBrd();
    if (VIDEO::brd != old) VIDEO::brdChange = VIDEO::brdnextframe = true;
}

static inline void putCarved(uint8_t* row, int fx, uint8_t v, int nc, int (*cx)[2]) {
    for (int k = 0; k < nc; k++) if (fx >= cx[k][0] && fx < cx[k][1]) return;
    row[fx ^ 2] = v;
}

// core1 between picture rows: the background SD read (sdcard.c sd_async_pump) posted by
// DivMMC's c17 path. A whole HGFX frame is one ~14 ms call on core1; pumped only at the
// top of render_core's loop, a posted sector waited past DivMMC's 3 ms and core0 read it
// itself. The Next pumps between its line batches the same way. One byte test otherwise.
#if PERF_TRACE
static uint32_t s_pRowPump, s_pRowSkip;   // row pumps given to the NeoGS / withheld (beam too close)
static uint32_t s_pGsSkip;                 // pair draws given up for the NeoGS (core1Pump)
#endif
#if !HOST_BUILD
#include "pico/platform.h"           // get_core_num
extern "C" volatile uint8_t g_sd_as_state;
extern "C" void sd_async_pump(void);
// ...and the NeoGS: its GS-Z80 runs on core1 off the wall clock (GS::pump in main.cpp's
// loop), and a whole frame drawn in one core1Pump call starved it for the draw's length
// (11-18 ms: one catch-up burst a frame, "the NeoGS sounds terrible", LIMSHOWM, owner
// 2026-11-16). A pump every row keeps it fed (rowPump below).
#if PERF_TRACE
// core1 time inside the pumps of the draw (rows and the palette gate): SD, NeoGS. The
// draw figure includes them; these say how much of it is not drawing (car part of
// PF2026: draw 10 ms on 100 rows, 2026-11-19).
static volatile uint32_t s_pC1Sd, s_pC1Gs;
#define C1T(acc, stmt) do { const uint32_t t_ = time_us_32(); stmt; acc = acc + (time_us_32() - t_); } while (0)
#else
#define C1T(acc, stmt) stmt
#endif
static inline void sdPumpC1() {
    if (__builtin_expect(g_sd_as_state == 1, 0)) C1T(s_pC1Sd, sd_async_pump());
}
// An idle-throttled card (nobody reads it: PF2026 plays through the SoundDMA) is not
// fed between rows: it gets render_core's loop after the draw. 1.1 ms of the car part's
// 10 ms draw went to it (hw 2026-11-19), the time core0 then waited for core1.
static inline void gsPump() {
    if (GS::enabled && !GS::idleThrottled && get_core_num() == 1) C1T(s_pC1Gs, GS::pump());
}
static inline void gatePump() {          // core1 waiting at the palette gate: the SD and the NeoGS go on
    sdPumpC1();
    gsPump();
}
// fy: the fb row about to be drawn. A pump every 8 rows (split23) fed the card 4000 T a
// call (GS::pump's chunk) for 0.5 ms of wall clock: a third of its rate through the draw
// (owner 2026-11-16: "still not clean"). Every row now, but only while the draw leads the
// beam by ROW_LEAD rows: the card eats core1 time the row needs, and a draw the beam
// catches is the sand again. Beam below the row (or blanking): it wrapped, plenty of lead.
static inline void rowPump(int fy) {
    if (get_core_num() == 1) sdPumpC1();
    enum { ROW_LEAD = 24 };
    const int beam = VIDEO::displayBeamRow();
    if (beam < 0 || beam >= fy || fy - beam >= ROW_LEAD) {
#if PERF_TRACE
        s_pRowPump++;
#endif
        gsPump();
    }
#if PERF_TRACE
    else s_pRowSkip++;
#endif
}
#else
static inline void gsPump() {}
static inline void gatePump() {}
static inline void rowPump(int) {}
#endif
// The row renderers below are ELM_ROW (flash, see the macro): the .dmaovl window has no
// room for them without lowering the pre-apply heap of every machine.
// One fb row from 2 output px per byte, colours in l[].
ELM_ROW static void outPair(int fy, int x0, const uint8_t* l, int bytes, const uint8_t* lut = &VIDEO::profi_pair_lookup[0][0]) {
    rowPump(fy);
    uint8_t* row = VIDEO::vga.frameBuffer[fy];
    int cx[8][2];
    const int nc = VIDEO::rowCarves(fy, cx);
    for (int x = 0; x < bytes; x++)
        putCarved(row, x0 + x, lut[l[x * 2] * 16 + l[x * 2 + 1]], nc, cx);
}

// HRC / HRXC pair frame a CELL at a time (8 px = 4 fb bytes): the cell's INK / PAPER give
// four pair bytes through the driver table, the 8 pixel bits pick one per pair, one word
// store. The per-pixel way (hrLine -> pidx -> outPair, 512 pixels a row through
// putCarved) took core1 18 ms a frame (hw 2026-11-16), longer than the beam's sweep.
// KeyLayer: a cell whose INK and PAPER are both the key is the bottom screen's cell, one
// with neither is the top one's; a cell with one of them keeps the per-pixel merge.
#if PERF_TRACE
static uint32_t s_pCellTop, s_pCellBot, s_pCellMix;   // KeyLayer cells per 60 frames: top screen / bottom / mixed
#endif
// In the RAM window (ELM_HOT): on core1 flash code runs through the XIP cache core0 keeps
// busy, and this loop from flash took 21 ms a frame (hw 2026-11-16), MORE than the per-pixel
// path it replaced.
// bm / at: the row's 64 bitmap bytes and its 64 attribute bytes, bm2 / at2 the KeyLayer's
// bottom screen's (nullptr: none) - per row, so a copy-on-write capture can take each from the
// live screen or the saved block (renderFrame).
ELM_HOT void pairRowFast(const uint8_t* bm, const uint8_t* at, const uint8_t* bm2, const uint8_t* at2, bool indexed, const uint8_t* lut, int fy, int x0) {
    rowPump(fy);
    Hot* H = s_hot;
    uint8_t* row = VIDEO::vga.frameBuffer[fy];
    int cx[8][2];
    const int nc = VIDEO::rowCarves(fy, cx);
    const bool flash = VIDEO::flashing != 0;
    const uint8_t own = indexed ? 32 : 0;
    const bool fast = !nc && !(x0 & 3);
    const uint8_t* pidx = H->pidx;
    uint16_t* cnt2 = indexed ? s_cnt2 : nullptr;
    const uint32_t km = s_keyMask;
    for (int c = 0; c < 64; c++) {
        uint8_t bits = bm[c];
        const uint8_t a = at[c];
        uint8_t ink, pap;
        if (indexed) { ink = a & 15; pap = (uint8_t)(16 | (a >> 4)); }
        else {
            if (flash && (a & 0x80)) bits = (uint8_t)~bits;
            const uint8_t br = (a & 0x40) ? 8 : 0;
            ink = (a & 7) | br; pap = ((a >> 3) & 7) | br;
        }
        uint8_t b0, b1, b2, b3;
        bool plain = true;
        if (bm2) {
            const bool kI = (km >> (ink & 31)) & 1, kP = (km >> (pap & 31)) & 1;
            if (kI || kP) {
                uint8_t bits2 = bm2[c], ink2, pap2;
                const uint8_t a2 = at2[c];
                if (indexed) { ink2 = (a2 & 15) + own; pap2 = (uint8_t)((16 | (a2 >> 4)) + own); }
                else {
                    if (flash && (a2 & 0x80)) bits2 = (uint8_t)~bits2;
                    const uint8_t br2 = (a2 & 0x40) ? 8 : 0;
                    ink2 = (a2 & 7) | br2; pap2 = ((a2 >> 3) & 7) | br2;
                }
                if (kI && kP) { bits = bits2; ink = ink2; pap = pap2; }
                else {
                    // Mixed: a pixel is the top screen's INK / PAPER, or the bottom screen's
                    // where the top one is the key. ix[]: the four candidates by table index,
                    // sel[top bit][bottom bit] picks one; the pairs then go as below.
                    // Per pixel the candidate is hi:lo, hi = top bit ? kI : kP, lo = hi ? bottom bit
                    // : top bit - 0 PAPER, 1 INK, 2 PAPER2, 3 INK2 - eight pixels at once in H / L;
                    // the four candidates packed a byte each (C: table index, S: slot). The arrays
                    // this replaced lived on the stack, ~150 instructions a cell (hw 2026-11-20:
                    // the NeoGS starved inside this loop; host test, 2 M cases, identical bytes
                    // and census).
                    plain = false;
                    const uint32_t T = bits, B = bits2;
                    const uint32_t H = ((kI ? T : 0u) | (kP ? ~T : 0u)) & 0xFFu;
                    const uint32_t L = (H & B) | (~H & T);
                    const uint32_t C = (uint32_t)pap | (uint32_t)ink << 8 | (uint32_t)pap2 << 16 | (uint32_t)ink2 << 24;
                    const uint32_t S = indexed ? ((uint32_t)pidx[pap] | (uint32_t)pidx[ink] << 8 |
                                                  (uint32_t)pidx[pap2] << 16 | (uint32_t)pidx[ink2] << 24) : C;
                    uint32_t o = 0;
                    for (int sh = 7; sh > 0; sh -= 2) {
                        const uint32_t l = ((H >> sh) & 1) << 1 | ((L >> sh) & 1), r = ((H >> (sh - 1)) & 1) << 1 | ((L >> (sh - 1)) & 1);
                        if (cnt2) cnt2[((C >> (l << 3)) & 63) << 6 | ((C >> (r << 3)) & 63)]++;
                        o = o << 8 | lut[((S >> (l << 3)) & 0xFF) * 16 + ((S >> (r << 3)) & 0xFF)];
                    }
                    b0 = (uint8_t)(o >> 24); b1 = (uint8_t)(o >> 16); b2 = (uint8_t)(o >> 8); b3 = (uint8_t)o;
#if PERF_TRACE
                    s_pCellMix++;
#endif
                }
#if PERF_TRACE
                if (plain) s_pCellBot++;
#endif
            }
#if PERF_TRACE
            else s_pCellTop++;
#endif
        }
        if (plain) {
            if (cnt2) {                  // the pairs of this cell by table index (pairLutUpdate)
                const uint32_t hi = bits & 0xAA, lo = (bits & 0x55) << 1;   // left / right pixel of each pair, aligned
                const uint32_t v11 = hi & lo, v10 = hi & ~lo, v01 = ~hi & lo & 0xAA;
                const uint32_t n11 = (v11 >> 7) + ((v11 >> 5) & 1) + ((v11 >> 3) & 1) + ((v11 >> 1) & 1);
                const uint32_t n10 = (v10 >> 7) + ((v10 >> 5) & 1) + ((v10 >> 3) & 1) + ((v10 >> 1) & 1);
                const uint32_t n01 = (v01 >> 7) + ((v01 >> 5) & 1) + ((v01 >> 3) & 1) + ((v01 >> 1) & 1);
                const uint32_t i6 = ink & 63, p6 = pap & 63;
                cnt2[i6 << 6 | i6] += n11; cnt2[i6 << 6 | p6] += n10;
                cnt2[p6 << 6 | i6] += n01; cnt2[p6 << 6 | p6] += 4 - n11 - n10 - n01;
            }
            const uint8_t A = indexed ? pidx[ink] : ink, B = indexed ? pidx[pap] : pap;
            // code = left << 1 | right, 1 = INK; the four pair bytes packed in a word (a stack
            // array before, stored and reloaded every cell)
            const uint32_t t = (uint32_t)lut[B * 16 + B] | (uint32_t)lut[B * 16 + A] << 8 |
                               (uint32_t)lut[A * 16 + B] << 16 | (uint32_t)lut[A * 16 + A] << 24;
            b0 = (uint8_t)(t >> ((bits >> 6) << 3)); b1 = (uint8_t)(t >> (((bits >> 4) & 3) << 3));
            b2 = (uint8_t)(t >> (((bits >> 2) & 3) << 3)); b3 = (uint8_t)(t >> ((bits & 3) << 3));
        }
        if (fast) *(uint32_t*)(row + x0 + c * 4) = b2 | (uint32_t)b3 << 8 | (uint32_t)b0 << 16 | (uint32_t)b1 << 24;
        else {
            putCarved(row, x0 + c * 4, b0, nc, cx); putCarved(row, x0 + c * 4 + 1, b1, nc, cx);
            putCarved(row, x0 + c * 4 + 2, b2, nc, cx); putCarved(row, x0 + c * 4 + 3, b3, nc, cx);
        }
    }
}

// The pair driver has fewer slots than 16 x 16 pairs (250, 210 with HDMI audio), and the
// shared table gives up fixed ones: right pixel 8 after a left 0..5, bright on another
// bright. A photo in 16 colours uses those like any other pair (HRXCIMGS: dark dots, the
// right pixel of a pair in the colour of slot 0; owner 2026-11-14) but not all 240 mixed
// pairs, so HRXC deals the slots by the picture: the pairs the last frame drew keep
// theirs, the rarest go to the nearest pair that stays. The driver shows a shared slot
// in the colours of its FIRST pair in table order, hence a target before the pair.
// The (c, c) slots stay where the shared table has them (overlays, border).
static void pairLutUpdate() {
    Hot* H = s_hot;
    const uint8_t* std = &VIDEO::profi_pair_lookup[0][0];
    if (!s_cnt2) s_cnt2 = (uint16_t*)tryCalloc(8192);
    if (!s_pair || !s_cnt2) { H->lutOn = false; if (s_cnt2) memset(s_cnt2, 0, 8192); return; }
    // Counted by table index and brought to slots HERE, through the palette of the frame
    // about to be drawn: kept by slot they were a frame late whenever the slots were
    // dealt again, and in a fade that is most frames - single pixels in a neighbour's
    // colour for one frame (owner 2026-11-14, LIMSHOWM; 9 such frames a picture).
    memset(H->cnt, 0, sizeof H->cnt);
    for (int i = 0; i < 4096; i++) {
        if (!s_cnt2[i]) continue;
        uint16_t& c = H->cnt[H->pidx[i >> 6] << 4 | H->pidx[i & 63]];
        const uint32_t v = (uint32_t)c + s_cnt2[i];
        c = (uint16_t)(v > 0xFFFF ? 0xFFFF : v);
    }
    const uint8_t* cur = H->lutOn ? H->lut : std;
    // Scratch in Hot::h (pairPalette's, free here): 1 KB more of core0 stack is too much.
    uint8_t* first = (uint8_t*)H->h;     // slot -> the pair that owns it
    uint8_t* fr = first + 256; uint8_t* lut = fr + 256;
    bool* seen = (bool*)(lut + 256);
    bool any = false, bad = false;
    memset(seen, 0, 256);
    for (int p = 0; p < 256; p++) if (!seen[cur[p]]) { seen[cur[p]] = true; first[cur[p]] = (uint8_t)p; }
    for (int p = 0; p < 256; p++) if (H->cnt[p]) { any = true; if (first[cur[p]] != p) bad = true; }
    if (!any) return;                    // nothing drawn yet (the census is zeroed by the draw, kept over skipped ones)
    // The same set of pairs as the last deal keeps the table: a fade changes the palette
    // every frame, not the pixels, and the nearest-surviving-pair choice below follows the
    // palette, so the table was dealt again on every step and the pixels whose slot
    // moved showed through the wrong one until core1's 18 ms redraw caught up (speckles
    // in the dark foreground of LIMSHOWM's fades, owner's recording 2026-11-16 17:14).
    static uint32_t s_lutSig[8];
    uint32_t sig[8] = { 0 };
    for (int p = 0; p < 256; p++) if (H->cnt[p]) sig[p >> 5] |= 1u << (p & 31);
    if (H->lutOn && !memcmp(sig, s_lutSig, sizeof sig)) return;
    memcpy(s_lutSig, sig, sizeof sig);
    if (bad) {
        int nf = 0;
        bool* drop = (bool*)first;       // `first` is done with
        memset(seen, 0, 256); memset(drop, 0, 256);
        for (int c = 0; c < 16; c++) seen[std[c * 17]] = true;
        for (int p = 0; p < 256; p++) if (!seen[std[p]]) { seen[std[p]] = true; fr[nf++] = std[p]; }
        // The (240 - nf) rarest pairs go: a selection pass per dropped pair was ~61 K steps
        // (part of frameSetup's 1.3 ms, WOWDEMO hw 2026-11-18). Sorted once instead, in the
        // same order the passes took them: count ascending, the higher pair first on a tie.
        {
            uint8_t* order = (uint8_t*)H->hist;   // pairPalette copied hist away before calling here
            int no = 0;
            for (int p = 255; p > 0; p--) if (p % 17) order[no++] = (uint8_t)p;
            const uint16_t* cnt = H->cnt;
            std::stable_sort(order, order + no, [cnt](uint8_t a, uint8_t b) { return cnt[a] < cnt[b]; });
            for (int d = 0; d < 240 - nf && d < no; d++) drop[order[d]] = true;
        }
        // Colour distances once (16 x 16) instead of two dist() calls per pair of pairs
        // (~32 K calls in flash per deal). Same sums, same first-best choice.
        uint32_t* D = H->rgb;                // frameSetup's table: read by pairPalette before this
        for (int a = 0; a < 16; a++) for (int b = a; b < 16; b++) D[a * 16 + b] = D[b * 16 + a] = dist(H->pal[a], H->pal[b]);
        int k = 0;
        for (int p = 0; p < 256; p++) {
            if (!(p % 17)) { lut[p] = std[p]; continue; }
            if (!drop[p]) { lut[p] = fr[k++]; continue; }
            uint32_t bd = ~0u; int b = 0;
            const uint32_t* dh = D + (p >> 4) * 16; const uint32_t* dl = D + (p & 15) * 16;
            for (int q = 0; q < p; q++) {
                if (drop[q]) continue;
                const uint32_t dd = dh[q >> 4] + dl[q & 15];
                if (dd < bd) { bd = dd; b = q; }
            }
            lut[p] = lut[b];
        }
#if PERF_TRACE || HOST_BUILD
        {   // what this deal cost: the [HGFX] pair line (hw) / PICOSPECCY_ELMLOG (bench)
            int dropped = 0, lost = 0; uint32_t lostPx = 0;
            for (int p = 0; p < 256; p++) if (p % 17 && drop[p]) { dropped++; if (H->cnt[p]) { lost++; lostPx += H->cnt[p]; } }
#if PERF_TRACE
            s_pLutFree = (uint32_t)nf; s_pLutLost = (uint32_t)lost; s_pLutLostPx = lostPx;
            memcpy(s_pLutPal, H->pal, sizeof s_pLutPal);
#endif
#if HOST_BUILD
            if (getenv("PICOSPECCY_ELMLOG"))
                Debug::log("[ELM] pair lut: %d free slots, %d pairs dropped, %d of them drawn (%u px); pal %06X %06X %06X %06X %06X %06X %06X %06X %06X %06X %06X %06X %06X %06X %06X %06X",
                           nf, dropped, lost, (unsigned)lostPx, (unsigned)H->pal[0], (unsigned)H->pal[1], (unsigned)H->pal[2], (unsigned)H->pal[3], (unsigned)H->pal[4], (unsigned)H->pal[5],
                           (unsigned)H->pal[6], (unsigned)H->pal[7], (unsigned)H->pal[8], (unsigned)H->pal[9], (unsigned)H->pal[10], (unsigned)H->pal[11], (unsigned)H->pal[12], (unsigned)H->pal[13], (unsigned)H->pal[14], (unsigned)H->pal[15]);
#endif
        }
#endif
        if (!H->lutOn || memcmp(lut, H->lut, 256)) {
            memcpy(H->lut, lut, 256);
            H->lutOn = true;
            VIDEO::samPairLut(H->lut);
#if PERF_TRACE
            s_pLutPush++;
#endif
        }
    }
}
// One fb row of palette slots.
ELM_ROW static void outDirect(int fy, int x0, const uint8_t* slots, int n) {
    rowPump(fy);
    uint8_t* row = VIDEO::vga.frameBuffer[fy];
    int cx[8][2];
    const int nc = VIDEO::rowCarves(fy, cx);
    if (nc || (x0 & 3)) { for (int x = 0; x < n; x++) putCarved(row, x0 + x, slots[x], nc, cx); return; }
    uint32_t* d = (uint32_t*)(row + x0);
    for (int x = 0; x + 3 < n; x += 4)
        *d++ = slots[x + 2] | (uint32_t)slots[x + 3] << 8 | (uint32_t)slots[x] << 16 | (uint32_t)slots[x + 1] << 24;
}

// FILL: a 0 repeats the last non-zero pixel from the left.
ELM_ROW static void fillLine(uint8_t* p, int n) {
    uint8_t last = 0;
    for (int x = 0; x < n; x++) { if (p[x]) last = p[x]; else p[x] = last; }
}
// The per-pixel loops of renderFrame, out of the flash. out[i] = map[in[i]].
ELM_ROW static void mapLine8(const uint8_t* in, const uint8_t* map, uint8_t* out, int n) {
    for (int x = 0; x < n; x++) out[x] = map[in[x]];
}
// ...and the same over a packed row (s_bpp 4 / 2): pixels x0, x0 + step, ...
ELM_ROW static void mapLinePx(const uint8_t* p, int x0, int step, const uint8_t* map, uint8_t* out, int n) {
    for (int x = 0; x < n; x++) out[x] = map[pxGet(p, x0 + x * step)];
}
// 512 px on 256: the left pixel, or the right over 0.
ELM_ROW static void halveLine(const uint8_t* p, uint8_t* out, int n) {
    for (int x = 0; x < n; x++) out[x] = p[x * 2] ? p[x * 2] : p[x * 2 + 1];
}
// Index 0 shows the ZX layer: four pixels of 0 are four pixels of the ZX line as they stand.
ELM_ROW static void underLine(const uint8_t* q, const uint8_t* zx, const uint8_t* map, uint8_t* out, int n) {
    for (int x = 0; x < n; x += 4) {
        if (!rd32(q + x)) { wr32(out + x, rd32(zx + x)); continue; }
        for (int k = x; k < x + 4; k++) out[k] = q[k] ? map[q[k]] : zx[k];
    }
}

// HAM8, as on the Amiga: the top two bits say what the low six do: 00 a colour of the
// first 64, 01 blue, 10 red, 11 green. The result goes through the fixed colour cube.
// The cube's dither: 4x4 ordered, a threshold in 1/16 of a level on every channel
// (the old 2x2 at a fixed +-18 left steps on the 85-wide blue levels, owner 2026-11-02).
static const uint8_t kBayer4[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
// A channel's cube level at Bayer step b (0..15). v is taken to 6 bits (HAM's modify
// values are 6-bit anyway) so hamCubeRowFast's tables give the same slot.
static inline int cubeLvl(int v, int n, int b) {
    const int t = b * 2 + 1;                                        // (0..15 + 0.5) / 16, in 1/32
    const int l = ((v & ~3) * (n - 1) * 32 + t * 255) / (255 * 32);
    return l < n - 1 ? l : n - 1;
}
static inline uint8_t cubeSlot(uint32_t rgb, int x, int y) {
    const int b = kBayer4[(y & 3) * 4 + (x & 3)];
    return s_cube[cubeLvl((int)(rgb >> 16), CUBE_R, b) * (CUBE_G * CUBE_B) + cubeLvl((int)((rgb >> 8) & 255), CUBE_G, b) * CUBE_B + cubeLvl((int)(rgb & 255), CUBE_B, b)];
}
// The cube in s_ham->lut while no picture palette uses it (n = 0): three tables of
// [Bayer step 16][v >> 2 64], R pre-scaled by CUBE_G * CUBE_B, G by CUBE_B, B by 1 - their sum is the
// s_cube index (HAMCOLOR: a whole-screen HAM gradient every frame, hw 2026-11-22).
static void hamCubeLutBuild() {
    s_hamCubeLut = false;
    if (!s_ham || s_ham->n) return;
    uint8_t* l = s_ham->lut;
    for (int b = 0; b < 16; b++) for (int i = 0; i < 64; i++) {
        l[b * 64 + i]        = (uint8_t)(cubeLvl(i * 4, CUBE_R, b) * (CUBE_G * CUBE_B));
        l[1024 + b * 64 + i] = (uint8_t)(cubeLvl(i * 4, CUBE_G, b) * CUBE_B);
        l[2048 + b * 64 + i] = (uint8_t)cubeLvl(i * 4, CUBE_B, b);
    }
    s_hamCubeLut = true;
}
// One row of HAM to RGB.
template <typename F> static inline void hamWalk(const uint8_t* p, int n, F f) {
    uint32_t c = 0;
    for (int x = 0; x < n; x++) {
        const uint8_t b = p[x], v = (uint8_t)((b & 0x3F) << 2);
        switch (b >> 6) {
        case 0: c = tableRgb(s_col + (b & 0x3F) * 3); break;
        case 1: c = (c & 0xFFFF03) | (v);                  break;
        case 2: c = (c & 0x03FFFF) | ((uint32_t)v << 16);  break;
        case 3: c = (c & 0xFF03FF) | ((uint32_t)v << 8);   break;
        }
        f(x, c);
    }
}
static inline uint32_t rgbBin(int r, int g, int b) { return (uint32_t)((r >> 4) << 8 | (g >> 4) << 4 | (b >> 4)); }
static uint8_t hamNearest(uint32_t bin) {
    const uint32_t c = ((bin >> 8) * 17) << 16 | (((bin >> 4) & 15) * 17) << 8 | ((bin & 15) * 17);
    uint32_t bd = ~0u; int best = 0;
    for (int k = 0; k < s_ham->n; k++) {
        const uint32_t d = dist(s_ham->rgb[k], c);
        if (d < bd) { bd = d; best = k; }
    }
    return palSlot(best);
}
// 0..255 of a dithered channel: USAT on the M33 (one instruction for the two compares).
static inline uint32_t sat8(int v) {
#if HOST_BUILD
    return v < 0 ? 0 : v > 255 ? 255 : (uint32_t)v;
#else
    uint32_t r; __asm__("usat %0, #8, %1" : "=r"(r) : "r"(v)); return r;
#endif
}
// PF2026's HAM video: core1 drew 256x192 in 18-20 ms, ~400 ns a pixel (hw 2026-11-16),
// and the frame could not be shorter than that. Per pixel here: one switch, three
// saturating adds, the bin, one LUT load; the table colours come from Hot::colRgb
// (renderFrame's per-frame copy, SRAM) instead of three byte loads from s_col in PSRAM.
ELM_ROW static void hamLine(const uint8_t* p, int n, int y, uint8_t* slots) {
    if (!s_ham || !s_ham->n) { hamWalk(p, n, [&](int x, uint32_t c) { slots[x] = cubeSlot(c, x, y); }); return; }
    static const int8_t bay[16] = { -8, 0, -6, 2, 4, -4, 6, -2, -5, 3, -7, 1, 7, -1, 5, -3 };   // 4x4 Bayer, x HAM_DITHER/8
    const int8_t* row = bay + (y & 3) * 4;
    int t[4];
    for (int k = 0; k < 4; k++) t[k] = row[k] * HAM_DITHER / 8;
    uint8_t* lut = s_ham->lut;
    const uint32_t* col = s_hot->colRgb;
    uint32_t c = 0;
    for (int x = 0; x < n; x++) {
        const uint32_t b = p[x], v = (b & 0x3F) << 2;
        switch (b >> 6) {
        case 0:  c = col[b & 0x3F];                   break;
        case 1:  c = (c & 0xFFFF03) | v;              break;
        case 2:  c = (c & 0x03FFFF) | (v << 16);      break;
        default: c = (c & 0xFF03FF) | (v << 8);       break;
        }
        const int tt = t[x & 3];
        const uint32_t bin = (sat8((int)(c >> 16) + tt) >> 4) << 8 | (sat8((int)((c >> 8) & 255) + tt) >> 4) << 4 |
                             (sat8((int)(c & 255) + tt) >> 4);
        uint8_t s = lut[bin];
        if (__builtin_expect(s == 0xFF, 0)) s = lut[bin] = hamNearest(bin);
        slots[x] = s;
    }
}

// hamLine's palette path straight into the framebuffer, four pixels a word in
// outDirect's byte order, in the eLeMeNt's RAM window. The row cost 54 us (210 ns,
// ~100 cycles a pixel) from flash on hw 2026-11-19 with everything it reads in SRAM:
// the XIP cache is shared with the frame's PSRAM traffic. n: a multiple of 4.
ELM_OVL_CODE static void hamRowFast(const uint8_t* p, int n, int y, uint32_t* d) {
    static const int8_t bay[16] = { -8, 0, -6, 2, 4, -4, 6, -2, -5, 3, -7, 1, 7, -1, 5, -3 };
    const int8_t* row = bay + (y & 3) * 4;
    int t[4];
    for (int k = 0; k < 4; k++) t[k] = row[k] * HAM_DITHER / 8;
    uint8_t* lut = s_ham->lut;
    const uint32_t* col = s_hot->colRgb;
    uint32_t c = 0;
    for (int x = 0; x < n; x += 4) {
        uint32_t s4[4];
        for (int k = 0; k < 4; k++) {
            const uint32_t b = p[x + k], v = (b & 0x3F) << 2;
            switch (b >> 6) {
            case 0:  c = col[b & 0x3F];                   break;
            case 1:  c = (c & 0xFFFF03) | v;              break;
            case 2:  c = (c & 0x03FFFF) | (v << 16);      break;
            default: c = (c & 0xFF03FF) | (v << 8);       break;
            }
            const int tt = t[k];
            const uint32_t bin = (sat8((int)(c >> 16) + tt) >> 4) << 8 | (sat8((int)((c >> 8) & 255) + tt) >> 4) << 4 |
                                 (sat8((int)(c & 255) + tt) >> 4);
            uint32_t sl = lut[bin];
            if (__builtin_expect(sl == 0xFF, 0)) sl = lut[bin] = hamNearest(bin);
            s4[k] = sl;
        }
        *d++ = s4[2] | s4[3] << 8 | s4[0] << 16 | s4[1] << 24;
    }
}
// The cube path the same way (hamCubeLutBuild's tables; hamLine + cubeSlot is the reference).
ELM_OVL_CODE static void hamCubeRowFast(const uint8_t* p, int n, int y, uint32_t* d) {
    const uint8_t* lr[4]; const uint8_t* lut = s_ham->lut;
    for (int k = 0; k < 4; k++) lr[k] = lut + kBayer4[(y & 3) * 4 + k] * 64;
    const uint32_t* col = s_hot->colRgb;
    uint32_t c = 0;
    for (int x = 0; x < n; x += 4) {
        uint32_t s4[4];
        for (int k = 0; k < 4; k++) {
            const uint32_t b = p[x + k], v = (b & 0x3F) << 2;
            switch (b >> 6) {
            case 0:  c = col[b & 0x3F];                   break;
            case 1:  c = (c & 0xFFFF03) | v;              break;
            case 2:  c = (c & 0x03FFFF) | (v << 16);      break;
            default: c = (c & 0xFF03FF) | (v << 8);       break;
            }
            const uint8_t* t = lr[k];
            s4[k] = s_cube[t[(c >> 18) & 63] + t[1024 + ((c >> 10) & 63)] + t[2048 + ((c >> 2) & 63)]];
        }
        *d++ = s4[2] | s4[3] << 8 | s4[0] << 16 | s4[1] << 24;
    }
}

// The same for a row already in RGB.
static void rgbLine(const uint32_t* c, int n, int y, uint8_t* slots) {
    if (!s_ham || !s_ham->n) { for (int x = 0; x < n; x++) slots[x] = cubeSlot(c[x], x, y); return; }
    static const int8_t bay[16] = { -8, 0, -6, 2, 4, -4, 6, -2, -5, 3, -7, 1, 7, -1, 5, -3 };
    const int8_t* row = bay + (y & 3) * 4;
    uint8_t* lut = s_ham->lut;
    for (int x = 0; x < n; x++) {
        const int t = row[x & 3] * HAM_DITHER / 8;
        const auto cl = [t](int v) { v += t; return v < 0 ? 0 : v > 255 ? 255 : v; };
        const uint32_t b = rgbBin(cl((int)(c[x] >> 16)), cl((int)((c[x] >> 8) & 255)), cl((int)(c[x] & 255)));
        uint8_t v = lut[b];
        if (v == 0xFF) v = lut[b] = hamNearest(b);
        slots[x] = v;
    }
}

// HRC under GigaScreen (g_zxi_008 = 1 two VRAMs, 2 two frames; TOCHIHRC: a fixed 1-pixel
// chequer of INK and PAPER whose attributes change every frame). The pair frame has 16
// colours and no blend, so the picture goes out 256 wide: a pixel is the mean of its
// two HRC pixels now and of the two it is mixed with, on the HAM palette. The frame
// before is kept as INK << 4 | PAPER a pixel in the HGFX buffers, idle below mode 3.
static bool s_gigaPrev;                 // the kept frame is a frame of this picture
static inline bool hrcGiga() { return mode == 1 && giga; }
// The ZX colours with G apart (sums of four fit), filled by frameSetup once a frame: per
// row it was 16 flash calls of VIDEO::zxRgb, 3072 a frame.
static uint32_t s_hrcZx[16];
static void hrcZxFill() {
    for (int i = 0; i < 16; i++) { const uint32_t c = VIDEO::zxRgb((uint8_t)i); s_hrcZx[i] = (c & 0xFF00FF) | (c & 0xFF00) << 12; }
}
// The frame before, row y. In s_buf (PSRAM) the draw read and wrote all 48 KB of it every
// frame through the XIP cache: a write-allocate line fill per 8 bytes and core0's code
// and guest pages evicted (TOCHIHRC slow with Gigascreen on, owner 2026-11-23). The SRAM
// arena is idle in HRC: the rows it holds live there (hw arenas run 24-57 KB).
static inline uint8_t* gigaPrevRow(int y) { return (y < s_gigaArenaRows ? s_arena : s_buf) + (uint32_t)y * WIDTH; }
// core0, frameEnd, after its drain (core1 not drawing). A move loses the history: the
// next frame is drawn unmixed and kept, as at the start of a mix.
static void gigaArenaManage() {
    const bool want = hrcGiga() && s_arena && !s_h1 && !s_sramOn[0] && !s_sramOn[1];
    if (want && !s_gigaArenaRows) {
        if (!arenaForUs()) return;           // lent to the NeoGS cache: back by a later frame
        const uint32_t rows = s_arenaSize / WIDTH;
        s_gigaArenaRows = (uint16_t)(rows > HEIGHT ? HEIGHT : rows);
        s_gigaPrev = false;
        Debug::log("[ELM] HRC Gigascreen: frame before in SRAM (the arena), %u of %u rows", (unsigned)s_gigaArenaRows, (unsigned)HEIGHT);
    } else if (!want && s_gigaArenaRows) {
        drain();                             // the last mixed draw may still be on core1
        s_gigaArenaRows = 0;
        s_gigaPrev = false;
        Debug::log("[ELM] HRC Gigascreen: arena released");
    }
}
static void hrcRow(const uint8_t* scr, int y, uint8_t* out) {
    hrLine(scr, y, false, out);
    if (keyBottom && scr != keyBottom) {
        hrLine(keyBottom, y, false, s_hot->line2);
        for (int x = 0; x < 512; x++) if (keyIs(out[x])) out[x] = s_hot->line2[x];
    }
}
// keep: this row becomes the frame before (the render, not the histogram pass).
static void hrcMixRow(int y, uint32_t* out, bool keep) {
    Hot* H = s_hot;
    const uint32_t* zx = s_hrcZx;
    const auto mix = [&](uint32_t a) { return ((a & 0x3FF03FF) >> 2 & 0xFF00FF) | ((a >> 22) & 0xFF) << 8; };
    hrcRow(keyTop ? keyTop : VIDEO::grmem, y, H->line);
    uint8_t* prev = gigaPrevRow(y);
    if (giga == 1 && gigaOther) {
        hrLine(gigaOther, y, false, H->slots);
        for (int x = 0; x < WIDTH; x++)
            out[x] = mix(zx[H->line[x * 2]] + zx[H->line[x * 2 + 1]] + zx[H->slots[x * 2]] + zx[H->slots[x * 2 + 1]]);
        return;
    }
    for (int x = 0; x < WIDTH; x++) {
        const uint8_t l = H->line[x * 2], r = H->line[x * 2 + 1];
        const uint8_t pv = s_gigaPrev ? prev[x] : (uint8_t)(l << 4 | r);
        out[x] = mix(zx[l] + zx[r] + zx[pv >> 4] + zx[pv & 15]);
        if (keep) prev[x] = (uint8_t)(l << 4 | r);
    }
}

// Gigascreen "Auto" for HRC: mix only while the picture flickers. A cell flickers when
// its attribute differs from the frame before and equals the one before that (TOCHIHRC
// swaps attributes every frame; a #7FFD bit 3 flip every frame reads the same way, the
// shown screen is what is compared). On after 4 such frames in a row with 48+ cells
// (1.5 % of 3072), off half a second after the last one: a still page keeps its 512 px.
// The two attribute frames live in the second HGFX buffer, idle below mode 3; they take
// turns (the older one is overwritten), one 3 KB PSRAM store a frame instead of two copies.
static bool hrcFlicker() {
    static uint8_t s_run, s_hold, s_side;
    const uint8_t* at = (keyTop ? keyTop : VIDEO::grmem) + 0x3000;
    uint8_t* p1 = s_buf + 0x10000 + (s_side ? 0xC00 : 0); uint8_t* p2 = s_buf + 0x10000 + (s_side ? 0 : 0xC00);
    int f = 0;
    for (int i = 0; i < 3072; i++) f += (at[i] != p1[i]) & (at[i] == p2[i]);
    memcpy(p2, at, 3072); s_side ^= 1;      // the frame before that is the frame before now
    if (f >= 48) { if (s_run < 4) s_run++; if (s_run == 4) s_hold = 25; }
    else { s_run = 0; if (s_hold) s_hold--; }
    return s_hold != 0;
}

// Median cut over the picture's bins: split the box with the most weight x extent
// along its longest axis at the weighted median, 168 boxes, each slot the box's
// weighted mean. false: no memory (the cube then).
static bool s_hamWrote;                 // hamProgram: slots were (re)written - a full draw is due
// hamProgram's new slot colours into the nearest-slot LUT (core0, core1 drained). The LUT
// used to be cleared on every refresh, and core1 then re-searched every bin it met with
// hamNearest over all slots - PF2026 refreshes write 1-7 of 168 slots (bench: 230 of 236),
// and that search was ~20 % of core1's late frames in the car part (hw prof 2026-11-28).
// A cached bin whose slot kept its colour can only move to a slot that changed, so it is
// compared with those alone: the same answer as hamNearest (least distance, then least k).
// A bin on a changed slot is cleared (searched lazily as before); many changes clear all.
static void hamLutUpdate(const uint32_t* nrgb, int on, int nn) {
    uint8_t* lut = s_ham->lut;
    if (!on) { memset(lut, 0xFF, HAM_BINS); return; }   // from the cube or empty: lut is not a slot map
    uint8_t chg[32]; bool changed[HAM_K];
    int nc = 0;
    for (int k = 0; k < nn; k++) {
        changed[k] = k >= on || nrgb[k] != s_ham->rgb[k];
        if (changed[k]) { if (nc == 32) { memset(lut, 0xFF, HAM_BINS); return; } chg[nc++] = (uint8_t)k; }
    }
    if (!nc) return;
    for (uint32_t b = 0; b < HAM_BINS; b++) {
        const uint8_t s = lut[b];
        if (s == 0xFF) continue;
        const uint8_t k0 = s_hamSlotK[s];
        if (k0 == 0xFF || k0 >= nn || changed[k0]) { lut[b] = 0xFF; continue; }
        const uint32_t c = ((b >> 8) * 17) << 16 | (((b >> 4) & 15) * 17) << 8 | ((b & 15) * 17);
        uint32_t bd = dist(nrgb[k0], c); int best = k0;
        for (int i = 0; i < nc; i++) {
            const int k = chg[i];
            const uint32_t d = dist(nrgb[k], c);
            if (d < bd || (d == bd && k < best)) { bd = d; best = k; }
        }
        if (best != k0) lut[b] = palSlot(best);
    }
}

// The picture's colours as hamProgram samples them (every fourth row), f(rgb) per pixel:
// the histogram pass and the slots' true-colour means walk the same pixels.
template <class F> static inline __attribute__((always_inline)) void hamSample(int n0, F f) {
    if (hrcGiga()) for (int y = 0; y < HEIGHT; y += 4) {
        uint32_t* c = s_hot->hist;       // core0 scratch; the frame is drained (frameEnd)
        hrcMixRow(y, c, false);
        for (int x = 0; x < WIDTH; x++) f(c[x]);
    } else {
        // hamWalk's colours from a table taken once (tableRgb read three bytes of s_col in
        // PSRAM per table pixel: the histogram was 1.3-1.4 ms of PF2026's re-check, hw 2026-11-24).
        uint32_t ct[64];
        for (int i = 0; i < 64; i++) ct[i] = tableRgb(s_col + i * 3);
        const int w = d_bpp == 8 && d_w == 360 ? 360 : WIDTH;   // HGFX 7 (PF2027: HAM8 on 360x288)
        for (int y = 0; y < d_h; y += 4) {
            const uint8_t* p = s_dm == mode ? rowOf(n0, y) : dispBuf(n0) + (uint32_t)y * d_stride;
            uint32_t c = 0;
            for (int x = 0; x < w; x++) {
                const uint32_t b = p[x], v = (b & 0x3F) << 2;
                switch (b >> 6) {
                case 0:  c = ct[b & 0x3F];                break;
                case 1:  c = (c & 0xFFFF03) | v;          break;
                case 2:  c = (c & 0x03FFFF) | (v << 16);  break;
                default: c = (c & 0xFF03FF) | (v << 8);   break;
                }
                f(c);
            }
        }
    }
}

#if HOST_BUILD
static uint64_t hamNs() { return time_us_64() * 1000u; }   // host: summed over many calls
static uint64_t s_hamT[8], s_hamTn;
#define HAMT(k) do { const uint64_t t_ = hamNs(); s_hamT[k] += t_ - s_hamT0; s_hamT0 = t_; } while (0)
#else
#define HAMT(k) do {} while (0)
#endif
static bool hamProgram(bool force, bool exact) {
#if HOST_BUILD
    uint64_t s_hamT0 = hamNs();
#endif
    if (!s_ham && (s_ham = (Ham*)tryMalloc(sizeof(Ham))) != nullptr) s_ham->n = 0;
    // The PSRAM fallback: counts, then the packed bins (4 B each), then the boxes.
    if (s_ham && !s_hamTmp)
        s_hamTmp = (uint16_t*)Buffer::palloc(HAM_BINS * sizeof(uint16_t) + HAM_BINS * sizeof(uint32_t) + HAM_K * sizeof(HamBox),
                                             Buffer::NEED_POINTER | Buffer::PREFER_PSRAM);
    if (!s_ham || !s_hamTmp) { s_hamCubeLut = false; drain(); free(s_ham); s_ham = nullptr; return false; }
    // The scratch in SRAM for this one call when the heap has it (8 KB of counts, then
    // ~6 KB of bins + 2.7 KB of boxes): in PSRAM every pass read h[idx[i]] at random
    // through the XIP cache the flash code shares - the level cut still took 6.6 ms of
    // the 8.9 ms re-check (hw HAMCOLOR 2026-11-22).
    ScopedHeap hS(HAM_BINS * sizeof(uint16_t));
    uint16_t* h = hS ? hS.as<uint16_t>() : s_hamTmp;
#if PERF_TRACE
    // Where the 15-18 ms of a re-check go (HAMCOLOR's 5 s spike, 2026-11-22): logged each call.
    const uint32_t tp0 = time_us_32();
    uint32_t tp1 = 0, tp2 = 0, tp3 = 0;
#endif
    memset(h, 0, HAM_BINS * sizeof(uint16_t));
    const int n0 = s_r[REG_VP] & 1;
    hamSample(n0, [h](uint32_t c) {
        uint16_t& hv = h[(c >> 20) << 8 | ((c >> 12) & 15) << 4 | ((c >> 4) & 15)];   // rgbBin
        if (hv != 0xFFFF) hv++;
    });
#if HOST_BUILD
    static const bool hamRef = getenv("PICOSPECCY_HAMREF") != nullptr;   // bench: the old passes alongside
    static uint32_t s_refCalls, s_refBad;
    if (hamRef && !hrcGiga()) {
        uint16_t* h2 = (uint16_t*)calloc(HAM_BINS, sizeof(uint16_t));
        for (int y = 0; y < s_h; y += 4)
            hamWalk(rowOf(n0, y), WIDTH, [h2](int, uint32_t c) {
                uint16_t& v = h2[rgbBin((int)(c >> 16), (int)((c >> 8) & 255), (int)(c & 255))];
                if (v != 0xFFFF) v++;
            });
        if (memcmp(h, h2, HAM_BINS * sizeof(uint16_t)) && s_refBad++ < 10) Debug::log("[HAMREF] histogram differs");
        free(h2);
    }
#endif
#if PERF_TRACE
    tp1 = time_us_32();
#endif
    HAMT(0);
    int n = 0;
    for (int b = 0; b < HAM_BINS; b++) n += h[b] != 0;
    if (!n) return false;
    // A picture that stands, or grows by a pixel a frame (PF2027's ray tracer: an hour for
    // 103 680 pixels): the timer pass saw a histogram a few pixels off the last one, cut it
    // a little differently and, sticky, moved live slots under colours still on screen -
    // every 1.5 s a patch of the red ball went pink until a later pass put it back (hw
    // video 2026-12-30), and each pass was 5-12 ms of core0 plus a full draw. The picture's
    // signature (64 coarse bins of the sampled histogram) against the one the palette was
    // last dealt from: under 2 % of the pixels moved = the palette stands, no pass; and a
    // pass that comes after 5 s of those (the drift added up) deals exact, as for a slide.
    // A video moves more than that between two passes and stays sticky, as before.
    static uint16_t s_sig[64];
    static bool s_sigExact;              // the last dealt pass was exact (nothing left to settle)
    static uint8_t s_sigSkips;           // passes skipped since
    uint16_t sig[64] = { 0 };
    uint32_t tot = 0, moved2 = 0;
    for (int b = 0; b < HAM_BINS; b++) if (h[b]) {
        uint16_t& q = sig[((b >> 10) & 3) << 4 | ((b >> 6) & 3) << 2 | ((b >> 2) & 3)];
        const uint32_t v = (uint32_t)q + h[b];
        q = (uint16_t)(v > 0xFFFF ? 0xFFFF : v);
        tot += h[b];
    }
    for (int i = 0; i < 64; i++) moved2 += (uint32_t)(sig[i] > s_sig[i] ? sig[i] - s_sig[i] : s_sig[i] - sig[i]);   // each moved pixel counts twice
    const bool still = moved2 * 25 < tot;
    if (!force && s_ham->n && still) {
        if (s_sigExact) {
            if (s_sigSkips < 255) s_sigSkips++;
#if HOST_BUILD
            if (getenv("PICOSPECCY_HAMLOG") && !(s_sigSkips & 15)) Debug::log("[ELM] HAM check: picture stands (%u of %u moved), %u passes skipped", (unsigned)(moved2 / 2), (unsigned)tot, s_sigSkips);
#endif
            s_hamWrote = false;
            return true;
        }
        exact = true;                    // settled after a sticky pass
    } else if (!force && s_ham->n && s_sigSkips >= 10) exact = true;   // slow drift, not a video
#if HOST_BUILD
    // bench: the screen's true HAM colours (every row, R G B bytes) whenever the picture
    // changes, for tools/ham_quant_model.py (what the slots / the bin table / the dither cost).
    if (const char* dd = getenv("PICOSPECCY_HAMDUMP")) {
        static int s_dumpBins = -1, s_dumpSeq;
        if (n != s_dumpBins && n > 1 && !hrcGiga()) {
            s_dumpBins = n;
            char fn[512]; snprintf(fn, sizeof fn, "%s/ham_%02d_%dx%d_%dbins.rgb", dd, s_dumpSeq++, (int)WIDTH, (int)s_h, n);
            if (FILE* f = fopen(fn, "wb")) {
                for (int y = 0; y < s_h; y++)
                    hamWalk(rowOf(n0, y), WIDTH, [f](int, uint32_t c) { fputc((int)(c >> 16), f); fputc((int)((c >> 8) & 255), f); fputc((int)(c & 255), f); });
                fclose(f);
            }
        }
    }
#endif
    // A bin is one word from here on: bits 0-11 the bin (R 8-11, G 4-7, B 0-3), 16-31 its weight.
    ScopedHeap itS(n * sizeof(uint32_t) + HAM_K * sizeof(HamBox));
    uint32_t* idx = itS ? itS.as<uint32_t>() : (uint32_t*)(s_hamTmp + HAM_BINS);
    HamBox* box = (HamBox*)(idx + (itS ? n : HAM_BINS));
    n = 0;
    for (int b = 0; b < HAM_BINS; b++) if (h[b]) idx[n++] = (uint32_t)b | (uint32_t)h[b] << 16;
    const auto ch = [](uint32_t b, int a) { return (int)((b >> (8 - 4 * a)) & 15); };
    const auto fit = [&](HamBox& x) {
        x.w = 0;
        uint32_t mn = 0xFFF, mx = 0;     // per channel, the nibbles side by side
        for (int i = x.lo; i < x.hi; i++) {
            const uint32_t e = idx[i];
            x.w += e >> 16;
            for (int a = 0; a < 3; a++) {
                const uint32_t m = 0xFu << (8 - 4 * a), v = e & m;
                if (v < (mn & m)) mn = (mn & ~m) | v;
                if (v > (mx & m)) mx = (mx & ~m) | v;
            }
        }
        for (int a = 0; a < 3; a++) { x.mn[a] = (uint8_t)ch(mn, a); x.mx[a] = (uint8_t)ch(mx, a); }
        // The box's best cut, as the pick loop used to work it out for every box on every
        // cut: the first axis with the largest weight x extent; 0 = cannot be cut.
        x.score = 0; x.axis = 0;
        if (x.hi - x.lo >= 2)
            for (int a = 0; a < 3; a++) {
                const uint32_t sc = x.w * (uint32_t)(x.mx[a] - x.mn[a]);
                if (sc > x.score) { x.score = sc; x.axis = (uint8_t)a; }
            }
    };
    int nb = 1;
    box[0].lo = 0; box[0].hi = (uint16_t)n; fit(box[0]);
#if HOST_BUILD
    static const int hamCap = getenv("PICOSPECCY_HAM_K") ? atoi(getenv("PICOSPECCY_HAM_K")) : HAM_K;   // bench: mse at fewer slots
#else
    enum { hamCap = HAM_K };
#endif
    while (nb < hamCap) {
        int pick = -1; uint32_t score = 0; int axis = 0;
        for (int k = 0; k < nb; k++)
            if (box[k].score > score) { score = box[k].score; pick = k; axis = box[k].axis; }
#if HOST_BUILD
        if (hamRef) {                    // the old pick: every box, every axis
            int p2 = -1; uint32_t s2 = 0; int a2 = 0;
            for (int k = 0; k < nb; k++) {
                if (box[k].hi - box[k].lo < 2) continue;
                for (int a = 0; a < 3; a++) {
                    const uint32_t sc = box[k].w * (uint32_t)(box[k].mx[a] - box[k].mn[a]);
                    if (sc > s2) { s2 = sc; p2 = k; a2 = a; }
                }
            }
            if ((p2 != pick || (pick >= 0 && a2 != axis)) && s_refBad++ < 10) Debug::log("[HAMREF] pick %d/%d vs %d/%d", pick, axis, p2, a2);
        }
#endif
        if (pick < 0) break;
        HamBox& b = box[pick];
        // The weighted median by level, not by a sort: a channel has 16 levels, so the
        // weights per level, the first level where half the weight is reached, and one
        // partition pass (a std::sort per cut was 13 of the 16 ms of a re-check, hw
        // HAMCOLOR 2026-11-22). Equal levels stay on one side; mn < mx (score > 0), so
        // [mn, L) and [L, mx] are both non-empty.
        const int sh = 8 - 4 * axis;
        uint32_t lw[16] = { 0 };
        for (int i = b.lo; i < b.hi; i++) lw[(idx[i] >> sh) & 15] += idx[i] >> 16;
        int L = b.mn[axis] + 1;
        for (uint32_t acc = 0; L < b.mx[axis]; L++) { acc += lw[L - 1]; if (acc * 2 >= b.w) break; }
        int cut = b.lo;
        for (int j = b.hi - 1; cut <= j; ) {
            if ((int)((idx[cut] >> sh) & 15) < L) cut++;
            else { const uint32_t t = idx[cut]; idx[cut] = idx[j]; idx[j--] = t; }
        }
        HamBox& c = box[nb++];
        c.lo = (uint16_t)cut; c.hi = b.hi; b.hi = (uint16_t)cut;
        fit(b); fit(c);
    }
#if PERF_TRACE
    tp2 = time_us_32();
#endif
    HAMT(1);
    // The slots' colours from the picture's TRUE colours, not from the 4-bit bin centres
    // (2026-12-18, tools/ham_quant_model.py over HGFXHAM8: the error left after the eye
    // averages the dither 74 -> 44, the slot count itself moved it by 1 %). One more walk
    // of the sampled rows: h[] turns into bin -> box, then R, G, B sums and a count per box.
    // Before pal[] is written: the Gigascreen walk uses s_hot->hist as its row.
    ScopedHeap smS(nb * 4 * sizeof(uint32_t));
    uint32_t* sm = smS ? smS.as<uint32_t>() : nullptr;
#if HOST_BUILD
    if (getenv("PICOSPECCY_HAM_BINMEAN")) sm = nullptr;   // bench: the old bin-centre means
#endif
    if (sm) {
        for (int k = 0; k < nb; k++) for (int i = box[k].lo; i < box[k].hi; i++) h[idx[i] & 0xFFF] = (uint16_t)k;
        memset(sm, 0, nb * 4 * sizeof(uint32_t));
        hamSample(n0, [h, sm](uint32_t c) {
            uint32_t* q = sm + h[(c >> 20) << 8 | ((c >> 12) & 15) << 4 | ((c >> 4) & 15)] * 4;
            q[0] += c >> 16; q[1] += (c >> 8) & 255; q[2] += c & 255; q[3]++;
        });
    }
    uint32_t* pal = s_hot->hist;         // core0 scratch, 256 words (off the 8 KB stack; the pair path is not this one)
    uint64_t err = 0, tw = 0;
    for (int k = 0; k < nb; k++) {
        uint32_t s3[3] = { 0, 0, 0 }, w = 0;
        for (int i = box[k].lo; i < box[k].hi; i++) {
            const uint32_t wt = idx[i] >> 16;
            for (int a = 0; a < 3; a++) s3[a] += wt * (uint32_t)(ch(idx[i], a) * 17);
            w += wt;
        }
        pal[k] = (s3[0] / w) << 16 | (s3[1] / w) << 8 | (s3[2] / w);
        for (int i = box[k].lo; i < box[k].hi; i++) {
            const uint32_t b = idx[i];
            err += (uint64_t)(b >> 16) * dist(pal[k], (uint32_t)(ch(b, 0) * 17) << 16 | (uint32_t)(ch(b, 1) * 17) << 8 | (uint32_t)(ch(b, 2) * 17));
        }
        tw += w;
    }
    // A picture the 168 colours do not hold (a smooth HAM gradient) keeps the cube: its
    // steps show as bands without a full dither. Mean squared error per pixel, RGB.
    // (Over the bins and their own means, as before: HAM_MAX_MSE was tuned on that.)
    const uint32_t mse = tw ? (uint32_t)(err / tw) : 0;
    if (sm) for (int k = 0; k < nb; k++) {
        const uint32_t* q = sm + k * 4;
        if (q[3]) pal[k] = (q[0] / q[3]) << 16 | (q[1] / q[3]) << 8 | (q[2] / q[3]);
    }
#if HOST_BUILD
    if (const char* dd = getenv("PICOSPECCY_HAMDUMP")) {   // the palette of this picture, for the model to compare
        char fn[512]; snprintf(fn, sizeof fn, "%s/pal_%dbins.txt", dd, n);
        if (FILE* f = fopen(fn, "w")) { for (int k = 0; k < nb; k++) fprintf(f, "%06X\n", (unsigned)pal[k]); fclose(f); }
    }
#endif
    HAMT(2);
    const bool useCube = mse > HAM_MAX_MSE;
#if PERF_TRACE
    tp3 = time_us_32();
    Debug::log("[ELM] HAM check: hist %uus, cut %uus (%d bins, %d boxes), mse %uus -> %s (mse %u), scratch %s/%s",
               (unsigned)(tp1 - tp0), (unsigned)(tp2 - tp1), n, nb, (unsigned)(tp3 - tp2), useCube ? "cube" : "palette", (unsigned)mse,
               hS ? "SRAM" : "PSRAM", itS ? "SRAM" : "PSRAM");
#endif
#if HOST_BUILD
    if (getenv("PICOSPECCY_HAMLOG")) Debug::log("[ELM] HAM check: %d bins, %d boxes, mse %u -> %s", n, nb, (unsigned)mse, useCube ? "cube" : "palette");
#endif
    static int8_t s_said = -1;
    if (s_said != (int8_t)useCube) { s_said = (int8_t)useCube; Debug::log("[ELM] HAM: %s (mse %u, %d bins)", useCube ? "dithered cube" : "picture palette", (unsigned)mse, n); }
    if (useCube) { if (s_ham->n) { drain(); s_ham->n = 0; } return false; }
    s_hamCubeLut = false;                // before the drain: core1 leaves the cube tables
    drain();                             // core1 maps through the table being rewritten
    static bool s_slotKInit;
    if (!s_slotKInit) { s_slotKInit = true; memset(s_hamSlotK, 0xFF, sizeof s_hamSlotK); for (int k = 0; k < HAM_K; k++) s_hamSlotK[palSlot(k)] = (uint8_t)k; }
    uint32_t* nrgb = s_hot->rgb;         // core0 scratch (frameSetup's pair path is not this one)
    uint8_t* ord = (uint8_t*)s_hot->h; bool* live = (bool*)(ord + HAM_K); bool* taken = live + HAM_K;
    static_assert(3 * HAM_K <= sizeof s_hot->h, "ord + live + taken in s_hot->h");
    const int on = s_ham->n;
    for (int k = 0; k < HAM_K; k++) { nrgb[k] = k < on ? s_ham->rgb[k] : 0; taken[k] = false; }
    HAMT(3);
    if (on) hamLiveSlots(live); else for (int k = 0; k < HAM_K; k++) live[k] = false;
    HAMT(4);
    for (int j = 0; j < nb; j++) ord[j] = (uint8_t)j;
    std::sort(ord, ord + nb, [&](uint8_t a, uint8_t b) { return box[a].w > box[b].w; });
    int nn = on, written = 0, moved = 0;
    // HAM_STICK is for video, where a slot within 16 levels of the new colour is not
    // worth a rewrite and a redraw (PF2026 drifts by 1-7 slots a re-check) - but a slide
    // show then drew every slide after the first on the previous slide's near colours
    // (83-145 colours on screen of 168, and the true-colour means above barely showed).
    // Exact colours, stick 0, when the picture stands: `exact` (frameSetup knows why),
    // or the same cut twice running - whatever a sticky pass left inexact. On its own
    // that second rule showed as a late change of every slide (owner on hw 2026-12-18),
    // hence `exact`; after an exact pass it finds every colour in place.
    // NOT for "many colours changed": an exact pass rewrites every slot, clears the
    // table and redraws the screen, and on a video that is snow (see frameSetup).
    static uint32_t s_palSum; static int s_palNb;
    uint32_t sum = 0;
    for (int k = 0; k < nb; k++) sum = sum * 31 + pal[k];
    const uint32_t stick = (exact || (!force && nb == s_palNb && sum == s_palSum)) ? 0 : HAM_STICK;
#if HOST_BUILD
    static const bool noSettle = getenv("PICOSPECCY_HAM_NOSETTLE") != nullptr;   // bench: always sticky, as before
    const uint32_t stickUse = noSettle ? (uint32_t)HAM_STICK : stick;
#else
    const uint32_t stickUse = stick;
#endif
    s_palSum = sum; s_palNb = nb;
    memcpy(s_sig, sig, sizeof s_sig); s_sigExact = stickUse == 0; s_sigSkips = 0;
    for (int i = 0; i < nb; i++) {
        const int j = ord[i];
        // Near enough to a slot we have (live or not): that slot serves the colour.
        int best = -1; uint32_t bd = ~0u;
        for (int k = 0; k < nn; k++) { const uint32_t d = dist(pal[j], nrgb[k]); if (d < bd) { bd = d; best = k; } }
        if (best >= 0 && bd <= stickUse) { taken[best] = true; continue; }
        // A slot nobody on screen uses: an unused one first, then a free one, then the
        // nearest live slot not yet claimed by this pass.
        int k = -1;
        for (int c = 0; c < nn && k < 0; c++) if (!live[c] && !taken[c]) k = c;
        if (k < 0 && nn < HAM_K) k = nn++;
        if (k < 0) { bd = ~0u; for (int c = 0; c < nn; c++) if (!taken[c]) { const uint32_t d = dist(pal[j], nrgb[c]); if (d < bd) { bd = d; k = c; } } if (k >= 0) moved++; }
        if (k < 0) continue;
        nrgb[k] = pal[j]; taken[k] = true; live[k] = true; written++;
        VIDEO::elmPaletteSet(palSlot(k), pal[j]);
    }
    HAMT(5);
    s_hamWrote = written || force;       // no slot moved: the mapping stands, nothing to redraw
    if (!written && !force) return true;
#if HOST_BUILD
    if (getenv("PICOSPECCY_ELMLOG")) Debug::log("[ELM] HAM refresh: %d colours, %d slots written, %d live slots moved, %d in use", nb, written, moved, nn);
#endif
    hamLutUpdate(nrgb, on, nn);
    HAMT(6);
#if HOST_BUILD
    if (hamRef && !(++s_refCalls % 50)) Debug::log("[HAMREF] %u calls, %u differ", s_refCalls, s_refBad);
    if (getenv("PICOSPECCY_HAMTIME") && !(++s_hamTn % 50))
        Debug::log("[HAMT] %u calls, us/call: hist %.0f cut %.0f mse %.0f drain %.0f live %.0f assign %.0f lut %.0f", (unsigned)s_hamTn,
                   s_hamT[0] / 1e3 / s_hamTn, s_hamT[1] / 1e3 / s_hamTn, s_hamT[2] / 1e3 / s_hamTn, s_hamT[3] / 1e3 / s_hamTn,
                   s_hamT[4] / 1e3 / s_hamTn, s_hamT[5] / 1e3 / s_hamTn, s_hamT[6] / 1e3 / s_hamTn);
#endif
    memcpy(s_ham->rgb, nrgb, nn * sizeof(uint32_t));
    s_ham->n = (uint8_t)nn;
#if HOST_BUILD
    if (getenv("PICOSPECCY_HAMCHK")) {   // bench: every kept bin = the full search on the new palette
        static uint32_t s_chk, s_bad, s_kept;
        for (uint32_t b = 0; b < HAM_BINS; b++)
            if (s_ham->lut[b] != 0xFF) { s_kept++; if (s_ham->lut[b] != hamNearest(b) && s_bad++ < 10) Debug::log("[HAMCHK] bin %03X lut %u full %u", b, s_ham->lut[b], hamNearest(b)); }
        if (!(++s_chk % 50)) Debug::log("[HAMCHK] %u refreshes, %u bins kept, %u bad", s_chk, s_kept, s_bad);
    }
#endif
    s_palAll = true;                     // the slots are HAM's now
    return true;
}

static void cubeProgram() {
    s_palAll = true;                     // the slots are the cube's now
    int k = 0;
    for (int r = 0; r < CUBE_R; r++) for (int g = 0; g < CUBE_G; g++) for (int b = 0; b < CUBE_B; b++, k++) {
        const uint8_t s = palSlot(k);
        s_cube[k] = s;
        VIDEO::elmPaletteSet(s, (uint32_t)(r * 255 / (CUBE_R - 1)) << 16 | (uint32_t)(g * 255 / (CUBE_G - 1)) << 8 | (b * 255 / (CUBE_B - 1)));
    }
    hamCubeLutBuild();
}

static bool wantPairFor2() {             // HGFX 2: text or a picture (owner's rule)
    uint32_t* hist = s_hot->hist; memset(hist, 0, 256 * sizeof(uint32_t));
    const uint8_t* buf = dispBuf(s_r[REG_VP] & 1);
    uint32_t total = 0;
    for (int y = 0; y < d_h; y += 8) {
        const uint8_t* p = buf + (uint32_t)y * d_stride;
        for (int x = 0; x < d_w; x += 3) { hist[p[x]]++; total++; }
    }
    uint32_t top = 0;
    for (int i = 0; i < 16; i++) {
        int b = 0;
        for (int k = 1; k < 256; k++) if (hist[k] > hist[b]) b = k;
        top += hist[b]; hist[b] = 0;
    }
    return top * 100 >= total * 97;
}

// Everything the pair draw reads, as one word: both screens (6912 B each), pidx, the LUT,
// the layout, FLASH when the attributes carry it (HRC; HRXC is indexed). ~3.5k words.
// HRC / HRXC pair frame: the screens as they were at the frame end, where the palette
// was dealt from the HRXC table. core1 draws up to ~20 ms later (its gate waits for the
// beam below the picture) and the machine has run on: WOWDEMO flips #7FFD bit 3 and fills
// the other screen in that time, and the draw read the NEW screen through the OLD table's
// palette - the whole picture in wrong colours for one frame (hw 2026-11-18, the owner's
// capture: 28 such frames in 22 s; the host draws at the frame end and never showed it).
// Butter PSRAM, 2 x 15 KB (owner 2026-11-18: no SRAM for it); without it the draw reads the
// live screens as before. Cost: ~2 ms of core0 a frame in WOWDEMO (`memcpy` 10.5 % of the PC
// profile with the copy in PSRAM, 11.5 % with it in SRAM: the cost is READING the screens
// through the XIP cache) - measured per frame in [HGFX] 60f `snap`.
enum { SNAP_BYTES = 0x3C00 };           // 512 x 192 bitmap + the 64 x 48 attributes
static uint8_t* s_snap;
static const uint8_t* s_drawTop;        // what renderFrame's pair draw reads (nullptr: live)
static const uint8_t* s_drawBot;
#if PERF_TRACE
static uint32_t s_pSnapUs, s_pSnapMax, s_pFeUs, s_pFeMax;   // per 60 frames: the copy, Hgfx::frameEnd
static uint32_t s_pDrnUs, s_pDrnMax, s_pDrnN, s_pSetUs, s_pSetMax;   // ...the drain before frameSetup (us, max, frames > 2 ms), frameSetup
static bool s_pPrinted;                 // this frameEnd printed the window: kept out of the maxima
#endif
static void snapCopy() {                // either core: the screens as they are now
    const uint8_t* top = keyTop ? keyTop : VIDEO::grmem;
    memcpy(s_snap, top, SNAP_BYTES);
    if (keyBottom) memcpy(s_snap + SNAP_BYTES, keyBottom, SNAP_BYTES);
    s_drawBot = keyBottom ? s_snap + SNAP_BYTES : nullptr;
    __sync_synchronize();
    s_drawTop = s_snap;
}
static void pairSnap() {
#if PERF_TRACE
    const uint32_t t0 = time_us_32();
#endif
    if (!s_snap) s_snap = (uint8_t*)Buffer::palloc(2 * SNAP_BYTES, Buffer::NEED_POINTER | Buffer::PREFER_PSRAM);
    if (!s_snap) { s_drawTop = nullptr; return; }
    snapCopy();
#if PERF_TRACE
    const uint32_t d = time_us_32() - t0;
    s_pSnapUs += d; if (d > s_pSnapMax) s_pSnapMax = d;
#endif
}
// The copy on core1 (2026-11-18, wowperf7: 1.35 ms of core0 every frame): right after the
// frame end's drain core1 is idle, so it takes Q_SNAP while core0 deals the palette
// (frameSetup, ~1.3 ms); core0 waits only for what is left, at the end of frameEnd, before
// the machine runs on and may write the screens. The queue keeps the order: the draw
// posted after it reads the finished copy.
static volatile uint32_t s_snapReq, s_snapDone;
static bool s_snapWant, s_snapPosted;  // frameEnd -> frameSetup: post the copy once the screens are read
// Superseding a draw that has not started (2026-11-18): the frame end used to drain - wait
// for core1's last draw - before it dealt the next palette, and that draw waits for the beam
// to leave the picture: up to 10-17 ms of core0 in some frames (the emulated 48.83 Hz drifts
// against the display's 50, so a window of frames lands just after the beam window; hw
// wowperf9/10: 20-24 frames of 60 > 2 ms there). A draw core1 has not begun is simply this
// frame's draw instead: core0 re-deals its tables / palette / screens and posts nothing.
// Dekker: core0 raises s_c0Hold and looks at s_c1Drawing, core1 the other way round.
static volatile bool s_c0Hold, s_c1Drawing;
#if PERF_TRACE
static uint32_t s_pSuper;                // frames superseded in the window
#endif
#if PERF_TRACE
static volatile uint32_t s_pSnapC1Us, s_pSnapC1Max;   // core1: the copy itself
#endif
static bool pairSnapPost() {
    if (!s_q || !g_elm_c1_live) return false;
    if (!s_snap) s_snap = (uint8_t*)Buffer::palloc(2 * SNAP_BYTES, Buffer::NEED_POINTER | Buffer::PREFER_PSRAM);
    if (!s_snap) return false;
    s_snapReq = s_snapReq + 1;
    pushRaw(Q_SNAP);
    return true;
}
static void pairSnapWait() {            // core0, end of frameEnd: the machine must not write the screens before
    if (s_snapDone == s_snapReq) return;
#if PERF_TRACE
    const uint32_t t0 = time_us_32();
#endif
    const uint32_t start = time_us_32();
    while (s_snapDone != s_snapReq) {
        if (g_pairPushNow | g_cowRelease) c0Poll();
        if (time_us_32() - start > 50000) { Debug::log("[ELM] pair snapshot on core1 stuck, copied on core0"); pairSnap(); s_snapDone = s_snapReq; break; }
    }
#if PERF_TRACE
    const uint32_t d = time_us_32() - t0;
    s_pSnapUs += d; if (d > s_pSnapMax) s_pSnapMax = d;
#endif
}
// Copy-on-write capture (2026-11-18, owner: "делай copy-on-write"). The full copy (core1,
// 1.6 ms) ran 30 KB of PSRAM traffic through the 16 KB XIP cache both cores share every
// frame: core0's flash code beside it slowed (frameSetup 1.3 -> 2.0 ms, pairLutUpdate x5) and
// core1's draw read PSRAM it had just evicted (5.4 -> 8-9 ms). Now the frame end keeps only
// the screens' pointers; their CPU pages get the window kind WK_COW (Element.cpp masks those
// slots off the eLeMeNt loop's fast path, every store then reaches Elm::memWrite), and the
// first store into a 256-byte block saves the block's frame-end bytes into s_snap before it
// lands. core1 reads each row's bitmap / attributes from the saved block if there is one,
// else live, and reads again from the saved copy if a block was saved under it (core0 sets
// the bit only after the copy, before the store). Ends when that draw is done (core1 raises
// g_cowRelease, core0 drops the kinds in c0Poll). A program that rewrites its shown screen
// in the window pays per block on core0: past COW_FALLBACK blocks the next frames use the
// full copy again for a while.
// COW_FALLBACK 24 -> 96 (2026-12-18, WOWDEMO "IDL jumps negative, depends on the start"):
// the demo flips and then unpacks into the screen it has just left; when its flip lands
// right after a frame end, 23-32 blocks are saved in the window (OpenOCD, s_cowSavedN).
// That is 32 cold stores + 8 KB of copies, well under a millisecond, but it tripped the
// limit and bought 50 frames of the full copy at +1.4 ms of frame end each ([NEG2] ef
// 0.9 -> 2.3 ms, neg 7-13 in such a second; a start whose flips stay in that phase lived
// on the full copy). The full copy is 120 blocks a screen: fall back near that, not at a
// fifth of it.
enum { COW_BLOCKS = SNAP_BYTES / 256, COW_FALLBACK = 96, COW_BACKOFF = 50 };
volatile bool g_cowOn;
#if HOST_BUILD
uint32_t g_cowRetries;
#endif
volatile bool g_cowRelease;
static const uint8_t* s_cowBase[2];     // the captured screens (top, KeyLayer bottom)
static volatile uint32_t s_cowSaved[2][2];   // bit per block: its frame-end bytes are in s_snap
static uint32_t s_cowDraw;              // the s_drawPosted number of the draw that reads it
static uint32_t s_cowSavedN;            // blocks saved in this window
static uint8_t  s_cowBackoff;           // frames on the full copy after a heavy window
#if PERF_TRACE
static uint32_t s_pCowFrames, s_pCowBlocks, s_pCowMax;   // per 60 frames: captures, blocks saved, the most in one
#endif
static inline bool cowBit(int i, uint32_t b) { return (s_cowSaved[i][b >> 5] >> (b & 31)) & 1; }
static void cowSave(int i, uint32_t b) {
    if (cowBit(i, b)) return;
    memcpy(s_snap + i * SNAP_BYTES + b * 256, s_cowBase[i] + b * 256, 256);
    __sync_synchronize();
    s_cowSaved[i][b >> 5] = s_cowSaved[i][b >> 5] | (1u << (b & 31));
    __sync_synchronize();
    s_cowSavedN++;
}
void cowGuard(const uint8_t* p, uint32_t n) {
    if (!g_cowOn || !n) return;
    for (int i = 0; i < 2; i++) {
        const uint8_t* base = s_cowBase[i];
        if (!base || p + n <= base || p >= base + SNAP_BYTES) continue;
        const uint32_t lo = p > base ? (uint32_t)(p - base) : 0;
        uint32_t hi = (uint32_t)(p + n - base);
        if (hi > SNAP_BYTES) hi = SNAP_BYTES;
        for (uint32_t b = lo >> 8; b <= (hi - 1) >> 8; b++) cowSave(i, b);
    }
}
void cowWrite(uint16_t a) {
    const uint8_t* slot = MemESP::ramCurrent[a >> 13];
    if (slot) cowGuard(slot + (a & 0x1FFF), 1);
    if (Elm::wrKind && Elm::wrKind[a >> 8] == Elm::WK_COW) Elm::wrKind[a >> 8] = 0;   // the block is saved: plain from now on
}
// The captured pages' CPU pages: WK_COW where nothing else claims them and the block is not
// saved yet. A slot holding half of a captured page maps blocks (its offset >> 8) + 0..31.
void cowMark() {
    if (!g_cowOn || !Elm::wrKind) return;
    for (int s = 0; s < 8; s++) {
        const uint8_t* rp = MemESP::ramCurrent[s];
        if (!rp) continue;
        for (int i = 0; i < 2; i++) {
            const uint8_t* base = s_cowBase[i];
            if (!base || rp < base || rp >= base + 0x4000) continue;
            const uint32_t b0 = (uint32_t)(rp - base) >> 8;
            for (uint32_t k = 0; k < 32; k++) {
                const uint32_t b = b0 + k;
                uint8_t& w = Elm::wrKind[s * 32 + k];
                if (b < COW_BLOCKS && !cowBit(i, b) && w == 0) w = Elm::WK_COW;
            }
        }
    }
}
static void cowEnd() {                  // core0, core1 not reading it (its draw done, or held off)
    if (!g_cowOn) return;
    g_cowOn = false;
    g_cowRelease = false;
    if (Elm::wrKind) for (int p = 0; p < 256; p++) if (Elm::wrKind[p] == Elm::WK_COW) Elm::wrKind[p] = 0;
    Elm::masksRefresh();
    s_cowBase[0] = s_cowBase[1] = nullptr;
#if PERF_TRACE
    s_pCowBlocks += s_cowSavedN; if (s_cowSavedN > s_pCowMax) s_pCowMax = s_cowSavedN;
#endif
    if (s_cowSavedN > COW_FALLBACK) s_cowBackoff = COW_BACKOFF;
#if HOST_BUILD
    {   // bench: what the captures cost (no PERF lines on the host)
        static uint32_t n, blocks, heavy; n++; blocks += s_cowSavedN; if (s_cowSavedN > COW_FALLBACK) heavy++;
        extern uint32_t g_cowRetries;
        if (n == 1 || !(n % 500)) Debug::log("[ELMCOW] captures %u, blocks saved %u, heavy %u, row retries %u", (unsigned)n, (unsigned)blocks, (unsigned)heavy, (unsigned)g_cowRetries);
    }
#endif
}
static bool cowBegin(uint32_t draw) {   // core0, frame end: the screens as they are now, for that draw
    if (!s_snap) s_snap = (uint8_t*)Buffer::palloc(2 * SNAP_BYTES, Buffer::NEED_POINTER | Buffer::PREFER_PSRAM);
    if (!s_snap || !Elm::wrKind) return false;
    s_cowBase[0] = keyTop ? keyTop : VIDEO::grmem;
    s_cowBase[1] = keyBottom;
    s_cowSaved[0][0] = s_cowSaved[0][1] = s_cowSaved[1][0] = s_cowSaved[1][1] = 0;
    s_cowSavedN = 0;
    s_cowDraw = draw;
    g_cowRelease = false;
    __sync_synchronize();
    g_cowOn = true;
    cowMark();
    Elm::masksRefresh();
#if PERF_TRACE
    s_pCowFrames++;
#endif
    return true;
}
void c0Poll() {
    if (g_cowRelease) {
        g_cowRelease = false;
        if (g_cowOn && (int32_t)(s_drawDone - s_cowDraw) >= 0) cowEnd();
    }
    if (g_pairPushNow) pairPushPoll();
}
// The pair frame's signature over what the draw reads under a capture: each block from where
// the rows will take it.
static uint32_t pairSigCow(bool idx, const uint8_t* lut, int x0, int y0) {
    const uint8_t* b0 = s_cowBase[0]; const uint8_t* b1 = s_cowBase[1];
    uint32_t h = 0x811C9DC5u ^ (uint32_t)x0 ^ (uint32_t)y0 << 8 ^ (uint32_t)keyColour << 16 ^ (idx ? 1u << 24 : 0) ^ (uint32_t)(uintptr_t)lut;
    if (!idx && VIDEO::flashing) h ^= 1u << 25;
    h ^= (uint32_t)(uintptr_t)b0 ^ (uint32_t)(uintptr_t)b1 << 4;
    for (int i = 0; i < 2; i++) {
        const uint8_t* base = i ? b1 : b0;
        if (!base) continue;
        for (uint32_t b = 0; b < COW_BLOCKS; b++) {
            const uint32_t* w = (const uint32_t*)((cowBit(i, b) ? s_snap + i * SNAP_BYTES : base) + b * 256);
            for (int k = 0; k < 64; k++) h = (h ^ w[k]) * 0x9E3779B1u;
        }
    }
    const uint32_t* w = (const uint32_t*)s_hot->pidx;
    for (int i = 0; i < 64 / 4; i++) h = (h ^ w[i]) * 0x9E3779B1u;
    if (lut == s_hot->lut) { w = (const uint32_t*)lut; for (int i = 0; i < 256 / 4; i++) h = (h ^ w[i]) * 0x9E3779B1u; }
    return h;
}
// The whole screen the draw reads (SNAP_BYTES): it hashed 6912 bytes, the ZX size, and a
// change below row 108 or in the attributes alone was skipped as "nothing changed".
ELM_HOT static uint32_t pairSig(const uint8_t* scr, const uint8_t* scr2, bool idx, const uint8_t* lut, int x0, int y0) {
    uint32_t h = 0x811C9DC5u ^ (uint32_t)x0 ^ (uint32_t)y0 << 8 ^ (uint32_t)keyColour << 16 ^ (idx ? 1u << 24 : 0) ^ (uint32_t)(uintptr_t)lut;
    if (!idx && VIDEO::flashing) h ^= 1u << 25;
    h ^= (uint32_t)(uintptr_t)scr ^ (uint32_t)(uintptr_t)scr2 << 4;
    const uint32_t* w = (const uint32_t*)scr;
    for (int i = 0; i < SNAP_BYTES / 4; i++) h = (h ^ w[i]) * 0x9E3779B1u;
    if (scr2) { w = (const uint32_t*)scr2; for (int i = 0; i < SNAP_BYTES / 4; i++) h = (h ^ w[i]) * 0x9E3779B1u; }
    w = (const uint32_t*)s_hot->pidx;
    for (int i = 0; i < 64 / 4; i++) h = (h ^ w[i]) * 0x9E3779B1u;
    if (lut == s_hot->lut) { w = (const uint32_t*)lut; for (int i = 0; i < 256 / 4; i++) h = (h ^ w[i]) * 0x9E3779B1u; }
    return h;
}

static void displayLatch() {
    memcpy(s_scrollL, s_scroll, sizeof s_scrollL);
    ElmSprite::latch(mode >= 3 && d_w >= 360 && d_w != 512 ? 0 : 48);
}

// Sprites on the border of a 256 x 192 picture (Reference: "drawn over the whole visible
// HDMI area, the border included; the border counts as background index 0"). The border
// itself is the generic video's (VIDEO::brd, repainted only when it changes): a row with
// a sprite - or one a sprite left - gets its border part again in the frame's border
// colour, then the sprites. Beam-exact border stripes are lost on those rows only.
// all: every such row (a full draw, or the border was repainted under the sprites).
// Sprite colours on a pair frame: the nearest of its 16 colours, as the pair (c, c), which
// every pair table keeps where the shared one has it.
static void pairSpriteMap(uint8_t* out) {
    const uint8_t* sp = ElmSprite::palette();
    const uint8_t* same = &VIDEO::profi_pair_lookup[0][0];
    for (int i = 0; i < 256; i++) {
        const uint32_t c = tableRgb(sp + i * 3);
        uint32_t bd = ~0u; int b = 0;
        for (int k = 0; k < 16; k++) {
            const uint32_t d = dist(s_zxPair ? VIDEO::zxRgb((uint8_t)k) : s_hot->pal[k], c);
            if (d < bd) { bd = d; b = k; }
        }
        out[i] = same[b * 17];
    }
}
// outPair with the sprites over the row: the pair bytes first (Hot::slots), then the
// sprites, a framebuffer byte a sprite pixel. fx: the row's first byte in the frame.
ELM_ROW static void outPairSpr(int fy, int x0, const uint8_t* l, int bytes, const uint8_t* cmap) {
    if (!ElmSprite::rowOn(fy)) { outPair(fy, x0, l, bytes); return; }
    uint8_t* o = s_hot->slots;
    const uint8_t* lut = &VIDEO::profi_pair_lookup[0][0];
    for (int x = 0; x < bytes; x++) o[x] = lut[l[x * 2] * 16 + l[x * 2 + 1]];
    ElmSprite::row(x0, fy, o, nullptr, bytes, cmap);
    outDirect(fy, x0, o, bytes);
}

static void spriteBorder(int x0, int y0, bool all, const uint8_t* cmap = nullptr) {
    Hot* H = s_hot;
    if (!cmap) cmap = H->sprMap;
    // Nothing on the border now and nothing left there by the last frame: WOLF2026's
    // sprites all sit in the picture, and its rows are not touched here.
    static bool s_was;
    const bool out = ElmSprite::outside(x0, y0, WIDTH, HEIGHT);
    if (!out && !s_was) return;
    if (out != s_was) all = true;
    s_was = out;
    const int xres = VIDEO::vga.xres, yres = VIDEO::vga.yres;
    static uint32_t s_brdSeen;
    const uint32_t brd = VIDEO::brd;
    if (brd != s_brdSeen) { s_brdSeen = brd; all = true; }
    const uint8_t bc = (uint8_t)brd;
    const int xr = x0 + WIDTH, nr = (xres - xr) & ~3, nl = x0 & ~3;
    for (int r = 0; r < yres && r < 320; r++) {
        if (!(all ? ElmSprite::rowHas(r) : ElmSprite::rowNeeds(r))) continue;
        if (r < y0 || r >= y0 + HEIGHT) {
            memset(H->slots, bc, (size_t)xres);
            ElmSprite::row(0, r, H->slots, nullptr, xres, cmap);
            outDirect(r, 0, H->slots, xres & ~3);
            continue;
        }
        if (nl > 0) {
            memset(H->slots, bc, (size_t)nl);
            ElmSprite::row(0, r, H->slots, nullptr, nl, cmap);
            outDirect(r, 0, H->slots, nl);
        }
        if (nr > 0) {
            memset(H->slots, bc, (size_t)nr);
            ElmSprite::row(xr, r, H->slots, nullptr, nr, cmap);
            outDirect(r, xr, H->slots, nr);
        }
    }
}

static void renderFrame() {
    const int xres = VIDEO::vga.xres, yres = VIDEO::vga.yres, x0 = (xres - WIDTH) / 2, y0 = VIDEO::screenTopRows();
    Hot* H = s_hot;
    const uint8_t* zx0 = keyTop ? keyTop : VIDEO::grmem;
    if (radastan && !mode) {
        for (int y = 0; y < HEIGHT; y++) {
            const uint32_t line = (y >> 1) * (64u + radPad);
            uint8_t* o = H->slots;
            for (int x = 0; x < 64; x++) {
                const uint8_t b = VIDEO::grmem[(radOffset + line + x) & 0x3FFF];
                const uint8_t h = (uint8_t)(16 + (b >> 4)), l = (uint8_t)(16 + (b & 15));
                *o++ = h; *o++ = h; *o++ = l; *o++ = l;
            }
            outDirect(y0 + y, x0, H->slots, WIDTH);
        }
        return;
    }
    if (mode == 1 || mode == 2) {
        const bool idx = mode == 2;
        const uint8_t* lut = idx && H->lutOn ? H->lut : &VIDEO::profi_pair_lookup[0][0];
        if (hrcGiga() && !s_pair) {
            for (int y = 0; y < HEIGHT; y++) {
                hrcMixRow(y, H->rgb, true);
                rgbLine(H->rgb, WIDTH, y, H->slots);
                outDirect(y0 + y, x0, H->slots, WIDTH);
            }
            s_gigaPrev = true;
            return;
        }
        if (s_pair) {
            // The gate: core0 pushed the staged palette with the beam below the picture and
            // set s_pairGo (pairPushPoll); the Q_DRAW gate in core1Pump holds the draw until
            // then (spinning on the NeoGS and the SD pump, which live on this core too).
            s_pairGo = false;
            // Nothing the draw reads has changed since the last one: the FB still holds it.
            // The draw is ~14 ms of core1 a frame, and LIMSHOWM holds a picture for seconds and
            // fades it with the palette alone (hw 2026-11-16: `pidx 0 pal 0 ... draw x60`, the
            // NeoGS at 14 of 20 MHz underneath). At most PAIR_CLEAN frames in a row, as the HGFX
            // modes' s_cleanRun: whatever paints over the FB (OSD, notify) is gone within 10.
            const bool cow = g_cowOn && s_cowBase[0];                 // copy-on-write capture (cowBegin)
            const uint8_t* top = cow ? s_cowBase[0] : s_drawTop ? s_drawTop : zx0;   // the frame end's screens
            const uint8_t* bot = cow ? s_cowBase[1] : s_drawTop ? s_drawBot : keyBottom;
            // The hardware sprites over the pair frame: a framebuffer byte is two picture
            // pixels of the frame's 16 colours, and a sprite unit at scale 2x is that byte -
            // the sprite's colour goes to the nearest of the 16, as the pair (c, c), which
            // every pair table keeps where the shared one has it. Hot::line2 = the map.
            const bool spr = ElmSprite::frame(x0, y0, false);
            if (spr && ElmSprite::changed()) s_pairStale = true;
            const uint32_t sig = cow ? pairSigCow(idx, lut, x0, y0) : pairSig(top, bot, idx, lut, x0, y0);
            static uint32_t s_sig; static uint8_t s_clean;
            enum { PAIR_CLEAN = 9 };
#if HOST_BUILD
            static const bool noSkip = getenv("PICOSPECCY_ELM_NOSKIP") != nullptr;   // bench: every frame drawn, for a shot-by-shot comparison
            if (noSkip) s_pairStale = true;
#endif
            if (sig == s_sig && !s_pairStale && s_clean < PAIR_CLEAN) {
                s_clean++;
                s_drawnBytes = 0;        // nothing read: no PSRAM cost, no rows
#if PERF_TRACE
                s_pSkips = s_pSkips + 1;
#endif
                return;
            }
            s_sig = sig; s_clean = 0; s_pairStale = false;
            { uint32_t m = 0; for (uint8_t c = 0; c < 32; c++) if (keyIs(c)) m |= 1u << c; s_keyMask = m; }
            if (idx && s_cnt2) memset(s_cnt2, 0, 8192);   // the census of THIS draw (pairLutUpdate)
            if (spr) pairSpriteMap(H->line2);
            const auto over = [&](int y) {
                const int fy = y0 + y;
                if (!spr || !ElmSprite::rowOn(fy)) return;
                const uint8_t* fb = VIDEO::vga.frameBuffer[fy] + x0;
                for (int x = 0; x < WIDTH; x++) H->line[x] = fb[x ^ 2];
                ElmSprite::row(x0, fy, H->line, nullptr, WIDTH, H->line2);
                outDirect(fy, x0, H->line, WIDTH);
            };
            if (!cow) {
                for (int y = 0; y < HEIGHT; y++) {
                    pairRowFast(top + (uint32_t)y * 64, top + 0x3000 + (y >> 2) * 64,
                                bot ? bot + (uint32_t)y * 64 : nullptr, bot ? bot + 0x3000 + (y >> 2) * 64 : nullptr,
                                idx, lut, y0 + y, x0);
                    over(y);
                }
            } else {
                const uint8_t* st = s_snap; const uint8_t* sb = s_snap + SNAP_BYTES;
                for (int y = 0; y < HEIGHT; y++) {
                    const uint32_t bb = (uint32_t)y >> 2, ab = 0x30 + ((uint32_t)y >> 4);   // the row's bitmap / attribute blocks
                    const uint32_t ob = (uint32_t)y * 64, oa = 0x3000 + (uint32_t)(y >> 2) * 64;
                    for (int tries = 0; tries < 2; tries++) {
                        const bool sb0 = cowBit(0, bb), sa0 = cowBit(0, ab);
                        const bool sb1 = bot && cowBit(1, bb), sa1 = bot && cowBit(1, ab);
                        pairRowFast(sb0 ? st + ob : top + ob, sa0 ? st + oa : top + oa,
                                    bot ? (sb1 ? sb + ob : bot + ob) : nullptr, bot ? (sa1 ? sb + oa : bot + oa) : nullptr,
                                    idx, lut, y0 + y, x0);
                        __sync_synchronize();
                        // A block saved while the row was read: the store may have landed under it.
                        if ((!sb0 && cowBit(0, bb)) || (!sa0 && cowBit(0, ab)) ||
                            (bot && ((!sb1 && cowBit(1, bb)) || (!sa1 && cowBit(1, ab))))) {
#if HOST_BUILD
                            extern uint32_t g_cowRetries; g_cowRetries++;
#endif
                            continue;
                        }
                        break;
                    }
                    over(y);
                }
            }
            if (spr) spriteBorder(x0, y0, true, H->line2);
        }
        return;
    }
    if (!mode) {                         // KeyLayer over the ZX screen, and / or the sprites over it
        const bool spr0 = ElmSprite::frame(x0, y0, false);
        for (int y = 0; y < HEIGHT; y++) {
            zxLine(zx0, y, H->line);
            if (keyBottom) {
                zxLine(keyBottom, y, H->line2);
                for (int x = 0; x < WIDTH; x++) if (keyIs(H->line[x])) H->line[x] = H->line2[x];
            }
            if (spr0) ElmSprite::row(x0, y0 + y, H->line, nullptr, WIDTH, H->sprMap);
            outDirect(y0 + y, x0, H->line, WIDTH);
        }
        if (spr0) spriteBorder(x0, y0, true);
        return;
    }
    // From here down the names are the DISPLAY's geometry (DISPLAY_MODE): the engine's
    // own while h20 is off.
    const bool dOwn = s_dm == mode;
    const int s_w = d_w, s_h = d_h, s_stride = d_stride, s_bpp = d_bpp;
    const auto bufN = [](int n) -> const uint8_t* { return dispBuf(n); };
    const auto rowAbs = [s_stride](int n, int y) -> uint32_t { return (n ? d_b1 : 0) + (uint32_t)y * (uint32_t)s_stride; };
    const auto rowOf = [&](int n, int y) -> const uint8_t* { return dOwn ? Hgfx::rowOf(n, y) : s_buf + rowAbs(n, y); };
    const uint8_t live0 = s_liveShown;
    int shown = live0 & 0x80 ? live0 & 1 : s_e[REG_VP] & 1;
    const uint8_t* buf = bufN(shown);
    bool flipped = false;
    // The program flipped while this draw runs: the rows from here on are the new buffer's.
    const auto liveFlip = [&]() {
        const uint8_t l = s_liveShown;
        if (!(l & 0x80) || (l & 1) == shown) return;
        shown = l & 1; buf = bufN(shown); flipped = true;
    };
    const uint8_t feature = s_e[REG_FEATURE];
    if (feature == 2 && s_col) for (int i = 0; i < 64; i++) H->colRgb[i] = tableRgb(s_col + i * 3);   // hamLine's copy
    const bool under = !(s_e20 & 4) && s_w <= 512 && s_h == HEIGHT;
    const bool fullScreen = s_w >= 360 && s_w != 512;
    // Dirty rows (s_dirty): the rows below are drawn only where the engine stored since
    // the last draw, unless the draw is full. The key is everything the row -> picture
    // mapping depends on besides the palette (that sets s_fullDraw itself).
    const uint32_t key = (uint32_t)shown | (uint32_t)feature << 8 | (uint32_t)s_e20 << 16 | (uint32_t)s_dm << 24;
    bool full = __atomic_exchange_n(&s_fullDraw, false, __ATOMIC_ACQ_REL);
    if (key != s_drawKey || under || ++s_partialDraws >= 10) full = true;
    if (full) { s_partialDraws = 0; s_drawKey = key; }
    uint32_t snap[BUF_SIZE / 256 / 32];
    for (uint32_t i = 0; i < BUF_SIZE / 256 / 32; i++) snap[i] = __atomic_exchange_n(&s_dirty[i], 0u, __ATOMIC_ACQ_REL);
#if PERF_TRACE
    {   // the dirty rows' range in the shown buffer (rows of 256 B): where the arena should sit
        const uint32_t u0 = (uint32_t)shown * (BUF1 / 256);
        for (uint32_t u = 0; u < BUF1 / 256; u++) if (snap[((u0 + u) >> 5) & (BUF_SIZE / 256 / 32 - 1)] & (1u << ((u0 + u) & 31))) {
            if (u < s_pDrMin) s_pDrMin = u;
            if (u > s_pDrMax) s_pDrMax = u;
        }
    }
#endif
    const auto rowDirty = [&](uint32_t a) {
        uint32_t u = a >> 8;
        const uint32_t ue = (a + (uint32_t)s_stride - 1) >> 8;
        for (; u <= ue; u++) if (snap[(u >> 5) & (BUF_SIZE / 256 / 32 - 1)] & (1u << (u & 31))) return true;
        return false;
    };
    s_drawnBytes = 0;
    // The hardware sprites over the picture's rows; a row they sit on (or left) is drawn
    // when they changed, dirty or not.
    // HAM8 on the 360 x 288 mode (HGFX 7; PF2027, core 20261203): the row through hamLine.
    const bool hamFull = fullScreen && feature == 2 && s_bpp == 8 && s_w == 360;
    const bool spr = (feature != 2 || hamFull) && ElmSprite::frame(fullScreen ? (xres - 360) / 2 : x0, fullScreen ? (yres - 288) / 2 : y0, fullScreen);
    // The display scroll (scrollReg), 8 bpp pictures of up to 360 px.
    int scW = s_scrollL[4] | s_scrollL[5] << 8, scH = s_scrollL[6] | s_scrollL[7] << 8;
    if (!scW || scW > s_w) scW = s_w;
    if (!scH || scH > s_h) scH = s_h;
    const int scX = (s_scrollL[0] | s_scrollL[1] << 8) % scW, scY = (s_scrollL[2] | s_scrollL[3] << 8) % scH;
    const bool scroll = (scX || scY) && s_bpp == 8 && s_w <= 360 && feature != 1;
    // Sprites over a HAM picture: their colours on the picture's own slots (the bin table
    // or the cube), nearest. H->line2 holds the map; the HAM rows do not use it.
    // On a pair frame (HGFX 2 as text, 3, 4, 5): Hot::slots' tail holds the map, its head
    // is the row's scratch (outPairSpr, spriteBorder; a row is at most 360 bytes).
    uint8_t* const pmap = H->slots + sizeof H->slots - 256;
    if (spr && s_pair) pairSpriteMap(pmap);
    if (spr && hamFull && !s_pair) {
        const uint8_t* sp = ElmSprite::palette();
        for (int i = 0; i < 256; i++) {
            const uint32_t c = tableRgb(sp + i * 3);
            if (!s_ham || !s_ham->n) { H->line2[i] = cubeSlot(c, 0, 0); continue; }
            const uint32_t b = rgbBin((int)(c >> 16), (int)((c >> 8) & 255), (int)(c & 255));
            uint8_t v = s_ham->lut[b];
            if (v == 0xFF) v = s_ham->lut[b] = hamNearest(b);
            H->line2[i] = v;
        }
    }
    if (fullScreen) {
        // 360x288 and the PAL modes fill the framebuffer; a smaller one shows the middle.
        const int rows = s_h > 300 ? yres : s_h > yres ? yres : s_h;
        const int srcRowStep2 = s_h > 300 ? 2 : 1;
        const int ytop = s_h > 300 ? 0 : (s_h - rows) / 2;
        for (int r = 0; r < rows; r++) {
            liveFlip();
            if (flipped) full = true;
            const uint32_t srow = (uint32_t)(ytop + r) * srcRowStep2;
            const uint8_t* p = buf + srow * s_stride;
            if (s_h > 300 && (ytop + r) * 2 >= s_h) break;
            const bool scRow = scroll && (int)srow < scH;
            const uint32_t srow2 = scRow ? (srow + (uint32_t)scY) % (uint32_t)scH : srow;
            if (!full && !rowDirty(rowAbs(shown, (int)srow)) && !(scRow && rowDirty(rowAbs(shown, (int)srow2))) &&
                !(spr && ElmSprite::rowNeeds(r))) continue;
            if (hamFull) {
                // The whole row from its first pixel (a HAM pixel depends on the one to its left).
                const uint8_t* hp = scRow ? scrollLine(p, buf + srow2 * s_stride, scX, scW, H->line + 360) : p;
                const int skip = (360 - xres) / 2;
                s_drawnBytes += (uint32_t)s_stride;
                hamLine(hp, 360, r, H->slots);
                if (spr) ElmSprite::row(0, r, H->slots + skip, nullptr, xres, H->line2);
                outDirect(r, 0, H->slots + skip, xres);
                continue;
            }
            if (scRow) p = scrollLine(p, buf + srow2 * s_stride, scX, scW, H->line2);
            s_drawnBytes += (uint32_t)s_stride;
            if (s_w == 720) {
                const int skip = (720 - xres * 2) / 2;
                if (s_pair) {
                    mapLinePx(p, skip, 1, H->pidx, H->line, xres * 2);
                    if (spr) outPairSpr(r, 0, H->line, xres, pmap); else outPair(r, 0, H->line, xres);
                } else {
                    mapLinePx(p, skip, 2, H->map, H->slots, xres);
                    if (spr) ElmSprite::row(0, r, H->slots, nullptr, xres, H->sprMap);
                    outDirect(r, 0, H->slots, xres);
                }
            } else {
                const int skip = (360 - xres) / 2;
                if (s_bpp == 8) mapLine8(p + skip, H->map, H->slots, xres);
                else mapLinePx(p, skip, 1, H->map, H->slots, xres);
                if (spr) ElmSprite::row(0, r, H->slots, s_bpp == 8 ? p + skip : nullptr, xres, H->sprMap);
                outDirect(r, 0, H->slots, xres);
            }
        }
        if (flipped) s_fullDraw = true;  // the rows above are the old buffer's
        return;
    }
    for (int y = 0; y < HEIGHT; y++) {
        liveFlip();
        if (flipped) full = true;
        const int sy = s_h > HEIGHT ? y * 2 : y;
        const bool scRow = scroll && s_w == WIDTH && sy < scH;
        const int sy2 = scRow ? (sy + scY) % scH : sy;
        if (!full && !rowDirty(rowAbs(shown, sy)) && !(scRow && rowDirty(rowAbs(shown, sy2))) &&
            !(spr && ElmSprite::rowNeeds(y0 + y))) continue;
        s_drawnBytes += (uint32_t)s_stride;
        const uint8_t* p = rowOf(shown, sy);
        if (scRow) p = scrollLine(p, rowOf(shown, sy2), scX, scW, H->line2);
        if (s_bpp != 8) {                // HGFX 3: 16 colours, every second row of 384
            if (s_pair) {
                mapLinePx(p, 0, 1, H->pidx, H->line, 512);
                if (spr) outPairSpr(y0 + y, x0, H->line, WIDTH, pmap); else outPair(y0 + y, x0, H->line, WIDTH);
            } else {
                mapLinePx(p, 0, 2, H->map, H->slots, WIDTH);
                if (spr) ElmSprite::row(x0, y0 + y, H->slots, nullptr, WIDTH, H->sprMap);
                outDirect(y0 + y, x0, H->slots, WIDTH);
            }
            continue;
        }
        if (s_pair) {                    // HGFX 2 as text
            memcpy(H->line2, p, WIDTH * 2);
            if (feature == 1) fillLine(H->line2, 512);
            mapLine8(H->line2, H->pidx, H->line, 512);
            if (spr) outPairSpr(y0 + y, x0, H->line, WIDTH, pmap); else outPair(y0 + y, x0, H->line, WIDTH);
            continue;
        }
        const uint8_t* q = p;
        if (s_w > WIDTH) {               // 512 px on 256: the left pixel, or the right over 0
            halveLine(p, H->line2, WIDTH);
            q = H->line2;
        } else if (feature == 1) {
            memcpy(H->line2, p, WIDTH);
            q = H->line2;
        }
        if (feature == 1) fillLine(const_cast<uint8_t*>(q), WIDTH);
        if (feature == 2) {
            const int fy = y0 + y;
            if (s_ham && (s_ham->n || s_hamCubeLut) && !(x0 & 3)) {
                rowPump(fy);
                int cx[8][2];
                if (!VIDEO::rowCarves(fy, cx)) {
                    if (s_ham->n) hamRowFast(q, WIDTH, y, (uint32_t*)(VIDEO::vga.frameBuffer[fy] + x0));
                    else hamCubeRowFast(q, WIDTH, y, (uint32_t*)(VIDEO::vga.frameBuffer[fy] + x0));
#if HOST_BUILD
                    {   // bench check (PICOSPECCY_ELM_CHECK): the row as hamLine + outDirect's order draw it
                        static const bool chk = getenv("PICOSPECCY_ELM_CHECK") != nullptr;
                        static uint32_t rows, bad;
                        if (chk) {
                            hamLine(q, WIDTH, y, H->slots);
                            const uint8_t* fb = VIDEO::vga.frameBuffer[fy] + x0;
                            bool same = true;
                            for (int x = 0; x < WIDTH && same; x++) same = fb[x ^ 2] == H->slots[x];
                            rows++;
                            if (!same && bad++ < 20) Debug::log("[ELMCHK] ham row MISMATCH y=%d", y);
                            if (!(rows & 0x3FFF)) Debug::log("[ELMCHK] ham %u rows checked, %u bad", (unsigned)rows, (unsigned)bad);
                        }
                    }
#endif
                    continue;
                }
            }
            hamLine(q, WIDTH, y, H->slots); outDirect(fy, x0, H->slots, WIDTH);
            continue;
        }
        if (under) {
            zxLine(VIDEO::grmem, y, H->line);
            underLine(q, H->line, H->map, H->slots, WIDTH);
        } else {
            mapLine8(q, H->map, H->slots, WIDTH);
        }
        if (spr) ElmSprite::row(x0, y0 + y, H->slots, q, WIDTH, H->sprMap);
        outDirect(y0 + y, x0, H->slots, WIDTH);
    }
    if (spr && s_w <= 512) spriteBorder(x0, y0, full, s_pair ? pmap : nullptr);
    if (flipped) s_fullDraw = true;      // the rows above are the old buffer's
}

// The frame's draw with its accounting, out of the RAM window (core1Pump is in it;
// noinline, or -Os pastes it back).
static __attribute__((noinline)) void drawFrame() {
    s_drawnBytes = WIDTH * HEIGHT;       // the paths without dirty rows read the whole picture
    renderFrame();
    const int n = s_e[REG_VP] & 1;
    s_use[n] = s_use[n] + s_drawnBytes;
    s_drawUse[n] = s_drawUse[n] + s_drawnBytes;
#if PERF_TRACE
    s_pRows = s_pRows + s_drawnBytes / 256;
#endif
}

// DISPLAY_MODE as this frame end has it (core0): a change waits for the drawing core, gives
// the SRAM row arenas back (they are laid out by the engine's mode) and asks for the
// palette and a full draw, as a mode change does.
static void dispRefresh() {
    const uint8_t w = dispWant();
    if (w == s_dm) return;
    drain();
    if (w != mode) {
        sramOff(true);
        if (s_h1) { h1Off(true, "display mode"); Elm::remap(); }
    }
    Debug::log("[ELM] HGFX display mode %u (g_zxi_001 = %u, h20 = %02X)", w, mode, s_h20);
    dispSet(w);
    s_palDirty = true; s_palAll = true; s_fbDirty = true; s_fullDraw = true;
}

// The palette a frame needs, or a change of output.
static void frameSetup() {
    uint32_t* rgb = s_hot->rgb; uint32_t* hist = s_hot->hist;   // wantPairFor2 uses hist first, done by then
    dispRefresh();
    const bool hr = mode == 1 || mode == 2;
    bool wantPair = (hr && !hrcGiga()) || s_dm == 5 || s_dm == 6 || s_dm == 7;
    if (!hrcGiga()) s_gigaPrev = false;
    else hrcZxFill();                    // core1 idle here (frameEnd / repaint drained)
    if (s_dm == 4) {
        if (s_pairHold) s_pairHold--;
        else { wantPair = wantPairFor2(); s_pairWant2 = wantPair; s_pairHold = 25; }
        wantPair = s_pairWant2;
    }
    if (mode != 2 && s_hot->lutOn) { s_hot->lutOn = false; VIDEO::samPairLut(nullptr); }
    if (mode != 2 && s_cnt2) { drain(); free(s_cnt2); s_cnt2 = nullptr; }
    if (hr && mode == 1 && wantPair) {
        for (int i = 0; i < 256; i++) { rgb[i] = 0; hist[i] = 0; }
        for (int i = 0; i < 12; i++) { rgb[i] = VIDEO::zxRgb((uint8_t)i); hist[i] = (uint32_t)(100 - i); }
        pairPalette(hist, rgb, 12);
        s_zxPair = true; s_fullDraw = true;
        return;
    }
    s_zxPair = false;
    if (wantPair) {
        int n = 256;
        memset(hist, 0, 256 * sizeof(uint32_t));
        if (mode == 2) {
            // KeyLayer: "every screen uses its own colour palette" (Reference), the
            // bottom one's 32 are indices 32..63 here. HRXCIMGS loads the two screens
            // one after the other; through the top table the bottom one showed in the
            // new picture's colours before its own table came (owner 2026-11-14).
            n = keyBottom ? 64 : 32;
            const uint8_t* ct = hrxcTable ? hrxcTable : VIDEO::grmem + HRXC_TABLE;
            for (int i = 0; i < 32; i++) rgb[i] = tableRgb(ct + i * 3);
            if (keyBottom) {               // latched with the top one's (Element.cpp), right behind it
                const uint8_t* cb = hrxcTable ? hrxcTable + HRXC_BYTES : keyBottom + HRXC_TABLE;
                for (int i = 0; i < 32; i++) rgb[32 + i] = tableRgb(cb + i * 3);
            }
            // Every cell of every screen shown: under KeyLayer the top one may be INK over a
            // key PAPER and the bottom one bring colours the top never uses, and a colour
            // met in one cell of three could miss the sample (HRXCIMGS: black dots where
            // the absent colour went to its nearest, owner 2026-11-14).
            for (const uint8_t* scr : { keyTop ? keyTop : (const uint8_t*)VIDEO::grmem, keyBottom }) {
                if (!scr) continue;
                const uint8_t* at = scr + 0x3000;
                uint32_t* hs = hist + (scr == keyBottom ? 32 : 0);
                for (int i = 0; i < 3072; i++) { hs[at[i] & 15]++; hs[16 | (at[i] >> 4)]++; }
            }
            if (keyBottom) hist[keyColour & 31] = 0;   // the key is never seen
            if (s_snapWant) { s_snapWant = false; s_snapPosted = pairSnapPost(); }   // the screens are read: core1 copies now
        } else {
            n = s_dm == 4 ? 256 : s_dm == 5 ? 16 : 4;
            for (int i = 0; i < n; i++) { rgb[i] = tableRgb(s_col + i * 3); hist[i] = (uint32_t)(n - i); }
            if (s_dm == 4) {
                const uint8_t* buf = dispBuf(s_r[REG_VP] & 1);
                memset(hist, 0, 256 * sizeof(uint32_t));
                for (int y = 0; y < d_h; y += 8) for (int x = 0; x < d_w; x += 3) hist[buf[(uint32_t)y * d_stride + x]]++;
                // The indexed border is a third of the picture's area and needs its own
                // colour among the 12 (the samples above are 4104).
                if (indexedBorder()) hist[VIDEO::borderColor & 7] += 2000;
            }
        }
        pairPalette(hist, rgb, n);
        s_slotsForeign = true;
        s_fullDraw = true;                   // pidx may have moved: every pair row again
        if (s_pair) { for (int i = 0; i < 16; i++) {
            uint32_t bd = ~0u; const uint32_t z = VIDEO::zxRgb((uint8_t)i);
            for (int k = 0; k < 16; k++) { const uint32_t d = dist(s_hot->pal[k], z); if (d < bd) { bd = d; s_hot->zxp[i] = (uint8_t)k; } }
        } return; }
    }
    if (s_pair) { pairOff(); s_palDirty = true; s_palAll = true; s_fullDraw = true; }
    if (radastan && !mode) {
        s_slotsForeign = true;
        for (int i = 0; i < 16; i++) {
            const uint8_t g = VIDEO::ulaplus_palette[radBank * 16 + i];
            const uint32_t r3 = (g >> 2) & 7, g3 = g >> 5, b2 = g & 3;
            VIDEO::elmPaletteSet((uint8_t)(16 + i), (r3 * 255 / 7) << 16 | (g3 * 255 / 7) << 8 | (b2 * 255 / 3));
        }
        return;
    }
    if (hrcGiga() || (mode >= 3 && s_r[REG_FEATURE] == 2)) {   // HAM, HRC mixed: a palette of the picture, refreshed twice a second
        const bool need = s_palDirty || !s_palValid;
        s_slotsForeign = true;
        // Twice a second while the machine keeps up. Behind (the frame that just ended
        // was late, or the next one is a skip) the re-check WAITS for a frame with slack:
        // it is 5-12 ms of core0 (plus the drain of core1's last draw) and, when slots
        // move, a 17-21 ms full draw on core1 that the next frame end waits for - every
        // 2.5 s that was still a 35-45 ms frame and a hiccup in the music (PF2026 at
        // 378 MHz, hw 2026-11-24, fdma2: 50 of 590 seconds had one, [NEG2] ef 20-30 ms).
        // A video keeps its last palette a little longer; the music keeps its beat.
        // The wait is bounded: a machine that is behind on every frame (PF2026's forest at
        // 378 MHz) would otherwise keep the palette dealt on the part's first frame - from a
        // picture not streamed in yet - for good: the forest came late or never (owner
        // 2026-11-24). After HAM_LATE_MAX frames of waiting the re-check runs anyway.
        enum { HAM_LATE_MAX = 50 };
        bool behind = VIDEO::skipLate || ESPectrum::idle < 3000;
#if HOST_BUILD
        static const bool forceBehind = getenv("PICOSPECCY_ELM_BEHIND") != nullptr;   // bench: the hw's always-late frame
        if (forceBehind) behind = true;
#endif
        // The guest has stopped drawing: it wrote the screen since the last pass and has
        // not for HAM_QUIET frames running. The palette of the finished picture then, at
        // once and exact, in the same frame as its redraw - not whenever the half-second
        // timer comes round. THREE clean frames, not one: PF2026's video writes 18-20
        // frames and rests one (OpenOCD on hw, 2026-12-18), and with one the rule fired
        // at every rest - 33 exact passes in 12 s, every slot rewritten and the screen
        // redrawn each time: the picture "snowed". A video never rests three frames and
        // stays on the timer and its wait for slack below.
        enum { HAM_QUIET = 3 };
        static bool s_hamWr;                 // screen writes since the last palette pass
        static uint8_t s_hamClean;           // frames without a screen write, running
        static uint8_t s_hamNeedGap = 255;   // frames since the last forced pass
        if (s_hamNeedGap < 255) s_hamNeedGap++;
        if (s_fbDirty) { s_hamWr = true; s_hamClean = 0; } else if (s_hamClean < 255) s_hamClean++;
        bool quiet = s_hamWr && s_hamClean == HAM_QUIET;
#if HOST_BUILD
        static const bool noQuiet = getenv("PICOSPECCY_HAM_NOSETTLE") != nullptr;   // bench: the timer alone, as before
        if (noQuiet) quiet = false;
#endif
        if (!need && !quiet && !s_hamHold && behind && s_hamLate < HAM_LATE_MAX) { s_hamLate++; return; }
        if (need || quiet || !s_hamHold) {
            s_hamHold = 25; s_hamLate = 0;
            s_hamWr = s_fbDirty || (s_hamClean < HAM_QUIET && !quiet);   // a timer pass inside the rest: the quiet one is still due
            s_palDirty = false; s_palValid = true;
            // A colour-table write on its own (a slide show loads the next slide's 64
            // colours: HGFXHAM8, 4 slides of 12 got a sticky pass from it and the exact
            // one half a second later) is a new picture too. A table rewritten within
            // half a second of the last time is a video's: sticky.
            const bool lone = need && s_hamNeedGap >= 25;
            if (need) s_hamNeedGap = 0;
#if HOST_BUILD
            if (hamProgram(need, quiet || (lone && !noQuiet))) {
#else
            if (hamProgram(need, quiet || lone)) {
#endif
                s_hamCubeOn = false;
                if (s_hamWrote) s_fullDraw = true;   // slots were dealt: every row through the new mapping
            } else {
                if (need || !s_hamCubeOn) { cubeProgram(); s_hamCubeOn = true; s_fullDraw = true; }
                // The cube again: the median cut is 15-18 ms of core0 (HAMCOLOR's
                // 1513 bins, hw 2026-11-22) - ask again in 5 s, not 0.5 s.
                s_hamHold = 250;
            }
        } else s_hamHold--;                  // never 0 here: 0 took one of the branches above
        return;
    }
    if (s_slotsForeign && s_hot) {
        s_slotsForeign = false;
        memset(s_hot->slotCol, 0xFF, sizeof s_hot->slotCol);   // no 24-bit colour: every slot is written
        s_palDirty = true;
    }
    if (s_palDirty || !s_palValid) {
        s_palDirty = false; s_palValid = true;
        s_palRecheck = 0;
        if (mode) { paletteProgram(s_palAll); s_palAll = false; s_fullDraw = true; spriteMap(); }
        else {                               // the ZX screen with sprites: every slot is theirs
            for (int k = 0; k < PAL_K; k++) if (s_hot->claim[k] != 2) s_hot->claim[k] = 0;
            spriteMap();
        }
    } else if (!mode && s_sprPalGen != ElmSprite::palGen()) {
        spriteMap();
    } else if (mode && s_palOver && ++s_palRecheck >= 25) {
        // Over the slots: the picture decides who has one, and it is drawn after its
        // palette came. Slots move only when the picture's colours moved.
        s_palRecheck = 0;
        if (paletteProgram(false)) s_fullDraw = true;
        if (spriteMap()) s_fullDraw = true;
    } else if (mode && s_sprPalGen != ElmSprite::palGen()) {
        if (spriteMap()) s_fullDraw = true;
    }
}

#if ELM_PALW
// Test builds: is what HGFX believes about its slots what the HDMI driver holds?
// Every 50 frames while paletteProgram owns the slots: (a) the slot cache (slotCol) vs the
// colour elmPaletteSet last got, (b) the driver's palette[] vs what elmPaletteSet wrote,
// (c) the TMDS words vs palette[]. Plus every foreign write into an owned slot, with its
// caller (symbolize `ra` against the ELF).
static void palwCheck() {
    const bool prog = s_live && mode && !s_pair && !(hrcGiga() || (mode >= 3 && s_r[REG_FEATURE] == 2)) && s_hot;
    if (!prog) { for (int w = 0; w < 8; w++) g_palw_own[w] = 0; }
    const uint32_t ne = g_palw_n;
    if (ne) {
        for (uint32_t e = 0; e < ne && e < 16; e++)
            Debug::log("[PALW] foreign write slot %u %06X -> %06X by %08X", g_palw_ev[e].slot, (unsigned)g_palw_ev[e].was,
                       (unsigned)g_palw_ev[e].c, (unsigned)g_palw_ev[e].ra);
        if (ne > 16) Debug::log("[PALW] ... %u foreign writes in all", (unsigned)ne);
        g_palw_n = 0;
    }
    static uint16_t s_tick;
    if (!prog || ++s_tick < 50) return;
    s_tick = 0;
    Hot* H = s_hot;
    int nA = 0, nB = 0, nC = 0, cl = 0, ap = 0;
    char ex[3][48]; int nex = 0;
    for (int k = 0; k < PAL_K; k++) {
        if (!H->claim[k]) continue;
        cl++;
        const uint8_t sl = palSlot(k);
        const bool a = g_palw_rgb[sl] != H->slotCol[k];
        const bool b = hdmi_palw_rgb(sl) != g_palw_c[sl];
        const bool c = hdmi_palw_verify(sl) != 0;
        nA += a; nB += b; nC += c;
        if ((a || b || c) && nex < 3)
            snprintf(ex[nex++], sizeof ex[0], "k%u/s%u %06X %06X %06X%s", k, sl, (unsigned)H->slotCol[k], (unsigned)g_palw_rgb[sl],
                     (unsigned)hdmi_palw_rgb(sl), c ? " TMDS" : "");
    }
    for (int i = 0; i < 256; i++) ap += H->approx[i];
    static int s_last = -1;
    const int bad = nA + nB + nC;
    if (bad || s_last != 0)
        Debug::log("[PALW] mode %u slots %d approx %d: cache %d rgb %d tmds %d %s %s %s", mode, cl, ap, nA, nB, nC,
                   nex > 0 ? ex[0] : "", nex > 1 ? ex[1] : "", nex > 2 ? ex[2] : "");
    s_last = bad;
}
#endif

static void frameEndBody();
void frameEnd() {
#if PERF_TRACE
    const uint32_t t0 = time_us_32();
    frameEndBody();
    pairSnapWait();
    const uint32_t d = time_us_32() - t0;
    s_pFeUs += d; if (d > s_pFeMax && !s_pPrinted) s_pFeMax = d;
    s_pPrinted = false;
#else
    frameEndBody();
    pairSnapWait();
#endif
#if ELM_PALW
    palwCheck();
#endif
}
static void frameEndBody() {
    arenaLendTick();
    // The card runs ahead on the plain screens too, not only while the engine draws on
    // core1: between LIMSHOWM's pictures (no extra video) it ran on the 2 ms cushion and
    // underran 120-170 times a second beside the SD and the frame end (hw 2026-11-20,
    // PERF-A und=, clamp ~40). setAhead returns at once while the value holds.
    gsAhead(true);
    if (s_direct && !s_directWant && s_directHold && !--s_directHold) s_direct = false;
    // Sprites over the plain ZX screen: the engine draws it (zxLine) while a sprite is
    // visible, and for a second after the last one left.
    static uint8_t s_sprHold;
    if (ElmSprite::visible()) s_sprHold = 50; else if (s_sprHold) s_sprHold--;
    const bool want = (mode >= 1 || keyBottom || radastan || s_sprHold) && ensure();
    if (want != s_live) {
        s_live = want;
        VIDEO::paper_hold = want;
        s_palDirty = true; s_palValid = false; s_palAll = true;
        s_slotsForeign = true;
        if (!want) {
            // The 48 KB go back to the heap the moment the program leaves the extra
            // video; a return to it earns them again through the lag rule.
            sramOff(true);
            s_sramRetry = 0; s_lagFrames = s_lagWindow = 0;
            if (s_pair) pairOff();
            if (s_cnt2) { drain(); free(s_cnt2); s_cnt2 = nullptr; }
            VIDEO::applyPalette();
            VIDEO::brdChange = VIDEO::brdnextframe = true;
            borderFollow(true);
        }
        Debug::log("[ELM] extra video %s (mode %u key %d rad %d)", want ? "on" : "off", mode, keyBottom != nullptr, (int)radastan);
#if HOST_BUILD
        ::host_slot_guard = want;
#endif
    }
#if PERF_TRACE && PERF_HIST
    // Without the extra video the [HGFX] line below never runs: the PC sampler still
    // dumps once a second (plain BASIC at 28 MHz, 2026-11-16).
    if (!s_live) { static uint8_t n; if (++n >= 60) { n = 0; ::pcprof_dump(); } }
#endif
    if (!s_live) { if (s_h1) { h1Off(true, "video off"); Elm::remap(); } if (s_gigaArenaRows) gigaArenaManage(); return; }
    // Who owns the border band. A full-screen display mode (360 or 720 wide) covers it with
    // the picture: a border repaint somebody else asked for (a notice that expired, a menu
    // that closed, a border port write) painted the ZX border over the picture's sides at
    // this frame end, and nothing put them back before the next full draw - WOLF2026's
    // title (mode 09) lost its sides when the " CPU: 20 MHz " notice went away (owner on hw
    // 2026-12-30). There the request becomes a full draw of the picture. Back in a 256 /
    // 512-wide mode the band is the ZX border's again and still holds the old picture
    // (the credits after that title, mode 03): one repaint.
    {
        static bool s_full;
        const uint8_t dm = dispWant();
        const bool full = dm >= 3 && dm < 10 && kGeo[dm].w >= 360 && kGeo[dm].w != 512;
        if (full) {
            if (VIDEO::brdChange || VIDEO::brdnextframe) { VIDEO::brdChange = VIDEO::brdnextframe = false; s_fullDraw = true; s_fbDirty = true; }
        } else if (s_full) VIDEO::brdChange = VIDEO::brdnextframe = true;
        s_full = full;
    }
    // A pair frame given up for the NeoGS: the card owes more than half its 24 ms backlog
    // (GS::behind). A picture change draws the whole picture every frame (17-21 ms on core1)
    // and stages a new palette for nearly every one; the row pumps are withheld while the
    // beam is close (the tear rule), and the credit ran into the cap: GS time dropped, the
    // sound broke at every change (hw 2026-11-20, LIMSHOWM: GS 9-17 MHz, cred=480000). This
    // frame is not dealt, captured or drawn: the screen keeps the last one whole (pixels and
    // palette, no tear), core0 does not wait for core1, and the next frame end deals and
    // draws the screens as they are then. Never two in a row: the change runs at >= 25 FPS.
    // (Skipping the draw on core1 never fired: its palette was staged, push at draw 57/60.)
    // Video > Frame skip (VIDEO::skipLate) takes the same way out, with the
    // same never-two-in-a-row rule: the picture is all this machine can skip.
    static bool s_gsSkipLast;
    if (s_pair && (mode == 1 || mode == 2) && s_q && g_elm_c1_live && !s_gsSkipLast &&
        ((GS::enabled && GS::behind()) || VIDEO::skipLate)) {
        s_gsSkipLast = true;
        if (VIDEO::skipLate) VIDEO::skipTaken = true;
#if PERF_TRACE
        s_pGsSkip++;
#endif
        return;
    }
    s_gsSkipLast = false;
    h1Manage();
    if (mode == 1 && !giga && gigaAuto && hrcFlicker()) giga = gigaAuto;
    if (s_palDirty || !s_palValid) s_fbDirty = true;
    const bool was = s_pair;
#if PERF_TRACE
    uint32_t tp = time_us_32();
#endif
    bool supersede = false;
    if (was && (mode == 1 || mode == 2) && s_q && g_elm_c1_live && s_drawDone != s_drawPosted &&
        s_qw == s_drawQw && s_drawDone + 1 == s_drawPosted) {
        s_c0Hold = true;
        __sync_synchronize();
        if (!s_c1Drawing && !s_pairGo) supersede = true;
        else s_c0Hold = false;
    }
    if (!supersede && (s_pair || s_dm == 4 || hrcGiga())) drain();   // the pair tables are rewritten under the frame; the HRC mix shares scratch
    gigaArenaManage();
    if (g_cowOn && (supersede || s_drawDone == s_drawPosted)) cowEnd();   // its draw is done (or held off and re-dealt)
    if (s_cowBackoff) s_cowBackoff--;
#if HOST_BUILD
    static const bool noCow = getenv("PICOSPECCY_ELM_NOCOW") != nullptr;   // bench A/B: the full copy
#else
    const bool noCow = false;
#endif
    const bool cowMode = was && (mode == 1 || mode == 2) && s_q && g_elm_c1_live && !s_cowBackoff && !g_cowOn && !noCow;
#if PERF_TRACE
    { const uint32_t t = time_us_32(), d = t - tp; tp = t; s_pDrnUs += d; if (d > s_pDrnMax) s_pDrnMax = d; if (d > 2000) s_pDrnN++; }
#endif
    // core1 copies while core0 deals the palette; posted by frameSetup itself right after
    // the HRXC histogram (3 KB of the screen read from PSRAM: beside the copy it doubled,
    // frameSetup 1.3 -> 2.1 ms, hw 2026-11-18 22:49), here for HRC (no histogram).
    s_snapWant = was && (mode == 1 || mode == 2) && !supersede && !cowMode;   // superseding: the queue's head is the draw - copy here
    s_snapPosted = false;
    s_superseding = supersede;
    frameSetup();
    s_superseding = false;
    if (s_snapWant) { s_snapWant = false; s_snapPosted = pairSnapPost(); }
    const bool snapPosted = s_snapPosted;
#if PERF_TRACE
    { const uint32_t d = time_us_32() - tp; s_pSetUs += d; if (d > s_pSetMax) s_pSetMax = d; }
#endif
    if (s_pair && (mode == 1 || mode == 2)) {   // core1 idle (the drain above) or held off: the screens of THIS frame end
        if (cowMode && cowBegin(supersede ? s_drawPosted : s_drawPosted + 1)) s_drawTop = nullptr;
        else if (!snapPosted) pairSnap();
    } else s_drawTop = nullptr;
    if (supersede) {
        s_pairStale = true;              // the queued draw is now this frame's: draw it whatever its signature
        __sync_synchronize();
        s_c0Hold = false;
#if PERF_TRACE
        s_pSuper++;
#endif
    }
    // The pair frame's border is a slot of the picture's palette, and a new palette deals
    // the slots again: the border stayed on its old slot in whatever colour came there
    // (HRXCIMGS: blue, green, beige for BORDER 0; owner 2026-11-14).
    static uint8_t s_brdPair = 0xFF;
    const uint8_t bp = s_pair ? pairBorder(VIDEO::borderColor) : 0xFF;
    if (was != s_pair || bp != s_brdPair) { VIDEO::updateBorderBrd(); VIDEO::brdChange = VIDEO::brdnextframe = true; }
    s_brdPair = bp;
    borderFollow();
    if (!s_q) { displayLatch(); renderFrame(); return; }
    g_elm_c1_live = true;
    gsAhead(true);                          // every frame: the card may have come up after us
    // A lag frame is one core0 actually WAITED on: "core1 not done yet" alone counted the
    // Q_DRAW gate's beam hold (up to 25 ms) and kept s_c1Limits true with a 5 ms draw, so
    // the arena stayed with the buffer the draw reads while core0's FastDMA stores went
    // to PSRAM (PF2026 stage0g hw 2026-11-17: h1=0 throughout, memcpy still ~9 %).
    if (s_waitedUs > 1000) s_lagFrames++;
    s_waitedUs = 0;
    if (++s_lagWindow == 30) {              // half a second, most of it behind
#if HOST_BUILD
        static const bool forceSram = getenv("PICOSPECCY_ELM_SRAM") != nullptr;   // bench: the hw lag rule never fires here
        if (forceSram) s_lagFrames = 15;
#endif
        s_c1Limits = s_lagFrames >= 15;
#if HOST_BUILD
        static const bool forcePromote = getenv("PICOSPECCY_ELM_PROMOTE") != nullptr;   // bench: the hw's row-block path
        if (s_c1Limits || forcePromote) sramPromote();
#else
        if (s_c1Limits) sramPromote();
#endif
        {   // The buffer whose half the arena holds (h1Manage): the one the draw reads most
            // while core1 is the limit, else the one with the most traffic; the other one
            // only with twice the figure, and the same answer on three windows in a row
            // (HGFXZOOM double-buffers: a per-window pick swapped the half every hold).
            const volatile uint32_t* u = s_c1Limits ? s_drawUse : s_use;
            int pref = u[1] > u[0] ? 1 : 0;
            if (s_h1) { const int cur = s_h1Base ? 1 : 0; if (pref != cur && u[pref] < 2 * u[cur]) pref = cur; }
            if (pref == s_h1Cand) { if (s_h1CandRun < 3) s_h1CandRun++; } else { s_h1Cand = (int8_t)pref; s_h1CandRun = 1; }
            if (s_h1CandRun >= 3) s_h1Pref = s_h1Cand;
        }
        s_lagWindow = s_lagFrames = 0;
        s_use[0] = s_use[1] = 0;
        s_drawUse[0] = s_drawUse[1] = 0;
    }
    {
        const bool alone = mode >= 3 && !s_pair && s_r[REG_FEATURE] != 2 &&
                           ((d_w >= 360 && d_w != 512) || (g20 & 4));
        { static uint32_t sprGen; const uint32_t g = ElmSprite::gen(); if (g != sprGen) { sprGen = g; s_fbDirty = true; } }
        if (alone && !s_fbDirty && s_cleanRun < 9) { s_cleanRun++; runFlush(); return; }
        s_fbDirty = false; s_cleanRun = 0;
    }
    // core1 still on the last frame: the machine waits for it. Dropping the frame instead
    // let core0 run ten frames ahead and showed one in ten (HGFXAGON: 5 of 60, in jerks).
    if (supersede) goto posted;          // the queued draw is this frame's (see s_c0Hold)
    // Video > Frame skip, outside the pair modes (those took the branch at the
    // top): core1 still on the last picture and this frame late - no wait, no draw. The
    // engine's runs still go to core1; the next frame end draws the picture as it is then
    // (s_fbDirty kept). The run-ahead the comment above warns of cannot happen: the pacing
    // holds the machine to wall time and frameSkipDecide never skips more than 4 in a row.
    if (s_drawDone != s_drawPosted && VIDEO::skipLate && !s_pair) {
        VIDEO::skipTaken = true;
        s_fbDirty = true;
        runFlush();
        goto posted;
    }
    // The same way out when the frame was NOT late at its start but would be by waiting
    // here: with Video > Frame skip on, the wait is bounded by what the frame still has
    // of its target, and a core1 that is not done by then costs this frame its draw (the
    // picture is dealt at the next frame end, s_fbDirty), up to Config::frame_skip_max - 1
    // in a row - the next one waits whatever it takes, as before. PF2026 at 378 MHz (hw 2026-11-24): the
    // HAM re-check's full redraw is 17-21 ms of core1 and the frame end after it waited
    // for it whole - ef 25-36 ms behind a 3 ms Z80 frame, twice a second, and the music
    // (Z80-timed) broke up on each. The skipLate branch above never saw those frames.
    if (s_drawDone != s_drawPosted) {
        const uint32_t t0 = time_us_32();
#if PERF_TRACE
        s_pDrop++;
#endif
        static uint8_t s_noDrawRun;
        bool give = false;
        if (Config::frame_skip && !s_pair && s_noDrawRun + 1 < Config::frame_skip_max) {   // the same cap as frameSkipDecide
            const int64_t slack = ESPectrum::ts_start + ESPectrum::target - (int64_t)time_us_64();
            const uint64_t lim = time_us_64() + (slack > 0 ? (uint64_t)slack : 0);
            while (s_drawDone != s_drawPosted && time_us_64() < lim) { if (g_pairPushNow | g_cowRelease) c0Poll(); }
            give = s_drawDone != s_drawPosted;
        }
        if (!give) {
            const uint64_t lim = time_us_64() + 100000;
            while (s_drawDone != s_drawPosted && time_us_64() < lim) { if (g_pairPushNow | g_cowRelease) c0Poll(); }
        }
        s_waitedUs = time_us_32() - t0;
#if PERF_TRACE
        s_pWaitUs += s_waitedUs;
#endif
        if (give) {
            s_noDrawRun++;
            VIDEO::skipTaken = true;
            s_fbDirty = true;
            runFlush();
            goto posted;
        }
        s_noDrawRun = 0;
    }
    displayLatch();
    s_drawPosted = s_drawPosted + 1;
    runFlush();
    s_drawAt = s_qw;
    pushRaw(Q_DRAW);
    s_drawQw = s_qw;
posted:
#if PERF_TRACE
    if (s_pQFr > s_pQMax) s_pQMax = s_pQFr;
    if (s_pQFr > s_pQMaxAll) s_pQMaxAll = s_pQFr;
    for (int k = 0; k < 4; k++) if (s_pQFr > (1024u << k)) s_pQOver[k]++;
    s_pQFr = s_qw - s_qr;                // what the next frame starts with
    static uint32_t n;
    if (++n == 60) {
        n = 0;
        static bool memOnce;
        if (!memOnce) {   // the SRAM picture once, for a UART capture that missed the boot
            memOnce = true;
            Debug::log("[ELM] mem: arena %u B h1 %d size %u blocks %u%u sramArena %u hot %u B | heap free %u largest %u",
                       (unsigned)s_arenaSize, s_h1 ? (int)(s_h1Base ? 1 : 0) : -1, (unsigned)s_h1Size,
                       (unsigned)s_sramOn[0], (unsigned)s_sramOn[1], (unsigned)s_sramArena, (unsigned)sizeof(Hot),
#if HOST_BUILD
                       (unsigned)getFreeHeap(), 0u);   // the probe mallocs tens of MB on a PC: a stall that shifts the run
#else
                       (unsigned)getFreeHeap(), (unsigned)getLargestAllocatable());
#endif
            CodeOverlay::logHeapRegions();
        }
        // z80 loop = entries of Z80::exec_nocheck_elm a frame (0 = the generic loop ran: fastmem
        // level 0, a COPY window at #4000+, a breakpoint); kw = key-wait skips / passes skipped.
        Debug::log("[HGFX] 60f: q=%u/fr wait=%uus/fr drop=%u | c1 engine %uus/fr (%u, cmd %uus) draw %uus x%u skip %u rows %u fill=%u | runs %u/fr %uB sram=%u%u h1=%d | pair pidx %u pal %u full %u lut %u | dr=%u..%u | z80 loop %u/fr gen %u/fr kw %u/%u ps %u/%u idle %u/fr %uT/fr",
                   s_pPush / 60, s_pWaitUs / 60, s_pDrop, s_pExecUs / 60, s_pExecN / 60, s_pCmdUs / 60,
                   s_pDraws > s_pSkips ? s_pDrawUs / (s_pDraws - s_pSkips) : 0, s_pDraws - s_pSkips, s_pSkips,
                   s_pDraws > s_pSkips ? s_pRows / (s_pDraws - s_pSkips) : 0, s_qw - s_qr,
                   s_pRuns / 60, s_pRunBytes / 60, (unsigned)s_sramOn[0], (unsigned)s_sramOn[1], s_h1 ? (int)(s_h1Base ? 1 : 0) : -1,
                   s_pPidxChg, s_pPalChg, s_pFullFlip, s_pLutPush, s_pDrMin == ~0u ? 0 : s_pDrMin, s_pDrMax, ::g_elm_loop_n / 60, ::g_elm_gen_n / 60, Elm::g_elm_kw[0], Elm::g_elm_kw[1], Elm::g_elm_ps[0] / 60, Elm::g_elm_ps[1] / 60, Elm::g_elm_idle[0] / 60, Elm::g_elm_idle[1] / 60);
        Debug::log("[HGFX] qdepth: max %u (session %u) of %u | frames > 1K %u, 2K %u, 4K %u, 8K %u | full %u x %uus",
                   s_pQMax, s_pQMaxAll, (unsigned)Q_N, s_pQOver[0], s_pQOver[1], s_pQOver[2], s_pQOver[3], s_pQFullN, s_pQFullUs);
        s_pQMax = 0; s_pQFullN = s_pQFullUs = 0; s_pQOver[0] = s_pQOver[1] = s_pQOver[2] = s_pQOver[3] = 0;
        Debug::log("[HGFX] c0/fr: superseded %u | frameEnd %uus (max %u) | drain %uus (max %u, %u frames > 2 ms) | frameSetup %uus (max %u) | pair snapshot wait %uus (max %u), core1 copy %uus (max %u)",
                   s_pSuper, s_pFeUs / 60, s_pFeMax, s_pDrnUs / 60, s_pDrnMax, s_pDrnN, s_pSetUs / 60, s_pSetMax, s_pSnapUs / 60, s_pSnapMax,
                   s_pSnapC1Us / 60, s_pSnapC1Max);
        s_pSnapC1Us = 0; s_pSnapC1Max = 0;
        Debug::log("[HGFX] cow/fr: captures %u, blocks saved %u (max %u in one, fallback past %u) | backoff %u",
                   s_pCowFrames, s_pCowBlocks, s_pCowMax, (unsigned)COW_FALLBACK, (unsigned)s_cowBackoff);
        s_pCowFrames = s_pCowBlocks = s_pCowMax = 0;
        s_pFeUs = s_pFeMax = s_pSnapUs = s_pSnapMax = 0; s_pSuper = 0;
        s_pDrnUs = s_pDrnMax = s_pDrnN = s_pSetUs = s_pSetMax = 0;
        s_pPrinted = true;
        s_pDrMin = ~0u; s_pDrMax = 0;
        ::g_elm_loop_n = ::g_elm_gen_n = 0; Elm::g_elm_kw[0] = Elm::g_elm_kw[1] = 0; Elm::g_elm_ps[0] = Elm::g_elm_ps[1] = 0; Elm::g_elm_idle[0] = Elm::g_elm_idle[1] = 0;
        {   // the ED mix a frame: which block / 16-bit ops would pay to paste into the loop
            uint32_t tot = 0; for (int i = 0; i < 256; i++) tot += ::g_elm_ed_hist[i];
            if (tot) {
                char line[120]; int pos = 0;
                for (int k = 0; k < 8 && pos < (int)sizeof(line) - 12; k++) {
                    int best = -1; uint32_t bv = 0;
                    for (int i = 0; i < 256; i++) if (::g_elm_ed_hist[i] > bv) { bv = ::g_elm_ed_hist[i]; best = i; }
                    if (best < 0) break;
                    pos += snprintf(line + pos, sizeof(line) - pos, " %02X:%u", best, (unsigned)(bv / 60));
                    ::g_elm_ed_hist[best] = 0;
                }
                pos += snprintf(line + pos, sizeof(line) - pos, " | in C/B:");
                for (int k = 0; k < 4 && pos < (int)sizeof(line) - 12; k++) {
                    int best = -1; uint32_t bv = 0;
                    for (int i = 0; i < 256; i++) if (::g_elm_in_hist[i] > bv) { bv = ::g_elm_in_hist[i]; best = i; }
                    if (best < 0) break;
                    pos += snprintf(line + pos, sizeof(line) - pos, " %02X:%u", best, (unsigned)(bv / 60));
                    ::g_elm_in_hist[best] = 0;
                }
                Debug::log("[HGFX] ed/fr: %u |%s", (unsigned)(tot / 60), line);
                {   // DD / FD: which prefixed ops would pay to paste into the eLeMeNt loop (FD shown as Fxx)
                    uint32_t dd = 0, fd = 0, cb = 0, sl = 0;
                    for (int i = 0; i < 256; i++) { dd += ::g_elm_dd_hist[i]; fd += ::g_elm_dd_hist[256 + i]; cb += ::g_elm_ddcb_hist[i]; sl += ::g_elm_slow_hist[i]; }
                    char l2[240]; int p = 0;
                    p = histTop(l2, p, sizeof(l2), ::g_elm_dd_hist, 512, 16);
                    p += snprintf(l2 + p, sizeof(l2) - p, " | cb:");
                    p = histTop(l2, p, sizeof(l2), ::g_elm_ddcb_hist, 256, 4);
                    p += snprintf(l2 + p, sizeof(l2) - p, " | slow %u:", (unsigned)(sl / 60));
                    histTop(l2, p, sizeof(l2), ::g_elm_slow_hist, 256, 5);
                    Debug::log("[HGFX] dd/fr: DD %u FD %u DDCB %u |%s", (unsigned)(dd / 60), (unsigned)(fd / 60), (unsigned)(cb / 60), l2);
                    for (int i = 0; i < 512; i++) ::g_elm_dd_hist[i] = 0;
                    for (int i = 0; i < 256; i++) { ::g_elm_ddcb_hist[i] = 0; ::g_elm_slow_hist[i] = 0; }
                }
                Debug::log("[HGFX] io/fr: dmaCopy plain %u copy %u | dmaFromCard %u B %uus | fdma run %u byte %u B %uus (chunkyWriteRun %uus, blits %u) | batch ldir %u/%uB inir %u/%uB",
                           Elm::g_elm_io_cnt[0] / 60, Elm::g_elm_io_cnt[1] / 60, Elm::g_elm_io_cnt[2] / 60, Elm::g_elm_io_us[0] / 60,
                           Elm::g_elm_io_cnt[3] / 60, Elm::g_elm_io_cnt[4] / 60, Elm::g_elm_io_us[1] / 60, Elm::g_elm_io_us[2] / 60,
                           Elm::g_elm_io_cnt[5] / 60,
                           g_elm_batch[0] / 60, g_elm_batch[1] / 60, g_elm_batch[2] / 60, g_elm_batch[3] / 60);
                for (int i = 0; i < 4; i++) g_elm_batch[i] = 0;
#if !HOST_BUILD
                // rows through the non-allocating alias a frame, and the coherence check (bad must stay 0)
                Debug::log("[HGFX] nc: rows %u/fr copy %u B/fr, checked %u bad %u", s_pNcRows / 60, s_pNcCopy / 60, s_pNcChk, s_pNcBad);
                s_pNcRows = 0; s_pNcCopy = 0;
#endif
                {   // where the frame's FastDMA (core0) and core1's time go, us a frame
                    const uint32_t fw = Elm::g_elm_io_us[1], fr = Elm::g_elm_io_us[2], fv = Elm::g_elm_io_us[3], fc = Elm::g_elm_io_us[4];
                    const uint32_t frest = fw > fr + fv + fc ? fw - fr - fv - fc : 0;
                    const uint32_t dsd = s_pC1Sd, dgs = s_pC1Gs, dr = s_pDrawUs;
                    const uint32_t dpure = dr > dsd + dgs ? dr - dsd - dgs : 0;
                    Debug::log("[HGFX] split/fr: fdma %uus = rows %u + vram %u + charge %u + rest %u | c1 pump %uus: draw %u (rows %u, sd %u, gs %u) | c1 loop sd %u gs %u | c1 busy %uus",
                               fw / 60, fr / 60, fv / 60, fc / 60, frest / 60,
                               ::g_c1_loop_us[2] / 60, dr / 60, dpure / 60, dsd / 60, dgs / 60,
                               ::g_c1_loop_us[0] / 60, ::g_c1_loop_us[1] / 60,
                               (::g_c1_loop_us[0] + ::g_c1_loop_us[1] + ::g_c1_loop_us[2]) / 60);
                    s_pC1Sd = s_pC1Gs = 0;
                    ::g_c1_loop_us[0] = ::g_c1_loop_us[1] = ::g_c1_loop_us[2] = 0;
                }
                Debug::log("[HGFX] fd/fr: src fill %u uram %u chunky %u page %u (bytewise %u) | pieces by dst kind %u %u %u %u %u %u %u %u | per-byte why %u %u %u %u %u %u %u",
                           Elm::g_elm_fd_src[0] / 60, Elm::g_elm_fd_src[1] / 60, Elm::g_elm_fd_src[2] / 60, Elm::g_elm_fd_src[3] / 60, Elm::g_elm_fd_src[4] / 60,
                           Elm::g_elm_fd_kind[0] / 60, Elm::g_elm_fd_kind[1] / 60, Elm::g_elm_fd_kind[2] / 60, Elm::g_elm_fd_kind[3] / 60,
                           Elm::g_elm_fd_kind[4] / 60, Elm::g_elm_fd_kind[5] / 60, Elm::g_elm_fd_kind[6] / 60, Elm::g_elm_fd_kind[7] / 60,
                           Elm::g_elm_fd_why[1] / 60, Elm::g_elm_fd_why[2] / 60, Elm::g_elm_fd_why[3] / 60, Elm::g_elm_fd_why[4] / 60,
                           Elm::g_elm_fd_why[5] / 60, Elm::g_elm_fd_why[6] / 60, Elm::g_elm_fd_why[7] / 60);
                for (int i = 0; i < 8; i++) Elm::g_elm_io_cnt[i] = 0;
                for (int i = 0; i < 5; i++) Elm::g_elm_io_us[i] = 0;
                for (int i = 0; i < 8; i++) { Elm::g_elm_fd_why[i] = 0; Elm::g_elm_fd_kind[i] = 0; Elm::g_elm_fd_src[i] = 0; }
                for (int i = 0; i < 256; i++) { ::g_elm_ed_hist[i] = 0; ::g_elm_in_hist[i] = 0; }
            }
        }
        if (s_pCellTop | s_pCellBot | s_pCellMix | s_pPushPoll | s_pPushLate | s_pPushCap) {   // the push counters on their own too (HRXC: WOWDEMO)
            Debug::log("[HGFX] pair cells/fr: top %u bottom %u mixed %u | push at draw %u late %u cap %u beam %u..%u (top %d) | gs row pumps %u skipped %u, draws given up %u | lut free %u lost %u (%u px)",
                       s_pCellTop / 60, s_pCellBot / 60, s_pCellMix / 60, s_pPushPoll, s_pPushLate, s_pPushCap, s_pPushBeamMin, s_pPushBeamMax, VIDEO::screenTopRows(),
                       s_pRowPump / 60, s_pRowSkip / 60, s_pGsSkip, s_pLutFree, s_pLutLost, s_pLutLostPx);
            // LIVE: the pair palette as dealt this frame (s_hot->pal), the guest's HRXC table
            // (first four entries, BGR bytes as written) and whether a push is still staged.
            const uint32_t* lp = s_hot->pal;
            const uint8_t* ht = hrxcTable ? hrxcTable : (const uint8_t*)VIDEO::grmem + HRXC_TABLE;
            Debug::log("[HGFX] pair pal now: %06X %06X %06X %06X %06X %06X %06X %06X %06X %06X %06X %06X %06X %06X %06X %06X | table %02X%02X%02X %02X%02X%02X %02X%02X%02X %02X%02X%02X | pend %d go %d lutOn %d",
                       (unsigned)lp[0], (unsigned)lp[1], (unsigned)lp[2], (unsigned)lp[3], (unsigned)lp[4], (unsigned)lp[5], (unsigned)lp[6], (unsigned)lp[7],
                       (unsigned)lp[8], (unsigned)lp[9], (unsigned)lp[10], (unsigned)lp[11], (unsigned)lp[12], (unsigned)lp[13], (unsigned)lp[14], (unsigned)lp[15],
                       ht[0], ht[1], ht[2], ht[3], ht[4], ht[5], ht[6], ht[7], ht[8], ht[9], ht[10], ht[11],
                       (int)s_pairPendValid, (int)s_pairGo, (int)s_hot->lutOn);
            (void)s_pLutPal;
            // The guest's tables whole (top screen, then the bottom one), RGB per entry, and
            // the deal's weights: which indices the histogram saw at all.
            for (int half = 0; half < (keyBottom ? 2 : 1); half++) {
                const uint8_t* t = ht + half * HRXC_BYTES;
                char line[240]; int pos = 0;          // 32 x 7 + 3 = 227 B; Debug::log takes 256
                for (int i = 0; i < 32 && pos < (int)sizeof line - 10; i++)
                    pos += snprintf(line + pos, sizeof line - (size_t)pos, "%06X%s", (unsigned)tableRgb(t + i * 3), i == 15 ? " / " : " ");
                Debug::log("[HGFX] hrxc %s: %s", half ? "bottom" : "top", line);
            }
            Debug::log("[HGFX] deal: n %u slots %u owned %u | h0..7 %u %u %u %u %u %u %u %u | pidx0..7 %u %u %u %u %u %u %u %u",
                       s_pDealN, s_pDealSlots, s_pDealOwned, (unsigned)s_pDealH[0], (unsigned)s_pDealH[1], (unsigned)s_pDealH[2], (unsigned)s_pDealH[3],
                       (unsigned)s_pDealH[4], (unsigned)s_pDealH[5], (unsigned)s_pDealH[6], (unsigned)s_pDealH[7],
                       s_hot->pidx[0], s_hot->pidx[1], s_hot->pidx[2], s_hot->pidx[3], s_hot->pidx[4], s_hot->pidx[5], s_hot->pidx[6], s_hot->pidx[7]);
            {   // which screen is which: the latch, the key, the first attribute bytes of each
                const uint8_t* tp = keyTop ? keyTop : (const uint8_t*)VIDEO::grmem;
                const uint8_t* bt = keyBottom;
                Debug::log("[HGFX] screens: vl %d top %08X bottom %08X grmem %08X key %u | top at %02X %02X %02X %02X %02X %02X %02X %02X | bottom at %02X %02X %02X %02X %02X %02X %02X %02X | hb0..7 %u %u %u %u %u %u %u %u",
                           (int)MemESP::videoLatch, (unsigned)(uintptr_t)tp, (unsigned)(uintptr_t)bt, (unsigned)(uintptr_t)VIDEO::grmem, keyColour,
                           tp[0x3000], tp[0x3001], tp[0x3002], tp[0x3003], tp[0x3100], tp[0x3101], tp[0x3800], tp[0x3801],
                           bt ? bt[0x3000] : 0, bt ? bt[0x3001] : 0, bt ? bt[0x3002] : 0, bt ? bt[0x3003] : 0, bt ? bt[0x3100] : 0, bt ? bt[0x3101] : 0, bt ? bt[0x3800] : 0, bt ? bt[0x3801] : 0,
                           (unsigned)s_pDealHb[0], (unsigned)s_pDealHb[1], (unsigned)s_pDealHb[2], (unsigned)s_pDealHb[3], (unsigned)s_pDealHb[4], (unsigned)s_pDealHb[5], (unsigned)s_pDealHb[6], (unsigned)s_pDealHb[7]);
            }
        }
        s_pPidxChg = s_pPalChg = s_pFullFlip = s_pLutPush = 0; s_pCellTop = s_pCellBot = s_pCellMix = 0;
        s_pPushPoll = s_pPushLate = s_pPushCap = 0; s_pPushBeamMin = 999; s_pPushBeamMax = 0; s_pRowPump = s_pRowSkip = 0; s_pGsSkip = 0;
#if PERF_HIST
        ::pcprof_dump();   // core0 PC sampler (PcProf.cpp): only the Next and the EP dumped it
#endif
        s_pPush = s_pWaitUs = s_pDrop = 0;
        s_pDrawUs = s_pDraws = s_pSkips = s_pExecUs = s_pExecN = s_pRuns = s_pRunBytes = s_pCmdUs = s_pRows = 0;
    }
#endif
}

bool extraLive() { return s_live; }
void repaint() { if (s_live) { drain(); s_pairStale = true; s_fullDraw = true; frameSetup(); displayLatch(); renderFrame(); } }

// core1: a bounded batch, then back to the loop for the other pumps.
// core1: a register entry, single or paired (writeRegFast). In .elmovl: .dmaovl must not grow.
ELM_OVL_CODE static void qRegApply(uint32_t e) {
    if ((uint8_t)(e >> 8) == REG_COUNT) s_e20 = (uint8_t)e; else s_e[(e >> 8) & 31] = (uint8_t)e;
    if ((e & (7u << 29)) == Q_REG2) s_e[(e >> 21) & 31] = (uint8_t)(e >> 13);
}
#if HOST_BUILD
// Bench self-check (PICOSPECCY_ELM_CHECK): a byte run against the per-byte path.
static void execBytesChk(uint16_t off, const uint8_t* p, uint32_t nb, bool rd) {
    static const bool check = getenv("PICOSPECCY_ELM_CHECK") != nullptr;
    if (!check) { execBytes(off, p, nb, rd); return; }
    static uint8_t* snap; static uint32_t s_chk, s_bad;
    const int cn = dstE(); const size_t rb = (size_t)s_stride;
    if (!snap) snap = (uint8_t*)malloc(0x20000 * 2);
    for (int y = 0; y < s_h; y++) memcpy(snap + y * rb, rowOf(cn, y), rb);
    execBytes(off, p, nb, rd);
    uint8_t* after = snap + 0x20000;
    for (int y = 0; y < s_h; y++) { memcpy(after + y * rb, rowOf(cn, y), rb); memcpy(rowOf(cn, y), snap + y * rb, rb); }
    for (uint32_t i = 0; i < nb; i++) execVram((uint16_t)(off + i), p[i], rd, 0xFFFF);
    bool same = true;
    for (int y = 0; y < s_h && same; y++) same = !memcmp(after + y * rb, rowOf(cn, y), rb);
    s_chk++;
    if (!same && s_bad++ < 20) Debug::log("[ELMCHK] MISMATCH off=%04X n=%u mode=%u pm=%u m=%02X bpp=%d w=%d", (unsigned)off, (unsigned)nb, mode, s_e[REG_MODE], s_e[REG_MASK], s_bpp, s_w);
    if (!(s_chk & 0x3FFF)) Debug::log("[ELMCHK] %u runs checked, %u bad", (unsigned)s_chk, (unsigned)s_bad);
}
#else
#define execBytesChk(off, p, nb, rd) execBytes(off, p, nb, rd)
#endif
// core1: a Q_BYTES | Q_BROWS entry (writeVramRows): the header, nr | stride << 16, then the
// rows packed four bytes to a word. A row is taken out of the ring on its own (<= 9 words,
// the ring may wrap anywhere), so the stack holds 40 bytes. Returns the words after the
// header. Flash: .dmaovl is full, and it runs once per transfer.
static __attribute__((noinline)) uint32_t execRowsQ(uint32_t e) {
    const uint32_t rl = ((e >> 16) & 31) + 1, w2 = s_q[(s_qr + 1) & (Q_N - 1)];
    const uint32_t nr = w2 & 0xFFFF, stride = w2 >> 16, words = (rl * nr + 3) >> 2;
    uint16_t off = (uint16_t)e;
    for (uint32_t k = 0; k < nr; k++, off = (uint16_t)(off + stride)) {
        const uint32_t b0 = k * rl, w0 = b0 >> 2, nw = ((b0 & 3) + rl + 3) >> 2;
        uint32_t t[10];
        for (uint32_t j = 0; j < nw; j++) t[j] = s_q[(s_qr + 2 + w0 + j) & (Q_N - 1)];
        execBytesChk(off, (const uint8_t*)t + (b0 & 3), rl, false);
    }
    return 1 + words;
}

bool c1QueueEmpty() { return s_qr == s_qw; }

ELM_HOT void core1Pump() {
#if PERF_TRACE
    const uint32_t t0 = time_us_32(); uint32_t draw = 0, cnt = 0;
#endif
    for (int n = 0; n < 256 && s_qr != s_qw; n++) {
        __sync_synchronize();
        const uint32_t e = s_q[s_qr & (Q_N - 1)];
        // One buffer, and a frame takes a third of a sweep: it starts with the beam off
        // the picture and stays ahead of it, or moving sprites tear at the beam. The
        // queue waits, not the core; a display without a beam position passes at once.
        if ((e & (7u << 29)) == Q_DRAW) {
            static uint32_t s_waitT;
            if (s_c0Hold) break;         // core0 is re-dealing this draw (frameEnd): come back
            const int top = VIDEO::screenTopRows(), beam = VIDEO::displayBeamRow();
            const uint32_t now32 = time_us_32();
            // A staged pair palette: the draw must start with the beam BELOW the picture
            // (pairPendApply pushes it first), not merely off it.
            // A staged pair palette: core0 pushes it with the beam below the picture and
            // raises s_pairGo (pairPushPoll); until then the draw waits here, the pump
            // returns to its other work (NeoGS, SD) in between. 30 ms cap.
            bool hold = beam >= top && beam < top + s_h;
            if (s_pairPendValid && !s_pairGo) {
                // Spin here, feeding the NeoGS and the SD pump, until core0 has pushed the
                // palette (beam below the picture) - leaving the pump instead cost one GS
                // slice of latency and the draw then started inside the picture (hw
                // 2026-11-16 19:34: "late 28 cap 28", the speckles back).
                g_pairPushNow = true;
                const uint32_t t0 = time_us_32();
                while (s_pairPendValid && !s_pairGo && time_us_32() - t0 < 30000) gatePump();
#if PERF_TRACE
                if (s_pairPendValid && !s_pairGo) s_pPushCap++;
#endif
                g_pairPushNow = false;
                hold = false;            // core0 pushed with the beam below the picture: draw now
            }
            if (hold) {
                if (!s_waitT) s_waitT = now32 | 1;
                if (now32 - s_waitT < 25000) break;
            }
            s_waitT = 0;
            s_c1Drawing = true;          // Dekker with frameEnd's s_c0Hold
            __sync_synchronize();
            if (s_c0Hold) { s_c1Drawing = false; break; }
        }
        switch (e & (7u << 29)) {
        case Q_VRAM: execVram((uint16_t)e, (uint8_t)(e >> 16), e & (1u << 24), 0xFFFF); break;
        case Q_REG:  case Q_REG2: qRegApply(e); break;
        case Q_CMD:  {
#if PERF_TRACE
            const uint32_t c0 = time_us_32();
#endif
            execCmd((uint8_t)e);
#if PERF_TRACE
            s_pCmdUs = s_pCmdUs + (time_us_32() - c0);
#endif
            break;
        }
        case Q_BYTES: {                     // the bytes follow, four to a word
            const uint32_t nb = ((e >> 16) & 31) + 1, words = (nb + 3) >> 2;
            if (e & Q_BROWS) { s_qr = s_qr + execRowsQ(e); break; }   // FastDMA rows (flash)
            uint32_t tmp[BRUN_MAX / 4];
            for (uint32_t w = 0; w < words; w++) tmp[w] = s_q[(s_qr + 1 + w) & (Q_N - 1)];
            execBytesChk((uint16_t)e, (const uint8_t*)tmp, nb, e & (1u << 24));
            s_qr = s_qr + words;
            break;
        }
        case Q_SNAP: {                       // the pair frame's screens (pairSnapPost)
#if PERF_TRACE
            const uint32_t s0 = time_us_32();
#endif
            snapCopy();
#if PERF_TRACE
            { const uint32_t d = time_us_32() - s0; s_pSnapC1Us = s_pSnapC1Us + d; if (d > s_pSnapC1Max) s_pSnapC1Max = d; }
#endif
            __sync_synchronize();
            s_snapDone = s_snapDone + 1;
            break;
        }
        case Q_RUN:  {                       // two words: the second is the read offset
            s_qr = s_qr + 1;
            execRun((uint16_t)e, (e >> 16) & 0x1FFF, (uint16_t)s_q[s_qr & (Q_N - 1)]);
            break;
        }
        default: {
#if PERF_TRACE
            const uint32_t d0 = time_us_32();
#endif
            drawFrame();                     // renderFrame + the PSRAM-cost accounting (flash)
#if PERF_TRACE
            draw += time_us_32() - d0;
            s_pDraws = s_pDraws + 1;
#endif
            s_drawDone = s_drawDone + 1;
            __sync_synchronize();
            s_c1Drawing = false;
            if (g_cowOn && (int32_t)(s_drawDone - s_cowDraw) >= 0) g_cowRelease = true;   // core0 ends the capture (c0Poll)
            break;
        }
        }
        s_qr = s_qr + 1;
#if PERF_TRACE
        cnt++;
#endif
    }
#if PERF_TRACE
    if (cnt) {
        s_pDrawUs = s_pDrawUs + draw;
        s_pExecUs = s_pExecUs + (time_us_32() - t0 - draw);
        s_pExecN = s_pExecN + cnt;
    }
#endif
}
void paletteLost() {
    s_palDirty = true; s_palAll = true; s_fullDraw = true; s_slotsForeign = true;
    // HAM / HRC mixed: hamProgram writes only colours its slot cache (s_ham->rgb) does not
    // hold, so slots rewritten under it (VIDEO::applyPalette - the menu's Video > Palette
    // preview hands its slots back that way) stayed the G3R3B2 ramp: PF2026 in wrong
    // colours after a walk through the Video menu (owner 2026-11-23). Put them back now.
    if (s_ham && s_ham->n && !s_hamCubeOn && (hrcGiga() || (mode >= 3 && s_r[REG_FEATURE] == 2)))
        for (int k = 0; k < s_ham->n; k++) VIDEO::elmPaletteSet(palSlot(k), s_ham->rgb[k]);
}

}

// The CPU's write hook (CPU.cpp, a window with a kind): the chunky window is taken here,
// in RAM; every other kind is Element.cpp's memWriteCold in flash.
namespace Elm {
ELM_HOT bool memWrite(uint16_t a, uint8_t v) {
    if (Hgfx::g_cowOn) Hgfx::cowWrite(a);   // the pair frame's captured screen: its block saved first (WK_COW)
    const uint8_t k = wrKind[a >> 8];
    if (a < 0x4000 && MemESP::divmmc_mapped) return false;   // the divMMC window is on top
    if (k == WK_CHUNKY) {
        Hgfx::chunkyWrite(slotPage[a >> 13] * 0x2000u + (a & 0x1FFF), v);
        return true;
    }
    // The VRAM window outside COPY mode (no read latch to consult): HGFXCUBE fills its
    // faces a byte at a time. The store lands in RAM too (false).
    if (k == WK_VRAM && !g_elm_vram_rd && Hgfx::s_r[Hgfx::REG_MASK]) {
#if HOST_BUILD
        static const bool vlog = getenv("PICOSPECCY_ELMVLOG") != nullptr;
        if (vlog) return memWriteCold(a, v);
#endif
        Hgfx::writeVram((uint16_t)(a - ((uint16_t)*vramHi << 8)), v, false, 0xFFFF);
        return false;
    }
    return memWriteCold(a, v);
}
}
