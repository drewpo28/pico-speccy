/*

ESPectrum, a Sinclair ZX Spectrum emulator for Espressif ESP32 SoC

Copyright (c) 2023, 2024 Víctor Iborra [Eremus] and 2023 David Crespo [dcrespo3d]
https://github.com/EremusOne/ZX-ESPectrum-IDF

Based on ZX-ESPectrum-Wiimote
Copyright (c) 2020, 2022 David Crespo [dcrespo3d]
https://github.com/dcrespo3d/ZX-ESPectrum-Wiimote

Based on previous work by Ramón Martinez and Jorge Fuertes
https://github.com/rampa069/ZX-ESPectrum

Original project by Pete Todd
https://github.com/retrogubbins/paseVGA

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <https://www.gnu.org/licenses/>.

To Contact the dev team you can write to zxespectrum@gmail.com or 
visit https://zxespectrum.speccy.org/contacto

*/

#ifndef VIDEO_h
#define VIDEO_h

#include <inttypes.h>
#include "app/ESPectrum.h"
#include "app/Config.h"
#include "drivers/framebuffer/VGA8Bit.h"
#include <list>
#include <vector>

#define SPEC_W 256
#define SPEC_H 192

// Free SRAM that must remain after the Gigascreen prev-FB is allocated, so the
// running system keeps working room. Shared by VIDEO::ensurePrevFB (the live
// allocation guard) and the SRAM budget gate (Subsystems::featureMargin for
// FEAT_GIGASCREEN) — they MUST use the same value, or the gate says ALLOW while
// ensurePrevFB silently declines (Gigascreen stays off, no popup).
// History: 24 KB originally, over an empirical "runs fine down to ~20 KB" floor.
// Lowered to 16 KB deliberately, to let Gigascreen coexist with the small audio
// features on a butter-less board (37.7 KB prev-FB out of ~66 KB of heap leaves no
// room for both otherwise). This is BELOW that measured floor: it is the emulator
// itself that keeps running, but what spends this headroom are the file dialogs,
// the browser index, ZIP extraction and network sessions — those are what to
// re-test after touching this number, not gameplay.
static constexpr size_t GIGASCREEN_PREVFB_HEADROOM = 16 * 1024;

#define TSTATES_PER_LINE 224
#define TSTATES_PER_LINE_128 228
#define TSTATES_PER_LINE_PENTAGON 224
#define TSTATES_PER_LINE_PROFI 224
#define TSTATES_PER_LINE_BYTE 224

#define TS_SCREEN_48           14335  // START OF ULA DRAW PAPER 48K
// Nemo KAY: UnrealSpeccy PRESET.KAY1024 paper 16132 vs PRESET.SCORPION 14344 (CPU.h).
#define TS_KAY_PAPER_DELTA     (16132 - 14344)
#define TS_SCREEN_128          14361  // START OF ULA DRAW PAPER 128K
#define TS_SCREEN_PENTAGON     17983  // START OF ULA DRAW PAPER PENTAGON
// TS-Conf's paper/border anchors are Pentagon's + 2, and the +2 is MEASURED,
// not derived — one revert happened because it had only been derived.
//
// hw 2026-09-12, PERF_TRACE, "Across the Edge", the same scene on both machines,
// 9 and 10 consecutive 60-frame windows, from [PERF] 60f:
//     Pentagon  brdT min 1638   accept at raw t = 71680 (= statesInFrame, p = 0)
//     TS-Conf   brdT min 1640   accept pinned at 2      intT = 2
// with the SAME pair of guest INT->OUT deltas (1638 / 2266) on both, which is
// what proves the guest is executing identically and the whole difference is
// where the interrupt is accepted. brdT is CPU::tstates at the OUT (#FE), i.e.
// pure guest time and independent of these constants, so the painted column
// (tstates - tStatesBorder) matches Pentagon's only with tStatesBorder + 2.
//
// The reason is the accept, not the RTL: our frame counter is anchored on the
// raster origin here, the FRAME INT is programmable and sits at vsint*224 +
// hsint (= 2 at reset), and haltAdvanceTo teleports exactly onto that window
// start — so TS-Conf's accept is PINNED at 2, while Pentagon's rides the Z80's
// own 4 T NOP grid and reaches 0. (The RTL arithmetic — interrupt at hcount 4,
// paper at vp_beg 80 / hp_beg 140, (80*448 + 140 - 4)/2 = 17988 T, Pentagon's
// own figure, which is what makes a ZX-Evo Pentagon-compatible — lands on the
// same +2, but it was not what settled it.)
//
// KNOWN RESIDUAL, do not chase it with another constant: Pentagon's accept is
// not a constant. p = t_halt mod 4 jitters 0..3 between windows (intT in the
// same capture reads 0,1,2,3), so +2 is exact only while p = 0, as it is in
// this demo's border-effect scene; in its static scenes the two machines sit
// within +-1 T of each other. The residual is bounded by Pentagon's own jitter
// and no raster constant removes it for every title.
//
// 17985 = 17990 (raster origin -> paper) minus this renderer's 5 T pipeline
// convention, the same one Pentagon's 17983 carries. Independent of hsint on
// purpose: hsint moves the INTERRUPT, never the raster.
#define TS_SCREEN_TSCONF       17985  // START OF ULA DRAW PAPER TS-CONF (PENTAGON + 2)
#define TS_SCREEN_PROFI        12583  // START OF ULA DRAW PAPER PROFI (56*224+39)
#define TS_SCREEN_BYTE         14392  // START OF ULA DRAW PAPER BYTE (64*224+56)

// Profi DS80 (512×240) sync-gen runs 192 T-states/line (not 224!) — ZXMAK2
// ProfiRenderer: c_ulaLineTime=192, c_ulaFirstPaperTact=24, 16T side borders (1T = 4 px).
// First paper line = 48 after INT, NOT ZXMAK2's 72: mcprofi2016's border effect
// is exactly 4608 OUTs × 12T = 55296T = 288 lines starting at T≈4574 after INT —
// it tiles the full 288-line window (24+240+24) with paper at line 48 (the value used
// until 2026-11-26, see below). With 72 the effect ends at paper bottom.
// Line phase from Karabas-Pro profi_video.vhd + T80a (2026-11-28, replaces the old
// hw-photo fit 10570 + HALT phase-0 snap): INT low from h=658 of the line where v becomes
// 257; the border sampled at the paper's left edge (h=8 of paper line, +1 rgbi register
// vs +9 for paper) is at 55*192 + 29.75 T after INT; #FE latches on /WR rising, which
// T80a drops in T2 = 8.06 T into OUT (n),A (ours: Ports::output at T 8). INT is sampled
// on the last T of HALT's M1 and served from the next T1: latency 1.06 + HALT phase
// (0..3, per launch, as on hw; FlushOnHaltTo keeps the inherited phase). New colour at
// paper col 16 iff OUT start + phase <= 10580 on hw and <= TS_BORDER + 7 here ->
// TS_BORDER_240 = 10573 (paper edge = phase 29), TS_SCREEN kept at TS_BORDER + 12.
// Unknown: CPU clock vs h_cnt phase inside the 4 h of a T (+-0.75 T).
// Paper line: 55 after INT for BOTH DS80 edges modes (owner 2026-11-26) = the Karabas-Pro
// raster. profi_video.vhd: v_cnt steps at h=591, INT at v=257 h=657 -> paper v=0 is line
// 55 after INT (phase ~30). Timed used paper 48 (the original Profi's 24+240+24 read off
// mcprofi2016) until 2026-11-26; on profi514 that put 7 more lines of squares above the
// yellow band than Black and than the real Karabas GO. Timed and Black now differ only in
// the crop. Timed: the whole 288-row / 180-T window is timed (it starts on line 31).
// Black (Machine > Profi/Karabas > Options > DS80 edges): what Karabas shows, 12 T of border
// each side and 16 lines above / below the paper (pcpm_brd_left/right = 48 h, brd_top/bot;
// hw-checked on the owner's Karabas GO video 2026-11-26: 11.9 / 11.6 T, 16.3 lines) =
// line phase 17..168, lines 39..310 = machine cols [4, 156) (paper cols 16..143), window
// rows 8..279 (paper rows 24..263), black outside: 56 px each side, 16 px top and bottom.
#define TSTATES_PER_LINE_PROFI_DS80 192
// 2026-11-30: border 1 T (4 px) later than the VHDL fit — prof_v12fin (HALT phase synced by
// its author, 59904 T frame) shows its border/paper squares aligned only so (hw-confirmed
// DVp2w, owner video 17-04-15). Paper unchanged. The ±0.75 T "unknown" above, resolved by hw.
#define TS_SCREEN_PROFI_DS80   10585  // TS_BORDER_240 + 13 (paper unchanged)
#define TS_BORDER_PROFI_DS80_240 10572 // border col 0 at line phase 12 (VHDL fit 10573 - 1)
#define TS_BORDER_PROFI_DS80_288 5964  // TS_BORDER_240 - 24*192 (24-row top band)
// The #7E row-palette base and the last-row clamp keep their absolute T (Video.cpp DS80_ROW_BASE).
#define DS80_VIS_C0   4
#define DS80_VIS_C1   156
#define DS80_VIS_ROW0 8
#define DS80_VIS_ROW1 279

#define TS_BORDER_320x240 8948  // START OF BORDER 48 (+5 correction)
#define TS_BORDER_320x240_128 8878  // START OF BORDER 128 (+5 correction)
#define TS_BORDER_320x240_PENTAGON 12595  // START OF BORDER PENTAGON
#define TS_BORDER_320x240_TSCONF 12597 // START OF BORDER TS-CONF (= PENTAGON + 2)
#define TS_BORDER_320x240_PROFI 7195      // START OF BORDER PROFI (24 top lines, centred: 12583 - 24*224 - 16 + 4)
#define TS_BORDER_320x240_BYTE 9005       // START OF BORDER BYTE (formula 9000 + 5)

#define TS_BORDER_360x200 13428  // START OF BORDER 48
#define TS_BORDER_360x200_128 13438  // START OF BORDER 128
#define TS_BORDER_360x200_PENTAGON 17075  // START OF BORDER PENTAGON
#define TS_BORDER_360x200_PROFI 11675     // START OF BORDER PROFI (= PENTAGON - 5400)
#define TS_BORDER_360x200_BYTE 13485      // START OF BORDER BYTE (formula 13480 + 5)

#define TS_BORDER_360x288 3564          // START OF BORDER 48 FULL (formula 3559 + 5)
#define TS_BORDER_360x288_128 3398      // START OF BORDER 128 FULL (formula 3393 + 5)
#define TS_BORDER_360x288_PENTAGON 7209 // START OF BORDER PENTAGON FULL (formula 7205 + 4)
#define TS_BORDER_360x288_TSCONF 7211 // START OF BORDER TS-CONF FULL (= PENTAGON + 2)
#define TS_BORDER_360x288_PROFI 1809    // START OF BORDER PROFI FULL (= PENTAGON - 5400)
#define TS_BORDER_360x288_BYTE 3621     // START OF BORDER BYTE FULL (formula 3616 + 5)

#define TS_BORDER_360x240 8940          // START OF BORDER 48 HALF (formula 8935 + 5)
#define TS_BORDER_360x240_128 8870      // START OF BORDER 128 HALF (formula 8865 + 5)
#define TS_BORDER_360x240_PENTAGON 12585 // START OF BORDER PENTAGON HALF (formula 12581 + 4)
#define TS_BORDER_360x240_TSCONF 12587 // START OF BORDER TS-CONF HALF (= PENTAGON + 2)
#define TS_BORDER_360x240_PROFI 7185    // START OF BORDER PROFI HALF (24 top lines, centred: 12583 - 24*224 - 26 + 4)
#define TS_BORDER_360x240_BYTE 8997     // START OF BORDER BYTE HALF (formula 8992 + 5)

// Colors as 8-bit palette indices (VGA8 mode)
// Standard Spectrum color order: 0-7 normal, 8-15 bright, 16 orange
#define BLACK       0
#define BLUE        1
#define RED         2
#define MAGENTA     3
#define GREEN       4
#define CYAN        5
#define YELLOW      6
#define WHITE       7
#define BRI_BLACK   8
#define BRI_BLUE    9
#define BRI_RED     10
#define BRI_MAGENTA 11
#define BRI_GREEN   12
#define BRI_CYAN    13
#define BRI_YELLOW  14
#define BRI_WHITE   15
#define ORANGE      16

#define NUM_SPECTRUM_COLORS 17

class SaveRectT {
  std::list<size_t> offsets;
  std::vector<uint8_t> ram_buf; // RAM fallback when no SD card
public:
  SaveRectT() : offsets() {
    offsets.push_back(0);
  }
  void save(int16_t x, int16_t y, int16_t w, int16_t h);
  void restore_last();
  void clear() { offsets.clear(); offsets.push_back(0); ram_buf.clear(); f_unlink("/tmp/save_rect.tmp"); }
  // Release ram_buf capacity (clear() leaves the vector's backing alloc in place).
  // Use before tight-heap operations like framebuffer growth.
  void dropCapacity() { std::vector<uint8_t>().swap(ram_buf); }
  void store_ram(const void* p, size_t sz);
  void restore_ram(void* p, size_t sz);
};

void initGigascreenBlendLUT();

class VIDEO
{
public:

  // Initialize video
  static void Init();

  // Claim the main framebuffer early in setup() — see the note at the definition.
  // Optional and idempotent: Init() does the same allocation if this never ran.
  // configKnown=false for the pre-Config::load() claim in setup(): the mode is the
  // compiled default there, so the failure branch must not downgrade or announce it.
  static void reserveFrameBuffer(bool configKnown = true);
  static size_t mainFbBytes();          // what the claim above wants, for the caller to test the heap first

  // Donated SRAM for the main framebuffer (plan item A, 2026-10-13): register a
  // block BEFORE reserveFrameBuffer(); the allocator fills as many whole rows from
  // it as it holds and takes only the remainder off the heap. `tag` is the caller's
  // own id (ESPectrum::setup uses the ZX page bits) — fbDonorsUsed() returns the OR
  // of the tags the live map actually took, which is what the caller must act on:
  // a donor the map did not use stays the caller's memory.
  static void     fbDonate(uint8_t* p, size_t bytes, uint32_t tag);
  static uint32_t fbDonorsUsed();
  // What the live map left of the donor registered with `tag`: *p = the first byte past
  // the rows it took (the whole donor when it took none), return = bytes, 0 = no such
  // donor or no framebuffer yet. The FB is fixed from VIDEO::Init on (a mode change is
  // a reboot), so the caller may keep these bytes for the session - it owns the donor.
  static size_t   fbDonorSpare(uint32_t tag, uint8_t** p);
  // Before reserveFrameBuffer(): *held = heap bytes the FB holds now, *after = heap
  // bytes it will hold once rebuilt over the donors registered so far (active mode).
  // getFreeHeap() + held - after = the free heap right after that rebuild.
  static void     fbHeapPlan(size_t* held, size_t* after);

  // Heap bytes a VM_* video mode costs: return value = main FB (one block where the
  // heap has a hole that big, otherwise 2-8 whole-row chunks — so this is a TOTAL,
  // which is what the caller's gate wants),
  // *prevBytes = the Gigascreen prev-FB that goes with it (0 on butter
  // boards, where the prev-FB lives in PSRAM). Pure arithmetic over vidmodes[] —
  // used by the menu's video-mode budget gate to refuse 720x480/576 on a board
  // that cannot fit them (the boot would OOM-hang otherwise).
  static size_t fbBytesForVM(uint8_t vm, size_t* prevBytes);


  // Reset video
  static void Reset();

  // Video draw functions
  static void EndFrame();
  // Repaint a full frame from the frozen machine state (used while CPU::paused,
  // where the renderer otherwise never runs — e.g. to erase a closed OSD menu).
  static void RedrawPausedFrame();
  static void Blank(unsigned int statestoadd, bool contended);
  // TS-Conf whole-line modes: the beam-race machinery is dead weight there, so
  // Draw becomes a T-state counter that renders one line per line boundary.
  static void TsDraw(unsigned int statestoadd, bool contended);
  static void TsDraw_Opcode(bool contended);
  static void tsDrawTick();
  static void tsBandRow(uint32_t row);   // one border-band fb row, at its own raster line
  static void tsBandReplay();            // ...and restore them after gmxBorderFrame's flat fill
  static uint32_t ts_line_t;        // T-state of the next line render; UINT32_MAX = no more lines (Blank)
  static void tsFastMemRecalc();    // recompute g_ts_fastmem (TsFastMem.h)
  static void Blank_Opcode(bool contended);
  static void Blank_Snow(unsigned int statestoadd, bool contended);
  static void Blank_Snow_Opcode(bool contended);
  // 48 / 128
  static void MainScreen_Blank(unsigned int statestoadd, bool contended);
  static void MainScreen_Blank_Opcode(bool contended);
  static void MainScreen(unsigned int statestoadd, bool contended);
  static void MainScreen_OSD(unsigned int statestoadd, bool contended);
  static void MainScreen_Opcode(bool contended);
  static void MainScreen_OSD_Opcode(bool contended);
  static void MainScreen_Blank_Snow(unsigned int statestoadd, bool contended);
  static void MainScreen_Blank_Snow_Opcode(bool contended);
  static void MainScreen_Snow(unsigned int statestoadd, bool contended);
  static void MainScreen_Snow_Opcode(bool contended);
  // Debug "Paper off": MainScreen's timing skeleton (contention, T-state flow,
  // line advance) with every pixel write removed — the border state machine owns
  // the paper columns instead (MiddleBorder paints straight through them).
  static void MainScreen_NoPaper(unsigned int statestoadd, bool contended);
  
  // static void DrawBorderFast();
  static void InitPrevBuffer();

  // Lend the (dormant) Gigascreen prev framebuffer as scratch SRAM for the
  // duration of a paused network session — only on butter-less boards where the
  // TLS/socket working set would otherwise OOM the heap. Detaches prevFrameBuffer
  // so the renderer can't read it while lent; reclaim re-attaches + clears it.
  // Returns true (and fills base/size) only when there's a region to lend.
  static bool gigascreenLendRegion(void*& base, size_t& size);
  static void gigascreenReclaimRegion();

  // Same purpose, for a prev-FB that got split into whole-row chunks: it is not one
  // region, so it cannot be lent — give it up entirely for the session instead and
  // rebuild it afterwards. Returns true when something was released (then the caller
  // MUST pair it with gigascreenRestoreAfterNet). No-op for a single-block prev-FB,
  // which takes the cheaper lending path above.
  static bool gigascreenReleaseForNet();
  static void gigascreenRestoreAfterNet();

  // Byte size the Gigascreen prev-FB needs in the *current* video mode (4-bit
  // packed). Used by the SRAM budget manager to cost the Gigascreen feature.
  static size_t gigascreenPrevFBBytes();
  // End of setup(): Gigascreen's prev-FB prefers SRAM from now on (butter boards).
  static void gigascreenPreferSram();

  // Largest SINGLE allocation the prev-FB needs. Smaller than gigascreenPrevFBBytes()
  // because the buffer is only ever addressed row by row (vga.prevFrameBuffer[]) and
  // falls back to whole-row chunks when the heap has no block big enough. This — not
  // the total — is what the budget gate must compare against the largest free block.
  static size_t gigascreenPrevFBBlockBytes();

  static void Border_Blank();

  // Unified border functions (all models, all resolutions)
  static void TopBorder_Blank();
  // Leningrad-1 (machines/Leningrad.h): its bottom band is the first ~48 lines of
  // the next frame, so at EndFrame the border machine is not parked but either
  // continued across the frame wrap (walked = EndFrame's DrawBorder() ran) or
  // re-armed at the band's start. Flash.
  static void lenBorderRearm(bool walked);
  static void TopBorder();
  static void MiddleBorder();
  static void BottomBorder();
  static void BottomBorder_OSD();
  // TopBorder with the OSD::notify band carved out — the twin of
  // BottomBorder_OSD, which does the same for the F8 stats rectangle. Without it
  // the banner is repainted by the border machine on every brdChange and only
  // restored at EndFrame, i.e. it FLICKERS on any screen with border effects.
  static void TopBorder_OSD();

  // Reserve/release that band. setNoticeBand takes the wanted pixel span and
  // snaps it outwards to the border machine's column granularity (brdcol_step is
  // 4 on 48K/128K = 8 px), writing back the span actually reserved so the caller
  // paints exactly what the border machine skips — an unpainted carved column
  // would keep a stale border colour.
  static void setNoticeBand(int y0, int y1, int& px0, int& px1);
  static void clearNoticeBand();
  
  static void (*Draw)(unsigned int, bool);
  static void (*Draw_Opcode)(bool);
  static void (*Draw_OSD169)(unsigned int, bool);
  static void (*Draw_OSD43)();
  
  static void (*DrawBorder)();

  static void vgataskinit(void *unused);

  static uint8_t* grmem;
  static uint8_t* profi_clrmem;   // Profi hires color attr page (56 or 58), NULL if in SPI PSRAM
  // pair_lookup[ink][paper] → safe HDMI palette index (avoids sync range 220-244, border 255).
  // Built by init_profi_pair_lookup() in Reset(). Used by rasterizer and passed to HDMI driver.
  static uint8_t profi_pair_lookup[16][16];
  // Live 16-color palette in RGB888 — modifiable by guest via OUT (port_low=0x7E).
  static uint32_t profi_palette_live[16];
  // 3:3:3 (512-color) palette latches — real DS80 hardware feeds the blue LSB (BX0)
  // and PAL_DETECT self-test from separate flip-flops on the palette IC, not from
  // the #7E data byte itself. See Ports::output/Ports::input and profiPaletteWrite.
  static uint8_t profi_bx0_latch;  // last value of port #FE bit7 (BX0, write)
  static uint8_t profi_gx0_latch;  // last GX0 (bit5 of the #7E-style palette byte)
  static volatile bool profi_palette_dirty;      // pending HDMI palette refresh — applied in EndFrame
  static volatile bool profi_ds80_activate_pending;   // deferred off→on mode switch (set in Ports, applied in EndFrame)
  static volatile bool profi_ds80_deactivate_pending; // deferred on→off mode switch (set in Ports, applied in EndFrame)
  static bool profi_ds80_osd_active;     // true while an OSD is open over a DS80 screen
  static void rebuildDS80ColorLut();     // rebuild Graphics8BitPalette::ds80_color_lut from profi_pair_lookup

  // ── Scorpion GMX 640x200x16 (gfx_ext, #7EFD D3) ────────────────────────────
  // Reuses the whole DS80 pair-slot machinery (profi_pair_lookup, the driver
  // pair tables via profi_ds80_driver_set, the Graphics8BitPalette remap): the
  // two modes belong to different machines and can never be live together.
  // Driver table rewrites are vblank-only (DS80 rule) — Ports only requests.
  static volatile bool gmx_ext_pending_on;
  static volatile bool gmx_ext_pending_off;
  static bool gmx_ext_live;              // renderer + driver in 640x200 mode
  static void gmxExtRequest(bool on);    // called from the #7EFD write handler
  static uint8_t* gmx_frame_bmp;         // per-frame latched bitmap page (57/59)
  static uint8_t* gmx_frame_att;         // per-frame latched attr page (121/123)
  static uint32_t gmx_frame_srow;        // per-frame latched scroll, in rows
  static bool gmx_border_dirty;          // top/bottom band needs a repaint
  static uint8_t gmx_border_col;         // last painted border colour
  static void gmxForceOff();             // immediate teardown (ESPectrum::reset)
  // ATM-Turbo: its EGA 320x200x16 / hires 640x200 / 80x25 text modes ride the GMX
  // 640x200 machinery (same 48K raster, same pair-slot driver path, same parked
  // border machine) with their own line renderer (atmRenderLine, flash). The ZX mode
  // is the ordinary beam renderer with the 16 hardware slots reprogrammed from the
  // ATM palette (atmPaletteFlush).
  static void atmVideoModeChanged();     // a #77 / #FE-address write moved the mode
  static void atmPaletteChanged();       // a palette port write (applied at EndFrame)
  static bool atmPaletteIsLive();   // the guest has programmed the ATM palette (.pss)
  static void atmPaletteFlush();         // EndFrame: palette -> hardware slots / pair table
  static void atmPaletteRestore();       // leaving the ATM: standard slots back
  static void atmRenderLine(uint32_t line, uint8_t* fb_row, int pad_l);
  static void gmxRenderLine(uint32_t line, uint8_t* fb_row, int pad_l);   // Scorpion GMX 640x200 (flash)
  static void atmDrawTick();      // ATM/Evo whole-line modes on the fast memory path (flash)
  // Pentagon 16col (#EFF7 D0): the same shape — one content line per raster line
  // (Pentagon::col16RenderLine) at the END of its paper, the per-T border machine
  // left running, and the fast memory path on when Pentagon::col16FastMemOk().
  static void col16DrawTick();    // flash; dispatched from tsDrawTick
  static bool col16Arm();         // flash; EndFrame's arming half

  // ── TS-Conf video modes (VConfig VM[1:0] / NOGFX / RRES[1:0]) ─────────────
  // TEXT (80x30, 640 px wide) borrows the DS80/GMX packed-pair framebuffer and
  // driver tables; 16c / 256c / NOGFX / the TSU render CRAM indices through
  // the ts256 slot remap, whose slot pool is split into palette-version BANKS
  // so a row always shows the colours it was rendered with (see ts256Version
  // in Video.cpp); in ZX mode the gpal CRAM bank sits on hardware slots 0..15
  // via tsPaletteFlush. In every non-ZX
  // mode the per-T-state border machine is parked and the bands are painted
  // frame-granular exactly like GMX (gmxBorderFrame). Mode/geometry switches
  // are applied from EndFrame only (vblank — the driver pair tables are read
  // by the scanout DMA in real time).
  enum TsVMode : uint8_t { TSV_ZX = 0, TSV_16C = 1, TSV_256C = 2, TSV_TEXT = 3, TSV_NOGFX = 4 };
  static uint8_t  ts_vmode_live;         // TSV_* the renderer/driver are in
  static uint8_t  ts_render_live;        // 1 = tsRenderLine owns the content rows (any non-ZX mode, or
                                         //     the TSU over ZX); 0 on every other machine — the one byte
                                         //     MainScreen tests
  static bool     ts_tsu_live;           // TSU layers composed (TSConfig S/T0/T1 enables, !NOTSU)
  static bool     ts_pal256_live;        // hardware palette = ts256 remap (every whole-line mode but TEXT)
  static uint8_t  ts_rres_live;          // RRES the geometry is set up for
  static uint8_t  ts_crop_top;           // content lines cut at the top (RRES 288 on a 240-row fb)
  static uint32_t ts_ygctr;              // running graphics Y counter (Unreal vid.ygctr)
  static void     tsVideoApplyPending(); // EndFrame: VConfig → renderer mode + geometry + driver
  static void     tsVideoForceOff();     // ESPectrum::reset: leave the pair-slot driver mode now
  static uint32_t tsCramToRgb(uint16_t cram);   // RGB555 cell → RGB888 through the real-PWM gamma
  static uint8_t  tsBorderSlot();        // Border register → fb byte for the live mode
  static void     tsRenderLine(uint32_t curline); // whole-line renderer (non-ZX modes / TSU); timed wrapper
  // One line, core1 or core0. tsl = the caller's 512-byte compose buffer (queue
  // renderers: one per core) or nullptr = the synchronous path (s_tsline, and it
  // publishes the render position itself).
  static void     tsRenderExec(const union TsRenderJob& j, const struct TsuState* st, const uint16_t* sfile, uint32_t seq, uint8_t* tsl = nullptr);
  static bool     tsC1HelpOne();         // core0: render one queued line if one is free (true = did)
  static void     tsRenderExecOvr(const union TsRenderJob& j, const struct TsuState* st, const uint16_t* sfile, uint32_t seq, const struct TsLineCtx& c); // the GFXOVR merge (flash)
  static void     tsRenderCore1Pump();   // core1 render loop: run queued lines
  static bool     snowAllowed();         // ULA snow exists on this machine (Render type)
  static void     pickMachineVideoMode(); // per-machine 50 Hz display mode (v_total) + publish
  static void     nextRasterSet();       // Spectrum Next: raster anchors of the machine timing
  static void     quorumRasterSet();     // Quorum 256..1024: anchors after a #00 D2 flip (frame boundary)
  static void     tsRenderDrain();       // core0: wait for the core1 queue to empty
  static bool     tsRenderOverlaps(uint32_t addr, uint32_t len); // a RAM write would race a queued line
  static bool     tsWatchedPage(uint32_t page);   // a queued line may read this physical page
  static bool     tsRenderQueueOn();     // lines (and bulk DMA) go to core1 right now
  static void     tsC1GsForget();        // GS: the card's old activity is over, the TS renderer may leave core0 now
  static void     tsRenderDrainOverlap(uint32_t addr, uint32_t len); // wait until no queued line reads the range
  static uint32_t tsTraceState();       // (pending core1 lines << 16) | lines posted this frame — for the DMA event ring (TS_VIDEO_TRACE)
  static void     tsVramDmaNote(uint32_t addr, uint32_t len);   // bulk DMA into video pages → next CRAM change is a re-index
  static void     tsPostDma(uint8_t ctrl, uint8_t len, uint8_t num, uint32_t saddr, uint32_t daddr);
  static void     tsRenderDrainDma();    // core0: wait for every queued DMA transaction
  static uint8_t  tsBorderSlotFor(uint8_t border, uint8_t palsel, uint8_t bank); // bank = palette version (ts256)
  // Claim core1's job/TSU/SFILE block. Called from setup() on a TS-Conf boot (a
  // pristine heap keeps it in SRAM) and lazily from tsVideoApplyPending.
  static void     tsC1RingAlloc();
  static void     tsuComposeLine(uint32_t line, uint8_t* ts512, const struct TsuState& st, const uint16_t* sfile, uint8_t palsel, uint32_t seq, uint8_t par); // TSU layers → 512-px CRAM line buffer
  // Top-border height in fb rows while the GMX 640x200 mode is live, 0 otherwise.
  // OSD::notify needs it: unlike every other mode, that band is STATIC in GMX (the
  // per-T-state border machine is parked), so a banner can live there with no
  // column reservation — and its height is not the border machine's 24/48.
  static int  gmxTopBandRows();
  // True while such a whole-line renderer is live at all (GMX 640x200 or any
  // TS-Conf non-ZX mode) — the band height above is then authoritative and may
  // be 0, where the border machine's 24/48 would be a lie.
  static bool bandBorderMode();
  // Profi/Karabas DS80: band height is 24 rows at 720x576 and 0 at 640x480; the
  // banner is reserved with setNoticeCarve in both (content rows AND border).
  static bool ds80BandMode();
  static int  ds80TopBandRows();
  // OSD::notify in a mode with no top band (TS-Conf RRES 320x240/360x288, Profi
  // DS80 at 640x480): the banner sits on the first content rows and the mode's
  // renderer carves them out, like the F8 stats rectangle.
  static void setNoticeCarve(int x0, int y0, int x1, int y1);
  // LED strip / panel rect (LED::draw) the Next whole-line renderer leaves
  // alone, the way it leaves the stats box and the notify banner: those rows
  // are repainted by core1 every frame, after the glyphs were drawn. y1 = -1: none.
  static void setLedCarve(int x0, int y0, int x1, int y1);
  static void setLedStrip(int y0);   // first fb row of the LED strip, -1 = none (Next: stamped per row)
  static void clearNoticeCarve();
  // LED indicator panel ("Solid background"): w fb bytes from the left edge of
  // the F8 stats box's 16 rows. Every renderer leaves the rect to LED::draw.
  static void setLedBar(int w);
  static int  ledBarW();        // the LED panel's width, 0 = no panel (setLedBar)
  static bool osdBoxCarved();
  // Overlay rects on fb row `row` a whole-frame renderer must leave alone (stats /
  // volume box + LED panel, notify banner, LED/lamp carves): fills cx[i] = {x0, x1},
  // returns the count (<= 8). Flash; for renderers that repaint every row (SAM).
  static int rowCarves(int row, int (*cx)[2]);
  static bool paper_hold;          // eLeMeNt HGFX owns the paper: the timing runs, no pixels
  // Video > Frame skip (ESPectrum::frameSkipDecide, set at the top of
  // EndFrame): the frame that begins now is emulated but not drawn. Every machine's
  // renderer reads it for its own frame (classic path below, NEXTVID, Sam, Ep, Hgfx).
  static bool skipLate;
  static bool skipTaken;           // a renderer did skip the frame (counted by frameSkipDecide)
  // A skipped frame on the beam renderer: MainScreen_Blank* take MainScreen_NoPaper
  // (contention and line timing kept, no pixels, bl_live too). Armed in EndFrame.
  static bool paper_skip;
  static void lateSkipPark();      // EndFrame's flash half for a late-skipped frame
  static void elmPaletteSet(uint8_t slot, uint32_t rgb);
  static uint32_t zxRgb(uint8_t i);
  // Cold EndFrame halves, flash-resident on purpose (EndFrame is RAM code):
  static void gmxApplyPending();         // deferred on/off switch, vblank only
  static void gmxBorderFrame(bool skipFrame); // top/bottom band repaint
  // A full-screen OSD over DS80 owns all 16 palette entries while it is open, so it can
  // use its own colours natively at 512x240 — the new menu installs the UI palette, the
  // ZX-keyboard page the standard ZX one. One snapshot slot, so the calls must nest
  // strictly (install → restore) rather than overlap.
  static void applyUiDS80Palette(const uint32_t rgb888[16]);
  static void restoreUiDS80Palette();
  // "a full-screen menu owns the pair palette right now" — the latch that says a
  // restore is owed. Read by the diagnostics: a guest wearing the interface
  // colours and a guest whose driver tables were clobbered look the same on
  // screen and are opposite bugs.
  static bool uiOwnsPairPalette();
  static void clearDS80Padding();        // re-blacken DS80 side-padding columns after OSD close
  static void profiPaletteReset();
  // The guest's 16 DS80 colours from outside the guest (snapshot load); lands in the
  // saved copy while the menu owns the pair palette, so its exit does not undo it.
  static void setGuestPalette16(const uint32_t rgb888[16]);
  static void getGuestPalette16(uint32_t out[16]);   // ditto, reading
  // Update palette[index] from a Profi RRRGGGBB color byte; sets dirty flag.
  static void profiPaletteWrite(uint8_t index, uint8_t profi_color);
  // Apply a pending live-palette refresh to the scanout driver. Call ONLY while
  // the display is in vertical blanking (right after the v_sync wait): the
  // conv_color rewrite races active scanout otherwise — visible as a stable
  // palette tear line during guest palette animation (Karabas-Pro tests).
  static void profiPaletteApplyPending();

  static bool isProfiDS80();
  static void updateBorderBrd(); // set VIDEO::brd correctly for current mode (DS80 or normal)

  static uint16_t spectrum_colors[NUM_SPECTRUM_COLORS];

  // Sized 240, filled for SPEC_H (192): Scorpion GMX runs 200 content lines, and
  // MainScreen_Blank indexes offBmp[curline] unconditionally — entries 192..239
  // are never used for rendering (the GMX branch has its own addressing) but must
  // be in bounds.
  static uint16_t offBmp[288];   // TS-Conf RRES 360x288 → curline reaches 287
  static uint16_t offAtt[288];

  static VGA8Bit vga;

  static uint8_t borderColor;
  static uint32_t border32[16];          // 8..15 = BRIGHT (the ATM-Turbo 4-bit border)
  static uint32_t brd;
  static bool brdChange;
  static bool brdnextframe;
  static bool brdGigascreenChange;
  // Live mirror of !Config::render_paper (Debug > Paper). True = paper hidden:
  // MainScreen_Blank* select MainScreen_NoPaper and MiddleBorder does not skip
  // the paper columns. Synced in Reset(); the menu hook flips it live.
  static bool paper_off;
  // Borderless mode (Config::borderless). bl_live = the scaler is running this
  // frame: MainScreen_Blank* point lineptr32 at a 256-byte staging line, and
  // blExpandLine() scales each finished line into its framebuffer row(s). Only
  // while the standard beam renderer owns the fb — DS80 / GMX 640x200 / Timex
  // hi-res / TS-Conf whole-line modes keep their own geometry. Decided per frame
  // in EndFrame (blRecalc), so the menu hook only has to write Config.
  static bool bl_live;
  // Leningrad-1 shift register glitch (machines/Leningrad.h glitchRow): the
  // standard renderer's line-completion block raises bl_line_done with it, and
  // blExpandLine patches the finished line before any scaling. Set by
  // Leningrad::apply(), zero on every other machine.
  static bool len_glitch;
  // The renderer raises bl_line_done at every line end while this is set (one load in
  // MainScreen, in place of len_glitch): len_glitch or Video > Clash fix (Declash.h)
  // active this frame. EndFrame recomputes it once a frame.
  static bool line_hook;
  // TS-Conf VDAC2 (FT812): VConfig b2 hands the whole framebuffer to the chip's
  // display list. ft_live = that mode is on: the beam renderer and the border
  // machine are parked, core1 renders the swapped list band by band into the fb
  // through a fixed dithered RGB cube on the ts256 slot pool (Video.cpp, "VDAC2").
  static bool ft_live;
  static void ftFrameTick();          // EndFrame (core0): REG_FRAMES, DLSWAP, INT_SWAP, redraw requests
  static void ftRenderPump();         // core1: one band of the pending frame
  static void ftPaletteProgram();     // the RGB cube onto the hardware slots (+ redraw)
  static void ftHold();               // core0: OSD takes the screen — stop core1's FT812 output until the next frame
  static void ftRedrawSync();         // core0: re-render the current list and wait (paused repaint)
  static void ftForceOff();           // ESPectrum::reset / mode teardown
  static void blRecalc();
  static void blExpandLine(uint32_t line);
  // Overlays that live in the border elsewhere sit on content here; the scaler
  // (and the big-mode row staging) leaves their rectangles alone while they are up
  // (fb bytes, 4-aligned).
  enum { BL_CARVE_LAMP = 0, BL_CARVE_LED, BL_CARVE_N };
  static void blSetCarve(int id, int x0, int y0, int x1, int y1);
  static void blClearCarve(int id);
  // Borderless pair scaler: the paper in OUTPUT pixels through the packed-pair
  // driver (the ZX palette, like Timex hi-res). Off under ULA+ / TS-Conf / ATM /
  // Profi / GMX, and wherever the output has no pair driver.
  static bool bl_pair_live;
  static void blPairRefresh();      // the ZX palette changed: re-push the pair tables
  static void blPairForceOff();     // machine reset: blRecalc re-arms it at EndFrame
  // SAM Coupe mode 3 (512 px, 4 colours) through the packed-pair driver: pair
  // index 0..3 = the four mode-3 CLUT colours, 4 = border, 5..15 = the ZX palette
  // (for overlays). samPairSync(want, rgb5) arms/refreshes it, true while live.
  static bool sam_pair_live;
  // rgb4: pair colours 12..15 too (eLeMeNt HRXC, a 16-colour table); the overlays then
  // draw their ZX 12..15 in whatever the picture put there.
  static bool samPairSync(bool want, const uint32_t rgb12[12], const uint32_t* rgb4 = nullptr);
  // The owner's own 256-byte pair table instead of profi_pair_lookup (nullptr: back to
  // it), pushed by the next samPairSync. Its (c, c) slots must be the shared table's.
  static void samPairLut(const uint8_t* lut);
  static void samPairForceOff();
  // A menu or dialog is about to draw over the framebuffer: drop the scanout
  // line map until the next EndFrame, so what it draws is shown row for row.
  static void blVmapSuspend();
  static uint32_t lastBrdTstate;

  static uint8_t tStatesPerLine;
  static int tStatesScreen;
  static int tStatesBorder;  

  static uint8_t flashing;
  static uint8_t flash_ctr;

  static uint8_t att1;
  static uint8_t bmp1;
  static uint8_t att2;
  static uint8_t bmp2;
  // static bool opCodeFetch;

  static uint8_t dispUpdCycle;
  static bool snow_att;
  static bool dbl_att;
  static uint8_t lastbmp;
  static uint8_t lastatt;    
  static uint8_t snowpage;
  static uint8_t snowR;
  static bool snow_toggle;
  
  #ifdef DIRTY_LINES
  static uint8_t dirty_lines[SPEC_H];
  // static uint8_t linecalc[SPEC_H];
  #endif // DIRTY_LINES
 
  static uint8_t OSD;

  static SaveRectT SaveRect;

///  static TaskHandle_t videoTaskHandle;

  static int VsyncFinetune[2];

  static uint32_t framecnt; // Frames elapsed

  static int video_mode;

  // Video mode helper methods
  static uint8_t activeVideoMode() {
#ifdef VGA_HDMI
    extern bool SELECT_VGA;
    return SELECT_VGA ? Config::vga_video_mode : Config::hdmi_video_mode;
#else
    return Config::hdmi_video_mode;
#endif
  }
  // Explicit tests, NOT >= comparisons: the VM_* values are the persisted NVS
  // byte and are append-only, so the 90/75 Hz set had to take 4..7 and the
  // ordering carries no geometry any more (VM_640x480_90 = 4 is a 320x240 mode
  // sitting above VM_720x576_50 = 3).
  static bool isFullBorder240()  { const uint8_t vm = activeVideoMode();
                                   return vm == Config::VM_720x480_60 || vm == Config::VM_720x480_90
                                       || vm == Config::VM_1440x480_60; }
  static bool isFullBorder288()  { const uint8_t vm = activeVideoMode();
                                   return vm == Config::VM_720x576_50 || vm == Config::VM_720x576_75
                                       || vm == Config::VM_800x600_X2
                                       || vm == Config::VM_720x576_169
                                       || vm == Config::VM_1440x576_X3; }
  static bool isFullBorderMode() { return isFullBorder240() || isFullBorder288(); }
  // Video > Screen position: rows of TOP border in the 288-row window (48/60/64 on a
  // Pentagon-raster machine per Config::screen_top, 48 elsewhere; 24 outside the
  // 288-row modes). The paper is always 192 rows below it.
  static int  screenTopRows();
  // Re-derive the window from Config::screen_top on a running machine (menu commit,
  // between frames). No-op outside the standard 288-row geometry.
  static void screenTopApply();
  // Video > DS80 edges changed (Config::ds80_edges): re-derive the DS80 window, repaint.
  static void ds80EdgesApply();
  // A big HDMI mode that shows only part of the framebuffer is on screen (1024x768 x4:
  // the centre 256x192; 800x600 x3: the centre 264x200). Returns that window.
  static bool bigWindow(int& fbx, int& w, int& oy, int& h);
  // Where the OSD overlays go (fb bytes / rows): the F8 stats / volume box and the
  // LED panel row (osd_bar_*), the LED panel's left edge, the corner FDD lamp, and
  // the visible area the notify banner and the classic dialogs fit in. Outside the
  // big modes these are the border positions they always had; in a big mode that
  // hides the border (osd_in_paper) they move onto the paper, and the beam
  // renderer stages the rows they cross and copies them around the overlays.
  // Recomputed by osdGeomRecalc() at every Reset.
  static int  osd_bar_x, osd_bar_y, osd_led_x, osd_lamp_x, osd_lamp_y;
  // The bottom OSD bar (F8 stats / F9-F10 volume / LED panel): its size. Both are
  // multiples of 8 and osd_bar_x is 8-aligned: the border renderers carve whole
  // 8-px columns (brdcol_step), and a box narrower than its carve left the
  // columns in between frozen with an old border (hw 2026-11-19, 360x288 Profi).
  // 20 rows = two 8-px text lines, 1 px of frame and 1 px of padding each side.
  static constexpr int OSD_BAR_W = 152, OSD_BAR_H = 20;
  static int  osd_win_x0, osd_win_y0, osd_win_x1, osd_win_y1;
  static bool osd_in_paper;
  static void osdGeomRecalc();
  static void ovRecalc();       // rows the beam renderer must stage (overlay rects changed)
  // A renderer copies rows around the overlay rectangles: the borderless scaler or a
  // big mode. Overlays then back themselves and reserve their rect (blSetCarve).
  static bool osdCarveLive() { return bl_live || osd_in_paper; }

  static bool gigascreen_enabled;
  static uint8_t gigascreen_auto_countdown;
  static uint32_t gigascreen_auto_flips;   // page flips seen while Auto is picked (diagnostic)

  // The ONE trigger of Auto mode. Every machine's paging port calls it when the
  // DISPLAYED page changes — 48K/128K/Pentagon/+3/Scorpion `#7FFD` D3, TS-Conf's
  // own `TsConf::write7ffd` SCR bit and its `TSW_VPAGE` register. Auto engages on
  // nothing else, so a machine that takes its own paging handler and forgets this
  // call has no Auto at all (TS-Conf, 2026-09-09) — hence one named function
  // instead of five copies of the same two lines.
  static inline void gigascreenAutoFlip() {
      if (Config::gigascreen_onoff != 2) return;   // Auto only
      gigascreen_auto_countdown = 3;
      gigascreen_auto_flips++;
  }

  // ── Gigascreen vs the whole-line video modes ──────────────────────────────
  // Gigascreen blends the previous frame out of a 4-bit prev-FB and owns palette
  // slots 17..136 for the blends. Both are incompatible with every mode whose
  // renderer owns the entire framebuffer row: Profi/Karabas DS80, Scorpion GMX
  // 640x200 and every TS-Conf non-ZX mode (TEXT/16c/256c/NOGFX, or the TSU over
  // ZX) — packed pair slots / palette-index rows the prev-FB window was never
  // laid out for, and (256c/TSU) a slot pool the blend LUT would overwrite.
  // Pentagon 16col (#EFF7 D0) joins them: its paper is never blended anyway.
  // The MODE decides, not the machine: Gigascreen stays available in the standard
  // ZX mode of those machines and is SUSPENDED while such a mode is live, coming
  // back on the way out. Config keeps the user's pick throughout.
  static bool gigascreen_mode_block;         // a whole-line mode owns the fb now
  static bool gigascreenModeIncompatible();  // ... one is live right now
  static bool gigascreenArmed();             // user has it on AND it is not suspended
  static void gigascreenModeGate();          // EndFrame: suspend/resume on the edge

  // Timex SCLD video modes
  static uint8_t timex_port_ff;   // last byte written to port 0xFF (read back whole)
  static uint8_t timex_mode;      // cached (timex_port_ff & 7)
  static uint8_t timex_hires_ink; // mode 6: ink palette index (0-7)
  // DEC (#FF) bit 6, TC2068 only: "17ms Interrupt Inhibit" — the SCLD holds the
  // 50 Hz interrupt off the CPU while it is set (MAME port_ff_w, Fuse
  // scld_dec_write). Tested by Z80Ops::isActiveINT; cleared by VIDEO::Reset().
  static bool    timex_int_inhibit;

  // ── Timex hi-res 512x192 (port #FF mode %110) ──────────────────────────────
  // Rendered through the DS80/GMX packed-pair framebuffer (1 fb byte = 2 output
  // pixels via profi_pair_lookup + the driver pair tables).  The fit is exact:
  // a hi-res line is 64 source bytes = 512 pixels = 256 fb bytes, which is the
  // SAME 256 content bytes a standard 256-pixel line occupies, at the same pad
  // and the same 192-line window — so the geometry, the border state machine
  // and the 24/48-row bands are the standard ZX ones and only the byte VALUES
  // change meaning.  Driver pair tables are vblank-only (the DS80 rule): the
  // port handler only requests, EndFrame applies.
  static volatile bool timex_hires_pending_on;
  static volatile bool timex_hires_pending_off;
  static bool timex_hires_live;          // renderer + driver in packed-pair mode
  static void timexHiresRequest(bool on);      // from the port #FF write handler
  static void timexHiresApplyPending();        // EndFrame
  static void timexHiresForceOff();            // machine reset / mode gone
  static void timexHiresColour();              // port #FF bits 3-5 changed (cheap)
  static void timexHiresRefresh();             // ... or the ZX palette was rebuilt
  // ZX Spectrum Next 640-wide frames (80-column tilemap): the same pair driver,
  // its 16 colours chosen per frame by NEXTVID and kept in profi_palette_live
  // (so the menu's palette swap, BMP capture and applyPalette's re-push treat it
  // exactly like Profi DS80). Callers drain the core1 line queue first.
  static bool nextPairOn(const uint32_t pal16[16]);   // false: no pair driver here
  static void nextPairOff();
  static void nextPairPalette(const uint32_t pal16[16]);
  static uint8_t timexHiresInk();              // 4-bit pair index, always BRIGHT
  static uint8_t timexHiresPaper();            // ... = ink ^ 7, also the border
  static const uint16_t* timexHiresLut();      // nibble -> 2 pair bytes (NEXTVID reuses it)

  // ULA+
  static bool ulaplus_enabled;
  static uint8_t ulaplus_reg;
  static uint8_t ulaplus_palette[64];
  static bool ulaplus_palette_dirty;  // deferred palette flush for HDMI sync
  static bool ulaplus_alubytes_dirty; // deferred AluByte/palette rebuild for HDMI sync
  // AluBytesUlaPlus moved to flash (AluBytesUlaPlus_flash in roms/AluBytesUlaPlus.c)
  static void regenerateUlaPlusAluBytes();
  static void ulaPlusUpdatePaletteEntry(uint8_t entry);
  static void ulaPlusFlushPalette();   // apply pending palette to hardware
  // TS-Conf: CRAM → hardware slots. A guest change marks tsCramDirty and the
  // framebuffer row it lands on (tsCramChanged). Under the banked ts256 remap
  // tsPalettePoll turns it into a new palette VERSION (next bank, written at
  // once — rows keep the bank they were rendered with); with a single bank it
  // applies the slots when the display beam reaches rows rendered after the
  // change — see the RobFgift note at tsPalettePoll.
  static bool tsCramDirty;
  static void tsCramChanged();
  static void tsPalSelWritten();    // PalSel: like tsCramChanged where the 16 slots / pair tables depend on it
  static void tsPalettePoll(bool force);
  // TS_VIDEO_TRACE only: keep the idle loops calling tsPalettePoll even when no
  // CRAM change is pending, so the beam can be walked for the mismatch count.
  static bool tsPalScanWanted;
  // A held re-index whose guest frame is over: the picture is rendered at the
  // next BLANKING (tsPalettePoll), not at the next guest frame — the flip must be
  // beam-relative or it lands mid-sweep whenever V-Sync pacing is off.
  static bool tsReindexReady;
  static inline bool tsPollWanted() { return tsCramDirty || tsPalScanWanted || tsReindexReady; }
  static int  displayBeamRow();     // fb row under the beam, -1 = blanking, -2 = driver has none
  static void setVsyncLead(bool on);   // TS whole-line modes: frame-pacing v_sync fires before blanking
  static void tsPaletteFlush();
  static void tsPaletteRestore();
  static void ulaPlusUpdateBorder();
  static void ulaPlusDisable();

  // 16col mode (Pentagon, Alone Coder): 4bpp packed, no attributes.
  // Enabled via port #EFF7 bit D0.
  static bool mode16col_enabled;
  static const uint8_t* mode16col_planes[4]; // base ptrs to 4 6144-byte planes
  static void mode16colUpdatePlanes();
  static void ensure16colLut();  // alloc+build the 512 B decode LUT (no-op if present)
  static void free16colLut();    // release the decode LUT — 16col costs 0 SRAM when off

  // Palette transform (Default, Grayscale, etc.)
  static void applyPalette();

  // Apply a Config::crt_filter change: colour stage (gamma + phosphor tint +
  // black lift) via applyPalette(), then the drivers' aperture grille.
  static void applyCrtFilter();

  // Fill 256-entry BMP palette (1024 bytes, BGRA format) matching current VGA palette
  static void getBmpPalette(uint8_t* out);
  // Reverse of profi_pair_lookup for the packed-pair modes (Profi DS80, Scorpion
  // GMX): out[slot] = (left << 4) | right, 0 for slots no pair maps to. Lets a
  // BMP capture expand each framebuffer byte back into its two pixels.
  static void getPairSlotReverse(uint8_t* out);   // 256 bytes

  // Custom palettes loaded from /palette.nvs
  static void loadCustomPalettes();
  static uint8_t paletteCount();           // built-in + custom
  static const char* paletteName(uint8_t idx); // name for menu display
  // Menu preview: writes preset idx's 16 ZX colours into slots base..base+15.
  static void palettePreview(uint8_t idx, uint8_t base);
  static uint8_t paletteGen;               // bumped by every applyPalette()
};

#define zxColor(color,bright) VIDEO::spectrum_colors[bright ? color + 8 : color]

#endif // VIDEO_h
