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

#ifndef CPU_h
#define CPU_h

#include <inttypes.h>
#include "app/ESPectrum.h"
#include "speccy/core/ArchRom.h"   // LYNX_ROM

#define TSTATES_PER_FRAME_48 69888
#define TSTATES_PER_FRAME_SAM 119808   // SAM Coupe: 6 MHz, 384 T x 312 lines
#define TSTATES_PER_FRAME_EP 79872     // Enterprise: 4 MHz, 256 T x 312 lines
#define TSTATES_PER_FRAME_128 70908
#define TSTATES_PER_FRAME_EVO60 58688   // ZX-Evo BaseConf 60 Hz raster: 262 lines x 224 T (video_sync_v.v)
#define TSTATES_PER_FRAME_PENTAGON 71680
#define TSTATES_PER_FRAME_PROFI 69888
// Profi / Karabas-Pro in DS80: the 24 MHz bus (karabas_pro.vhd clk_ctrl, DS80 = 1)
// -> CPU 3.0 MHz, 312 lines x 192 T (profi_video.vhd) = 59904 T, the same 19968 us.
#define TSTATES_PER_FRAME_PROFI_DS80 59904
#define TSTATES_PER_FRAME_BYTE  69888
// Scorpion ZS-256: 224 T/line, uncontended, paper starting 14336 T after INT.
// Two PCB revisions differ ONLY in total frame length (ZXMAK2 UlaScorpion*/MAME):
// Yellow = 312 lines (the 48K frame), Green = 316 lines (MAME scorpiontb's +4).
#define TSTATES_PER_FRAME_SCORPION 69888
#define TSTATES_PER_FRAME_SCORPION_GR 70784
// Nemo KAY family (incl. ZXM-Phoenix): UnrealSpeccy PRESET.KAY1024 =
// 69887,16132,224,50,32,0,1,0,0,0 ("tuned for kay_demo") — frame 69887 T, paper at
// 16132, 224 T/line, 32 T INT, no even-M1, 4T border, no floating bus, no port-FF
// float. Its ini has no Phoenix preset, so the Phoenix takes this one too.
#define TSTATES_PER_FRAME_KAY 69887
#define INT_END_KAY 32

#define MICROS_PER_FRAME_48 19968
#define MICROS_PER_FRAME_128 19992
#define MICROS_PER_FRAME_PENTAGON 20480
#define MICROS_PER_FRAME_EVO60 16768       // 58688 T / 3.5 MHz
#define MICROS_PER_FRAME_PROFI 19968
#define MICROS_PER_FRAME_BYTE  19968
#define MICROS_PER_FRAME_SCORPION 19968
#define MICROS_PER_FRAME_SCORPION_GR 20224   // 70784 T / 3.5 MHz

#define INT_START48 0
#define INT_END48 32
#define INT_END_SAM 128                // SAM frame INT: 128 T (SimCoupe INT_ACTIVE_TIME)
#define INT_END_BYTE48 33
#define INT_START128 0
#define INT_END128 36 // 35 in real +2 and Weiv's Spectramine. I'll have to check those numbers
// +2A/+3 (Amstrad gate array): 32 T, not the 128K's 36 (libspectrum
// timings_frame_amstrad_asic). The four extra T-states let a handler that
// re-enables interrupts 33..36 T after the frame start take a second one: an RZX
// of DNA Warrior (+2A, Spectaculator) plays all 82561 frames at 32..35 and
// desyncs at frame 7273 at 36 (host replay on redcode, 2026-10-01).
#define INT_END_P3 32
#define INT_START_PENTAGON 0
// Pentagon INT pulse = 32 T, NOT the 36 T of a real 128K (which is where this
// value came from before). Settled from RTL: Karabas-Pro's pentagon_video.vhd
// re-evaluates int_sig only when `chr_col_cnt = 6 and hor_cnt(2 downto 0)="111"`
// — once every 8 character columns — and drives it low for the single window
// hor_cnt(5 downto 3)="100" (hor_cnt 32..39). One character column is 8 px = 4 T,
// so the pulse is exactly 8 * 4 = 32 T. Its TURBO branch narrows the window to
// 4 columns (hor_cnt 36..39), i.e. the CPU still sees 32 of ITS T-states at
// 7 MHz — a second, independent confirmation of the 32 figure.
// Cross-checks: ZXMAK2 UlaPentagon.cs c_ulaIntLength = 32, Unreal intlen = 32
// (unreal.ini). ZEsarUX alone says 36 (cpu.c "en spectrum, 32. en pentagon, 36")
// and the RTL does not support it.
// Why it matters: with 36 T a handler that returns between 33 and 36 T after the
// INT takes a SECOND interrupt, shifting every frame by ~19-33 T — cycle-exact
// border demos then tear. Same failure class as the Pentagon-1024 EFF7 D4 turbo
// window (see CLAUDE.md).
#define INT_END_PENTAGON 32
#define INT_START_PROFI 0
#define INT_END_PROFI 39
// DS80 INT: profi_video.vhd holds it low for h_cnt 657..767 of line 257 = 111
// pixels of 12 MHz = 27.75 T of the 3 MHz CPU.
#define INT_END_PROFI_DS80 28
#define INT_START_SCORPION 0
#define INT_END_SCORPION 36   // Yellow PCB: libspectrum's 36 T (the board's RC pulse has no measured figure)
// Turbo+ / Green PCB (and GMX, 1024, ProfROM, which take its frame): the INT is a
// digital pulse of a fixed 9 us (maker's article, zxlab.ucoz.ru "Плата Scorpion ZS-256
// Turbo+") = 31.5 T at 3.5 MHz; ZXMAK2 UlaScorpionGreen and xpeccy-plus both use 32.
// Under turbo CPU::updateStatesInFrame doubles it (IntEnd <<= m): 64 ≈ the 63 T a
// 9 us pulse spans at 7 MHz.
#define INT_END_SCORPION_GR 32



/// TODO:
#define IRAM_ATTR

// Scorpion Yellow-PCB even-M1: the board holds /WAIT so every M1 cycle fetching
// from 0x4000+ starts on an even T-state (ZXMAK2 UlaScorpionYellow busRDM1,
// Unreal evenM1_C0=0xC0, MAME is_m1_even — the Green/Turbo+ boards dropped it).
// Set in CPU::reset; the fetch paths do NOT test it: Scorpion::m1Phase() turns it
// into g_m1_wait below. (Before 2026-12-14 only fetchOpcode() tested it, and
// exec_nocheck's inline fetch — most of the frame — ran Yellow without even-M1,
// i.e. as the Green board.)
extern bool g_scorp_even_m1;
// M1 /WAIT alignment, the one byte both opcode-fetch paths test: 0 = off, else an
// M1 from 0x4000+ waits one T when (T1 & 1) == value - 1. Composed by
// CPU::m1WaitRecalc (CPU.cpp) from the machines' own phases: Leningrad's g_len_m1,
// Scorpion::m1Phase().
extern uint8_t g_m1_wait;
// Leningrad-1 / -2 (machines/Leningrad.h), all derived in Leningrad::apply() from
// CPU::reset and CPU::updateStatesInFrame, zero on every other machine:
//  g_len_m1 / g_len_rd — /WAIT alignment of an opcode fetch / a data read from RAM
//      (0x4000+): one extra T when (T1 & 1) == value - 1;
//  g_len_fe — OUT to an ODD port also clocks the #FE latch (1 = any odd port,
//      2 = odd ports with A5 = 0);
//  g_len_kemp_hi — OR-ed into a Kempston read (L1: D5-D7 float high);
//  g_len_kbmask — AND-ed into a keyboard read (L2: D5 and D7 are grounded);
//  g_len_wrap — the bottom border lies past the frame end (VIDEO::EndFrame).
extern uint8_t g_len_m1, g_len_rd, g_len_fe, g_len_kemp_hi, g_len_kbmask;
// Quorum (machines/Quorum.h): 0 = none, 1 = Quorum 64, 2 = Quorum 128, 3 = Quorum 128+.
// Set by Quorum::reset (CPU::reset); gates one early port dispatch and the DOS trap.
extern uint8_t g_quorum;
// PK Hobbit (machines/Hobbit.h): bit 0 = the machine, bit 1 = its DOS flip-flop is up.
// Set by Hobbit::reset (CPU::reset) and Hobbit's remap.
extern uint8_t g_hobbit;
extern bool g_len_wrap;
// A GMX romset live (isScorpGmxRomset) — set in CPU::reset, gates the GMX port
// family, the 2 MB page composition and the ProfROM plane arithmetic.
extern bool g_scorp_gmx;
// See CPU.cpp: a Timex machine decodes #FF on the low byte alone.
extern bool g_timex_machine;
// Scorpion ZS-1024 (R_SCORP_1024): 1FFD D6,D7 extend the 0xC000 page to 64 pages
// (1 MB) — page = D7D6<<4 | D4<<3 | 7FFD 0-2 (MAME scorpion_update_memory, ZXMAK2
// MemoryScorpionProfRom1024 GetRamPage). Green/Turbo+ timing, no even-M1.
extern bool g_scorp_1024;
// Scorpion Turbo+ speed toggle: the machine switches its own clock when the guest
// READS a port — #1FFD-shaped -> 3.5 MHz, #7FFD-shaped -> 7 MHz (MAME scorpiontb).
// Every romset but the Yellow PCB has it; MAME puts the two read handlers in
// scorpiontb_state, and plain scorpion_state (our R_SCORP) does not inherit them.
extern bool g_scorp_turbo_plus;
// Scorpion ProfROM romset live (R_SCORP_PROF): 4 ROM planes x 4 banks with the
// plane picked by the legacy 0x0100-0x010F M1 tap (ZXMAK2 MemoryScorpionProfRom
// BusProfRomGate), ZS-1024 paging, Green/Turbo+ timing, no even-M1. Set in
// CPU::reset only, like the others.
extern bool g_scorp_prof;
// Either banked-ROM Scorpion romset (GMX or plain ProfROM): romInUse carries a
// ProfROM plane in bits 2+, so every place that composes or masks a Scorpion ROM
// bank has to know. What stays GMX-specific is the GMX hardware itself (the port
// family, #1FFD D2, 2 MB paging, 640x200).
extern bool g_scorp_banked;
// GMX ProfROM 0x0100-0x010F read tap armed (service bank mapped at 0x0000, ROM
// visible). Recomputed by Ports::scorpionRomUpdate/check_trdos — one almost-
// always-false global test on the peek8/fetchOpcode hot paths.
extern bool g_gmx_tap;
// Nemo KAY romset live (isKayRomset): 0 = not a KAY, else which board — 2 = KAY256
// (+1FFD D4), 3 = KAY1024 (+1FFD D7 and 7FFD D7), 4 = ZXM-Phoenix (2 MB,
// Unreal MM_PHOENIX page order, 1FFD D1 = service page, no turbo line). Gates the KAY #1FFD decode, its ROM select (1FFD D3 XORs
// the DOS bit), the page bits and the 1FFD D2 turbo-off line (Ports.cpp).
extern uint8_t g_scorp_kay;
// ScorpEvo romset live (R_SCORP_EVO): the ZX-Evo Scorpion configuration — the
// ProfROM machine on the Pentagon raster with the board's Gluk clock on #DFF7/#BFF7.
extern bool g_scorp_evo;

class CPU
{
public:
    static void step();

    // call this for executing a frame's worth of instructions
    static void loop();
    static void loopRzx(uint64_t loopT0);   // RZX playback frame (Rzx.h)
    static void loopSpec256(uint64_t loopT0);   // Spec256 frame (Spec256.h), flash
    static void flashFrameTail(uint64_t loopT0);   // EndFrame + FDD + frame wrap of the two loops above

    static void updateStatesInFrame();

    // call this for resetting the CPU
    static void reset();

    // Flush screen
    static void FlushOnHalt();
    static void FlushOnHaltTo(uint32_t stEnd); // explicit target (TS-Conf sliced loop)
    static void haltAdvanceTo(uint32_t stEnd); // HALT sleep, video walked per line (TS-Conf Stage D)
    static void tsFrameLoop(uint64_t loop_t0, bool pbbp, int nbp, uint32_t zifi_pump_due); // TS-Conf frame, in the .tsovl window (CPU.cpp)
    static void nextFrameLoop(uint64_t loop_t0, bool pbbp, int nbp, uint32_t zifi_pump_due);
    static void epFrameLoop(uint64_t loop_t0, bool pbbp, int nbp);  // Enterprise frame (flash, CPU.cpp)
#if LYNX_ROM
    static void lynxFrameLoop(uint64_t loop_t0, bool pbbp, int nbp); // Camputers Lynx frame (flash, CPU.cpp)
#endif
#if ELEMENT_ZX
    static void elmEintFrameLoop(uint64_t loop_t0, bool pbbp, int nbp); // eLeMeNt ZX frame with eINT on (flash, CPU.cpp)
#endif
    static void samFrameLoop(uint64_t loop_t0, bool pbbp, int nbp, uint32_t zifi_pump_due); // SAM Coupe frame (flash, CPU.cpp) // Next frame rest, in the .nxovl window (CPU.cpp)
    template <bool NEXT> static void frameRest(uint64_t loop_t0, bool pbbp, int nbp, uint32_t zifi_pump_due);

    // CPU Tstates elapsed in current frame
    static uint32_t tstates;

    static int32_t prev_tstates;
    static uint32_t tstates_diff;

    // CPU Tstates elapsed since reset
    static uint64_t global_tstates;

    // CPU Tstates in frame
    static uint32_t statesInFrame;
    static uint32_t tstates_frame;  // tstates at end of last frame (before reset)
    static uint32_t tstates_active; // tstates of real code (excluding HALT idle)

    // Late timing
    static uint8_t latetiming;

    // INT signal lenght
    static int32_t IntStart;
    static int32_t IntEnd;

    // CPU Tstates in frame - IntEnd
    static uint32_t stFrame;

    static bool portBasedBP;

    static bool paused;
};

#endif // CPU_h
