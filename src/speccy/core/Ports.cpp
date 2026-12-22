/*

ESPectrum, a Sinclair ZX Spectrum emulator for Espressif ESP32 SoC

Copyright (c) 2023, 2024 Víctor Iborra [Eremus] and 2023 David Crespo
[dcrespo3d] https://github.com/EremusOne/ZX-ESPectrum-IDF

Based on ZX-ESPectrum-Wiimote
Copyright (c) 2020, 2022 David Crespo [dcrespo3d]
https://github.com/dcrespo3d/ZX-ESPectrum-Wiimote

Based on previous work by Ramón Martinez and Jorge Fuertes
https://github.com/rampa069/ZX-ESPectruma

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
To Contact the dev team you can write to zxespectrum@gmail.com or
visit https://zxespectrum.speccy.org/contacto

*/

#include "speccy/machines/Sam/Sam.h"
#include "speccy/machines/Enterprise/Ep.h"
#include "speccy/machines/Lynx/Lynx.h"
#include "Ports.h"
#include "hardware/structs/timer.h"
#if PERF_TRACE
uint32_t g_brd_first_t = 0, g_brd_min = 0xFFFFFFFF, g_brd_max = 0, g_brd_delta = 0;
uint32_t g_halt_t = 0; bool g_halt_set = false;
bool g_brd_first_set = false;
#endif
#include "speccy/devices/sound/AySound.h"
#include "speccy/devices/sound/OpnFm.h"
#include "speccy/devices/sound/OplFm.h"
#include "speccy/devices/sound/OpllFm.h"
#include "speccy/devices/sound/MoonPcm.h"
#include "speccy/devices/sound/PiMusica.h"
#include "speccy/devices/sound/SnSound.h"
#include "speccy/devices/sound/SAASound.h"
#include "speccy/z80/CPU.h"
#include "app/Config.h"
#include "app/ESPectrum.h"
#include "ui/LEDIndicators.h"
#include "MemESP.h"
#include "speccy/machines/Alf.h"
#include "speccy/devices/tape/Tape.h"
#include "speccy/video/Video.h"
#include "app/PerfScope.h"
#include "speccy/z80/z80.h"
#include "drivers/sound/pwm_audio.h"
#include "roms.h"
#include "speccy/devices/disk/wd1793.h"
#include "app/Debug.h"

#include "ui/OSDMain.h"

#include "drivers/graphics/graphics.h"
extern "C" const uint32_t profi_default_palette16[16];

#include "speccy/devices/sound/Midi.h"
#include "speccy/devices/Z80DMA.h"
#include "speccy/devices/gs/GS.h"
#include "speccy/machines/TsConf/TsConf.h"
#include "speccy/machines/Timex.h"
#include "speccy/devices/storage/DivMMC.h"
#include "speccy/devices/storage/IDE.h"
#include "speccy/machines/Plus3/Plus3eIde.h"
#include "speccy/devices/storage/DivideIde.h"
#include "speccy/devices/zifi/ZiFi.h"
#include "speccy/machines/Element/Element.h"
#include "speccy/devices/storage/RTC.h"
#include "speccy/devices/storage/Nvram24.h"
#include "speccy/devices/disk/MB02.h"
#include "speccy/devices/disk/PlusD.h"
#include "speccy/devices/Multiface.h"
#include "speccy/devices/disk/If1.h"
#include "speccy/machines/Plus3/Plus3Fdc.h"
#include "speccy/machines/Next/NextReg.h"
#include "speccy/machines/Next/NextVideo.h"
#include "speccy/machines/Next/NextPorts.h"
#include "hardware/gpio.h"
#include "drivers/sdcard/sdcard.h"
#include "speccy/machines/Atm.h"
#include "speccy/machines/Quorum.h"   // Quorum early port dispatch
#include "speccy/machines/Hobbit.h"   // PK Hobbit early port dispatch
#include "speccy/machines/EvoBase.h"
#include "speccy/machines/Scorpion.h"
#include "speccy/machines/Pentagon.h"
#include "speccy/machines/Plus3/Plus3.h"
#include "speccy/machines/Byte.h"
#include "speccy/machines/Profi/Profi.h"

// Spectrum Next: a port #FF write with NR 0x82 bit 0 clear. zxnext.vhd drops
// it (port_ff_wr needs port_ff_io_en) and TBBLUE.FW v1.44 clears that bit for
// every 48K/128K/+3/Pentagon personality, the TC2048 one included — so on the
// board no Timex program can switch a screen mode. DELIBERATE DEVIATION (owner,
// 2026-10-08): the write is applied anyway. Logged once per boot.
__attribute__((noinline)) static void nextPortFFOverride(uint8_t v) {
  static bool said = false;
  if (!said) {
    said = true;
    Debug::log("[NEXT] OUT #FF,%02X with port FF disabled (NR 82h=%02X): applied anyway (Timex deviation)",
               v, NextReg::reg[0x82]);
  }
  NextReg::writePortFF(v);
}

// Set to 1 to trace every 0x7FFD / 0xDFFD paging-port write (Profi debugging).
// Off by default — these fire thousands of times during DS80/CP/M init.
#ifndef PROFI_PORT_TRACE
#define PROFI_PORT_TRACE 0
#endif

#include "app/Col16Trace.h"
#ifndef MC7FFD_TRACE
#define MC7FFD_TRACE 0
#endif
#ifndef TSFM_TRACE
#define TSFM_TRACE 0
#endif
#if TSFM_TRACE
// TSFM budget probe (TheLink tunnel stutter, 2026-08-14). At 3.5 MHz the
// tunnel frame leaves ~11.4k T after delay+copy, all of it for the music
// call — and the log showed ~25% of INTs landing while the ZX still waits in
// the post-music handshake. This measures WHERE the music's guest-T goes:
//   stRd      — YM2203 status reads (IN #FFFD in ready-poll mode) per window
//   wr        — #FFFD/#BFFD writes per window
//   lastT     — latest FM-port access tstate seen in any frame of the window
//               (how deep into the frame the player runs; frame = 71680 at 3.5)
//   late      — frames whose last FM access came past tstates 68000
//   maxStRd/fr— longest status-poll burst in one frame (timer-flag spinning?)
// Frames are detected by tstates wrap between FM accesses, so only frames
// with FM traffic are counted — rates are per counted frame.
static uint32_t tsfm_st_rd = 0, tsfm_wr = 0;
static uint16_t tsfm_frames = 0, tsfm_late = 0;
static uint32_t tsfm_max_t = 0, tsfm_frame_last = 0, tsfm_prev_ts = 0;
static uint16_t tsfm_frame_strd = 0, tsfm_max_strd = 0;
static void tsfmProbe(bool status_read) {
  uint32_t ts = CPU::tstates;
  if (ts < tsfm_prev_ts) {   // frame boundary passed since the last FM access
    tsfm_frames++;
    if (tsfm_frame_last > 68000) tsfm_late++;
    if (tsfm_frame_strd > tsfm_max_strd) tsfm_max_strd = tsfm_frame_strd;
    if (tsfm_frame_last > tsfm_max_t) tsfm_max_t = tsfm_frame_last;
    tsfm_frame_strd = 0; tsfm_frame_last = 0;
    if (tsfm_frames >= 100) {
      Debug::log("TSFM: fr=%u stRd=%lu wr=%lu lastT=%lu late(>68k)=%u maxStRd/fr=%u",
                 tsfm_frames, (unsigned long)tsfm_st_rd, (unsigned long)tsfm_wr,
                 (unsigned long)tsfm_max_t, tsfm_late, tsfm_max_strd);
      tsfm_frames = 0; tsfm_late = 0; tsfm_st_rd = 0; tsfm_wr = 0;
      tsfm_max_t = 0; tsfm_max_strd = 0;
    }
  }
  tsfm_prev_ts = ts;
  if (status_read) { tsfm_st_rd++; tsfm_frame_strd++; } else tsfm_wr++;
  tsfm_frame_last = ts;
}
#endif
#if MC7FFD_TRACE
// One-shot capture of #7FFD write times, for beam-raced multicolor diagnosis
// (TheLink tunnel, 2026-08-14: 1-scanline attr stripes in column 0 of rows
// 19-23). The tunnel's ZX side is phase-locked to the beam: HALT on INT, a
// 17,285 T delay loop, then 24 iterations of exactly 1792 T (one attr row of
// beam time), each flipping the displayed screen 4x via OUT (C),A to #7FFD
// with every flip designed to land in a horizontal border — the second flip
// of each iteration falls on the 17920 + 1792*i grid exactly (= start of
// machine line 80+8i on the Pentagon it was tuned for). This trace measures
// where OUR core puts those flips: the offset of flip #2 from the 17920 grid
// is the phase error vs TS_SCREEN_PENTAGON, and the spacing between flips is
// the actual per-block cost in this core (design: 437/429/452/452+22).
//
// Arms itself on the multicolor signature — >= 90 paging writes in one frame
// (the tunnel does 96: 4 per attr row) — then records the next ~200 writes
// with their frame-relative tstate and dumps once per boot. A frame boundary
// shows up in the dump as tstates decreasing.
static uint32_t mc_tr_t[200];
static uint8_t  mc_tr_d[200];
static uint16_t mc_tr_n = 0;
static uint16_t mc_frame_writes = 0;
static uint32_t mc_prev_ts = 0;
static uint8_t  mc_state = 0;      // 0=watching 1=recording 2=cooldown
static uint16_t mc_cool = 0;       // frames left in cooldown
static uint16_t mc_dump_no = 0;
static void mc7ffdTrace(uint8_t data) {
  uint32_t ts = CPU::tstates;
  bool new_frame = ts < mc_prev_ts;
  mc_prev_ts = ts;
  if (mc_state == 2) {             // cooldown between captures (~5 s), then re-arm
    if (new_frame && --mc_cool == 0) { mc_state = 0; mc_frame_writes = 0; }
    return;
  }
  if (mc_state == 0) {
    if (new_frame) {
      if (mc_frame_writes >= 90) {
        mc_state = 1;
        mc_tr_n = 0;
        Debug::log("MC7FFD: armed #%u (%u writes/frame)", mc_dump_no, mc_frame_writes);
      }
      mc_frame_writes = 0;
    }
    mc_frame_writes++;
    if (mc_state == 0) return;
  }
  mc_tr_t[mc_tr_n] = ts;
  mc_tr_d[mc_tr_n] = data;
  if (++mc_tr_n < 200) return;
  mc_state = 2;
  mc_cool = 250;
  Debug::log("MC7FFD: dump #%u tsScreen=%d tsLine=%d frame=%u IntEnd=%ld",
             mc_dump_no++, VIDEO::tStatesScreen, (int)VIDEO::tStatesPerLine,
             (unsigned)CPU::statesInFrame, (long)CPU::IntEnd);
  for (int i = 0; i < 200; i += 8) {
    Debug::log("MC7FFD: %lu/%02X %lu/%02X %lu/%02X %lu/%02X %lu/%02X %lu/%02X %lu/%02X %lu/%02X",
               (unsigned long)mc_tr_t[i],   mc_tr_d[i],
               (unsigned long)mc_tr_t[i+1], mc_tr_d[i+1],
               (unsigned long)mc_tr_t[i+2], mc_tr_d[i+2],
               (unsigned long)mc_tr_t[i+3], mc_tr_d[i+3],
               (unsigned long)mc_tr_t[i+4], mc_tr_d[i+4],
               (unsigned long)mc_tr_t[i+5], mc_tr_d[i+5],
               (unsigned long)mc_tr_t[i+6], mc_tr_d[i+6],
               (unsigned long)mc_tr_t[i+7], mc_tr_d[i+7]);
  }
}
#endif

// Helper so MemESP.h writebyte() can read the Z80 PC without pulling
// in Z80_JLS/z80.h (which would create circular include chains via MemESP.h).
// Unconditional (not just under PROFI_PORT_TRACE) — the #0100 write trace
// below also needs it, independently of the DS80 display-write trace.
uint16_t _ds80_dbg_get_pc(void) { return Z80::getRegPC(); }

// TurboSound chip decode for an AY port access: the NedoPC latch (writing #FF /
// #FE to #FFFD) is the ONLY chip select. An earlier build additionally routed any
// A8=0 access to chip 1 ("old TS" #FEFD/#BEFD address scheme) — that broke real
// single-AY software, which relies on the Pentagon's partial decode (A15=1, A1=0,
// A8 is DON'T CARE): players hitting the AY through A8=0 aliases had their
// select/data stream split across the two chips (per-chip register latches went
// out of step → silence or garbage). Symptom on hw (2026-07-27): demos on ONE
// TRD played or stayed mute depending on which port alias their player used.
// Returns chip0 when the latched chip does not exist (chip1 is heap-allocated by
// TurboSubsys and may lag a Config change, or have failed on OOM).
static inline AySound* ayChipFor(uint16_t /*address*/) {
  AySound* ch = chips[AySound::selected_chip];
  return ch ? ch : chips[0];
}

// One #FFFD/#BFFD access, both halves of the latched YM2203. The FM half keeps
// its own register-number latch (OpnFm::writeAddr) instead of reading AySound's:
// ayChipFor() falls back to chip0 when chip1 does not exist, which is right for
// the AY side but would put every chip-1 FM write on chip 0. opnfm[] is null
// unless TsfmSubsys is up, so this costs one null test while TSFM is off.
// `genSample` is false only on the DMA path, which has never caught the mixer up.
static inline void ayPortWrite(uint16_t address, uint8_t data, bool genSample) {
#if TSFM_TRACE
  tsfmProbe(false);
#endif
  AySound* chip = ayChipFor(address);
  OpnFm*   fm   = opnfm[AySound::selected_chip];
  if ((address & 0x4000) != 0) {
    if (chip) chip->selectRegister(data);
    if (fm)   fm->writeAddr(data);
  } else {
    if (genSample && Tape::tapeStatus != TAPE_LOADING) ESPectrum::AYGetSample();
    if (chip) chip->setRegisterData(data);
    if (fm)   fm->writeData(data);
  }
}

// ── Timex TC2068: #F4 (SCLD horizontal MMU) and the AY-3-8912 on #F5/#F6 ──────
// Low-byte decode only, on both ports and in both directions: Fuse's periph table
// masks 0x00ff ({0x00ff,0x00f4} SCLD HSR, {0x00ff,0x00f5} AY address,
// {0x00ff,0x00f6} AY data) and MAME's ts2068_io mirrors 0xff00 over the same three.
// Cold flash code — these run on a port access, never per instruction. The #F5
// register-number latch lives in Timex::ayReg so a machine reset clears it with the
// rest of the SCLD state.

// The two built-in joysticks are read through AY port A (register 14), active LOW,
// with A8 selecting joystick 1 and A9 joystick 2 (Fuse tc2068_ay_dataport_read).
// Bit layout is the Timex one, NOT Kempston's: up/down/left/right/fire =
// 0x01/0x02/0x04/0x08/0x80 (Fuse joystick.c timex_mask).
// DELIBERATE SIMPLIFICATION: the bits are re-mapped from the Kempston byte the
// input layer already maintains, so the machine's joysticks work when the user has
// picked Kempston in Options and read as "unplugged" (0xFF) otherwise. Joystick 2
// is always idle — there is one pad mapping in this firmware.
static inline uint8_t tc2068JoyBits(uint8_t which) {
    if (which != 0 || Config::joystick != JOY_KEMPSTON) return 0;
    const uint8_t k = Ports::port[Config::kempstonPort];   // 0=right 1=left 2=down 3=up 4=fire
    uint8_t v = 0;
    if (k & 0x08) v |= 0x01;   // up
    if (k & 0x04) v |= 0x02;   // down
    if (k & 0x02) v |= 0x04;   // left
    if (k & 0x01) v |= 0x08;   // right
    if (k & 0x10) v |= 0x80;   // fire
    return v;
}

#if TIMEX_PORT_TRACE
// Every SCLD/AY access with the PC that made it. The ROM's own bank switcher builds
// each new #F4 value out of a READ-BACK of #F4 and #FF (EX-ROM 0x64BE-0x64F4), so
// the only way to see a paging fault is the two registers side by side with the PC.
// Runs of the same (port, direction, value, pc) are collapsed — the key scan polls
// #FE and the dispatcher polls #F4 in tight loops, and an uncollapsed log floods the
// UART and drowns the one line that matters (the GMX trace lesson).
static void timexTrace(char dir, uint8_t port, uint8_t val) {
    static uint32_t budget = 800;
    static uint32_t key_last = 0xFFFFFFFF, runs = 0;
    if (!budget) return;
    const uint16_t pc = Z80::getRegPC();
    const uint32_t key = ((uint32_t)dir << 24) | ((uint32_t)port << 16) | ((uint32_t)val << 8) | (pc & 0xFF);
    if (key == key_last) { runs++; return; }
    if (runs) { Debug::log("[TMX]   ... x%u", (unsigned)runs); runs = 0; }
    key_last = key;
    budget--;
    Debug::log("[TMX] %c %02X=%02X pc=%04X hsr=%02X dec=%02X ex=%d mmu=%d",
               dir, port, val, pc, (unsigned)Timex::hsr,
               (unsigned)VIDEO::timex_port_ff, (int)Timex::exromSel,
               (unsigned)g_timex_mmu);
}
#define TMX_TRACE(d, p, v) timexTrace(d, p, v)
#else
#define TMX_TRACE(d, p, v) do {} while (0)
#endif

// Returns true when the access belonged to one of the three ports.
static bool tc2068PortRead(uint16_t address, uint8_t* out) {
    switch (address & 0xFF) {
    case 0xF4:                                   // HSR read-back
        *out = Timex::hsr;
        TMX_TRACE('r', 0xF4, Timex::hsr);
        return true;
    case 0xF5:
    case 0xF6: {
        AySound* chip = chips[0];
        // Fuse returns 0xFF for register 14 on the ADDRESS port and only serves the
        // joysticks on the DATA port; the chip's own getRegisterData() already
        // implements the "port A is an input → 0xFF" rule from mixer bit 6.
        uint8_t v = 0xFF;
        if (Timex::ayReg == 14) {
            if ((address & 0xFF) == 0xF6) {
                v = chip ? chip->getRegisterData() : 0xFF;
                if (address & 0x0100) v &= (uint8_t)~tc2068JoyBits(0);
                if (address & 0x0200) v &= (uint8_t)~tc2068JoyBits(1);
            }
        } else {
            v = chip ? chip->getRegisterData() : 0xFF;
        }
        LED::touchR(LED::AY);
        TMX_TRACE('r', (uint8_t)(address & 0xFF), v);
        *out = v;
        return true;
    }
    default:
        return false;
    }
}

static bool tc2068PortWrite(uint16_t address, uint8_t data) {
    switch (address & 0xFF) {
    case 0xF4:
        LED::touchW(LED::RAM);
        TMX_TRACE('w', 0xF4, data);
        Timex::writeHsr(data);
        return true;
    case 0xF5: {
        TMX_TRACE('w', 0xF5, data);
        Timex::ayReg = data;
        AySound* chip = chips[0];
        if (chip) chip->selectRegister(data);   // also ticks the external envelope clock
        LED::touchW(LED::AY);
        return true;
    }
    case 0xF6: {
        AySound* chip = chips[0];
        TMX_TRACE('w', 0xF6, data);
        if (Tape::tapeStatus != TAPE_LOADING) ESPectrum::AYGetSample();
        if (chip) chip->setRegisterData(data);
        LED::touchW(LED::AY);
        return true;
    }
    default:
        return false;
    }
}

#if PROFI_PORT_TRACE
// Pointers to the CURRENT display pages (updated whenever profi_clrmem/grmem change).
// writebyte() compares ramCurrent[slot] against these to detect writes to display pages.
uint8_t* ds80_dbg_clrmem = nullptr;  // display color-attribute page (56 or 58)
uint8_t* ds80_dbg_grmem  = nullptr;  // display pixel page (4 or 6)
int      ds80_dbg_wr_cnt = 0;        // reset each frame so we always capture first write
#endif

#if FDD_PORT_TRACE
// Watchdog for the DS80/CP/M paging hang investigated 2026-07-08/09: DFFD/7FFD
// writes cycling forever among a small handful of PCs, with no manual dump
// timing possible (the freeze point isn't predictable enough to catch by hand).
// Call from every DFFD/7FFD write. Tracks the last few DISTINCT write-site PCs;
// once we've gone a long stretch without seeing a genuinely NEW one, we're
// stuck cycling — dump full registers once (not spamming) so the next repro
// self-documents without a manual debug-dump.
void checkPagingStuck(uint16_t pc) {
  static uint16_t recentPC[8] = {0};
  static uint8_t recentCount = 0;
  static uint32_t stuckRun = 0;
  static bool alreadyLogged = false;
  for (uint8_t i = 0; i < recentCount; i++) {
    if (recentPC[i] == pc) {
      stuckRun++;
      if (stuckRun == 4000 && !alreadyLogged) {
        alreadyLogged = true;
        Debug::log("[STUCK-PAGING] %lu paging writes cycling among {%04X %04X %04X %04X %04X %04X %04X %04X} romInUse=%d",
                   (unsigned long)stuckRun, recentPC[0], recentPC[1], recentPC[2], recentPC[3],
                   recentPC[4], recentPC[5], recentPC[6], recentPC[7], MemESP::romInUse);
        Debug::log("[STUCK-PAGING] AF=%04X BC=%04X DE=%04X HL=%04X AF'=%04X BC'=%04X DE'=%04X HL'=%04X",
                   Z80::getRegAF(), Z80::getRegBC(), Z80::getRegDE(), Z80::getRegHL(),
                   Z80::getRegAFx(), Z80::getRegBCx(), Z80::getRegDEx(), Z80::getRegHLx());
        Debug::log("[STUCK-PAGING] IX=%04X IY=%04X SP=%04X PC=%04X",
                   Z80::getRegIX(), Z80::getRegIY(), Z80::getRegSP(), Z80::getRegPC());
      }
      return;
    }
  }
  // Genuinely new PC — the cycle just grew (or broke); reset the streak.
  if (recentCount < 8) {
    recentPC[recentCount++] = pc;
  } else {
    for (uint8_t i = 0; i < 7; i++) recentPC[i] = recentPC[i + 1];
    recentPC[7] = pc;
  }
  stuckRun = 0;
  alreadyLogged = false;
}
#endif

// Per-frame port-call counters — read and reset in VIDEO::EndFrame diagnostic.
uint32_t Ports::port7ffd_cnt  = 0;
uint32_t Ports::portdffd_cnt  = 0;
volatile uint32_t Ports::fdd_ports_us = 0;
volatile uint32_t Ports::fdd_ports_calls = 0;  // stepping calls (µs/call = us/calls)
volatile uint32_t Ports::fdd_ports_max = 0;    // longest single stepping call, µs

// IDE_PORT_TRACE (PROFI IDE/HDD port tracing) is defined by CMake (default 0).
// Undefined → 0 in #if, so no fallback #define is needed here.

// Place hot port functions in SRAM instead of XIP flash
#undef IRAM_ATTR
#define IRAM_ATTR __not_in_flash("ports")

#pragma GCC optimize("O3")

// Values calculated for BEEPER, EAR, MIC bit mask (values 0-7)
// Taken from FPGA values suggested by Rampa
//   0: ula <= 8'h00;
//   1: ula <= 8'h24;
//   2: ula <= 8'h40;
//   3: ula <= 8'h64;
//   4: ula <= 8'hB8;
//   5: ula <= 8'hC0;
//   6: ula <= 8'hF8;
//   7: ula <= 8'hFF;
// and adjusted for BEEPER_MAX_VOLUME = 97
uint8_t Ports::speaker_values[8] = {0, 19, 34, 53, 97, 101, 130, 134};
uint8_t Ports::port[128];
uint8_t Ports::extPort[8] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
uint8_t Ports::port254 = 0;
void Ports::resetBorderLatch() { port254 = 0; }
uint8_t Ports::sndriveLatch[6] = {0, 0, 0, 0, 0, 0};
uint8_t Ports::sndriveUsed = 0;
uint8_t Ports::portAFF7 = 0;
uint8_t Ports::portDFFD = 0;
uint8_t Ports::port1FFD = 0;
uint8_t Ports::portEFF7 = 0;
uint8_t Ports::gmxPort00 = 0;
uint8_t Ports::gmxPort78FD = 0;
uint8_t Ports::gmxPort7EFD = 0;
uint8_t Ports::gmxScrollLo = 0;
uint8_t Ports::gmxScrollHi = 0;
uint8_t Ports::gmxPlane = 0;
uint8_t Ports::gmxMagicShift = 0;
uint8_t Ports::portDFFDgmx = 0;
// Defined next to the SMUC handlers below; the hot paths test it first.
static inline bool smucActive();
#if SMUC_TRACE
void smucTraceGated(bool wr, uint16_t address, uint8_t v);
#endif

uint8_t Ports::smucSys = 0;
uint8_t Ports::smucFdd = 0;
uint8_t Ports::port008B = 0;
uint8_t Ports::port018B = 0;
uint8_t Ports::port028B = 0;
uint8_t Ports::serialMouseCtl = 0;
uint8_t Ports::serialMouseIntEn = 0;

Ports::PIT8253Channel Ports::pitChannels[3] = {};

uint8_t (*Ports::getFloatBusData)() = &Ports::getFloatBusData48;

#if SND_PORT_TRACE
uint32_t Ports::sndTraceWr[256];
uint32_t Ports::sndTraceRd[256];
uint8_t  Ports::sndTraceLastVal[256];
// Not IRAM: called once per ~5 s from the main loop. Prints every port (by low
// address byte) touched since the previous dump, then clears the histograms.
void Ports::sndTraceDump() {
    char buf[512];
    int pos = snprintf(buf, sizeof(buf), "SNDTRC bank=%d rom=%d DFFD=%02X W:",
                       (int)MemESP::bankLatch, (int)MemESP::romLatch, portDFFD);
    for (int p = 0; p < 256; p++) {
        if (!sndTraceWr[p]) continue;
        pos += snprintf(buf + pos, sizeof(buf) - pos, " %02X=%lu(%02X)",
                        p, (unsigned long)sndTraceWr[p], sndTraceLastVal[p]);
        sndTraceWr[p] = 0;
        if (pos > (int)sizeof(buf) - 16) break;
    }
    Debug::log("%s\n", buf);
    pos = snprintf(buf, sizeof(buf), "SNDTRC R:");
    for (int p = 0; p < 256; p++) {
        if (!sndTraceRd[p]) continue;
        pos += snprintf(buf + pos, sizeof(buf) - pos, " %02X=%lu",
                        p, (unsigned long)sndTraceRd[p]);
        sndTraceRd[p] = 0;
        if (pos > (int)sizeof(buf) - 16) break;
    }
    Debug::log("%s\n", buf);
}
#endif

IRAM_ATTR uint8_t Ports::getFloatBusData48() {

  unsigned int currentTstates = CPU::tstates;

  unsigned int line = (currentTstates / 224) - 64;
  if (line >= 192) {
#if HALT2INT_TRACE
    Debug::log("[FLOAT] ts=%u line=%d(off) -> 0xFF (lt=%u IntEnd=%d)",
               currentTstates, (int)line, (unsigned)CPU::latetiming, (int)CPU::IntEnd);
#endif
    return 0xFF;
  }

  unsigned char halfpix = (currentTstates % 224) - 3;
  if ((halfpix >= 125) || (halfpix & 0x04)) {
#if HALT2INT_TRACE
    Debug::log("[FLOAT] ts=%u line=%u halfpix=%u -> 0xFF (lt=%u)",
               currentTstates, line, (unsigned)halfpix, (unsigned)CPU::latetiming);
#endif
    return 0xFF;
  }

  int hpoffset = (halfpix >> 2) + ((halfpix >> 1) & 0x01);

  uint8_t fbdata = (halfpix & 0x01)
                       ? VIDEO::grmem[VIDEO::offAtt[line] + hpoffset]
                       : VIDEO::grmem[VIDEO::offBmp[line] + hpoffset];
#if HALT2INT_TRACE
  Debug::log("[FLOAT] ts=%u line=%u halfpix=%u hpoff=%d %s byte=%02X (lt=%u)",
             currentTstates, line, (unsigned)halfpix, hpoffset,
             (halfpix & 0x01) ? "ATT" : "BMP", fbdata, (unsigned)CPU::latetiming);
#endif
  return fbdata;
}

// Scorpion's #FF floating bus is ATTRIBUTE-dominant — it does NOT alternate
// bitmap/attribute on odd/even T-states the way the genuine 48K ULA does. The
// "ТЕСТ SCORPION 1992" port-FF diagnostic proves it: it fills attribute row 23
// (0x5AE0..0x5AFF) with 0x55/0xAA, then does two IN A,(#FF) reads *15 T-states
// apart* (odd spacing: IN=11T + LD E,A=4T) and requires BOTH to read back that
// value. Under a per-T bitmap/attribute alternation an odd gap always flips the
// parity — one read sees the attribute (0x55), the next sees the bitmap (0x00)
// — so the two can never be equal and the test can never pass. Returning the
// attribute byte across the whole readable window makes both reads land on the
// uniform 0x55/0xAA row. Timing skeleton (224 T/line, paper at T 14336, the
// #FF/no-data windows) is otherwise identical to the 48K function.
IRAM_ATTR uint8_t Ports::getFloatBusDataScorp() {
  unsigned int currentTstates = CPU::tstates;

  unsigned int line = (currentTstates / 224) - 64;
  if (line >= 192)
    return 0xFF;

  unsigned char halfpix = (currentTstates % 224) - 3;
  if ((halfpix >= 125) || (halfpix & 0x04))
    return 0xFF;

  int hpoffset = (halfpix >> 2) + ((halfpix >> 1) & 0x01);
  return VIDEO::grmem[VIDEO::offAtt[line] + hpoffset];
}

IRAM_ATTR uint8_t Ports::getFloatBusDataNone() { return 0xFF; }
IRAM_ATTR uint8_t Ports::getFloatBusDataNext() { return 0xFF; }

IRAM_ATTR uint8_t Ports::getFloatBusData128() {

  unsigned int currentTstates = CPU::tstates - 1;

  unsigned int line = (currentTstates / 228) - 63;
  if (line >= 192)
    return 0xFF;

  unsigned char halfpix = currentTstates % 228;
  if ((halfpix >= 128) || (halfpix & 0x04))
    return 0xFF;

  int hpoffset = (halfpix >> 2) + ((halfpix >> 1) & 0x01);
  ;

  if (halfpix & 0x01)
    return (VIDEO::grmem[VIDEO::offAtt[line] + hpoffset]);

  return (VIDEO::grmem[VIDEO::offBmp[line] + hpoffset]);
}

static uint32_t p_states;

IRAM_ATTR void Ports::FDDStep(bool force) {

  CPU::tstates_diff += p_states - CPU::prev_tstates;
  CPU::prev_tstates = p_states;

  // Fast exit: less than one WD step elapsed since the previous port access.
  // CP/M's SYS-status busy-wait polls run ~30-60 T per iteration
  // (< WD177XSTEPSTATES), and those callers pass force=true — but force only
  // means "step even without HLD/HLT"; with steps==0 rvmWD1793Step(0) is a
  // pure no-op (its whole body is the `for (;steps > 0;)` loop), so skipping
  // the call is semantics-identical for force too.  This removes ~2000 no-op
  // flash calls + time_us_64() pairs per frame during CP/M polling (measured
  // ports=7ms/frame → the dominant worst-frame cost after the strcmp fix).
  if (CPU::tstates_diff < WD177XSTEPSTATES)
    return;

  if (force ||
      ((ESPectrum::fdd.control & (kRVMWD177XHLD | kRVMWD177XHLT)) != 0)) {
    uint8_t pre_step_state = ESPectrum::fdd.stepState;
    uint32_t steps = CPU::tstates_diff / WD177XSTEPSTATES;
    uint64_t _t0 = time_us_64();
    rvmWD1793Step(&ESPectrum::fdd, steps); // FDD
    uint32_t _dt = (uint32_t)(time_us_64() - _t0);
    fdd_ports_us += _dt;
    fdd_ports_calls++;
    if (_dt > fdd_ports_max) fdd_ports_max = _dt;
    // One-shot trace of an anomalously slow single step call (rate-limited):
    // pins down WHAT is slow inside — state machine step vs something it calls.
    if (_dt > 300) {
      static uint64_t last_slow_log = 0;
      if (time_us_64() - last_slow_log > 1000000) {
        last_slow_log = time_us_64();
        Debug::log("[FDDSLOW] dt=%u steps=%u preSS=%u SS=%u st=%u cmd=%02X",
                   _dt, (unsigned)steps, pre_step_state,
                   ESPectrum::fdd.stepState, (unsigned)ESPectrum::fdd.state,
                   ESPectrum::fdd.command);
      }
    }
  }

  CPU::tstates_diff = CPU::tstates_diff % WD177XSTEPSTATES;
}

IRAM_ATTR static void FDDStep_MB02(bool force) {
  CPU::tstates_diff += p_states - CPU::prev_tstates;
  CPU::prev_tstates = p_states;
  if (CPU::tstates_diff < WD177XSTEPSTATES)   // same fast exit as FDDStep
    return;
  if (force ||
      ((ESPectrum::mb02_fdd.control & (kRVMWD177XHLD | kRVMWD177XHLT)) != 0))
    rvmWD1793Step(&ESPectrum::mb02_fdd, CPU::tstates_diff / WD177XSTEPSTATES);
  CPU::tstates_diff = CPU::tstates_diff % WD177XSTEPSTATES;
}

uint8_t nes_pad2_for_alf(void);
// Same at boot for the Timex DOCK cartridge: put back whatever was in the slot, so
// a TC2068 that was running a cartridge comes back running it. A missing SD file
// just leaves the slot empty (the machine then boots its own BASIC) — never hang.
void timexBindCart() {
    if (Config::dckCartPath.empty()) { Timex::ejectDck(); return; }
    if (Timex::dckMounted() && Timex::dckPath() == Config::dckCartPath) return;
    if (!Timex::mountDck(Config::dckCartPath)) Config::dckCartPath = "";
}
static uint8_t profi_fdc_busy = 0;
// Profi CP/M: detect DSKKE9A "CALL 0x40EA → JR 0x40D9" re-issue loop.
// When drive has no disk, successive OUT(0x1F) commands are issued at CPU
// speed via the re-issue loop. After a few re-issues we force-exit: walk
// the Z80 stack to find the original return address (non-0x40DE frame) and
// redirect execution there via EI+RET, avoiding stack overflow and crash.
int profi_nodisk_reissue_cnt = 0;   // also Profi::fdcNoDiskBreak
// Tracks whether the last Profi CP/M FDC command was issued via the shifted
// 0x83 port path (Dos5 5.30 driver) vs the standard 0x1F/0x3F path.
// Used to decide what IN A,(0x3F) returns: INTRQ/DRQ status (shifted scheme)
// vs track register (standard scheme). Set on CMD write via 0x83; cleared on
// CMD write via normal path (address & 0xE3 == 0x03).
static bool profi_shifted_fdc = false;

extern int ram_pages, butter_pages, psram_pages, swap_pages;

// Proxy for GS.cpp — that TU includes Z80_redcode.h which clashes with
// Z80_JLS/z80.h, so it can't query the host PC directly.
extern "C" uint16_t gs_host_z80_pc(void) { return Z80::getRegPC(); }
// Guest clock for the GS host-poll pacing (GS.cpp hostReadBB, RAM-resident in .gsovl):
// pointers in RAM so the read needs no call into this file's flash code per #BB poll
// (TheLink's dragon: ~72k reads/s, hw 2026-12-03 [BBT]).
extern "C" {
uint32_t* g_gs_host_tstates = &CPU::tstates;
uint32_t* g_gs_host_sif     = &CPU::statesInFrame;
uint8_t*  g_gs_host_mult    = &ESPectrum::multiplicator;
bool*     g_gs_host_maxsp   = &ESPectrum::maxSpeed;
int64_t*  g_gs_host_target  = &ESPectrum::target;
int64_t*  g_gs_host_t0      = &ESPectrum::ts_start;
}
#if HOST_BUILD
// Monotonic guest T-state count (does not wrap at the frame end) for the host's
// GS lockstep, plus the current clock multiplier.
extern "C" uint64_t gs_host_guest_t(uint8_t* mult) {
  *mult = ESPectrum::multiplicator;
  return CPU::global_tstates + CPU::tstates;
}
#endif
// Return address of whatever called the #BB poll loop. The PC alone is useless
// there — all three waits are three-byte loops and the host sits in one of them
// permanently — but the word on top of its stack names the routine, exactly as
// the memory dump did when 8758 identified FGETVTS.
extern "C" uint16_t gs_host_z80_ret(void) {
    uint16_t sp = Z80::getRegSP();
    return (uint16_t)(MemESP::readbyte(sp) | (MemESP::readbyte(sp + 1) << 8));
}
inline static size_t extendedZxRamPages() {
  if (Z80Ops::is1024)
    return 64;
  if (Z80Ops::is512)
    return 32;
  if (Z80Ops::isScorpion) {
    if (g_scorp_kay) return g_scorp_kay == 4 ? 128 : (g_scorp_kay == 3 ? 64 : 16);
    return g_scorp_gmx ? 128 : (g_scorp_1024 ? 64 : 16);
  }
  if (Z80Ops::is128 || Z80Ops::isP3 || (Z80Ops::isPentagon || Z80Ops::isProfi))
    return 8;   // the +3 has the same eight 16K banks as a 128K
  return 4;
}


// ── ZX Spectrum +3e (IDEDOS): the "simple 8-bit" IDE interface ─────────────────
// The port map and the evidence for it are in Plus3eIde.h, which the host test
// tools/plus3e_ide_test.cpp checks against the shipped ROM. Two notes belong here:
// the decode sits AHEAD of ZiFi in both directions because their #xxEF windows
// overlap (the NIC is forced off while a +3e runs, the same treatment Beta gets on
// the +3), and the interface is 8 bits wide, which is why IDE::eight_bit steps the
// data register two buffer bytes at a time and why IDEDOS images are half-sector.
static inline bool p3eIde(uint16_t address) {
    // IDE::portScheme, not the romset: the interface is a CARD (the ROM works
    // with none plugged in), so an explicit Off — and a scheme with no image
    // mounted, which is the same thing to the guest — has to silence it. This
    // gate used to test isPlus3e() alone, so neither did.
    return IDE::portScheme == IDE::PLUS3E && plus3eIdePort(address);
}
static inline uint8_t p3eIdeReg(uint16_t address) { return plus3eIdeReg(address); }

// ── DivIDE: the other IDE interface a +3e ROM can be built for ─────────────────
// Port map and evidence in DivideIde.h (Fuse peripherals/ide/divide.c). Gated on
// IDE::portScheme for the same reason as the +3e above — the card is a card, so an
// explicit Off, or a scheme with no image mounted, has to silence it.
//
// This decode runs FIRST, which is what settles its two collisions, exactly the way
// the full divIDE card behind esxDOS -> DivIDE settles them further down (there it is
// spelled `GS::enabled && !DivMMC::divide_mode`): General Sound's host ports #B3/#BB
// ARE divIDE's cyl-lo and device/head registers, and the Profi CP/M shifted FDC claims
// #A3 and #E3. Neither is reachable while the scheme is live — which is precisely why
// resolveConstraints ties the scheme to the romset built for it rather than offering a
// second, driverless divIDE on every machine.
static inline bool divIde(uint16_t address) {
    return IDE::portScheme == IDE::DIVIDE && divideIdePort(address);
}
static inline uint8_t divIdeReg(uint16_t address) { return divideIdeReg(address); }

#if IDE_PORT_TRACE >= 2
// The register conversation. It has to be LOW VOLUME or it destroys what it is
// meant to observe: the +3e's drive probe writes the sector-count register 256
// times and then scans up to 255 cylinders at five register writes each, which at
// one line per access is ~1300 lines. A capture of that (hw 2026-09-04) arrived
// with ~87% of its bytes dropped by the UART, mangled mid-line, and with the few
// lines that mattered — the IDENTIFY command, the sector reads — missing entirely,
// so nothing could be concluded from it. Three rules keep it readable:
//
//  * runs of accesses to the SAME register collapse into one line with a count and
//    the first/last value,
//  * the data register is only ever counted (256 accesses per sector), and the
//    count is the useful part: 256 says the 8-bit stride is right, 512 says it is
//    not,
//  * a read of a register that was just written is checked against what was
//    written, because that IS the probe's drive test — a mismatch is the answer,
//    and it is reported with both values instead of leaving them to be inferred
//    from a thousand lines.
//
// The Z80 PC names the ROM routine, which is what makes a capture readable:
//   0x2745 device select (inside the ready-wait at 0x2741)   0x24E0/0x24E5 the
//   sector-count write/read-back drive test   0x24F2 IDENTIFY   0x2501.. the
//   READ SECTORS set-up   0x268D the status poll (mask #C0, expect #40)
//   0x25C9 the 256 x INI burst
// One tracer for both machine-ROM IDE interfaces — the +3e's #xxEF window and the
// divIDE taskfile the "+3 (divIDE)" romset drives. They can never be live at the
// same time (one scheme, and each is tied to its own romset), so they share the
// run/burst state and only the tag changes.
static const char* p3e_tag = "+3e IDE";
static uint32_t p3e_data_rd = 0, p3e_data_wr = 0;
static uint8_t  p3e_wrote[8];          // last value written to each register
static bool     p3e_wr_valid[8];
static uint32_t p3e_rb_pairs = 0, p3e_rb_bad = 0;   // read-back pairs / mismatches
// A run is keyed on the REGISTER only. The drive test alternates write and read on
// the same register, so keying on the direction as well flushed on every single
// access — 512 lines for the one line this is meant to be.
static int      p3e_run_reg = -1;      // -1 = nothing pending
static uint32_t p3e_run_wr_n = 0, p3e_run_rd_n = 0;
static uint8_t  p3e_run_first = 0, p3e_run_last = 0;
static const char* const kP3eRegName[8] = {
    "data", "err/feat", "count", "sector", "cyl-lo", "cyl-hi", "dev/head", "cmd/stat"
};

static void p3eRunFlush() {
    if (p3e_run_reg < 0) return;
    const char* nm = kP3eRegName[p3e_run_reg];
    const uint32_t n = p3e_run_wr_n + p3e_run_rd_n;
    if (n == 1)
        Debug::log("[%s] %s %-8s %02X", p3e_tag, p3e_run_wr_n ? "WR" : "RD", nm, p3e_run_first);
    else
        Debug::log("[%s] %-8s wr=%lu rd=%lu %02X..%02X", p3e_tag, nm,
                   (unsigned long)p3e_run_wr_n, (unsigned long)p3e_run_rd_n,
                   p3e_run_first, p3e_run_last);
    p3e_run_reg = -1;
    p3e_run_wr_n = p3e_run_rd_n = 0;
}

static void p3eDataFlush() {
    if (!p3e_data_rd && !p3e_data_wr) return;
    p3eRunFlush();
    Debug::log("[%s] data burst rd=%lu wr=%lu", p3e_tag, (unsigned long)p3e_data_rd,
               (unsigned long)p3e_data_wr);
    p3e_data_rd = p3e_data_wr = 0;
}

// Called before the +3e trace goes quiet for a while, so a pending run/burst and the
// read-back tally reach the log instead of waiting for traffic that may never come.
static void p3eTraceIdle() {
    p3eDataFlush();
    p3eRunFlush();
    if (p3e_rb_pairs) {
        Debug::log("[%s] read-back: %lu pairs, %lu mismatched", p3e_tag,
                   (unsigned long)p3e_rb_pairs, (unsigned long)p3e_rb_bad);
        p3e_rb_pairs = p3e_rb_bad = 0;
    }
}

static void p3eTrace(uint16_t address, uint8_t reg, uint8_t val, bool write,
                     const char* tag = "+3e IDE") {
    p3e_tag = tag;
    if (reg == 0) {
        p3eRunFlush();
        if (write) p3e_data_wr++; else p3e_data_rd++;
        return;
    }
    p3eDataFlush();

    // The drive test is "write the sector-count register, read it straight back".
    // Verify it here: a silent mismatch is exactly the failure that makes the +3e
    // give up before it ever issues IDENTIFY. Only the task-file registers 2..6 read
    // back what was written — register 7 is command on write and status on read, and
    // register 1 is features on write and error on read, so pairing those two reports
    // a mismatch on every single access and drowns the real ones.
    const bool pairable = (reg >= 2 && reg <= 6);
    if (!pairable) p3e_wr_valid[reg] = false;
    if (!write && pairable && p3e_wr_valid[reg]) {
        p3e_rb_pairs++;
        if (val != p3e_wrote[reg]) {
            p3e_rb_bad++;
            if (p3e_rb_bad <= 4) {
                p3eRunFlush();
                Debug::log("[%s] READ-BACK MISMATCH %s wrote=%02X read=%02X pc=%04X", p3e_tag,
                           kP3eRegName[reg], p3e_wrote[reg], val, Z80::getRegPC());
                return;
            }
        }
    }
    if (write && pairable) { p3e_wrote[reg] = val; p3e_wr_valid[reg] = true; }
    else                   { p3e_wr_valid[reg] = false; }   // a read consumes the pairing

    if (p3e_run_reg != reg) {
        p3eRunFlush();
        p3e_run_reg = reg;
        p3e_run_first = val;
    }
    if (write) p3e_run_wr_n++; else p3e_run_rd_n++;
    p3e_run_last = val;
    (void)address;
}
#endif

void Ports::ideTraceFlush() {
#if IDE_PORT_TRACE >= 2
    p3eTraceIdle();
#endif
}


#if ZC_PORT_TRACE || ATM_PAGE_TRACE
// ATM port trace (ZC_PORT_TRACE builds): writes to the ATM3 paging / DOS ports and
// every Z-Controller #xx57 access, runs of the same (dir, port, value) collapsed.
static void atmPortTrace(char dir, uint16_t address, uint8_t v) {
  static uint16_t n = 0, lastA = 0; static uint8_t lastV = 0; static char lastD = 0;
  static uint32_t rep = 0;
  if (n >= 800) return;
  if (dir == lastD && address == lastA && v == lastV) { rep++; return; }
  if (rep) { Debug::log("[ATMP] ... x%lu", (unsigned long)rep); rep = 0; n++; }
  lastD = dir; lastA = address; lastV = v;
  Debug::log("[ATMP] %c %04X=%02X pc=%04X dos=%d", dir, address, v, Z80::getRegPC(),
             (int)ESPectrum::trdos);
  n++;
}
static inline bool atmPortTraced(uint16_t a) {
  const uint8_t lo = (uint8_t)a;
  // #xxF7 page writes are left out: FatFs copies every sector between pages and
  // they flooded the UART (2026-09-28 capture).
  return lo == 0x57 || lo == 0xBF || lo == 0xBE;
}
// The last 16 ATM paging writes (#xxF7, #xxFD, #xx77), kept for the RST-38 trace in
// Z80_JLS.cpp — a jump into an untouched page is a paging mistake, and the writes
// that led there are the whole question.
uint16_t g_atm_pg_port[16], g_atm_pg_pc[16];
uint8_t  g_atm_pg_val[16], g_atm_pg_i = 0;
bool g_atm_trace_armed = false;   // set by the page-table write trace (CPU.cpp)
static inline void atmPageTrace(uint16_t address, uint8_t v) {
  const uint8_t lo = (uint8_t)address;
  // Window 0 page registers (A15..A14 = 0), #7FFD outside the IM1 handler (#003F/#0041
  // are the user kernel's INT entry, two lines per frame), #xx77, #xxE7, #BF.
  const bool w0 = (lo == 0xF7 || lo == 0xE7) && (address >> 14) == 0;
  const bool fd = lo == 0xFD && Z80::getRegPC() != 0x003F && Z80::getRegPC() != 0x0041;
  if (g_atm_trace_armed && (w0 || fd || lo == 0x77 || lo == 0xBF)) {
    static uint16_t n = 0;
    if (n < 200) { n++;
      Debug::log("[ATMARM] %04X=%02X pc=%04X 7ffd=%02X s0w0=%03X s1w0=%03X", address, v,
                 Z80::getRegPC(), Atm::p7ffd, Atm::pF7[0], Atm::pF7[4]); }
  }
  if (lo != 0xF7 && lo != 0xFD && lo != 0x77) return;
  const uint8_t k = g_atm_pg_i++ & 15;
  g_atm_pg_port[k] = address; g_atm_pg_val[k] = v; g_atm_pg_pc[k] = Z80::getRegPC();
}
#endif
// ATM-Turbo reads that must come ahead of the generic decode (ZC #57, GS #B3/#BB,
// then the ATM system ports). FLASH, not RAM: reached only while Z80Ops::isAtm,
// so the RAM-resident input() keeps one test and a call for every other machine.
static __attribute__((noinline)) bool atmPortReadEarly(uint16_t address, uint8_t* out) {
  if (DivMMC::zc_enabled && (uint8_t)address == 0x57) {   // see the output twin
    LED::touchR(LED::ZCTRL);
#if ZC_PORT_TRACE
    { const uint8_t v = DivMMC::zc_read_data(); atmPortTrace('R', address, v); *out = v; return true; }
#endif
    *out = DivMMC::zc_read_data(); return true;
  }
  // General Sound #B3/#BB ahead of the ATM decode: the 2+'s printer status
  // (%nnnnn011) matches both and answered #7F — command bit stuck at 1, so every
  // GS detect timed out (NedoOS gp.com). UnrealSpeccy decodes GS first of all.
  if (GS::enabled && !DivMMC::divide_mode) {
    const uint8_t a8 = (uint8_t)address;
    if (a8 == 0xB3 || a8 == 0xBB) {
      LED::touchR(LED::GS);
      *out = (a8 == 0xB3) ? GS::hostReadB3() : GS::hostReadBB();
      return true;
    }
  }
  return Atm::portRead(address, *out);
}

// ---------------------------------------------------------------------------
// Profi / Karabas-Pro: the port decode is written ONCE and compiled TWICE.
// Profi's branches are woven through the whole generic decode (~35 sites in
// input(), ~40 in output(), ~6.7 KB of RAM code together) and cannot be cut
// out without re-ordering a decode whose order is load-bearing. So the body is
// a template on PROFI (every Z80Ops::isProfi / Config::arch == A_PROFI reads
// the template argument instead):
//   * <false> is inlined into the RAM-resident entry point — the Profi code is
//     constant-folded away, so no other machine pays SRAM for it;
//   * <true> lives in FLASH (noinline wrapper) and is reached only while
//     Z80Ops::isProfi. Profi's port I/O runs from the XIP cache — the GMX /
//     ATM cold-dispatch trade, for the whole decode at once.
// One source, so the two cannot drift; the per-instance statics are all under
// *_TRACE flags. Rule for a new machine with woven-in branches: same shape.
// ---------------------------------------------------------------------------
// Next's fully decoded keyboard port with no tape inserted. The caller has
// already applied the early I/O cycle and breakpoint/profiling hooks. No device
// preceding the ULA decode claims #xxFE on Next (NEMO requires A2:A1 = 00).
// Flash on purpose (the pc-2 read is MemESP::readbyte, ~500 B inlined into RAM
// code otherwise); only reached with a tape in the deck.
static __attribute__((noinline)) bool nextKbdStoppedTapeIdle() {
  const uint16_t pc = Z80::getRegPC();
  if (pc < 0x4000) return Tape::stoppedReadIdle(pc, 0, 0, 0);
  return Tape::stoppedReadIdle(pc, MemESP::readbyte((uint16_t)(pc - 2)),
                               MemESP::readbyte(pc), MemESP::readbyte((uint16_t)(pc + 1)));
}
static inline __attribute__((always_inline)) uint8_t nextKeyboardRead(uint16_t address) {
  VIDEO::Draw(3, g_ula_io_contend);
  NextPorts::kbdPollSkip(address);   // a no-HALT key wait at 28 MHz ("2048"): whole poll passes at once
  uint8_t data = 0xBF;
  unsigned rows = (~(address >> 8)) & 0xFF;
  while (rows) {
    data &= Ports::port[__builtin_ctz(rows)];
    rows &= rows - 1;
  }
  if ((Ports::feLatch() & 0x10) ||
      ((NextReg::reg[0x08] & 1) && (Ports::feLatch() & 0x08))) data |= 0x40;
  if (Tape::tapeEarBit) data ^= 0x40;
  return data;
}

template<bool PROFI> __attribute__((always_inline)) inline uint8_t Ports::inputImpl(uint16_t address) {
  PERF_PORT_SCOPE(address & 0xFF);
  uint8_t data;
#if SND_PORT_TRACE
  sndTraceRd[address & 0xFF]++;
#endif
  if (Config::numPortReadBP > 0 && Config::hasBreakPoint(address, Config::BP_PORT_READ))
    CPU::portBasedBP = true;
  uint8_t rambank = address >> 13;
  p_states = CPU::tstates;

#if FDD_PORT_TRACE
  // Unconditional probe: fires for ANY IN on a Profi FDC-relevant low byte,
  // regardless of whether the CPM/ROM14 gates below actually claim it — shows
  // whether the Z80 program even reaches these addresses, and with what
  // cpm/rom14/trdos/romInUse/disk state, when the normal FDD_PORT_TRACE
  // logging (inside wd1793.cpp, reached only once a gate already passed)
  // stays silent.
  if (PROFI) {
    Profi::fdcInProbe(address);
  }

  // SPI-flash port probe (Karabas-Pro dev manual: #C7/#87/#A7/#E7/#67, CS
  // requires ~IORQ=0 & A(7:0)=port & CPM(DFFD.5)=1 & ROM14(7FFD.4)=1 &
  // DS80(DFFD.7)=1 — pico-speccy doesn't decode these at all). PQDOS bank0 ROM
  // has real IN/OUT to #C7/#A7/#E7 (~0x2492-0x24DB in profi64k.rom) — unknown
  // yet whether the boot/hang path actually reaches it. Unconditional probe,
  // capped, to settle that on real hardware.
  if (PROFI) {
    uint8_t lo8spi = address & 0xFF;
    if (lo8spi == 0xC7 || lo8spi == 0x87 || lo8spi == 0xA7 || lo8spi == 0xE7 || lo8spi == 0x67) {
      static uint32_t spiInCnt = 0;
      if (spiInCnt < 200) {
        spiInCnt++;
        Debug::log("[SPI-FLASH IN] addr=%04X lo=%02X cpm=%d rom14=%d ds80=%d pc=%04X",
                   address, lo8spi, (portDFFD >> 5) & 1, (int)MemESP::romLatch,
                   (portDFFD >> 7) & 1, Z80::getRegPC());
      }
    }
  }
#endif

  if (Z80Ops::isByte && address >= 0xC000) {
    Byte::ioContention(address);   // DD10/DD11 PROM table, flash (machines/Byte.cpp)
  } else {
    // // ULA ports (A0=0): ULA always applies contention during display area
    // // Non-ULA ports (A0=1): contention only if port address maps to contended memory
    // bool earlyContend = ((address & 0x0001) == 0) ? !(Z80Ops::isPentagon || PROFI) : MemESP::busContended[rambank];
    // VIDEO::Draw(1, earlyContend); // I/O Contention (Early)
    // Early contention depends on ADDRESS (contended memory?), not port type
    // Wiki: ULA port non-contended addr = N:1,C:3; contended addr = C:1,C:3
    //        Non-ULA contended addr = C:1,C:1,C:1,C:1; non-contended = N:4
    VIDEO::Draw(1, MemESP::busContended[rambank]); // I/O Contention (Early)
  }

  // MGT Plus D (#E3 #EB #F3 #FB #EF #E7 #F7: A7-A5 and A1-A0 high). Kept off beside
  // DivMMC (#E3/#EB) by setup and the menu. Flash handler: disk-time traffic only.
  if (!PROFI && __builtin_expect(PlusD::enabled, 0) && (address & 0xE3) == 0xE3) {
    ioContentionLate(MemESP::busContended[rambank]);
    return PlusD::portIn(address & 0xFF);
  }
  // ZX Interface 1 (#E7 #EF #F7), never beside the Plus D.
  if (!PROFI && __builtin_expect(If1::enabled, 0) && If1::portHit((uint8_t)address)) {
    ioContentionLate(MemESP::busContended[rambank]);
    return If1::portIn((uint8_t)address);
  }
  // Multiface 128 (#BF page in, #3F page out), while its button made it visible.
  if (!PROFI && __builtin_expect(Multiface::active, 0) && Multiface::portHit((uint8_t)address)) {
    uint8_t v;
    if (Multiface::portIn((uint8_t)address, v)) {
      ioContentionLate(MemESP::busContended[rambank]);
      return v;
    }
  }

  // TS-Conf register file: any port #nnAF, register = high address byte.
  // Full low-byte decode; the only known collision is DivIDE's #AF (ATA
  // sector-number register), and esxDOS is forced off on TS-Conf.
  if (Z80Ops::isTsconf && (address & 0xFF) == 0xAF)
    return TsConf::portRead((uint8_t)(address >> 8));

  // TS-Conf virtual floppies (FDDVirt / VDOS): the window-0 swap is triggered by
  // the controller ports themselves, so this has to run before anything else
  // claims them — the Kempston #1F branch included, because while TR-DOS (or
  // OPEN_VG) owns those ports they are not the joystick. An EATEN read means the
  // WD1793 is not selected: open bus. The (addr & 0x1F) == 0x1F pre-filter keeps
  // the cost of the hook on the hot I/O path to one test (#1F/#3F/#5F/#7F/#FF all
  // satisfy it; fddPortIo rejects the other three).
  if (Z80Ops::isTsconf && (address & 0x1F) == 0x1F &&
      TsConf::fddPortIo(address, false, 0) == TsConf::FDD_EATEN)
    return 0xFF;

  // Spectrum Next: the SD SPI data port answers here, before the ~40 other
  // machines' decodes below — the TS-Conf #nnAF shape. It is the hottest port
  // the Next has: 512 reads a sector through INIR, and NextZXOS's driver polls
  // it up to 12800 times after every sector write (enNextZX page 2 0x1925 /
  // 0x19A1 — its busy wait only ends on timeout). Nothing between here and the
  // DivMMC branch claims 0xEB on the Next, so the answer is the same one.
  // eLeMeNt ZX the same (PF2026's sector reads, by DMA and by IN): nothing in between
  // claims #xxEB there either (Elm::isPort, SMUC &#A3, Nemo IDE &6, MB-02+ &#9F all miss);
  // portOn is all-ones off the Next.
  if (!PROFI && (address & 0xFF) == 0xEB && (Z80Ops::isNext || Z80Ops::isElm) &&
      DivMMC::enabled && !DivMMC::divide_mode && NextReg::portOn(NextReg::PE_SPI)) {
    LED::touchR(LED::SD);
    return DivMMC::mmc_read();
  }

  // ...and with a tape STOPPED in the deck as well, unless this read is one
  // the auto-start logic in Tape::TapePortRead might count (its rules are in
  // Tape::stoppedReadIdle): "2048" ran its 28 MHz key-wait loop through the
  // whole chain + that flash function because a .tap was mounted (prof 2026-10-19).
  if (!PROFI && Z80Ops::isNext && (address & 0xFF) == 0xFE && Tape::tapeStatus != TAPE_LOADING &&
      (Tape::tapeFileType == TAPE_FTYPE_EMPTY || nextKbdStoppedTapeIdle()))
    return nextKeyboardRead(address);
  // Next Kempston (#1F / #37): a title waiting for a key busy-polls the keyboard
  // AND the joystick — Alien Neoplasma's intro, ~5600 IN (#1F) a frame at 28 MHz,
  // each walking the whole decode chain to NextPorts::input (hw 2026-10-15,
  // IDL -1000). Same answer and the same (early-only) timing as that path; a
  // mode with no joystick on the port falls through to it as before.
  if (!PROFI && Z80Ops::isNext && ((address & 0xFF) == 0x1F || (address & 0xFF) == 0x37)) {
    const int v = NextPorts::joyPortRead((uint8_t)address);
    if (v >= 0) {
      // A key-or-fire wait reads #1F once a pass and all eight #FE rows from ONE
      // PC (D7EC.. in the 2026-10-21 dump), so the #FE memo never meets its own
      // row again — the #1F read is the pass marker; the pad, like the matrix,
      // only changes between frames.
      NextPorts::kbdPollSkip(address);
      return (uint8_t)v;
    }
  }
  // zxnDMA read-back (#6B / #0B) on the Next: a title streaming a WAV through
  // the DMA (burst + prescaler into the DAC, auto-restart) refills its buffer
  // halves by polling the port A address — `IN A,(C) / BIT 2,A / JR Z`, ~18k
  // reads a frame at 28 MHz (GetOut's title screen, 30 FPS / IDL -1300: the
  // same chain walk as the #1F case above, hw 2026-10-19). Same answer and the
  // same late contention as the DMA block further down, which this duplicates.
  if (!PROFI && Z80Ops::isNext &&
      (((address & 0xFF) == 0x6B && NextReg::portOn(NextReg::PE_DMA6B)) ||
       ((address & 0xFF) == 0x0B && NextReg::portOn(NextReg::PE_DMA0B)))) {
    LED::touchR(LED::DMA);
    ioContentionLate(MemESP::busContended[rambank]);
    Z80DMA::nextZ80Mode = ((address & 0xFF) == 0x0B);   // a read sets the latch too (zxnext.vhd 1816)
    const uint8_t v = Z80DMA::readPort();
    if (Z80DMA::nxPending) NextPorts::dmaPollSkip();   // the poll loop itself: skip to the next byte
    return v;
  }

  // PI-CARD MUSICA (#63 command/status, #67 argument frame), low-byte decode.
  // Before the Beta alias switch, which takes #63/#67 for the WD1793 DATA
  // register in DOS context; not on Profi (the VV55 sits there on real hardware
  // too). One byte test here, the protocol in flash (PiMusica.cpp).
  if (!PROFI && g_pimus_on && (address & 0xFB) == 0x63) {
    uint8_t v;
    if (PiMusica::portRead((uint8_t)address, v)) { ioContentionLate(MemESP::busContended[rambank]); return v; }
  }

  if (MEM_PG_CNT > 64 && !Z80Ops::isTsconf && address == 0xAFF7) {
    LED::touchR(LED::RAM);
    return portAFF7;
  }
  if (PROFI && address == 0xDFFD) {
    LED::touchR(LED::RAM);
    return portDFFD;
  }
  bool ia = Z80Ops::isALF;
  uint8_t p8 = address & 0xFF;
#if SCORP_FF_TRACE
  // SAMPLING trace (never exhausts): a "once each" or capped scheme burned its
  // whole budget on TR-DOS's own #FF/keyboard polling during LOAD, before the
  // test ever ran (hw 2026-09-05, "log only up to the test"). The port-FF test
  // runs in a CONTINUOUS loop ("ЦИКЛ"), so sampling every Nth access catches it
  // while it is looping, with no flood.
  if (Z80Ops::isScorpion) {
    static uint32_t inN=0; inN++;
    if (p8 == 0xFF && (inN & 0x3F) == 0)             // every 64th #FF read
      Debug::log("[FFin] pc=%04X addr=%04X trdos=%d sysen=%d val-next",
        Z80::getRegPC(), address, (int)ESPectrum::trdos,
        (int)((port1FFD&0x02)!=0));
    if ((inN & 0x1FFF) == 0)                          // every 8192nd IN, any port
      Debug::log("[Sin] port=%02X addr=%04X pc=%04X trdos=%d", p8, address,
                 Z80::getRegPC(), (int)ESPectrum::trdos);
  }
#endif

  // «Байт»: any access to the Kempston-decoded port (#1F/#9F) toggles the
  // DD71 доп. ПЗУ overlay — the built-in test's switch stub at #387A is
  // IN A,(#9F); RET. Side effect only: the read still falls through to
  // whatever answers below (Kempston joystick / bus float). In TR-DOS #1F
  // belongs to the FDC.
  if (Z80Ops::isByte && !ESPectrum::trdos && (p8 & 0x7F) == 0x1F)
    Config::byteTestRomToggle();

  // Hidden RAM — Pentagon 512/1024 (and Profi) only. Plain Pentagon 128 must NOT
  // react: stock software probes #xxFB (printer port) — e.g. BALLQ's loader does
  // IN A,(#FB) at init — and remapping bank 0 to ram[MEM_PG_CNT+romLatch] sends
  // every bank-0 access through SD-swap on no-PSRAM boards (FPS halves).
  if ((Z80Ops::is512 || Z80Ops::is1024 || PROFI) && (p8 == 0xFB || p8 == 0x7B))
    return Pentagon::hiddenRam(p8);
  // IDE/HDD — NEMO scheme. Enabled on ANY machine when the user selects NEMO
  // (the NEMO interface is a bus card, not machine-specific). Decoded BEFORE the
  // ULA even-port branch because NEMO register ports (e.g. 0xC8/0xD0/0xF0) have
  // A0=0 and would otherwise be swallowed by the ULA port handler. 16-bit data
  // via A0 latch. Authentic NEMO is mapped outside TR-DOS; on Profi the SYSEN
  // line keeps ESPectrum::trdos permanently asserted (not real TR-DOS paging),
  // so the !trdos rule is bypassed there.
  if (IDE::portScheme == IDE::NEMO && !(address & 6) && (PROFI || (Z80Ops::isAtm && (Atm::atm3 || Atm::evo)) || !ESPectrum::trdos)) {
    if (Z80Ops::isAtm && Atm::evo) { uint8_t v; if (EvoBase::nemoRead(address, v)) return v; } // #10 word trigger (flash)
    if (address & 1) { LED::touchR(LED::IDE); return IDE::read_latch(); } // A0=1: high-byte latch
    if ((address & 0x18) == 0x08 && (address & 0xE0) == 0xC0) {          // control / alt-status
      LED::touchR(LED::IDE); return IDE::read8(8);
    }
    if ((address & 0x18) == 0x10) {                                      // register window
      LED::touchR(LED::IDE);
      uint8_t reg = (address >> 5) & 7;
      return (reg == 0) ? IDE::read_data_low() : IDE::read8(reg);
    }
    // else: not an IDE sub-address — fall through (don't shadow AY/ULA etc.)
  }
  // IDE/HDD — SMUC scheme (Scorpion: TR-DOS/service address space; TS-Conf: a
  // ZXBUS card with its ports always open). Like NEMO this must precede the ULA
  // even-port branch: every SMUC port has A0=0.
  if (smucActive()) {
    uint8_t v;
    if (smucPortRead(address, &v)) return v;
  }
#if SMUC_TRACE
  else if (Z80Ops::isScorpion || Z80Ops::isTsconf || Z80Ops::isAtm) smucTraceGated(false, address, 0);
#endif
  // OPL3 (YMF262) VGM-player card: the status register lives at the address
  // ports (#C4/#C6); data ports read 0x00, as verified on real YMF262 (MAME).
  // Bits 2..1 read LOW — that is how software tells an OPL3 from an OPL2 —
  // and the plugin's detect ("start timer 1, wait ~950 us, expect 0xC0")
  // needs the timers advanced to NOW, which only gen() does: catch up first.
  // Decoded BEFORE the ULA even-port branch (like NEMO): #C4/#C6 have A0=0
  // and would otherwise read back as keyboard rows; also shadows Kempston's
  // A5=0 partial decode further down. oplfm is non-null only while OplSubsys
  // is up (Config::opl3), so nothing changes while the card is off.
  if (oplfm && (address & 0x00FC) == 0x00C4) {
    if ((address & 3) == 0) {
      if (Tape::tapeStatus != TAPE_LOADING) ESPectrum::OPLGetSample();
      return oplfm->status();
    }
    return 0x00;
  }
  // ZXM-MoonSound wavetable ports #7E (address) / #7F (data), low-byte decode
  // (the card's CPLD: CA7..CA1 = 0111111) and switched off while the DOS signal
  // is up — #7F is the WD1793 data register under TR-DOS. Before the ULA branch:
  // #7E is even, and the card's IORQG keeps it off the rest of the bus. A read
  // of #7E answers the FM status, as the chip's status port does.
  // Quorum: #7E reads are its extended keyboard (Quorum::ownsMoonRead, flash; only
  // reached with the card on and a Quorum running).
  // Profi/Karabas: CPM=1 & DOS=0 is the BOOTFDD scheme, the WD1793 on #1F..#7F
  // (karabas_pro.vhd RT_F1_1): #7F is its DATA register, the card stays off.
  if (moonpcm && (address & 0xFE) == 0x7E && !ESPectrum::trdos
      && !(PROFI && (portDFFD & 0x20))
      && !(__builtin_expect(g_quorum != 0, 0) && Quorum::ownsMoonRead(address))) {
    if (Tape::tapeStatus != TAPE_LOADING) ESPectrum::OPLGetSample();
    return (address & 1) ? ESPectrum::MoonWaveRead() : (oplfm ? oplfm->status() : 0x00);
  }
  // Scorpion GMX register read-backs — cold flash dispatch, see gmxPortRead.
  if (g_scorp_gmx) {
    uint8_t gmxData;
    if (gmxPortRead(address, &gmxData)) return gmxData;
  }
  // ATM-Turbo: the ATM1's CPSYS read latch (any A2=0 read), the 2+'s IDE and its
  // INTRQ status port — cold flash dispatch (src/Atm.cpp), ahead of the ULA branch.
  if (Z80Ops::isAtm) {
    uint8_t atmData;
    // The late half of the I/O cycle (3 T, uncontended on ATM/Evo) that every
    // generic path below adds itself: without it each IN the machine claims was
    // 3 T short against the raster (Across the Edge on BaseConf, 2026-10-04).
    if (atmPortReadEarly(address, &atmData)) { VIDEO::Draw(3, false); return atmData; }
  }
  // eLeMeNt ZX: the ZXi register files (flash), with the same late 3 T.
  if (__builtin_expect(Z80Ops::isElm, 0) && Elm::isPort(address)) {
    uint8_t elmData;
    if (Elm::portIn(address, &elmData)) { VIDEO::Draw(3, false); return elmData; }
  }
  // Quorum: #00 / #7E / #80-#85 / #1F and the partial #FE decode — cold flash
  // dispatch (machines/Quorum.cpp), ahead of the ULA and Beta-128 branches.
  if (__builtin_expect(g_quorum != 0, 0)) {
    uint8_t qData;
    if (Quorum::portIn(address, &qData)) { VIDEO::Draw(3, false); return qData; }
  }
  // PK Hobbit: #0F and, in the shadow configurations, the 8255s (machines/Hobbit.cpp).
  if (__builtin_expect(g_hobbit != 0, 0)) {
    uint8_t hData;
    if (Hobbit::portIn(address, &hData)) { VIDEO::Draw(3, false); return hData; }
  }
  // Scorpion Turbo+ speed toggle. The clock is switched by READING a port, not by
  // writing one: MAME's scorpiontb_state::scorpion_io installs
  //   map(0x0021).mirror(0x3fdc) -> m_turbo = 0, set_clock_scale(1)   // #1FFD-shaped
  //   map(0x4021).mirror(0x3fdc) -> m_turbo = 1, set_clock_scale(2)   // #7FFD-shaped
  // both returning 0xFF. ~0x3FDC = 0xC023, so the decode is A15=0, A14 picks the
  // speed, A5=1, A1=0, A0=1. This is what the Shadow monitor's "Computer speed" item
  // drives (hw 2026-09-20: the item did nothing, while the monitor still displayed
  // the speed correctly after Alt+F2 — it MEASURES the clock, so the display was
  // never the broken half). Was listed as a known gap in CLAUDE.md, deferred over a
  // fear that the partial decode would swallow ordinary reads; it does not, because
  // A1 must be 0 and A0 must be 1: the Beta ports (#1F/#3F/#5F/#7F/#FF), Kempston
  // #1F, #FADF and the keyboard all have A1=1 or A0=0, and the AY at #FFFD has
  // A15=1. AFTER gmxPortRead, because #7AFD/#7CFD/#7EFD match the fast pattern and
  // MAME gives the GMX register file precedence the same way (its io view is
  // installed after the turbo handlers).
  // 0x8023, not 0xC023: A14 must be FREE in the test — it is what picks the speed.
  if (g_scorp_turbo_plus && (address & 0x8023) == 0x0021)
    return Scorpion::turboPlusRead(address);   // flash (machines/Scorpion.cpp)
  // Timex TC2068: the SCLD horizontal-select register (#F4) and the AY-3-8912 on
  // #F5/#F6. Low-byte decode only (Fuse periph mask 0x00ff; MAME ts2068_io mirrors
  // 0xff00), and BEFORE the ULA even-port branch because #F4 and #F6 have A0=0 and
  // would otherwise read back as keyboard rows.
  if (Z80Ops::isTc2068) {
    uint8_t tData;
    if (tc2068PortRead(address, &tData)) { ioContentionLate(MemESP::busContended[rambank]); return tData; }
    // The Timex ULA is FULLY decoded — it answers only when the low byte is 0xFE
    // (MAME ts2068_io `map(0xfe,0xfe).select(0xff00)`, Fuse PERIPH_TYPE_ULA_FULL_DECODE
    // for every Timex machine). A 48K or a TC2048 decodes A0 alone (MAME keeps
    // `select(0xfffe)` in tc2048_io), so this is a TC2068-only rule: without it every
    // even port the machine's own software touches reads back keyboard rows. There is
    // no floating bus either (Fuse: spectrum_unattached_port_none), hence 0xFF.
    if ((address & 0x0001) == 0 && p8 != 0xFE) {
      ioContentionLate(MemESP::busContended[rambank]);
      return 0xFF;
    }
  }
  // ULA PORT
  if ((address & 0x0001) == 0) {
    VIDEO::Draw(3, g_ula_io_contend); // I/O Contention (Late)
    if (ia && p8 == 0xFE) {
      data = nes_pad2_for_alf(); // default port value is 0xFF.
    } else {
      data = 0xbf; // default port value is 0xBF.
      uint8_t portHigh = ~(address >> 8) & 0xff;
      for (int row = 0, mask = 0x01; row < 8; row++, mask <<= 1) {
        if ((portHigh & mask) != 0)
          data &= port[row];
      }
      data &= g_len_kbmask;   // Leningrad-2: DD40/DD42 put GND on D5 and D7
      // Profi extended keyboard: bit 5 of each standard row.
      // portHigh bit i set → row i is selected → AND extPort[i] with bit 5 only.
      // (other bits of extPort are kept 1 so they don't affect bits 0-4 of data)
      if (PROFI && Config::profi_ext_keys) {
        for (int row = 0, mask = 0x01; row < 8; row++, mask <<= 1) {
          if ((portHigh & mask) != 0)
            data &= (extPort[row] | 0xDF); // mask: only bit 5 can be cleared
        }
      }
      // PAL_DETECT (bit7) = GX0 XOR BX0 — lets DS80 software self-detect the
      // palette IC's presence/type (3:3:2 vs 3:3:3) by writing known values to
      // GX0 (#7E) / BX0 (#FE bit7) and reading this back.
      if (PROFI) {
        if (VIDEO::profi_gx0_latch ^ VIDEO::profi_bx0_latch)
          data |= 0x80;
        else
          data &= ~0x80;
      }
      // ATM-Turbo 1: bit 7 is the PAL-detect line (Unreal atm450_z).
      if (Z80Ops::isAtm) data = Atm::feRead(data);
    }
    if (Tape::tapeStatus == TAPE_LOADING) LED::touchR(LED::TAPE);
    if (Tape::TapePortRead()) return data;
    // A PLAYING tape drives EAR (bit 6) by itself: the port-254 feedback (Issue 2
    // MIC bit 3, the speaker bit 4, the Pentagon's idle-high input) only decides
    // the level with no signal. XORing it in inverted the tape whenever the
    // loader's border OUT has MIC set — the ROM's LD-EDGE always writes OR 8 —
    // which a polarity-sensitive loader cannot survive: Wizball (PZX, and TAP
    // played in real time) reset ~5200 bytes in on a 48K with Issue 2 (hw +
    // host sim 2026-10-24). This used to apply to loaders at 0xFE00+ only.
    if (Tape::tapeStatus == TAPE_LOADING) {
      if (Tape::tapeEarBit)
        data |= 0x40;
    } else {
      if ((Z80Ops::is48) &&
          (Config::Issue2)) { // Issue 2 behaviour only on Spectrum 48K
        if (port254 & 0x18)
          data |= 0x40;
      } else if (Z80Ops::isTsconf || Z80Ops::isAtm ||
                 (Z80Ops::isPentagon && (Z80Ops::is512 || Z80Ops::is1024))) {
        // P512 / P1024 / TS-Conf / ATM: the EAR input idles HIGH with nothing
        // connected. Neo8Tracker's PentEvo/TS-Conf/Pent1024v2 memory driver
        // detects a ZXEVO with `IN A,(#04BE); CP 255` — an idle-0 EAR made
        // every even port read 0xBF and misdetected ZXEVO on P512/P1024. Tape
        // pulses still toggle via the tapeEarBit XOR below.
        // Pentagon 128 is NOT here (2026-12-01): a real one reads bit 6 = 0 in
        // Slava Strunov's Port Demonstration 3.2 (owner's hw), so it takes the
        // Issue-3 rule below, as ZXMAK2 (TapeDevice.cs) and the Sinclair FAQ
        // 48K reference do: EAR = last OUT #FE bit 4.
        data |= 0x40;
      } else {
        // Spectrum Next: NR 08 bit 0 = issue 2 keyboard, MIC (bit 3) feeds the
        // EAR input too (zxnext.vhd 1636, 3459).
        if ((port254 & 0x10) ||
            (Z80Ops::isNext && (NextReg::reg[0x08] & 0x01) && (port254 & 0x08)))
          data |= 0x40;
      }
      if (Tape::tapeEarBit)
        data ^= 0x40;
    }
  } else {
    ioContentionLate(MemESP::busContended[rambank]);
    // +3e IDE (see p3eIde above). Ahead of ZiFi, whose windows overlap it.
    if (p3eIde(address)) {
      LED::touchR(LED::IDE);
      const uint8_t r = p3eIdeReg(address);
      const uint8_t v = IDE::read8(r);
#if IDE_PORT_TRACE >= 2
      p3eTrace(address, r, v, false);
#endif
      return v;
    }
    // DivIDE taskfile (see divIde above) — ahead of General Sound, whose #B3/#BB
    // are two of these registers.
    if (divIde(address)) {
      LED::touchR(LED::IDE);
      const uint8_t r = divIdeReg(address);
      const uint8_t v = IDE::read8(r);
#if IDE_PORT_TRACE >= 2
      p3eTrace(address, r, v, false, "divIDE");
#endif
      return v;
    }
    // ZiFi NIC port: A0..A7 == 0xEF, A8..A15 selects register (0x00..0xC7)
    // 0xEFF7 (hi=0xEF > 0xC7) falls through to Pentagon mode16col handler below
    if (Config::zifi_enabled && p8 == 0xEF) {
      uint8_t zifi_hi = address >> 8;
      if (zifi_hi <= 0xC7)
        return ZiFi::read(zifi_hi);
      if (zifi_hi >= 0xF8) // 16550 UART window (#F8EF..#FFEF) — raw-UART drivers
        return ZiFi::uart16550Read(zifi_hi);
    }
    // ZX UNO register file (#FC3B address / #FD3B data) — Karabas-Pro's UART
    // bridge to its on-board ESP8266. Full 16-bit decode (as on the FPGA), bit8
    // picks the data port; bridges to the same ESP link as the #xxEF windows.
    if (Config::zifi_enabled && (address | 0x0100) == 0xFD3B)
      return ZiFi::unoUartRead(address & 0x0100);
    // MC146818 RTC data read (#BFF7) — Pentagon/Profi "Mr Gluk" TimeKeeper.
    // Register index was latched via OUT (#DFF7). Port is RTC-specific on these
    // machines, so no extra gating needed.
    // Nemo KAY: a Gluk clock is an add-on card there, and without one #xxF7 is the
    // joystick port (Reset Service 0.2b's note) — so the pair answers only while
    // "CMOS + NVRAM" fits it, and falls through to Kempston otherwise.
    if ((Z80Ops::isPentagon || PROFI || Z80Ops::isTsconf || g_scorp_evo ||
         (g_scorp_kay && Config::rtc_enabled)) && address == 0xBFF7) {
      // RTC off → static response (see RTC::readDisabled) instead of leaving the
      // port unclaimed; keeps the boot clock's UIP-wait from hanging.
      // TS-Conf: the clock is on the ZX-Evo board and TS-BIOS keeps its setup in
      // its NVRAM (#B0..#E8, CRC16-checked at every START) — with the RTC off the
      // BIOS lands in SETUP on every boot, so Options > RTC does not apply there.
      uint8_t rv = (Config::rtc_enabled || Z80Ops::isTsconf) ? RTC::readData() : RTC::readDisabled();
#if RTC_PORT_TRACE
      // Rate cap: the ROMain status clock polls 6 regs per 50 Hz frame — an
      // uncapped log (~300 lines/s) exceeds the 115200 console and stalls
      // emulation. First 150 reads verbatim, then 1 of every 256.
      {
        static uint32_t rd_n = 0;
        if (++rd_n <= 150 || (rd_n & 0xFF) == 0)
          Debug::log("[RTC RD ] BFF7 sel=%02X -> %02X pc=%04X eff7=%02X n=%u",
                     RTC::dbgSel(), rv, Z80::getRegPC(), Ports::portEFF7, (unsigned)rd_n);
      }
#endif
      return rv;
    }
    // Karabas-Pro's OWN native RTC port interface (#FF/#BF AS, #DF/#9F DS) is
    // handled LATER in this function, after the Beta-128/FDC switch — see the
    // comment there for why (it must run only once FDC has declined the address).
#if RTC_PORT_TRACE
    // Catch-all: any other IN with low byte 0xF7 (reveals a non-#BFF7 data port).
    if ((Z80Ops::isPentagon || PROFI || Z80Ops::isTsconf) && (address & 0xFF) == 0xF7) {
      static uint32_t in_n = 0;
      if (++in_n <= 150 || (in_n & 0xFF) == 0)
        Debug::log("[RTC IN?] %04X pc=%04X eff7=%02X sel=%02X n=%u",
                   address, Z80::getRegPC(), Ports::portEFF7, RTC::dbgSel(), (unsigned)in_n);
    }
#endif
    if (ia && bitRead(p8, 7) == 0) Alf::portRead(p8);   // #1D/#1F: cart RAM on/off
    // ZX Next ports (machines/Next/NextPorts.cpp, flash)
    if (Z80Ops::isNext) {
      int nv = NextPorts::input(address);
      if (nv >= 0) return (uint8_t)nv;
    }
    // ULA+ data port read
    if (Config::ulaplus && address == 0xFF3B &&
        NextReg::portOn(NextReg::PE_ULAP)) {
      LED::touchR(LED::ULAPLUS);
      uint8_t reg = VIDEO::ulaplus_reg;
      if ((reg & 0xC0) == 0x00)
        return VIDEO::ulaplus_palette[reg & 0x3F];
      else
        return VIDEO::ulaplus_enabled ? 1 : 0;
    }
    // ShamaZX MIDI — status read from 0xA1CF
    // Bit 6 = "receiver full" — reflect real UART FIFO state
    // enabled 2=ShamaZX HW, 3=Soft Synth (both use ShamaZX ports)
    if (Midi::enabled >= 2 && address == 0xA1CF) {
      return Midi::busy() ? 0x40 : 0x00;
    }
    // ShamaZX MIDI — read from 0xA0CF (parallel mode handshake)
    if (Midi::enabled >= 2 && address == 0xA0CF) {
      return 0x00;
    }
    // General Sound — host-side status/data ports
    // {
    //   uint8_t a8 = address & 0xFF;
    //   if (a8 == 0xB3 || a8 == 0xBB) {
    //     Debug::log("IN %04X (a8=%02X) GS.en=%d", address, a8, GS::enabled);
    //   }
    // }
    if (GS::enabled && !DivMMC::divide_mode) {
      uint8_t a8 = address & 0xFF;
      if (a8 == 0xB3 || a8 == 0xBB) {
        LED::touchR(LED::GS);
        ioContentionLate(MemESP::busContended[rambank]);
        return (a8 == 0xB3) ? GS::hostReadB3() : GS::hostReadBB();
      }
    }
    // Timex SCLD port read — skip when TR-DOS is active (port conflict).
    // DECODE: on a real Timex machine the SCLD answers the LOW BYTE alone (MAME
    // tc2048_io / ts2068_io both `map(0xff,0xff).mirror(0xff00)`, Fuse's periph
    // mask is 0x00ff). That matters because `IN A,(#FF)` puts **A** on the high
    // address byte, and the TC2068's own boot does exactly that with A=1: its
    // read-modify-write of the DEC register (ROM 0x0E0F and EX-ROM 0x6818 —
    // IN / SET 7 / OUT, which is how the machine pages its EX-ROM in at reset)
    // never matched an `address == 0x00FF` test. When Timex video is a CARD on an
    // ordinary 48K/128K the A8=0 qualifier has to stay: the SAA1099 shares the
    // #FF family there (0x00FF data / 0x01FF address).
    // g_elm_ff_off: the eLeMeNt's SetUp switched the #FF read off (tested last: only
    // an IN from #FF with the Timex modes on gets this far).
    if (Config::timex_video && !ESPectrum::trdos && p8 == 0xFF &&
        (g_timex_machine || !(address & 0x0100)) && !g_elm_ff_off) {
      LED::touchR(LED::TIMEX);
      TMX_TRACE('r', 0xFF, VIDEO::timex_port_ff);
      ioContentionLate(MemESP::busContended[rambank]);
      return VIDEO::timex_port_ff;
    }
    // Z80 DMA / zxnDMA port read: listen on both 0x0B and 0x6B
    // (Next always has its DMA on both: #0B Zilog mode, #6B zxn mode)
    if ((Config::dma_mode && ((address & 0xFF) == 0x0B || (address & 0xFF) == 0x6B)) ||
        (Z80Ops::isNext && (((address & 0xFF) == 0x6B && NextReg::portOn(NextReg::PE_DMA6B)) ||
                            ((address & 0xFF) == 0x0B && NextReg::portOn(NextReg::PE_DMA0B))))) {
      LED::touchR(LED::DMA);
      ioContentionLate(MemESP::busContended[rambank]);
      Z80DMA::nextZ80Mode = ((address & 0xFF) == 0x0B);   // a read sets the latch too (zxnext.vhd 1816)
      return Z80DMA::readPort();
    }
    // The default port value is 0xFF.
    data = 0xff;

    // MB-02+ ports: FDC (#0F/#2F/#4F/#6F), floppy status (#13)
    if (MB02::enabled) {
      uint8_t lo = address & 0xFF;
      if ((lo & 0x9F) == 0x0F) { // WD2797 registers
        FDDStep_MB02(true); // force step — WD2797 needs step advancement for Seek/Restore
        ioContentionLate(MemESP::busContended[rambank]);
        uint8_t r = (lo >> 5) & 3;
        // FDD lamp/glyph/hum now come from rvmWD1793::fdd_active_decay (set by the
        // WD1793 state machine on genuine activity — see wd1793.h/.cpp), not from
        // port-access direction, so no LED::touchR here.
        uint8_t val = rvmWD1793Read(&ESPectrum::mb02_fdd, r);
        return val;
      }
      if (lo == 0x13) { // Floppy status (poll — not counted as access)
        FDDStep_MB02(true);
        ioContentionLate(MemESP::busContended[rambank]);
        return MB02::readPort13();
      }
    }

    if (DivMMC::enabled) {
      uint8_t lo = address & 0xFF;
      if (lo == 0xE3 && NextReg::portOn(NextReg::PE_DIVMMC)) {   // paging, not the card: no LED::SD
        return (DivMMC::conmem ? 0x80 : 0) | (DivMMC::mapram ? 0x40 : 0) | DivMMC::bank;
      }
      if (DivMMC::divide_mode) {
        if ((lo & 0xE3) == 0xA3) {   // DivIDE: the IDE indicator comes from DivMMC's sector moves
          uint8_t reg = (lo >> 2) & 0x07;
          return DivMMC::ide_read(reg);
        }
      } else {
        if (lo == 0xEB && NextReg::portOn(NextReg::PE_SPI)) {
          LED::touchR(LED::SD);
          return DivMMC::mmc_read();
        }
        if (lo == 0xE7 && NextReg::portOn(NextReg::PE_SPI)) {
          LED::touchR(LED::SD);
          return 0xFF;
        }
      }
    }

    if (DivMMC::zc_enabled) {
      uint8_t lo = address & 0xFF;
      if (lo == 0x77) { LED::touchR(LED::ZCTRL); return DivMMC::zc_read_status(); }
      if (lo == 0x57) { LED::touchR(LED::ZCTRL); return DivMMC::zc_read_data(); }
    }

#if IDE_PORT_TRACE
    // Unconditional probe — fires for ANY IN with (addr&0xFF&0x9F)==0x8B
    // (the IDE-PROFI family: #xxCB/#xxEB/#xxAB), regardless of the IDE::scheme
    // and cpm/rom14 gates below. See the matching comment near the top of this
    // function for why (same investigation as the FDC/RTC probes).
    if (PROFI && ((address & 0xFF) & 0x9F) == 0x8B) {
      Debug::log("[IDE IN probe] addr=%04X scheme=%d/%d cpm=%d rom14=%d trdos=%d pc=%04X",
                 address, (int)IDE::scheme, (int)IDE::portScheme,
                 (portDFFD & 0x20) != 0, MemESP::romLatch,
                 ESPectrum::trdos, Z80::getRegPC());
    }
#endif
    // IDE/HDD — PROFI scheme. Per Karabas-Pro/Profi manual "Порты IDE HDD (CF)":
    //   read regs at #xxCB, write regs at #xxEB, system reg at #xxAB.
    //   register selector = high byte A(10:8) = (address>>8)&7; #00CB = data low.
    //   CS active when (CPM=1 & ROM14=1) OR (DOS=1 & ROM14=0).
    //   CPM=(portDFFD&0x20), ROM14=MemESP::romLatch, DOS=ESPectrum::trdos.
    // Profi IDE — per UnrealSpeccy io.cpp MM_PROFI modified-ports section:
    //   Gate: (p7FFD & 0x10) && (pDFFD & 0x20) = ROM14=1 AND CPM=1 only.
    //   Port decode: (p1 & 0x9F)==0x8B, then A6 selects CS1 vs CS3.
    //   16-bit latch: #xxCB(A6=1,A5=0) → read_data()+latch_hi, return lo;
    //                 #xxEB(A6=1,A5=1) → return latch_hi (HIGH byte).
    if (IDE::portScheme == IDE::PROFI && PROFI) {
      uint8_t v;
      if (Profi::ideRead(address, &v)) return v;
    }

    // PQ-DOS extended config ports #008B/#018B/#028B. CS formula verified
    // against the actual FPGA source (andykarpov/karabas-pro,
    // firmware/src/fpga/profi/rtl/karabas_pro.vhd:1332-1365) rather than just
    // the dev manual — #008B/#018B are CPM/ROM14/DOS-gated, but #028B is NOT
    // (cs_028b has no cpm/rom14/dos_act term at all, unlike cs_008b/cs_018b).
    // Register contents are stored/read back faithfully. Side effects wired
    // per the FPGA "TR-DOS FLAG" process (2026-07-10): #008B ONROM (bit6) =
    // forced DOS level (applied in the write handler below + exit suppression
    // in Z80::check_trdos), UNLOCK_128 (bit7) = 0x3Dxx automap also from the
    // 128K ROM (consumed in the trap). #028B TURBO_MODE (bits 5-6) is live
    // (synthesized from/applied to ESPectrum::multiplicator). The rest are
    // dead signals even in real hardware (rom1..rom5, ram0..ram7 assigned but
    // unused; rom0 only feeds the FPGA config-flash loader path — not
    // applicable to pico-speccy's static ROM-array model). No PQDOS build up to
    // BIOS 0.41h1 touches #008B/#018B at all (checked 2026-07-08).
    if (PROFI) {
      uint8_t v;
      if (Profi::extRead(address, &v)) return v;
    }

    // ZX Spectrum +3 uPD765. Ahead of the Beta-128 block below because Beta is forced
    // off on this machine anyway, and these decodes must not fall through to it.
    //   #2FFD  main status register (read only)      #3FFD  data register
    // (Fuse machines/machines_periph.c upd765_ports; both are mask 0xF002.)
    if (Z80Ops::isP3) {
      if ((address & 0xF002) == 0x2000) { VIDEO::Draw(3, false); return Plus3Fdc::readStatus(); }
      if ((address & 0xF002) == 0x3000) { VIDEO::Draw(3, false); return Plus3Fdc::readData(); }
    }

    // Beta-128 ports: accessible when TR-DOS ROM is paged in,
    // or when a raw-format disk (UDI/FDI/MBD/PRO) is inserted (copy-protected
    // loaders + Profi CP/M access WD1793 ports from RAM with TR-DOS ROM paged out)
    // Profi SYS ROM (romInUse=0) probes FDC during boot — use the stub below
    // (no real disk attached) so the BIOS boot menu can proceed. But if ANY
    // disk is mounted (TRD/SCL/FDI/UDI/MBD/Pro), route to real FDC so TR-DOS
    // and CP/M boot disk detection works.
    bool has_raw_disk = ESPectrum::fdd.disk[ESPectrum::fdd.diskS] &&
        (ESPectrum::fdd.disk[ESPectrum::fdd.diskS]->IsUDIFile ||
         ESPectrum::fdd.disk[ESPectrum::fdd.diskS]->IsFDIFile ||
         ESPectrum::fdd.disk[ESPectrum::fdd.diskS]->IsMBDFile ||
         ESPectrum::fdd.disk[ESPectrum::fdd.diskS]->IsTD0File ||
         ESPectrum::fdd.disk[ESPectrum::fdd.diskS]->IsProFile);
    // Any mounted disk — includes TRD/SCL which are not "raw" but still need
    // real FDC routing so Profi SYS ROM disk probe succeeds.
    bool has_any_disk = ESPectrum::fdd.disk[ESPectrum::fdd.diskS] != nullptr;
    // Scorpion SYSEN (1FFD D1): the service monitor drives the WD1793 directly —
    // ZXMAK2 FddController: "Ports active when DOSEN=1 or SYSEN=1". Without this
    // the monitor's disk boot (reached from the guest 128 menu's TR-DOS row, the
    // reset-to-TR-DOS chain and the magic NMI) polls #1F forever: the FDC branch
    // declines (trdos=false — DOSEN drops at PC>=0x4000 while SYSEN stays), the
    // Kempston block below answers 0x00, and the monitor's head-load wait
    // `IN A,(#1F); AND #E0; JR Z` never exits (hw dump 2026-08-30: PC=0237 in
    // bank2, romInUse=2, romLatch=1).
    // (Nemo KAY: 1FFD D1 is the Centronics /Q8 line, not SYSEN.)
    bool scorp_sysen = (Z80Ops::isScorpion && !g_scorp_kay && (port1FFD & 0x02))
                    || (Z80Ops::isAtm && Atm::shaden);   // ATM3 #BF D0: DOS ports without DOS ROM
    // skip_real_fdc: bypass real WD1793 during Profi SYS ROM boot ONLY when
    // no disk is mounted at all.  With any disk (TRD/SCL/FDI/...), let the
    // real FDC handle it so the SYS ROM disk probe can succeed.
    bool skip_real_fdc = (PROFI && MemESP::romInUse == 0 && !has_any_disk);

    // Profi CP/M mode: FDC data registers shift to 0x83/0xA3/0xC3/0xE3
    // UnrealSpeccy decode: (addr & 0x9F) == 0x83 → reg index = (addr >> 5) & 3
    //   0x83 → reg0 (CMD/STATUS), 0xA3 → reg1 (TRACK),
    //   0xC3 → reg2 (SECTOR),     0xE3 → reg3 (DATA)
    // 0xBF & 0x9F == 0x9F ≠ 0x83, so SYS port 0xBF falls through to switch below.
    // Profi CP/M shifted FDC: 0x83/0xA3/0xC3/0xE3 → WD1793 regs 0..3.
    // The Karabas-Pro manual p.22 says this is gated by ROM14=0, but the
    // Dos5 5.30 CP/M floppy driver (e.g. at 0x8625: OUT (0x3F)/OUT (0x83) cmd;
    // IN (0x83) BUSY poll) accesses these ports with ROM14=1 too. Gating on
    // ROM14=0 left IN (0x83) returning 0xFF (bus float) → BUSY bit stuck high
    // → the Type-I busy-wait at 0x862B (IN A,(0x83); RRCA; JR C) spun forever.
    // CPM=1 alone is the correct enable; 0xBF (SYS) is unaffected since
    // 0xBF & 0x9F == 0x9F ≠ 0x83.
    // Same OR-gate as RTC AS/DS and #008B/#018B: the PQDOS self-test's FDC
    // register round-trip check (ROM 0x140C: OUT/IN (0xC3), i.e. the SECTOR
    // register via this shifted decode) runs from the SYS ROM boot context
    // (DOS=1, ROM14=0, CPM=0 — CPM hasn't been toggled on yet at POST time),
    // so CPM-only left this port unclaimed → floating-bus mismatch → self-test
    // "Floppy Disc Controller: Fail" (confirmed via ROM disassembly of a
    // hardware self-test memory dump plus a live hw trace: skip_real_fdc was
    // true at that exact IN — see below — this block MUST be placed before
    // the skip_real_fdc gate, not just gain the DOS&&!ROM14 OR-term).
    // DELIBERATELY placed BEFORE skip_real_fdc/has_any_disk gating below:
    // a real WD1793 register (esp. the plain SECTOR register under test here)
    // is directly readable/writable regardless of whether a disk is in the
    // drive — only STATUS bits depend on media presence, and those are
    // synthesized separately (the #1F/#03-family stub right below, and the
    // real rvmWD1793 status bits elsewhere). Gating this on skip_real_fdc
    // (no disk mounted) left it fully unclaimed during the SYS ROM self-test
    // (which never has a disk mounted at that point) — floating-bus mismatch
    // on the very first OUT/IN(0xC3) pair → immediate self-test "Fail".
    bool cpm83 = (portDFFD & 0x20), rom14_83 = MemESP::romLatch, dos83 = ESPectrum::trdos;
    uint8_t fr83 = (address >> 5) & 0x3;
    // In the DOS&&!ROM14 SYS-ROM context (CPM not yet toggled on) ALL FOUR
    // shifted registers are the WD1793 — per the official Profi peripheral
    // map ("Основная периферия v0.03", CPM=0 & ROM14=0 BAS=0 ПЗУ SYS page):
    // #83=CMD/STATUS, #A3=TRACK, #C3=SECTOR, #E3=DATA, and RQ93 SYS = #3F
    // (dedicated branch below; 0x3F&0x9F≠0x83 so no overlap here).
    // HISTORY: fr was once restricted to 0/2 here on the belief that the
    // self-test's drive-select went through #A3 ("ROM 0x148D, OUT (#A3),A") —
    // that was a misread: 0x148D is `OUT (0x3F),A` (reset-release half of the
    // 0x147F drive-select routine; the whole routine only ever touches #3F),
    // and the self-test was actually fixed by the dedicated #3F SYS branch.
    // The leftover fr restriction bounced the BIOS boot loader's writes into
    // the case-0xa3/0xe3 SYS decode: OUT (#A3),track at ROM 0x15F5 became
    // profiFdcSysWrite(0) → bit2(reset)=0 → rvmWD1793Reset → track=0xFF →
    // every RDSEC RecordNotFound → the RESTORE↔RDSEC infinite retry loop
    // ("PQDOS BIOS boot hangs", hw log 2026-07-09: [FDC SYS] data=00 pc=15F7
    // + [FDC T2-STATUS] recNF=1 track=255 on all 20 reads). Same for the
    // SEEK-target write OUT (#E3) at ROM 0x15B3 (pc=15B5).
    if (PROFI && ((address & 0x9F) == 0x83) &&
        (cpm83 || (dos83 && !rom14_83))) {
      // FDDStep(false) here, NOT (true): this path is now reachable with NO
      // disk mounted (moved outside skip_real_fdc, see above) — force=true
      // unconditionally drives rvmWD1793Step()'s real state machine, which
      // was never previously exercised with fdd.disk[]==nullptr (force=true
      // reads were always gated behind !skip_real_fdc, i.e. a disk present).
      // The self-test's tight 0x140C round-trip loop (~254 back-to-back
      // OUT/IN pairs) calling that every iteration hard-faulted the board
      // (reboot loop, hw-confirmed 2026-07-08). force=false matches the
      // sibling WRITE path just below (already proven safe with no disk:
      // it's been reachable unconditionally all along) — with no disk, HLD/
      // HLT are never set, so this is a no-op step, which is fine: register
      // *contents* don't need FDC-state advancement to read back correctly.
      FDDStep(false);
      return rvmWD1793Read(&ESPectrum::fdd, fr83);
    }

    // Profi CP/M mode: when the selected drive has no disk, FDC status reads
    // must return NOT_READY | SEEK_ERROR (0x90) with BUSY=0.
    //
    // Without this, IN A,(0x1F) returns 0xFF (bus float — FDC input not handled),
    // and the DSKKE9A busy-wait at 0x4043-0x4060 (IN A,(0x1F); RRCA; JR C loop)
    // spins forever: the timeout at 0x4050 has been disabled by self-modifying code
    // from a previous successful operation, so there is no exit.
    //
    // Returning 0x90 (BUSY=0, NOT_READY=1, SEEK_ERROR=1):
    //   • bit 0 = 0  → RRCA carry = 0 → JR C not taken → busy-wait exits normally
    //   • bit 4 = 1  → AND 0x10 ≠ 0  → error path at 0x40BD (SCF/RET carry=1)
    if (PROFI && (portDFFD & 0x20) && !has_raw_disk &&
        (address & 0xE3) == 0x03) {
      return kRVMWD177XStatusNotReady | kRVMWD177XStatusSeek;
    }

    if (!skip_real_fdc && (ESPectrum::trdos || scorp_sysen || has_raw_disk)) {

      // Profi CP/M port 0x3F: per manual "Порты FDD", in the ROM14=1 & CPM=1
      // (MBOOTHDD) scheme #3F is the WD93 SYS register (RQ93) — read returns the
      // status (INTRQ bit7, DRQ bit6), used in the sector-read loop at 0x86A4
      // (IN A,(0x3F); AND 0xC0; JP M → INI from 0xE3). In ROM14=0 & CPM=1
      // (BOOTFDD) #3F is the WD track register — handled by case 0x23 below.
      // Gate matches the OUT(#3F) SYS write path: CPM=1 & ROM14=1.
      // THIRD context (CPM=0, ROM14=0, DOS=1 — the SYS-ROM self-test itself,
      // before CP/M is ever toggled on): #3F is ALSO the SYS register here.
      // Confirmed by disassembling github.com/andykarpov/karabas-pro's
      // bios_pqdos.hex (ROM 0x1432/0x1478, the FDD0:/FDD1: detect routine):
      // it computes a drive/side/reset/test control byte and writes it to
      // #3F while ROM14=0 and CPM has not been set — treating #3F as track
      // register there (case 0x23) meant the self-test's drive-select write
      // was silently dropped, so fdd.diskS never left its default and
      // FDD0:/FDD1: showed "Fail" even with a disk mounted (hw-confirmed
      // 2026-07-09).
      bool cpm3f = (portDFFD & 0x20), rom14_3f = MemESP::romLatch, dos3f = ESPectrum::trdos;
      if (PROFI && ((address & 0xFF) == 0x3F) &&
          ((cpm3f && rom14_3f) || (dos3f && !rom14_3f && !cpm3f))) {
        // SYS status poll — not counted as disk access.
        FDDStep(true);
        uint8_t v = 0;
        if (ESPectrum::fdd.control & kRVMWD177XDRQ)                        v |= 0x40;
        if (ESPectrum::fdd.control & (kRVMWD177XINTRQ | kRVMWD177XFINTRQ)) v |= 0x80;
        return v;
      }

      // Profi port #BF: per manual "Порты FDD" (table on p.22) + "Системный
      // регистр ВГ93 (RQ93)" (p.23), in the ROM14=0 & CPM=1 (BOOTFDD) scheme
      // #BF is the WD93 SYS register — same bit layout as #3F above (read:
      // INTRQ bit7, DRQ bit6; write: DRIVE0/1, RESET, HRDY, SIDE, ~DDEN —
      // already implemented by profiFdcSysWrite() on the write side via case
      // 0xa3 below). Only the READ side was missing: IN A,(#BF) fell through
      // this whole switch unclaimed (0xBF&0xE3==0xA3 has no read case),
      // returning floating-bus garbage instead of DRQ/INTRQ. PQDOS's boot
      // loader (romInUse=2, CPM=1/ROM14=0) polls #BF waiting for DRQ/INTRQ
      // and spun forever — hw-confirmed 2026-07-09 (log: tight IN(#7F)/IN(#BF)
      // loop at pc=BC84/BC8D, thousands of iterations/frame, "PQ-DOS
      // Loading..." hang).
      if (PROFI && (portDFFD & 0x20) && !MemESP::romLatch &&
          ((address & 0xFF) == 0xBF)) {
        FDDStep(true);
        uint8_t v = 0;
        if (ESPectrum::fdd.control & kRVMWD177XDRQ)                        v |= 0x40;
        if (ESPectrum::fdd.control & (kRVMWD177XINTRQ | kRVMWD177XFINTRQ)) v |= 0x80;
#if FDD_PORT_TRACE
        // Capture the FDC state while the boot loader spins on #BF with neither
        // DRQ nor INTRQ (v==0) — the "load hangs mid-sector" stall. Rate-limited.
        if (v == 0) {
          static uint64_t lastLog = 0;
          uint64_t now = time_us_64();
          if (now - lastLog > 500000) {
            lastLog = now;
            auto &f = ESPectrum::fdd;
            int dt = f.disk[f.diskS] ? (int)f.disk[f.diskS]->t : -1;
            Debug::log("[BF-STALL] state=%u ss=%u c=%u retry=%u cmd=%02X "
                       "trk=%u dt=%d sec=%u side=%u ctrl=%05X trkPend=%u fast=%u "
                       "fdiSecCnt=%d ldCyl=%d ldSide=%d ldUnit=%d dS=%u pc=%04X",
                       (unsigned)f.state, (unsigned)f.stepState, (unsigned)f.c,
                       (unsigned)f.retry, f.command, f.track, dt, f.sector, f.side,
                       (unsigned)f.control, (unsigned)f.trackLoadPending,
                       (unsigned)f.fastmode, f.fdiSectorCount,
                       f.diskLoadedCyl, f.diskLoadedSide, f.diskLoadedUnit,
                       (unsigned)f.diskS, Z80::getRegPC());
            // Dump the MFM stream around indx so we can see whether the data
            // mark (A1 A1 A1 FB) the byte-scan waits for is actually present.
            if (f.disk[f.diskS] && f.diskTrackBuf && f.diskTrackLen) {
              uint32_t ix = f.disk[f.diskS]->indx;
              uint32_t tl = f.diskTrackLen;
              char sids[96]; int p = 0;
              for (int n = 0; n < f.fdiSectorCount && n < 10 && p < 80; n++)
                p += snprintf(sids + p, sizeof(sids) - p, "%u:%02X ",
                              (unsigned)f.fdiSectorIdPos[n],
                              (unsigned)f.fdiSectorFlags[n]);
              Debug::log("[BF-STALL2] indx=%u trkLen=%u idPos/flags: %s",
                         (unsigned)ix, (unsigned)tl, sids);
              if (ix < tl) {
                char hx[80]; int q = 0;
                for (int i = -4; i <= 19 && q < 70; i++) {
                  int a = (int)ix + i;
                  if (a >= 0 && a < (int)tl)
                    q += snprintf(hx + q, sizeof(hx) - q, "%02X ",
                                  f.diskTrackBuf[a]);
                }
                Debug::log("[BF-STALL2] buf[indx-4..+19]: %s", hx);
              }
            }
          }
        }
#endif
        return v;
      }

      // SPI-flash ports (#C7/#87/#A7/#E7/#67 per Karabas-Pro dev manual) are
      // reserved for the on-board flash chip regardless of CPM/ROM14/DS80
      // state — real hardware never routes them to the WD1793. The (address &
      // 0xe3) alias mask below was widened to catch the #FF/#BF "families"
      // for OTHER hw-confirmed cases, but #A7 (aliases #BF/case 0xa3) and #67
      // (aliases #7F DATA reg/case 0x63) collide with it: PQDOS's own SPI-
      // flash probe (bank0 ROM ~0x28xx, IN A,(#A7)/#C7 polling FLASH_READY)
      // got back bogus WD1793 status/data instead of flash status — hw log
      // 2026-07-09. #C7/#87 happen not to alias into this mask, but exclude
      // all 5 for correctness/documentation symmetry with the write side.
      if (PROFI) {
        uint8_t lo8spiEx = address & 0xFF;
        if (lo8spiEx == 0x67 || lo8spiEx == 0x87 || lo8spiEx == 0xA7 ||
            lo8spiEx == 0xC7 || lo8spiEx == 0xE7)
          goto skip_fdc_alias_switch;
      }
      // ZX-Evo: the FPGA decodes the WD1793 by the WHOLE low byte (zports.v
      // loa==VGCOM/VGTRK/VGSEC/VGDAT), so #2F, #4F, #6F, #8F... are no port
      // at all and read #FF. EvoProfROM's TR-DOS reads #2F as its per-drive
      // "real/virtual" flags (bit 7 drive A, bit 6 drive B): the Beta alias
      // gave it the TRACK register, bit 7 clear, and every sector went through
      // the ProfROM HDD-driver path with its ~110 ms motor spin-up each.
      if (Z80Ops::isAtm && Atm::evo && (address & 0x1F) != 0x1F)
        goto skip_fdc_alias_switch;

      switch (address & 0xe3) {
      case 0x03:
        // Port #1F is shared: WD1793 status register AND the standard Kempston
        // joystick (decodes A5=0). With a raw disk mounted (e.g. TD0/Pro CP/M
        // images stay mounted while a game runs), this FDC branch shadowed the
        // Kempston read below and broke the joystick. Per Karabas-Pro manual
        // p.24 the FDC owns #1F only when CPM=1 (DOS=0) — i.e. an active loader
        // context: TR-DOS ROM paged in or Profi CP/M mode. Otherwise (a running
        // game polling the joystick) let it fall through to the Kempston block.
        if (Config::joystick == JOY_KEMPSTON && !ESPectrum::trdos && !scorp_sysen &&
            !(PROFI && (portDFFD & 0x20)))
          break;
        // fallthrough — FDC owns #1F in loader/CP-M context
      case 0x23:
      case 0x43:
      case 0x63:
        FDDStep(false);
        return rvmWD1793Read(&ESPectrum::fdd, ((address >> 5) & 0x3));

      case 0xa3:
        // Port #BF (address & 0xe3 == 0xa3) is the RQ93 SYS register only in
        // ROM14=0 & CPM=1 (BOOTFDD). When ROM14=1 the SYS register moves to #3F
        // (MBOOTHDD scheme, handled before this switch) and #BF is reassigned
        // to extended periphery.
        if (!PROFI || MemESP::romLatch)
          break;
        goto fdc_sys_status;
      case 0xe3:
        // Port #FF is the Beta128 SYS register ONLY when the TR-DOS ROM is
        // paged in (real Beta128 decodes its FDC ports only while its ROM is
        // active). With a raw disk merely mounted but TR-DOS not paged (e.g. a
        // 48K program running with an FDI/UDI image still mounted), #FF must
        // float — otherwise IN A,(0xFF) returns FDC status (~0x00) instead of
        // the floating bus, breaking floating-bus reads (games + halt2int's
        // Float test → "Unknown"). On Profi trdos is permanently asserted
        // (SYSEN), so its SYS-register path is unaffected. Scorpion's SYSEN is
        // a separate latch (1FFD D1) — the service monitor selects drives via
        // #FF too, so it counts as "TR-DOS paged" here.
        if (!ESPectrum::trdos && !scorp_sysen)
          break;
        // Port #FF (and #FF-family) is the SYS register only in the standard
        // scheme (CPM=0). In CP/M the SYS register is at #BF/#3F and the
        // #FF-family belongs to extended periphery (IDE etc.) — see the write
        // path. So do NOT return FDC status for these ports in CP/M mode.
        if (PROFI && (portDFFD & 0x20))
          break;
      fdc_sys_status: {
        // SYS-register status read: bit 7 = INTRQ, bit 6 = DRQ (Beta-128
        // ordering, verified on Profi 5.06 SYS-ROM at 0x07A4: `JP M`).
        // Pure status poll — not counted as disk access (would pin the LED).
        FDDStep(true);
        uint8_t v = 0;
        if (ESPectrum::fdd.control & kRVMWD177XDRQ)                        v |= 0x40;
        if (ESPectrum::fdd.control & (kRVMWD177XINTRQ | kRVMWD177XFINTRQ)) v |= 0x80;
        return v;
      }
      }
    skip_fdc_alias_switch: ;
    }

    // Same RTC:: singleton, Karabas-Pro's OWN native port interface (dev manual
    // v1.01, distinct from the Gluk #DFF7/#BFF7 pair above):
    //   #FF/#BF = AS (address latch, write-only, low byte only, bit6 don't-care)
    //   #DF/#9F = DS (data, R/W, low byte only, bit6 don't-care)
    // Full CS per the manual: (CPM=1&&ROM14=1)||(DOS=1&&ROM14=0). Placed HERE
    // (after the Beta-128/FDC switch above, instead of using the same early
    // spot as the Gluk ports) so it only ever fires once FDC has had first
    // refusal on #FF/#BF: the switch above already `return`s for every case it
    // claims and only reaches here via `break` (declined) or by never entering
    // at all (skip_real_fdc, or trdos==false && !has_raw_disk). Confirmed via a
    // real PC dump (2026-07-08, PQDOS BIOS 0.41h1 self-test, romInUse=0,
    // romLatch=0, no disk mounted -> skip_real_fdc=true, FDC inert) that the
    // boot-time RTC-format patch (pqdos_rtc_patch.asm get_ad/set_ad) runs
    // exactly in this ROM14=0 window and NEEDS the DOS=1&&ROM14=0 branch —
    // dropping it (as an earlier revision of this code did, to dodge a
    // *theoretical* collision with FDC case 0xa3 when a disk IS mounted) left
    // #BF/#9F unclaimed by anyone during the self-test, which is why RTC kept
    // showing Fail even after the port decode itself was verified correct.
#if RTC_PORT_TRACE
    // Unconditional probe log: fires even when the gate is false, so a trace
    // capture shows whether PQDOS ever touches #FF/#BF/#DF/#9F at all, and
    // with what cpm/rom14/trdos state, when the gate doesn't pass.
    if (PROFI) {
      uint8_t lo8t = address & 0xFF;
      if ((lo8t | 0x40) == 0xFF || (lo8t | 0x40) == 0xDF) {
        static uint32_t pin_n = 0;
        if (++pin_n <= 150 || (pin_n & 0x3FF) == 0)
          Debug::log("[RTC-AS/DS IN probe] addr=%04X lo=%02X cpm=%d rom14=%d trdos=%d pc=%04X n=%u",
                     address, lo8t, (portDFFD & 0x20) != 0, MemESP::romLatch,
                     ESPectrum::trdos, Z80::getRegPC(), (unsigned)pin_n);
      }
    }
#endif
    if (PROFI) {
      bool cpm = (portDFFD & 0x20), rom14 = MemESP::romLatch, dos = ESPectrum::trdos;
      if ((cpm && rom14) || (dos && !rom14)) {
        uint8_t lo8 = address & 0xFF;
        if ((lo8 | 0x40) == 0xDF) {
          // RTC off → static response (UIP-clear on status regs) so ROMain's
          // boot MC146818 UIP-wait exits instead of spinning on 0xFF forever.
          uint8_t rv = Config::rtc_enabled ? RTC::readData() : RTC::readDisabled();
#if RTC_PORT_TRACE
          Debug::log("[RTC-DS IN] sel=%02X -> %02X pc=%04X", RTC::dbgSel(), rv, Z80::getRegPC());
#endif
          return rv;
        }
        // #FF/#BF (AS) is write-only per the manual — no read defined.
      }
    }

    /// if (ESPectrum::ps2mouse && Config::mouse == 1)
    // Karabas-Pro manual p.25-27: Kempston Mouse gate is "CPM=0" — in CP/M
    // mode #xxDF ports are reassigned to extended periphery (e.g. RTC #DF).
    // Decode: the manual specifies FULL 16-bit addresses (#FADF/#FBDF/#FFDF),
    // so on Profi we match them exactly — the classic partial &0x05FF decode
    // aliased e.g. #0ADF onto the buttons port, which is exactly the address
    // ROMain's Karabas-RTC presence probe reads (reg 0x0A in A → IN A,(#DF)),
    // and a non-0xFF answer there fakes an RTC.
    // Elsewhere the high byte follows the ORIGINAL Kempston interface (k1.spdns.de,
    // "decodes address lines A5, A8, A9 and A10"): X = A10..A8 011, Y = 111, buttons =
    // A9=1 A8=0 with A10 free. The low byte stays the full #DF — the original looks at
    // A5 alone, which here would steal Kempston joystick / Beta reads.
    if (!(PROFI && (portDFFD & 0x20)) && NextReg::portOn(NextReg::PE_MOUSE)) {
      const bool lowDF = (address & 0xff) == 0xdf;
      const uint16_t hi = address & 0x0700;
      if (PROFI ? address == 0xFBDF : (lowDF && hi == 0x0300)) {
        LED::touchR(LED::KEMPMOUSE);
        return (uint8_t)ESPectrum::mouseX;
      }
      if (PROFI ? address == 0xFFDF : (lowDF && hi == 0x0700)) {
        LED::touchR(LED::KEMPMOUSE);
        return (uint8_t)ESPectrum::mouseY;
      }
      if (PROFI ? address == 0xFADF : (lowDF && (hi & 0x0300) == 0x0200)) {
        LED::touchR(LED::KEMPMOUSE);
        // No mouse ever attached → keep the bus-float 0xFF so presence
        // detection (buttons==0xFF) still reads "absent".
        if (!ESPectrum::mouseSeen) return 0xff;
        // Wheel mouse, one layout on every machine (Karabas-Pro manual p.25, the
        // DIY interface in DonNews #19, the ZX Next): bit0=R, bit1=L, bit2=M (all
        // active low), bit3 tied to 1, bits 4-7 = a 4-bit up/down wheel counter
        // (+1 per notch scrolled up).
        //
        // A CLASSIC two-button mouse drives only bits 0-1 and floats bits 2-7
        // high, i.e. the idle byte is 0xFF — and software tests for exactly that.
        // Workbench +3e does `IN A,(#FADF) / CP #FF / JR NZ` per frame (pointer
        // routine at RAM #EBC6) and reads anything else as "a button is down",
        // which is what left its whole GUI unresponsive (hw 2026-09-14). The
        // wheel counter is free-running and every driver reads DELTAS, so its
        // power-up value is ours to choose: ESPectrum::mouseWheel starts at 0x0F,
        // which makes an untouched wheel mouse answer that same 0xFF. Only a
        // wheel actually turned (or a middle click) can confuse such software —
        // as it would on real hardware, where the machine reset that re-centres
        // our counter is the same way out.
        return (uint8_t)(((ESPectrum::mouseWheel & 0x0F) << 4) | 0x08 |
                         (ESPectrum::mouseButtonM ? 0 : 0x04) |
                         (ESPectrum::mouseButtonL ? 0 : 0x02) |
                         (ESPectrum::mouseButtonR ? 0 : 0x01));
      }
    }

    // Profi FDC stub: return WD1793 "no disk" sequence so boot ROM's FDC
    // detection fails cleanly instead of hanging in its wait-for-BUSY loop.
    // Stateful: returns 0x81 (BUSY|NOT_READY) once after an OUT command, then
    // 0x90 (SEEK_ERROR|NOT_READY) — ROM sees error at 0x073D → gives up on FDC.
    // Applies when SYS ROM is active (Profi BIOS probes FDC even with SYSEN).
    if (PROFI && MemESP::romInUse == 0 && (address & 0xE3) == 0x03) {
      if (profi_fdc_busy) {
        profi_fdc_busy = 0;
        return 0x81; // BUSY|NOT_READY — exits ROM wait-for-busy at 0x0710
      }
      return 0x90; // SEEK_ERROR|NOT_READY — fails FDC presence check at 0x073D
    }

    // Kempston Joystick
    // Standard Kempston decodes A5=0 — always honored so games like Dizzy
    // that read port 0x1F keep working even when an alternate kempstonPort
    // (0x37, 0x5F) is selected for boards that also map joystick reads there.
    // Karabas-Pro manual p.24: gate is "CPM=0 & DOS=0" — in CP/M mode the
    // port #1F belongs to the FDC and Kempston must stay off the bus.
    if (Config::joystick == JOY_KEMPSTON && !Z80Ops::isNext &&   // Next: NextPorts::joyRead
        !(PROFI && (portDFFD & 0x20)) &&
        NextReg::portOn(p8 == 0x37 ? NextReg::PE_37 : NextReg::PE_1F)) {
      if (((p8 & 0x20) == 0) || (p8 == Config::kempstonPort)) {
        LED::touchR(LED::KEMPJOY);
        return ia ? (port[Config::kempstonPort] ^ 0xA0)
                  : (uint8_t)(port[Config::kempstonPort] | g_len_kemp_hi);   // Leningrad-1: D5-D7 float
      }
    }

    // Fuller Joystick
    if (Config::joystick == JOY_FULLER && p8 == 0x7F)
      return port[0x7f];

    // Sound (AY-3-8912)
    if (ESPectrum::AY_emu && NextReg::portOn(NextReg::PE_AY)) {
      if ((address & 0xC002) == 0xC000) {
        LED::touchR(LED::AY);
        AySound* chip = ayChipFor(address);
        // TurboSound FM status mode (see the #F8..#FF select in Ports::output):
        // the YM2203 status byte is bit 7 = BUSY plus the two timer-overflow
        // flags in bits 1..0. BUSY is always clear — every register write here
        // completes inside the OUT, so there is nothing to wait for, and a driver
        // polling BUSY has to see it go away or it spins forever (hw 2026-08-07).
        // The timer flags are real (OpnFm runs both timers); with no FM half
        // allocated they read 0, which is the same "idle" answer as before.
        uint8_t rd;
        if (AySound::ts_status_read) {
#if TSFM_TRACE
          tsfmProbe(true);
#endif
          OpnFm* fm = opnfm[AySound::selected_chip];
          rd = fm ? fm->status() : 0x00;
        } else {
          rd = chip ? chip->getRegisterData() : 0xFF;
        }
        if (ia) {
          return rd | Alf::newBit;
        }
        return rd;
      }
    }
    // Scorpion DOES have the port-#FF floating bus (see CPU::reset) — include it
    // here. Pentagon/Profi keep 0xFF (no float bus). The 128K "IN #7FFD rewrites
    // the latch" quirk below is a 128K-ULA artifact and must stay OFF for
    // Scorpion (it has its own paging; a stray float-bus read would corrupt it).
    if (!(Z80Ops::isPentagon || PROFI || Z80Ops::isTsconf)) {
#if HALT2INT_TRACE
      if (address == 0xFFFF)
        Debug::log("[FLOAT-IN] addr=%04X ts=%u ia=%d", address, CPU::tstates, (int)ia);
#endif
      data = getFloatBusData();
#if SCORP_FF_TRACE
      if (Z80Ops::isScorpion && (address & 0xFF) == 0xFF) {
        static uint32_t fn=0; fn++;
        if ((fn & 0x3F) == 0) {
          unsigned ts=CPU::tstates; int ln=(int)(ts/224)-64;
          Debug::log("[FFval] data=%02X ts=%u line=%d grmem=%p offAtt184=%u",
            data, ts, ln, (void*)VIDEO::grmem,
            (unsigned)VIDEO::offAtt[184>=192?0:184]);
        }
      }
#endif
      // ATM-Turbo: its paging is Atm::remap()'s alone (it owns ramCurrent[] and
      // derives videoLatch/bankLatch from its own #7FFD copy). The BIOS 1.07.13 reads
      // #7DFD at boot (0x809E), which this loose decode matched — 0xFF from the bus
      // paged RAM 7 in, set the 48 lock and flipped the screen to page 7 behind the
      // memory manager's back (hw 2026-09-26: menu drawn in pages 5/1, junk shown).
      if ((!Z80Ops::is48) && (!Z80Ops::isP3) && !Z80Ops::isScorpion && !Z80Ops::isAtm && !Z80Ops::isNext &&
          ((address & 0x8002) == 0) &&
          (!Z80Ops::isALF || (address & 0x0080))) { // ALF: #7FFD reflect, A7=1 only
        LED::touchR(LED::RAM);
        // //  Solo en el modelo 128K, pero no en los +2/+2A/+3, si se lee el
        // puerto
        // //  0x7ffd, el valor leído es reescrito en el puerto 0x7ffd.
        // //  http://www.speccy.org/foro/viewtopic.php?f=8&t=2374
        if (!MemESP::pagingLock) {
          MemESP::pagingLock = bitRead(data, 5);
          uint32_t page = (data & 0x7);
          if (MEM_PG_CNT > 64) {
            page += portAFF7 * extendedZxRamPages();
            uint32_t pages =
                ram_pages + butter_pages + psram_pages + swap_pages;
            if (page >= pages) {
              page = (data &
                      0x7); // W/A: protection of incorrect page selection logic
            }
          }
          if (MemESP::bankLatch != page) {
            C16_BANK();
            MemESP::bankLatch = page;
            MemESP::plug16(3, MemESP::ram[page].sync(3), page & 0x01);
            if (__builtin_expect(Z80Ops::isElm, 0)) Elm::remap();
          }
          if (MemESP::videoLatch != bitRead(data, 3)) {
        C16_FLIP();
            MemESP::videoLatch = bitRead(data, 3);
            if (PROFI && (portDFFD & 0x80)) {
              VIDEO::grmem = MemESP::videoLatch ? MemESP::ram[6].direct() : MemESP::ram[4].direct();
              uint32_t clrPage = MemESP::videoLatch ? 58 : 56;
              uint32_t totPages = ram_pages + butter_pages + psram_pages + swap_pages;
              VIDEO::profi_clrmem = (clrPage < totPages) ? MemESP::ram[clrPage].direct() : nullptr;
            } else {
              VIDEO::grmem = MemESP::videoLatch ? MemESP::ram[7].direct() : MemESP::ram[5].direct();
              if (PROFI) VIDEO::profi_clrmem = nullptr;
            }
            VIDEO::gigascreenAutoFlip();          // Gigascreen Auto: the displayed page changed
            if (VIDEO::mode16col_enabled) VIDEO::mode16colUpdatePlanes();
          }
          MemESP::romLatch = bitRead(data, 4);
          if (!ESPectrum::trdos) {
            // Profi: 7FFD bit4 selects bank 2 (128K compat) vs bank 3 (SOS)
            // — banks 0 (SYS) and 1 (TR-DOS) are reserved for SYSEN/DOSEN.
            MemESP::romInUse = (PROFI)
                ? (MemESP::romLatch ? 3 : 2)
                : MemESP::romLatch;
            MemESP::recoverPage0();
          }
        }
      }
    }
  }
  return data;
}

__attribute__((noinline)) uint8_t Ports::inputProfi(uint16_t address) { return inputImpl<true>(address); }

#if NEXT_TRACE
extern void nxIoNote(uint16_t port, uint32_t us, bool out);   // NextReg.cpp
#endif
// Spectrum Next register ports 0x243B / 0x253B: ~2500 accesses a frame in
// TX-1696 (raster polls), each walking the whole decode chain into the flash
// NextPorts handler (~0.7-1 us). Same timing as that path: 1 T early + the late
// I/O part (contended on reads, not on writes — NextPorts::output's return).
static inline __attribute__((always_inline)) bool nxRegPort(uint16_t address) {
  return Z80Ops::isNext && (address == 0x253B || address == 0x243B);
}
#if HOST_BUILD
uint32_t g_host_ins[256], g_host_in_n;   // host bench: INs per low port byte (PICOSPECCY_PCLOG)
#endif
IRAM_ATTR uint8_t Ports::input(uint16_t address) {
#if HOST_BUILD
  g_host_ins[address & 0xFF]++; g_host_in_n++;
#endif
  if (__builtin_expect(Z80Ops::isProfi, 0)) { return inputProfi(address); }
  if (__builtin_expect(Z80Ops::isSam, 0)) return Sam::portIn(address);
  if (__builtin_expect(Z80Ops::isEnt, 0)) return Ep::portIn(address);
  if (__builtin_expect(Z80Ops::isLynx, 0)) return Lynx::portIn(address);
  if (nxRegPort(address) && Config::numPortReadBP == 0) {
    const bool c = MemESP::ramContended[address >> 13];
    VIDEO::Draw(1, c);
    p_states = CPU::tstates;
#if NEXT_TRACE
    const uint32_t t0 = timer_hw->timerawl;
#endif
    ioContentionLate(c);
    const uint8_t v = address == 0x243B ? NextReg::selected : NextReg::read(NextReg::selected);
#if NEXT_TRACE
    nxIoNote(address, timer_hw->timerawl - t0, false);
#endif
    return v;
  }
#if NEXT_TRACE
  // ONE call site: with two, GCC inlined inputImpl<false> into this RAM function
  // twice (+4.7 KB of SRAM, and +5.5 KB in output() — the trace build ran out of
  // heap in Config::load on DVp2w, 2026-11-15).
  {
    const bool nx = Z80Ops::isNext;
    const uint32_t t0 = nx ? timer_hw->timerawl : 0;
    const uint8_t v = inputImpl<false>(address);
    if (nx) nxIoNote(address, timer_hw->timerawl - t0, false);
    return v;
  }
#else
  return inputImpl<false>(address);
#endif
}

// Profi CP/M system (RQ93) register write: drive select, soft-reset, HLT/test,
// side select (bit4: 1→side0, 0→side1) and density (bit5: ~DDEN). Shared by the
// standard scheme (SYS at 0xBF/0xFF) and the Dos5 5.30 shifted scheme, where the
// MBOOTHDD loader addresses the SYS register at 0x3F (not 0xBF). Without routing
// 0x3F here it landed in the WD TRACK register (0x3F&0xe3==0x23), so the
// side-select OUT(0x3F),0x1C was silently lost and fdd.side stuck → side-compare
// rejected the catalog on track0/side0 → "FDD Read Error".
static inline void profiFdcSysWrite(uint8_t data) {
#if FDD_PORT_TRACE
  // Some ROMs pulse just the HLT bit (bit3) in a tight software-timed wait loop —
  // logging every single write there floods/garbles the UART (thousands of lines
  // that only ever alternate bit3) and drowns out the far rarer, more useful
  // [FDC CMD] trace. Dedupe on everything EXCEPT bit3, so a genuine drive/reset/
  // side/density change still logs even while HLT happens to be mid-pulse.
  static uint8_t lastData = 0xFF; // no register write is 0xFF at reset, forces first log
  if ((data & ~0x08) != (lastData & ~0x08)) {
    lastData = data;
    Debug::log("[FDC SYS] data=%02X drv=%d reset=%d hlt(bit3)=%d side(bit4)=%d dden=%d pc=%04X",
               data, data & 3, (int)((data & 0x04) == 0), (int)((data & 0x08) != 0),
               (int)((data & 0x10) != 0), (int)((data & 0x20) == 0),
               Z80::getRegPC());
  }
#endif
  // Change active disk unit. Full 2-bit select (4 units), per the Karabas-Pro
  // dev manual RQ93 register (DRIVE bits 0-1). ZXMAK2's classic-Profi model
  // masked this to 1 bit (2 physical drives, WD1793.cs:227) and we used to
  // follow it on Profi — but that aliased C: onto A: (and D: onto B:), so a
  // TR-DOS "LIST C:" showed drive A's catalog and units 2/3 were unreachable.
  uint8_t new_drive = data & 0x3;
  if (ESPectrum::fdd.diskS != new_drive) {
    ESPectrum::fdd.diskS = new_drive;
    if (ESPectrum::fdd.disk[ESPectrum::fdd.diskS] != NULL &&
        ESPectrum::fdd.side &&
        ESPectrum::fdd.disk[ESPectrum::fdd.diskS]->sides == 1)
      ESPectrum::fdd.side = 0;
    ESPectrum::fdd.sclConverted = false;
    // Fastmode is per-disk: re-evaluate it for the newly selected drive so a
    // raw image in one slot doesn't force a standard disk in another to slow.
    rvmWD1793UpdateFastmode(&ESPectrum::fdd);
  }

  if (!(data & 0x4)) {
    rvmWD1793Reset(&ESPectrum::fdd);
    profi_nodisk_reissue_cnt = 0;
    profi_shifted_fdc = false;
  }

  if (data & 0x8)
    ESPectrum::fdd.control |= kRVMWD177XTest;
  else
    ESPectrum::fdd.control &= ~kRVMWD177XTest;

  if (data & 0x10)
    ESPectrum::fdd.side = 0;
  else {
    if (ESPectrum::fdd.disk[ESPectrum::fdd.diskS] != NULL)
      ESPectrum::fdd.side =
          ESPectrum::fdd.disk[ESPectrum::fdd.diskS]->sides == 1 ? 0 : 1;
    else
      ESPectrum::fdd.side = 1;
  }

  // RQ93 bit 5: ~DDEN (0=MFM double density, 1=FM single density)
  if (data & 0x20)
    ESPectrum::fdd.control &= ~kRVMWD177XDDEN;
  else
    ESPectrum::fdd.control |= kRVMWD177XDDEN;
}

void Ports::fdcSysWrite(uint8_t data) { profiFdcSysWrite(data); }

// GMX ProfROM 0x0100-0x010F read tap: armed only while the SERVICE bank sits at
// 0x0000 with ROM actually mapped (ZXMAK2 MemoryScorpionProfRom256 gates on SYSEN;
// MAME taps 0x0100-0x010C when (bank & 3) == SYS && !romram). Recomputed on every
// romInUse change for Scorpion, so the hot-path test in peek8/fetchOpcode is one
// almost-always-false global load.
#if GMX_TRACE
// Scorpion GMX paging trace (-DGMX_TRACE=ON): every ROM-bank transition, GMX
// register write, magic reset and TR-DOS trap event, capped so the boot
// sequence fits the UART without stalling emulation. Shared with Z80_JLS.cpp.
uint32_t g_gmxTraceN = 0;
// The budget must be spent on DISTINCT events. The firmware's paging is full of
// tight cycles that repeat hundreds of times and say nothing after the first pass
// — the loader's RAM sizing (1FFD D4 at pc=6A78), the service monitor's
// byte-at-a-time thunk (1FFD D1 at pc=E4FC/E506, a 4-line cycle run 1000+ times)
// and its plane-4/5 dance (7EFD C0/D0 + 1FFD 12/10 at pc=E3FD/E448/E429/E4E7, an
// EIGHT-line cycle) each burn the whole budget on their own, and both a working
// boot and a broken one die inside them — which made the traces indistinguishable
// (hw 2026-08-31, three rounds lost to it).
//
// So: keep a ring of recent line HASHES and suppress anything matching one of
// them, counting the suppressions and reporting the tally when a genuinely new
// line arrives. Hashes, not strings, because the window has to be deep enough for
// the longest cycle — 32 × 4 B is both deeper and smaller than the 4 × 96 B of
// full lines it replaces (which caught the 4-line cycle and missed the 8-line
// one). A hash collision only costs one suppressed line, and the tally says how
// many were dropped. No PC or port is hard-coded as noise.
#define GMXT_RING 32
static uint32_t gmxt_ring[GMXT_RING];
static uint8_t  gmxt_ring_w = 0;
static uint32_t gmxt_reps = 0;

void gmxTrace(const char* fmt, ...) {
    char buf[144];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    uint32_t h = 2166136261u;                       // FNV-1a
    for (const char* p = buf; *p; p++) { h ^= (uint8_t)*p; h *= 16777619u; }
    if (!h) h = 1;                                  // 0 marks an empty slot
    for (int i = 0; i < GMXT_RING; i++)
        if (gmxt_ring[i] == h) { gmxt_reps++; return; }   // in the cycle: no budget
    if (g_gmxTraceN >= 600) return;
    if (gmxt_reps) {
        g_gmxTraceN++;
        Debug::log("[GMX] ... %u repeated lines collapsed", (unsigned)gmxt_reps);
        gmxt_reps = 0;
    }
    gmxt_ring[gmxt_ring_w] = h;
    gmxt_ring_w = (uint8_t)((gmxt_ring_w + 1) % GMXT_RING);
    g_gmxTraceN++;
    Debug::log("%s", buf);
}

// The 1 Hz heartbeat must NOT share the event budget: it exists precisely for the
// case where the firmware has wedged and stops producing events, which is also
// when the budget has just been burned by whatever cycle it is stuck in. Its own
// (generous) cap keeps a forgotten session from filling the disk.
void gmxTraceHb(const char* fmt, ...) {
    static uint32_t hb = 0;
    if (hb >= 900) return;                 // 15 minutes at 1 Hz
    hb++;
    char buf[144];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    Debug::log("%s", buf);
}

void gmxTraceReset() {
    g_gmxTraceN = 0;
    gmxt_reps = 0;
    gmxt_ring_w = 0;
    for (int i = 0; i < GMXT_RING; i++) gmxt_ring[i] = 0;
}
#endif

static inline void gmxTapUpdate() {
  // The legacy ProfROM 0x0100-0x010F read tap is DISABLED on GMX (hw trace
  // 2026-08-31): the v2.94 service monitor (plane 4 bank 2) checksums its whole
  // 16K with 1FFD D1 set — the CPI loop at 0x31B8 reads straight through
  // 0x0100-0x010F, and the tap flipped the plane to 0 mid-execution
  // (GMX_TRACE: "[GMX romU] 18->2 ... plane=0 pc=31B9"), landing the CPU in
  // plane 0's DATA bank — the striped-screen crash. The GMX firmware switches
  // planes exclusively via #7EFD D4-6 (same trace: every deliberate plane
  // change is a 7EFD write from the RAM thunks at E3FD/E429); the 0x010x tap
  // belongs to the ProfROM add-on for the Yellow/Green boards (ZXMAK2
  // MemoryScorpionProfRom256 — ZXMAK2 has no GMX machine at all, and MAME's
  // scorpiongmx only inherits the tap from scorpiontb). Keep gmxProfRomTap /
  // kProfPlaneMap for a future ProfROM romset — the arming condition there
  // was ((romInUse & 3) == 2) && !page0ram, on M1 ONLY (the data-read hook in
  // peek8 is what fired on the checksum; ZXMAK2 subscribes both, but ZXMAK2
  // never ran this firmware).
  g_gmx_tap = false;
  // ...but it IS the mechanism on the plain ProfROM romset (R_SCORP_PROF), which
  // is the firmware ZXMAK2's gate was written against. Armed exactly like its
  // BusProfRomGate: only while SYSEN (1FFD D1 — the service bank at 0x0000) and
  // only while ROM is actually visible there. BOTH hooks fire for this romset
  // (Z80Ops::peek8 and Z80Ops::fetchOpcode, CPU.cpp): the ordinary plane switch
  // is the DATA read of the trampoline `LD HL,#010C / LD L,(HL)` that plane N
  // bank 0 copies into RAM, and the M1 half serves the cross-plane jumps
  // (plane 1 bank 3 does JP #010E at bank offset 0x0030). Shipping this M1-only
  // was the 2026-09-04 bug — ProfROM ran its RAM test and then fell back into
  // plane 0's 128 ROM ("black screen, then 48K"). What must stay off is GMX's
  // tap (its own monitor sweeps the window while checksumming itself).
  if (g_scorp_prof) {
    g_gmx_tap = (Ports::port1FFD & 0x02) && !MemESP::page0ram && !MemESP::newSRAM;
#if GMX_TRACE
    // A plane switch that silently does not happen is THE ProfROM failure mode
    // (hw 2026-09-04), and it looks like nothing at all in a trace — so log the
    // arm state itself, not just the fires.
    { static int8_t was = -1;
      if ((int8_t)g_gmx_tap != was) {
        was = (int8_t)g_gmx_tap;
        GMXT("[PROF arm] tap=%d 1FFD=%02X p0ram=%u romU=%u pc=%04X",
             (int)g_gmx_tap, Ports::port1FFD, (unsigned)MemESP::page0ram,
             (unsigned)MemESP::romInUse, Z80::getRegPC());
      } }
#endif
  }
  if (g_scorp_prof) profRegisterLiveOverlay(MemESP::romInUse);
  // GMX banks are stored deduplicated + as overlays over ROMs already in flash
  // (scorpion_gmx_banks.h). MemESP's overlay registry keys ONE overlay per base
  // pointer, and several GMX banks derive from the SAME base (plane 1 and plane 4
  // both patch the Sinclair 128K halves) — so the registration is DYNAMIC: every
  // romInUse change lands here (scorpionRomUpdate / gmxTapRecheck) and re-registers
  // the overlay of the bank now live at 0x0000. Only the live bank's pointer is
  // ever consulted, so a stale entry for a base that is not paged in is harmless.
  // For a raw bank this registers nullptr — a no-op. The table itself must be
  // touched only from Config.cpp (see gmxRegisterLiveOverlay's comment).
  if (g_scorp_gmx) gmxRegisterLiveOverlay(MemESP::romInUse);
}

// The 0xC000 RAM page from all three latches: 7FFD bits 0-2 (low3), 1FFD D4 (+8),
// and on GMX the #DFFD 3 extra bits (<<4) — 128 pages = 2 MB (MAME scorpiongmx).
// Bounds W/A like the Profi combine: never walk off the page strip.
// Nemo KAY's 7FFD D7 (the 1 MB page bit) — the only 7FFD bit that the Scorpion
// latches do not already keep. Cleared with port1FFD on every machine reset.
uint8_t Ports::kay7FFDd7 = 0;


// Scorpion ROM select — MAME's hardware-derived function (sinclair/scorpion.cpp):
//   rom = 1FFD D1 ? 2 : ((dos << 1) | 7FFD D4)
// bank0/1 = BASIC-128/BASIC-48, bank2 = service monitor, bank3 = TR-DOS. Note the
// quirk that IS the hardware: in DOS with the 128 ROM selected (D4=0) the SERVICE
// page appears, not TR-DOS — normal TR-DOS software always runs with D4=1.
// GMX: the bank lands inside the live ProfROM plane (romInUse = plane*4 + bank),
// and 1FFD D2 hard-wires the DOS page at 0x0000 (overriding even RAM0) with the
// Beta interface forced on — MAME scorpiongmx scorpion_update_memory.
// The ONLY place Scorpion's rom bank is derived — callers: the #1FFD handler, the
// Scorpion arm of the #7FFD rom-select, check_trdos entry/exit, the .z80 loader.
// recoverPage0() already orders newSRAM > page0ram > rom[romInUse], which matches
// the hardware (RAM0 wins over the service override).
void Ports::scorpionRomUpdate() {
#if GMX_TRACE
  uint8_t gmxt_prev = MemESP::romInUse;
#endif
  if (g_scorp_gmx && (port1FFD & 0x04)) {
    MemESP::romInUse = (gmxPlane << 2) | 3;
    ESPectrum::trdos = true;   // Beta on; check_trdos holds DOS while D2 is set
    MemESP::plugPtr16(0, MemESP::rom[MemESP::romInUse].direct());
    gmxTapUpdate();
#if GMX_TRACE
    if (MemESP::romInUse != gmxt_prev)
      GMXT("[GMX romU] %u->%u D2-hold 1FFD=%02X plane=%u pc=%04X",
           gmxt_prev, (unsigned)MemESP::romInUse, port1FFD, gmxPlane, Z80::getRegPC());
#endif
    return;
  }
  // Nemo KAY: the ROM's A15 is 1FFD D3 XOR the DOS line, A14 is 7FFD D4 — same
  // four roles, but D3 swaps the pair instead of D1 overriding it (UnrealSpeccy
  // MM_KAY: rom1 = (1ffd >> 2) & 2; if (TRDOS) rom1 ^= 2). So D3 with DOS off shows
  // service/TR-DOS, D3 with DOS on shows 128/48; the BASIC-128 reset patch uses
  // exactly that for its Caps Shift "service" and Symbol Shift "TR-DOS" boots.
  // ZXM-Phoenix adds the Scorpion's D1 override on top (Unreal MM_PHOENIX).
  uint8_t bank = (g_scorp_kay == 4 && (port1FFD & 0x02)) ? 2
               : g_scorp_kay
               ? (uint8_t)((((port1FFD & 0x08) ? 2 : 0) ^ (ESPectrum::trdos ? 2 : 0)) | MemESP::romLatch)
               : (port1FFD & 0x02) ? 2
               : ((((uint8_t)ESPectrum::trdos) << 1) | MemESP::romLatch);
  // gmxPlane is the ProfROM plane on both banked romsets (GMX just widens it to
  // 8 planes and drives it from #7EFD instead of the 0x010x tap).
  MemESP::romInUse = (g_scorp_banked ? (gmxPlane << 2) : 0) | bank;
  MemESP::recoverPage0();
  gmxTapUpdate();
#if GMX_TRACE
  if (MemESP::romInUse != gmxt_prev)
    GMXT("[GMX romU] %u->%u 1FFD=%02X dos=%d rom14=%u plane=%u pc=%04X",
         gmxt_prev, (unsigned)MemESP::romInUse, port1FFD, (int)ESPectrum::trdos,
         (unsigned)MemESP::romLatch, gmxPlane, Z80::getRegPC());
#endif
}

// Nemo KAY 1FFD D2: 0 = turbo, 1 = normal, "if JP3 is closed" (z00m128/kay1024
// README) — the board's own turbo switch JP1 is ANDed with it. Modelled on the
// Pentagon-1024SL #EFF7 D4 policy: honoured only while the USER has turbo on
// (Alt+F2 / Menu+F11 stand in for JP1), where D2=1 pulls the clock down to 3.5 MHz.
// A session at 3.5 MHz stays at 3.5 whatever the ROM writes — every KAY ROM
// writes #1FFD at boot with D2 clear, which on a board with JP1 on means 7 MHz.
void Ports::kayTurboUpdate() {
  // (ZXM-Phoenix: Unreal models no turbo line on #1FFD.)
  if ((g_scorp_kay != 2 && g_scorp_kay != 3) || !ESPectrum::multUser) return;
  const uint8_t want = (port1FFD & 0x04) ? 0 : ESPectrum::multUser;
  if (want != ESPectrum::multiplicator) {
    ESPectrum::multiplicator = want;
    CPU::updateStatesInFrame();
  }
}

// MAME scorpiontb prof_plane_map — the ProfROM plane-switch table, driven from
// inside the service bank; clamps to planes 0-3 even on GMX (the full 0-7 range
// is reachable only via #7EFD D4-6).
//
// The whole 16-byte window switches (ZXMAK2's rule: any address, plane slot =
// address bits 2-3), NOT just the four offsets 0/4/8/C MAME accepts — because
// ProfROM itself uses the others: plane 1 bank 3 jumps to #010E at bank offset
// 0x0030, and ten sites across the image jump to #0103, the identity slot that
// re-enters the common code without changing plane. Under MAME's stricter rule
// neither address would do anything.
static const uint8_t kProfPlaneMap[16] = {
    0, 1, 2, 3,
    3, 3, 3, 2,
    2, 2, 0, 1,
    1, 0, 1, 0,
};

// Called from Z80Ops::peek8/fetchOpcode when g_gmx_tap is armed and the address
// is 0x0100-0x010F (ZXMAK2 subscribes the whole 16-byte window; the plane slot
// is addr bits 2-3). Out of line — the armed case is rare.
void Ports::gmxProfRomTap(uint16_t address) {
  uint8_t plane = kProfPlaneMap[(address & 0x0C) | (gmxPlane & 0x03)];
#if GMX_TRACE
  GMXT("[PROF tap] @%04X plane %u->%u pc=%04X", address, gmxPlane, plane,
       Z80::getRegPC());
#endif
  if (plane != gmxPlane) {
    gmxPlane = plane;
    scorpionRomUpdate();
  }
}

void Ports::gmxTapRecheck() { gmxTapUpdate(); }

// ── Scorpion GMX port family (MAME sinclair/scorpion.cpp scorpiongmx) ────────
// Deliberately NOT IRAM: called from the RAM-resident Ports::output/input only
// while g_scorp_gmx, and the register file is not on any hot path — keeping the
// bodies in flash saves ~1 KB of the RAM code budget.
bool Ports::gmxPortWrite(uint16_t address, uint8_t data) {
  if ((address & 0x00FF) == 0) {
    // Port #00 global config: D5=BLKEXT (GMX register file off), D4=fixrom
    // (freeze the ProfROM plane), D3 arms the magic shift-register readout
    // 0x88|(D0-2) and, with fixrom off, pulses CPU reset — the GMX "magic
    // jump" into the boot ROM (MAME global_cfg_w).
    gmxPort00 = data;
#if GMX_TRACE
    GMXT("[GMX p00] %02X blkext=%d fixrom=%d magic=%d pc=%04X",
         data, (int)((data >> 5) & 1), (int)((data >> 4) & 1),
         (int)((data >> 3) & 1), Z80::getRegPC());
#endif
    if (data & 0x08) {
      gmxMagicShift = 0x88 | (data & 0x07);
      if (!(data & 0x10)) {
#if GMX_TRACE
        GMXT("[GMX p00] magic reset shift=%02X (CPU only)", gmxMagicShift);
#endif
        Z80::reset();   // CPU only — RAM/paging stay
      }
    }
    return true;
  }
  if (gmxPort00 & 0x20) return false;     // BLKEXT → register file off
  switch (address) {                      // full 16-bit decode (MAME mirror 0)
    case 0x78FD: {
      // RAM page at 0x8000 (CPU bank 2): page = value ^ 2, so 0 = the
      // default page 2. Full 7-bit page number (2 MB).
      gmxPort78FD = data & 0x7F;
      uint32_t pg = gmxPort78FD ^ 2;
      uint32_t pages = ram_pages + butter_pages + psram_pages + swap_pages;
      if (pg >= pages) pg = 2;
      MemESP::plug16(2, MemESP::ram[pg].sync(2), false);
      LED::touchW(LED::RAM);
      return true;
    }
    case 0x7AFD: gmxScrollLo = data & 0xF0; return true;  // 640x200 v-scroll
    case 0x7CFD: gmxScrollHi = data & 0x3F; return true;
    case 0x7EFD: {
#if GMX_TRACE
      if (data != gmxPort7EFD)
        GMXT("[GMX 7EFD] %02X plane=%u gfx=%d turbo=%d pc=%04X",
             data, (unsigned)((data >> 4) & 7), (int)((data >> 3) & 1),
             (int)((data >> 7) & 1), Z80::getRegPC());
#endif
      gmxPort7EFD = data;
      // D7 = turbo (7 MHz), and it is AUTHORITATIVE — the same call TS-Conf's
      // ZCLK made on 2026-09-06, for the same reason. This is the machine's own
      // speed register: the Shadow monitor's "S. Set Up -> V. Computer speed"
      // item writes it, and its plane switcher (RAM thunk E4B0: `OR 0xC0`)
      // re-asserts it on every far call, so the firmware genuinely runs fast and
      // says so. Gating it on the user's Alt+F2 pick — the Pentagon-1024SL #EFF7
      // D4 policy this used to copy — made that menu item look broken: it read
      // "Fast" while the machine stayed at 3.5 MHz, and the #7EFD read-back
      // (turbo in D2, below) reported the latch rather than reality, so the two
      // disagreed (hw 2026-09-20). #EFF7 D4 keeps its policy because there the
      // Gluk RTC rewrites the port as a SIDE EFFECT; nothing writes #7EFD except
      // code that means to. MAME: `m_turbo = BIT(data,7);
      // set_clock_scale(1 << m_turbo)` — unconditional.
      // Alt+F2 / Menu+F11 therefore become an override that lasts until the
      // guest's next #7EFD write; both already cycle from `multiplicator`.
      {
        const uint8_t want = (data & 0x80) ? 1 : 0;   // scale 1<<turbo = 3.5 / 7
        if (want != ESPectrum::multiplicator) {
          ESPectrum::multiplicator = want;
          CPU::updateStatesInFrame();
          OSD::notifyClock(want ? " CPU: 7 MHz " : " CPU: 3.5 MHz ");
        }
      }
      // D4-6 = ProfROM plane (28F400 A16-18), frozen by fixrom (port #00 D4)
      if (!(gmxPort00 & 0x10)) {
        uint8_t plane = (data >> 4) & 0x07;
        if (plane != gmxPlane) {
          gmxPlane = plane;
          scorpionRomUpdate();
        }
      }
      // D3 = gfx_ext 640x200x16 — applied in vblank (EndFrame), the driver
      // palette tables must never be rewritten mid-scanout (DS80 precedent)
      VIDEO::gmxExtRequest((data & 0x08) != 0);
      // D2 = magic_disabled, D1 = Vpp, D0 = EWR (28F400 flash write) — ignored
      return true;
    }
    case 0xDFFD:
      // 3 extra RAM-page bits for the 0xC000 window ((dffd&7)<<4 → 2 MB)
      portDFFDgmx = data & 0x07;
      MemESP::bankLatch = Scorpion::c000Page(MemESP::bankLatch & 0x07);
      MemESP::plug16(3, MemESP::ram[MemESP::bankLatch].sync(3), false);
      LED::touchW(LED::RAM);
      return true;
    default: return false;
  }
}

// ── SMUC — Scorpion Multi Unit Controller (IDE + 24LC16 NVRAM + RTC + ISA) ────
// Port map, verified three ways: UnrealSpeccy 0.37 Io.cpp, ZXMAK2 IdeSmuc.cs,
// and a disassembly of the SMUC driver in ProfROM plane 1 bank 3 (which is
// also GMX plane 5 bank 3 — the same code we already ship).
//
//   outer decode  A12=A11=A7=A5=A1=1, A0=0    -> low byte #BA / #BE
//   #5FBA  R   version   (#FF here means "no SMUC" to the ROM's detect)
//   #5FBE  R   revision
//   #7FBA  RW  virtual-FDD control latch
//   #7FBE  R   8259 (ISA) — answered as "not installed"
//   #DFBA  RW  MC146818 clock; SYS D7 picks address (0) vs data (1)
//   #FFBA  RW  SYS: NVRAM I2C bits + HDD reset + the D7 mode bit
//   #F8BE..#FFBE  RW  ATA registers 0..7 (register number = A8-A10)
//   #D8BE..#DFBE  RW  16-bit data high-byte latch
//
// With SYS D7 set, the ATA window addresses the Control/AltStatus register
// instead (ZXMAK2; Unreal does not model it) — that is how the driver issues
// its software reset: OR #80 -> #FFBA, then #0C and 0 to #FEBE.
//
// Deliberate deviations, both documented in CLAUDE.md:
//  - SYS D0 resets the drive on the 0->1 EDGE, where Unreal/ZXMAK2 reset on the
//    level. The ProfROM driver HOLDS D0 set through normal operation (0x1E78:
//    OR #81, later AND #7F / OR #01), so a level-triggered reset would fire on
//    every later SYS write — including the RTC address/data mux — and kill a
//    transfer in flight.
//  - The ATA INTRQ bit (SYS read D7) is always 0: there is no interrupt model
//    behind IDE::, and every known driver polls BSY.

// Is the card FITTED? Two switches bring it up and both describe the same
// board: Devices -> "CMOS + NVRAM" (its MC146818 + 24LC16 — the reason the card
// is in most machines) and Devices -> IDE/HDD -> SMUC (its ATA connector). One
// card, so the disk cannot be there without the clock, and — the point of the
// split — the clock must not need the disk. The old gate was the IDE scheme
// alone: with the default "CMOS + NVRAM" off and no HDD image picked the WHOLE
// card vanished, so ProfROM's Setup had nowhere to keep its settings and every
// boot re-initialised them ("настройки БИОС не сохраняются между F12",
// 2026-09-07). Config, not Z80Ops, for the two switches: they are read live.
static inline bool smucCardFitted() {
  // TS-Conf: the card is a ZXBUS one there and Wild Commander offers it as a
  // panel drive (`DRV=3/4` IDEsmucMaster/Slave, wc.ini), so the IDE/HDD row
  // alone fits it — "CMOS + NVRAM" on a ZX-Evo means the machine's OWN Gluk
  // clock, which is the AVR keyboard controller and is always live. The card's
  // own MC146818 + 24LC16 come with it, as on a Scorpion.
  // Nemo KAY: "CMOS + NVRAM" is its Gluk clock (above), so the SMUC card — an
  // optional ZX-BUS card there — is fitted by the IDE row alone, the TS-Conf rule.
  if (Z80Ops::isTsconf || g_scorp_kay) return IDE::scheme == IDE::SMUC;
  return Z80Ops::isScorpion &&
         (Config::rtc_enabled || IDE::scheme == IDE::SMUC);
}
static inline bool smucActive() {
  if (!smucCardFitted()) return false;
  // On a Scorpion the card sits inside the DOS address space. A ZX-Evo has no
  // SYSEN and enters TR-DOS only through the #3Dxx trap, so a gated card would
  // never answer software running from RAM — which is every WC panel driver.
  // That is the "SMUC с открытыми портами" configuration WC's own changelog
  // names, and it is what its driver was written against.
  if (Z80Ops::isTsconf) return true;
  if (g_scorp_kay) return ESPectrum::trdos;               // KAY: no SYSEN (1FFD D1 = printer)
  return ESPectrum::trdos || (Ports::port1FFD & 0x02);   // DOSEN or SYSEN
}
// Whether a DRIVE hangs on the card's ATA bus is the IDE/HDD row's business
// alone — and `portScheme` is OFF unless an image is really mounted, so "scheme
// SMUC, no image" reads exactly like "no scheme" here. Either way the taskfile
// answers 0x00 — device absent, which is what our own empty slave presents and
// what the ProfROM and GMX probes read as "hard disk not found" (they time out
// of the BSY/DRDY polls). Note the window still DECODES, because the card is
// fitted: letting these addresses fall through to the ULA is the shared-bus
// deviation the handlers exist to avoid. It must also never serve another
// scheme's images: NEMO/PROFI are different cards.
static inline bool smucDiskActive() { return IDE::portScheme == IDE::SMUC; }

#if SMUC_TRACE
// SMUC port log. Two lessons are built in, both learned the hard way here:
//
//  - **The noise must be collapsed, not merely capped.** The first version
//    logged every accepted access with one shared 400-line budget; the NVRAM's
//    bit-banged I2C plus the clock poll spend hundreds of SYS writes per second,
//    so the budget was gone before the guest ever reached the disk and the
//    capture showed zero ATA traffic on a session that had in fact executed 292
//    ATA commands (hw 2026-09-04). SYS/RTC/FDD are now counted and summarised;
//    the ATA window and the VER/REV detect — the two things anyone actually
//    traces this for — get their own budget.
//  - **An access the DOSEN/SYSEN gate REJECTED must be visible**, or "the guest
//    never found the card" and "we refused to answer" look identical.
static uint16_t s_smuc_tr = 0;      // ATA + detect + gated budget
// Folded accesses, split by port family. One lumped counter said "71680
// accesses" and left the whole question open — a bit-banged 2 KB NVRAM pass is
// ~74000 SYS writes and a polled clock is ~14 reads a second, so the total
// alone cannot tell "the guest is streaming the settings image" from "the guest
// is idling on the clock". Split, it answers that in one line.
static uint32_t s_smuc_q_sys = 0;   // #FFBA — the NVRAM's I2C bus + HDD reset
static uint32_t s_smuc_q_rtc = 0;   // #DFBA — the MC146818
static uint32_t s_smuc_q_fdd = 0;   // #7FBA — the virtual-FDD latch
#define SMUC_TR_CAP   600
#define SMUC_QUIET_EVERY 512
static const char* smucRegName(uint16_t a) {
  if (a & 0x0040) return "?";
  if (a & 0x0004) {
    if (!(a & 0x8000)) return (a & 0x2000) ? "PIC(7FBE)" : "REV(5FBE)";
    return (a & 0x2000) ? "ATA" : "HI-LATCH";
  }
  if (a & 0x8000) return (a & 0x2000) ? "SYS(FFBA)" : "RTC(DFBA)";
  return (a & 0x2000) ? "FDD(7FBA)" : "VER(5FBA)";
}
// true for the accesses worth a line of their own: the ATA window, the high-byte
// latch, and the version/revision ports a driver reads to decide the card exists.
static inline bool smucInteresting(uint16_t a) {
  if (a & 0x0004) return true;              // ...BE family: ATA, latch, REV, PIC
  return !(a & 0x8000) && !(a & 0x2000);    // VER (#5FBA)
}
static void smucTrace(bool wr, uint16_t a, uint8_t v, bool gated) {
  if (!gated && !smucInteresting(a)) {
    if (!(a & 0x8000))           s_smuc_q_fdd++;   // #7FBA
    else if (a & 0x2000)         s_smuc_q_sys++;   // #FFBA
    else                         s_smuc_q_rtc++;   // #DFBA
    return;
  }
  if (s_smuc_tr >= SMUC_TR_CAP) return;
  if (++s_smuc_tr == SMUC_TR_CAP) { Debug::log("[SMUC] ==== TRACE CAP ===="); return; }
  // The folded count rides along with a line that was going to be printed
  // anyway. Printing it on its own schedule (it was every 512 accesses) put a
  // line on the UART several times a second for as long as the guest polled
  // the clock — ~69000 accesses in one boot, i.e. 138 lines of pure noise that
  // also GARBLED the lines that mattered (a capture from 2026-09-20 carries
  // "accesses fs folded" / "foolded" where two writers interleaved).
  if (s_smuc_q_sys | s_smuc_q_rtc | s_smuc_q_fdd) {
    Debug::log("[SMUC] ...folded: NVRAM-bus(FFBA)=%u clock(DFBA)=%u FDD(7FBA)=%u",
               (unsigned)s_smuc_q_sys, (unsigned)s_smuc_q_rtc, (unsigned)s_smuc_q_fdd);
    s_smuc_q_sys = s_smuc_q_rtc = s_smuc_q_fdd = 0;
  }
  Debug::log("[SMUC%s] %s %04X %-9s %02X reg=%u dos=%d 1FFD=%02X sys=%02X pc=%04X",
             gated ? " GATED" : "", wr ? "wr" : "rd", a, smucRegName(a), v,
             (unsigned)((a >> 8) & 7), (int)ESPectrum::trdos, Ports::port1FFD,
             Ports::smucSys, Z80::getRegPC());
}
// Called from the hot paths ONLY under this option. Applies the SAME A6 rule as
// the decoder — without it the keyboard port #FEFE matches the loose outer mask
// and floods the log with reads that were never ours (hw 2026-09-04).
void smucTraceGated(bool wr, uint16_t address, uint8_t v) {
  if ((address & 0x18A3) != 0x18A2) return;
  if (address & 0x0040) return;
  smucTrace(wr, address, v, true);
}
#endif

// The 2 KB 24LC16 image lives on the heap and only while the card is fitted.
// It cannot be created from a port handler (init() reads the file off the SD
// card), so the decision is refreshed wherever either switch or the machine can
// change: Config::requestMachine and the tail of the menu commit. Both calls
// are idempotent — init() no-ops while it is up, close() while it is down.
static bool smucCardConfigured() {
  if (Config::arch == A_TSCONF ||
      (Config::arch == A_SCORP && isKayRomset(Config::romSetScorp)))
    return Config::ide_scheme == IDE::SMUC;
  return Config::arch == A_SCORP &&
         (Config::rtc_enabled || Config::ide_scheme == IDE::SMUC);
}
void Ports::smucCardUpdate() {
  if (smucCardConfigured()) Nvram24::init();
  else                      Nvram24::close();
}

void Ports::smucReset() {
  smucSys = 0;
  smucFdd = 0;
  Nvram24::reset();
}

bool Ports::smucPortWrite(uint16_t address, uint8_t data) {
  if ((address & 0x18A3) != 0x18A2) return false;
  if (address & 0x0040) return false;              // A6 must be 0
#if SMUC_TRACE
  smucTrace(true, address, data, false);
#endif

  if (address & 0x0004) {                          // ...#BE family
    if (!(address & 0x8000)) {                     // #5FBE / #7FBE: read-only
      return true;                                 // swallow (never reaches ULA)
    }
    if (!smucDiskActive()) return true;            // card fitted, no drive on it
    LED::touchW(LED::IDE);
    uint8_t reg = (address >> 8) & 7;
#if VDISK_TRACE
    // Raw ATA-window write: which address, which decoded register, what byte.
    // The write sector routine addresses the data register at #F9BE (A8=1),
    // the read routine at #F8BE (A8=0) — this shows whether our reg decode
    // sends written sector data to the data buffer (reg 0) or elsewhere.
    Debug::log("[VDISK ATAwr] %04X reg=%u lat=%d val=%02X sys=%02X", address, reg,
               (int)!(address & 0x2000), data, smucSys);
#endif
    if (!(address & 0x2000)) { IDE::write_latch(data); return true; }  // #D8BE..
    // SYS D7 remaps ONLY reg 6 (#FEBE) to the ATA Control block (Device Control
    // write / AltStatus read) — that is the one address the driver's soft reset
    // uses (`OR #80 -> #FFBA` then `#0C`/`#00 -> #FEBE`), and its SRST pulse is
    // what makes the drive report DRDY afterwards (IDE::write8 case 8 ->
    // reset_signature -> reg_status = READY). Every OTHER register — the DATA
    // register (reg 0) and, critically, the STATUS register (reg 7) — stays the
    // real command-block register regardless of D7.
    //
    // The earlier version remapped the WHOLE window under D7 (data -> Control,
    // odd regs -> 0xFF). That broke virtual-disk WRITES on GMX (post-write status
    // read at #FFBE came back 0xFF -> the driver's success test failed -> it
    // rewrote the same LBA forever). Removing it ENTIRELY then broke ProfROM
    // 4.xx.015 boot instead: its DRDY poll at #FFBE hung because the soft reset's
    // #FEBE writes no longer reached the Control register, so SRST never ran and
    // reg_status stayed 0x00 with DRDY clear (hw 2026-09-05, "boot menu hangs at
    // the BIT 6,D loop"). Remapping reg 6 alone satisfies both.
    if ((smucSys & 0x80) && reg == 6) IDE::write8(8, data);   // Device Control
    else if (reg == 0)                IDE::write_data_low(data);
    else                              IDE::write8(reg, data);
    return true;
  }

  // ...#BA family
  if (address & 0x8000) {
    if (address & 0x2000) {                        // #FFBA SYS
      // D0 0->1 resets the drive — but only OUR drive: with another scheme
      // selected, IDE:: holds a NEMO/PROFI register file we must not touch.
      if ((data & 0x01) && !(smucSys & 0x01) && smucDiskActive()) IDE::reset();
      Nvram24::write(data);
      smucSys = data;
    } else {                                       // #DFBA clock
      // The MC146818 is ON THE CARD: once the card is fitted its clock is live,
      // with no second switch of its own. Testing Config::rtc_enabled HERE was
      // the bug — that switch decides whether the card exists (smucCardFitted),
      // and a card that exists always has its chip. With it read per access the
      // Setup's writes were swallowed and its reads came back 0xFF: every boot
      // said "CMOS checksum error" and the settings lived only in the
      // firmware's RAM copy — kept across F11, lost on every F12 (2026-09-07).
      // `false` = not the Gluk window: the chip on the card is a plain
      // MC146818, never the ZX-Evo AVR (RTC.h). Deliberate deviation on
      // TS-Conf, where the two clocks are separate chips on real hardware and
      // one `RTC::` singleton here: they share the register file and the
      // select latch. Nothing drives both — WC's SMUC driver is a DISK driver
      // — and the alternative (letting these fall through) would put the
      // card's clock on the ULA border.
      if (smucSys & 0x80) RTC::writeData(data, false);
      else                RTC::selectReg(data);
    }
  } else {
    if (address & 0x2000) {                        // #7FBA virtual FDD
      smucFdd = data;
#if VDISK_TRACE
      // D6/D7 = which drive the SMUC firmware has switched to virtual (the
      // bridge target). This is the correlation anchor for [VDISK FDC]/[VDISK IDE].
      Debug::log("[VDISK 7FBA] %02X vsel=%d D6=%d D7=%d pc=%04X", data,
                 (data >> 6) & 3, (data >> 6) & 1, (data >> 7) & 1,
                 Z80::getRegPC());
#endif
    }
    // else #5FBA version: read-only, swallowed
  }
  return true;
}

bool Ports::smucPortRead(uint16_t address, uint8_t* out) {
  if ((address & 0x18A3) != 0x18A2) return false;
  if (address & 0x0040) return false;              // A6 must be 0
#if SMUC_TRACE
  struct TrOut { uint16_t a; uint8_t* p; ~TrOut() { smucTrace(false, a, *p, false); } } tr{address, out};
#endif

  if (address & 0x0004) {                          // ...#BE family
    if (!(address & 0x8000)) {
      // #5FBE revision / #7FBE 8259. ZXMAK2 answers 0x17 / 0x57; the ROM only
      // requires "not #FF" for the version pair (IN A,(#5FBA) / INC A / JR Z =
      // "SMUC absent") and decodes the number from D7,D6,D5 with D3 folded into
      // the LSB, so these values pick a version, not a behaviour.
      *out = (address & 0x2000) ? 0x57 : 0x17;
      return true;
    }
    if (!smucDiskActive()) { *out = 0x00; return true; }   // device absent
    LED::touchR(LED::IDE);
    uint8_t reg = (address >> 8) & 7;
#if VDISK_TRACE
    Debug::log("[VDISK ATArd] %04X reg=%u lat=%d sys=%02X", address, reg,
               (int)!(address & 0x2000), smucSys);
#endif
    if (!(address & 0x2000)) { *out = IDE::read_latch(); return true; }
    // reg 6 under D7 = AltStatus (= the real status byte, not 0xFF); everything
    // else is the real command-block register. See the write-side note.
    if ((smucSys & 0x80) && reg == 6) *out = IDE::read8(8);   // AltStatus
    else *out = (reg == 0) ? IDE::read_data_low() : IDE::read8(reg);
    return true;
  }

  if (address & 0x8000) {
    if (address & 0x2000) {
      // SYS read: NVRAM SDA comes back on D6; D7 would be the drive's INTRQ.
      *out = Nvram24::read() & 0x7F;
    } else {
      *out = RTC::readData(false);  // the card's own clock: always live, never the AVR (write side)
    }
  } else {
    // #5FBA version (must never be #FF) / #7FBA the FDD latch read-back.
    // #7FBA read-back forces the low bits high exactly as UnrealSpeccy does
    // (`return comp.p7FBA | 0x3F`). It was 0x37 here — a transcription slip that
    // cleared bit 3 on a port Unreal calls VirtualFDD, i.e. the one the TR-DOS
    // pseudo-disk mapping runs through, so a driver polling that bit for "disk
    // present" would have been told no.
    *out = (address & 0x2000) ? (uint8_t)(smucFdd | 0x3F) : 0x57;
  }
  return true;
}

// GMX register read-backs (live state; the MAME magic-lock snapshots are not
// modelled — no GMX Magic/NMI button in this port).
bool Ports::gmxPortRead(uint16_t address, uint8_t* out) {
  if (gmxPort00 & 0x20) return false;     // BLKEXT → register file off
  if (address == 0x78FD) {
    // BRD1 (last #FE bit1) | RAM-at-0x8000 page | magic shift-register bit 0
    *out = (uint8_t)((port254 & 0x02) << 6) | (gmxPort78FD & 0x7F) | (gmxMagicShift & 0x01);
#if GMX_TRACE
    // The loader reads this port eight times and assembles bit 0 of each read into
    // its BOOT MODE (magic & 7), which is what picks the profile descriptor — and
    // hence the plane it hands over to. Nothing else in the trace shows it.
    GMXT("[GMX p78 rd] %02X shift=%02X pc=%04X", *out, gmxMagicShift, Z80::getRegPC());
#endif
    gmxMagicShift >>= 1;
    return true;
  }
  if (address == 0x7AFD) {
    // BRD0 | the composed 0xC000 paging state: DFFD<<4 | 1FFD.D4<<3 | 7FFD 0-2
    *out = (uint8_t)((port254 & 0x01) << 7)
         | (uint8_t)((portDFFDgmx & 0x07) << 4)
         | (uint8_t)((port1FFD & 0x10) >> 1)
         | (uint8_t)(MemESP::bankLatch & 0x07);
#if GMX_TRACE
    GMXT("[GMX p7A rd] %02X brd=%02X pc=%04X", *out, port254, Z80::getRegPC());
#endif
    return true;
  }
  if (address == 0x7EFD) {
    // BRD2 | 1FFD.D0(RAM0)<<6 | BLKEXT<<5 | port00.D7<<4 | gfx<<3 | turbo<<2
    //      | videoLatch<<1 | pagingLock
    *out = (uint8_t)((port254 & 0x04) << 5)
         | (uint8_t)((port1FFD & 0x01) << 6)
         | (uint8_t)(gmxPort00 & 0x20)
         | (uint8_t)((gmxPort00 & 0x80) >> 3)
         | (uint8_t)(gmxPort7EFD & 0x08)
         | (uint8_t)((gmxPort7EFD & 0x80) >> 5)
         | (uint8_t)((MemESP::videoLatch & 1) << 1)
         | (uint8_t)(MemESP::pagingLock & 1);
#if GMX_TRACE
    // The other half of the conversation: the monitor's plane-4/5 loop reads these
    // back, and bit 7 of each read is a BRD bit straight out of the #FE latch —
    // exactly the kind of leftover that can differ between a cold boot and an F11
    // after a game (the first #78FD read came back 0x80 vs 0x00 between the two,
    // hw 2026-08-31). `ESPectrum::reset` zeroes that latch since then, which is
    // what closed this particular difference; guest RAM it deliberately leaves.
    GMXT("[GMX p7E rd] %02X brd=%02X pc=%04X", *out, port254, Z80::getRegPC());
#endif
    return true;
  }
  return false;
}

// ATM-Turbo writes that must come ahead of the generic decode (see output()).
// FLASH, not RAM — reached only while Z80Ops::isAtm. true = the write was taken.
static __attribute__((noinline)) bool atmPortWriteEarly(uint16_t address, uint8_t data) {
#if ZC_PORT_TRACE
  if (atmPortTraced(address)) atmPortTrace('W', address, data);
#endif
#if ZC_PORT_TRACE || ATM_PAGE_TRACE
  atmPageTrace(address, data);
#endif
  if (DivMMC::zc_enabled && (uint8_t)address == 0x57) {
    LED::touchR(LED::ZCTRL);   // activity; "write" = a stored sector (DivMMC::storeSector)
    // ZX-Evo in shadow mode: #57 with A15 = 1 is the card's CS line (what #77 is
    // outside shadow mode) — zports.v sdcfg_wr.
    if (Atm::evo && (ESPectrum::trdos || Atm::shaden) && (address & 0x8000)) DivMMC::zc_write_config(data);
    else DivMMC::zc_write_data(data);
    return true;
  }
  // The VGM-card ports with A1=0 (#C0/#C1 OPLL, #C4/#C5 OPL3, #C9 SN) match the 2+'s
  // loose #7FFD decode whenever the high byte (= the data byte of OUT (n),A) has
  // A15=0 — i.e. every other register write would page memory. Same deliberate
  // shared-bus deviation as on the Pentagon: while a chip is on, its ports skip the
  // ATM decode and reach the chip blocks below.
  {
    const uint8_t lo = (uint8_t)address;
    const bool vgm = (oplfm && (lo & 0xFC) == 0xC4) ||
                     (opllfm && (lo == 0xC0 || lo == 0xC1)) ||
                     (snChip && (lo == 0xC2 || lo == 0xC3 || lo == 0xC9));
    return !vgm && Atm::portWrite(address, data);
  }
}


template<bool PROFI> __attribute__((always_inline)) inline void Ports::outputImpl(uint16_t address, uint8_t data) {
  PERF_PORT_SCOPE(256 + (address & 0xFF));
#if SCORP_FF_TRACE
  if (Z80Ops::isScorpion) {
    static uint32_t outN=0; outN++;
    uint8_t o8 = address & 0xFF;
    if (o8 == 0xFF && (outN & 0x1F) == 0)            // every 32nd #FF write
      Debug::log("[FFout] pc=%04X addr=%04X val=%02X trdos=%d sysen=%d",
        Z80::getRegPC(), address, data, (int)ESPectrum::trdos,
        (int)((port1FFD&0x02)!=0));
    if ((outN & 0x1FFF) == 0)
      Debug::log("[Sout] port=%02X addr=%04X val=%02X pc=%04X", o8, address, data,
                 Z80::getRegPC());
  }
#endif
  int Audiobit;
#if SND_PORT_TRACE
  sndTraceWr[address & 0xFF]++;
  sndTraceLastVal[address & 0xFF] = data;
#endif
  if (Config::numPortWriteBP > 0 && Config::hasBreakPoint(address, Config::BP_PORT_WRITE))
    CPU::portBasedBP = true;
  uint8_t rambank = address >> 13;
#if FDD_PORT_TRACE
  // Unconditional probe — see the matching read-side comment in Ports::input.
  if (PROFI) {
    Profi::fdcOutProbe(address, data);
  }

  // SPI-flash port probe (write side) — see matching comment in Ports::input.
  if (PROFI) {
    uint8_t lo8spi = address & 0xFF;
    if (lo8spi == 0xC7 || lo8spi == 0x87 || lo8spi == 0xA7 || lo8spi == 0xE7 || lo8spi == 0x67) {
      static uint32_t spiOutCnt = 0;
      if (spiOutCnt < 200) {
        spiOutCnt++;
        Debug::log("[SPI-FLASH OUT] addr=%04X lo=%02X data=%02X cpm=%d rom14=%d ds80=%d pc=%04X",
                   address, lo8spi, data, (portDFFD >> 5) & 1, (int)MemESP::romLatch,
                   (portDFFD >> 7) & 1, Z80::getRegPC());
      }
    }
  }
#endif
  // Profi dynamic palette (#7E): per ZXMAK2 UlaProfi5XX.WritePortFE / hardware
  // docs, any OUT with (address & 0x0081) == 0 (CS: A0=0, A7=0) is a palette
  // write:
  //   index = (port254 XOR 0x0F) & 0x0F               (last BORDER nibble)
  //   color = ~(address >> 8), decoded GX2:0|RX2:0|BX2:1 (3-3-2).
  // GX0 (bit5 of color) is latched for PAL_DETECT regardless of DS80 state —
  // real hardware self-test can probe the palette IC before DS80 video mode is
  // engaged. The actual RGB store (now 3-3-3 via profi_bx0_latch, see
  // profiPaletteWrite) only applies once DS80 is active, to avoid corrupting
  // defaults from incidental #7E-pattern writes during BIOS startup.
  if (PROFI && (address & 0x0081) == 0) {
    uint8_t index = (port254 ^ 0x0F) & 0x0F;
    uint8_t color = ~(uint8_t)(address >> 8);
    VIDEO::profi_gx0_latch = (color >> 5) & 1;
    if (portDFFD & 0x80)
      VIDEO::profiPaletteWrite(index, color);
  }

  if (Z80Ops::isByte && address >= 0xC000) {
    Byte::ioContention(address);   // DD10/DD11 PROM table, flash (machines/Byte.cpp)
  } else {
    // Early contention depends on ADDRESS only (contended memory?), not port type.
    // Wiki: ULA port non-contended addr = N:1,C:3; contended addr = C:1,C:3
    //       Non-ULA contended addr = C:1,C:1,C:1,C:1; non-contended = N:4
    // Matches Ports::input behavior for symmetry.
    VIDEO::Draw(1, MemESP::busContended[rambank]); // I/O Contention (Early)
  }
  uint8_t a8 = (address & 0xFF);
  p_states = CPU::tstates;
  // MGT Plus D (see Ports::input).
  if (!PROFI && __builtin_expect(PlusD::enabled, 0) && (a8 & 0xE3) == 0xE3) {
    PlusD::portOut(a8, data);
    ioContentionLate(MemESP::busContended[rambank]);
    return;
  }
  if (!PROFI && __builtin_expect(If1::enabled, 0) && If1::portHit(a8)) {
    If1::portOut(a8, data);
    ioContentionLate(MemESP::busContended[rambank]);
    return;
  }
  // Multiface 128: it only listens, the write goes on to whatever else sits there.
  if (!PROFI && __builtin_expect(Multiface::active, 0) && Multiface::portHit(a8))
    Multiface::portOut(a8);

  // «Байт»: any access to the Kempston-decoded port (#1F/#9F) toggles the
  // DD71 доп. ПЗУ overlay (the built-in test's switch stub at #387A is
  // IN A,(#9F); RET). In TR-DOS #1F belongs to the FDC. Side effect only —
  // the write itself has no other target here.
  if (Z80Ops::isByte && !ESPectrum::trdos && (a8 & 0x7F) == 0x1F)
    Config::byteTestRomToggle();

  // +3e IDE (see p3eIde above). Ahead of ZiFi, whose windows overlap it.
  if (p3eIde(address)) {
    LED::touchW(LED::IDE);
    const uint8_t r = p3eIdeReg(address);
#if IDE_PORT_TRACE >= 2
    p3eTrace(address, r, data, true);
#endif
    IDE::write8(r, data);
    return;
  }
  // DivIDE taskfile (see divIde above) — ahead of General Sound, whose #B3/#BB
  // are two of these registers.
  if (divIde(address)) {
    LED::touchW(LED::IDE);
    const uint8_t r = divIdeReg(address);
#if IDE_PORT_TRACE >= 2
    p3eTrace(address, r, data, true, "divIDE");
#endif
    IDE::write8(r, data);
    return;
  }
  // ...and its write-only control register (CONMEM / MAPRAM / EPROM bank). There is
  // no divIDE memory here on purpose (DivideIde.h): the driver lives in the machine
  // ROM, and paging the card's EPROM over 0x0000-0x3FFF would replace the banks it
  // runs from. Swallowed rather than ignored so the write cannot land on another
  // card's decode of the same address.
  if (IDE::portScheme == IDE::DIVIDE && divideCtrlPort(address)) return;
  // TS-Conf register file (see the matching read hook in Ports::input).
  if (Z80Ops::isTsconf && a8 == 0xAF) {
    TsConf::portWrite((uint8_t)(address >> 8), data);
    return;
  }

  // TS-Conf virtual floppies — see the matching hook in Ports::input. A write to
  // #FF always latches the drive number (that latch is in the FPGA, not in the
  // controller); an EATEN write is one the WD1793 must not see.
  if (Z80Ops::isTsconf && (a8 & 0x1F) == 0x1F &&
      TsConf::fddPortIo(address, true, data) == TsConf::FDD_EATEN)
    return;

  // ZiFi NIC port: A0..A7 == 0xEF, A8..A15 selects register (0x00..0xC7)
  // 0xEFF7 (hi=0xEF > 0xC7) falls through to Pentagon mode16col handler below
  if (Config::zifi_enabled && a8 == 0xEF) {
    uint8_t zifi_hi = address >> 8;
    if (zifi_hi <= 0xC7) {
      ZiFi::write(zifi_hi, data);
      return;
    }
    if (zifi_hi >= 0xF8) { // 16550 UART window (#F8EF..#FFEF) — raw-UART drivers
      ZiFi::uart16550Write(zifi_hi, data);
      return;
    }
  }
  // ZX UNO register file (#FC3B address / #FD3B data) — Karabas-Pro's UART
  // bridge to its on-board ESP8266. Full 16-bit decode (as on the FPGA), bit8
  // picks the data port; bridges to the same ESP link as the #xxEF windows.
  // Not on the eLeMeNt: its #FC3B/#FD3B are the whole ZX-Uno register file
  // (Radastan #40..#43 among them) and Elm::portOut passes the UART registers
  // on to ZiFi itself. Taking the pair here hid Radastan with ZiFi on (T-REX).
  if (Config::zifi_enabled && (address | 0x0100) == 0xFD3B && !Z80Ops::isElm) {
    ZiFi::unoUartWrite(address & 0x0100, data);
    return;
  }
  // Scorpion GMX port family — cold flash-resident dispatch, see gmxPortWrite.
  // Placed BEFORE the ULA and #7FFD blocks on purpose: port #00 is even (the
  // ULA branch would repaint the border with config bytes — the Scorpion PAL
  // decodes ULA as A5=1&A1=1&A0=0, so #00 never reaches it on hardware), and
  // #78FD/#7AFD/#7CFD/#7EFD have A15=0/A1=0 (the loose 7FFD gate would eat
  // them as paging writes).
  if (g_scorp_gmx && gmxPortWrite(address, data)) return;
  // ATM-Turbo system ports (#7FFD / #7DFD / #FDFD on the ATM1; #7FFD and the DOS-space
  // #xx77 / #xxF7 / IDE / #FF palette on the 2+) — cold flash dispatch (src/Atm.cpp),
  // placed before the ULA and #7FFD blocks for the same reasons as GMX's.
  // Z-Controller data #57 ahead of the ATM decode: the 2+'s DOS-space #xx77 family
  // leaves A5 undecoded (%0nn101n1), so #57 would otherwise land in write77 and
  // reprogram the memory map. UnrealSpeccy tests #57 first, before every DOS port.
  // + the late 3 T of the I/O cycle, as above: Across the Edge on BaseConf lost 3 T a
  // line through one such OUT, and every border change slid 6 px per line (hw 2026-10-04).
  if (Z80Ops::isAtm && atmPortWriteEarly(address, data)) { VIDEO::Draw(3, false); return; }
  if (__builtin_expect(Z80Ops::isElm, 0) && Elm::isPort(address) && Elm::portOut(address, data)) {
    VIDEO::Draw(3, false);
    return;
  }
  // Quorum system ports (machines/Quorum.cpp): #00, #7FFD/#80FD on the 128, the
  // WD1793 on #80-#85; every even port but #FE is swallowed (the board decodes
  // 1xx11xx0 for the ULA), as are the Beta-128 ports it does not have.
  if (__builtin_expect(g_quorum != 0, 0) && Quorum::portOut(address, data)) { VIDEO::Draw(3, false); return; }
  if (__builtin_expect(g_hobbit != 0, 0) && Hobbit::portOut(address, data)) { VIDEO::Draw(3, false); return; }
  // MC146818 RTC (Pentagon/Profi "Mr Gluk" TimeKeeper):
  //   OUT (#DFF7), reg  → latch register index
  //   OUT (#BFF7), data → write selected register
  if ((Z80Ops::isPentagon || PROFI || Z80Ops::isTsconf || g_scorp_evo ||
       (g_scorp_kay && Config::rtc_enabled))) {
#if RTC_PORT_TRACE
    if (a8 == 0xF7) {
      static uint32_t out_n = 0;
      if (++out_n <= 150 || (out_n & 0xFF) == 0)
        Debug::log("[RTC OUT] %04X <- %02X pc=%04X eff7=%02X n=%u",
                   address, data, Z80::getRegPC(), Ports::portEFF7, (unsigned)out_n);
    }
#endif
    // Register-select is latched even when the RTC is off, so a subsequent read
    // returns the right static value (RTC::readDisabled). Data writes only take
    // effect when enabled — disabled = "ports don't act" but still respond.
    if (address == 0xDFF7) { RTC::selectReg(data); return; }
    if (address == 0xBFF7) { if (Config::rtc_enabled || Z80Ops::isTsconf) RTC::writeData(data); return; }  // TS-Conf: always live (see input)
  }
  // Karabas-Pro's own native RTC ports (#FF/#BF AS, #DF/#9F DS) are handled
  // LATER in this function, after the Beta-128/FDC write switch — see the
  // read-side comment in Ports::input for why (FDC must get first refusal).

  if (!Z80Ops::isTsconf && address == 0xAFF7) {
    LED::touchW(LED::RAM);
    uint8_t prev = portAFF7;
    uint8_t d6 = data & 0b00111111; // limit it for 64 planes
    if (prev != d6) {
      portAFF7 = d6;
      if (!MemESP::pagingLock) {
        size_t zxPages = extendedZxRamPages();
        uint32_t page = MemESP::bankLatch + d6 * zxPages - prev * zxPages;
        uint32_t pages = ram_pages + butter_pages + psram_pages + swap_pages;
        if (page < pages) { // W/A: protection of incorrect page selection logic
          MemESP::bankLatch = page;
          MemESP::plug16(3, MemESP::ram[page].sync(3),
              (Z80Ops::isPentagon || PROFI) ? false : (page & 0x01));
        }
      }
    }
  }

  // Profi extended paging port 0xDFFD
  // bits [2:0]: upper RAM page group (combined with 0x7FFD bits[2:0] → 8 groups × 8 pages)
  // bit [4]: map bank0 to RAM page 0 (else ROM)
  // bit [5]: DOS ports / TR-DOS enable (handled by existing TR-DOS mechanism)
  // bit [6]: map bank2 to page 6
  // bit [7]: hires video mode — screen at RAM page 4/6 instead of 5/7
  if (PROFI && address == 0xDFFD) {
    Profi::writeDFFD(data);
  }

  // Port #EFF7 — extended-feature register (per UnrealSpeccy emul.h):
  //   D0 (0x01) = EFF7_4BPP      — 4-bit-per-pixel mode
  //   D1 (0x02) = EFF7_512       — 512-pixel hires mode (Profi CP/M)
  //   D2 (0x04) = EFF7_LOCKMEM
  //   D3 (0x08) = EFF7_ROCACHE
  //   D4 (0x10) = EFF7_GIGASCREEN — MISNAMED in emul.h: on Pentagon-1024SL it
  //               is TURBO OFF (pentevo io.cpp: turbo(pEFF7&0x10 ? 1 : 2));
  //               handled in the dedicated #EFF7 paging handler further down
  //   D5 (0x20) = EFF7_HWMC      — hardware multicolor
  //   D6 (0x40) = EFF7_384       — 384-line video
  //   D7 (0x80) = EFF7_CMOS      — CMOS RTC enable
  if ((Z80Ops::isPentagon || PROFI) && address == 0xEFF7) {
    Pentagon::eff7Video(data);
  }

  bool ia = Z80Ops::isALF;
  if (ia && Alf::portWrite(address, a8, data)) {
    // ALF uses incomplete decoding (A7=0, A0=1) for the bank latch, so the
    // same OUT also hits MB-02 FDC (#0F/#2F/#4F/#6F), DMA (#0B/#6B), Beta-128
    // and other A7=0 odd-port peripherals. Take the bank-select exclusively.
    ioContentionLate(MemESP::busContended[rambank]);
    return;
  }
  // IDE/HDD — NEMO scheme. Enabled on ANY machine when the user selects NEMO
  // (bus card, not machine-specific). Decoded BEFORE the ULA even-port branch
  // (NEMO register ports have A0=0). 16-bit data via A0 latch. On Profi the
  // SYSEN line keeps ESPectrum::trdos permanently asserted, so the !trdos rule
  // (authentic NEMO is outside TR-DOS) is bypassed there.
  if (IDE::portScheme == IDE::NEMO && !(address & 6) && (PROFI || (Z80Ops::isAtm && (Atm::atm3 || Atm::evo)) || !ESPectrum::trdos)) {
    if (Z80Ops::isAtm && Atm::evo) { if (EvoBase::nemoWrite(address, data)) return; }          // #10 word trigger (flash)
    if (address & 1) { LED::touchW(LED::IDE); IDE::write_latch(data); return; } // A0=1: high latch
    if ((address & 0x18) == 0x08 && (address & 0xE0) == 0xC0) {                // control
      LED::touchW(LED::IDE); IDE::write8(8, data); return;
    }
    if ((address & 0x18) == 0x10) {                                           // register window
      LED::touchW(LED::IDE);
      uint8_t reg = (address >> 5) & 7;
      if (reg == 0) IDE::write_data_low(data); else IDE::write8(reg, data);
      return;
    }
    // else: not an IDE sub-address — fall through (don't shadow AY/ULA etc.)
  }
  // IDE/HDD — SMUC scheme (see the input twin).
  if (smucActive()) { if (smucPortWrite(address, data)) return; }
#if SMUC_TRACE
  else if (Z80Ops::isScorpion || Z80Ops::isTsconf || Z80Ops::isAtm) smucTraceGated(true, address, data);
#endif
  // OPL3 (YMF262) — the AlexZor DivMMC VGM-player sound card: address/data
  // register pairs on #C4/#C5 (set #1) and #C6/#C7 (set #2), low-byte decode
  // (the plugin uses OUT (n),A, so the high address byte is the data byte).
  // Decoded BEFORE the ULA even-port branch — #C4/#C6 have A0=0 — and it
  // RETURNS, a deliberate deviation from a shared real bus: on a Pentagon's
  // partial decodes an OPL access would also hit the ULA (OUT (#C4) = border
  // write), the AY (OUT (#C5),#A4 = I/O address #A4C5 = AY data write) and
  // even #7FFD paging (OUT (#C4),#04 = #04C4); emulating that would flash the
  // border and corrupt paging mid-tune. oplfm is non-null only while
  // OplSubsys is up (Config::opl3), so nothing changes while the card is off.
  // PI-CARD MUSICA — the read side's twin: #63 = one byte of the host's 8-byte
  // command, #67 = file data for the card's read request.
  if (!PROFI && g_pimus_on && (address & 0xFB) == 0x63) {
    LED::touchW(LED::AY);
    PiMusica::portWrite((uint8_t)address, data);
    ioContentionLate(MemESP::busContended[rambank]);
    return;
  }
  if (oplfm && (address & 0x00FC) == 0x00C4) {
    // Queued, not applied: generating the elapsed samples inside every OUT
    // re-faulted gen()'s flash code through the XIP cache hundreds of times
    // per frame on write-heavy VGMs (IDL < 0). OPLGenSound applies the queue
    // at the exact sample positions, so timing is unchanged.
    LED::touchW(LED::AY); // music-note glyph: VGM playback = a stream of writes
    ESPectrum::OPLPortWrite(address & 3, data);
    ioContentionLate(MemESP::busContended[rambank]);
    return;
  }
  // ZXM-MoonSound wavetable ports #7E/#7F — see the read side. The address
  // write is a latch; data writes go through the OPL queue (MoonWaveData).
  // Profi/Karabas: off under CPM=1 (the FDC owns #7F there, see the read side),
  // and an #xx7E write also reaches the ULA branch below: it is the Profi palette
  // port, whose index comes from port254 (written here too, with BX0 + border).
  if (moonpcm && (address & 0xFE) == 0x7E && !ESPectrum::trdos
      && !(PROFI && (portDFFD & 0x20))) {
    LED::touchW(LED::AY);
    if (address & 1) ESPectrum::MoonWaveData(data);
    else             moonpcm->writeAddr(data);
    if (!PROFI || (address & 1)) {
      ioContentionLate(MemESP::busContended[rambank]);
      return;
    }
  }
  // YM2413/OPLL (VGM-player card): address port #C0, data port #C1 (VGM cmd
  // 0x51). Write-only silicon — no input decode. Both ports are even and sit
  // BEFORE the ULA branch; NB NEMO IDE claims #C0/#C1 via its lo&6==0 decode
  // (its block runs first), so with the NEMO scheme selected the OPLL loses —
  // the same clash the real cards would have.
  if (opllfm) {
    uint8_t opll_lo = address & 0xFF;
    if (opll_lo == 0xC0 || opll_lo == 0xC1) {
      LED::touchW(LED::AY); // music-note glyph
      ESPectrum::OPLLPortWrite(opll_lo & 1, data);
      ioContentionLate(MemESP::busContended[rambank]);
      return;
    }
  }
  // 2x SN76489 (VGM-player card): single write-only register byte per chip.
  // Current plugin map: chip 1 = #C3 (VGM cmd 0x50), chip 2 = #C2 (cmd 0x30);
  // an older build wrote chip 1 to #C9 — kept as an alias. (The card family
  // also reserves #C0 reg / #C1 data for a YM2413/OPLL — NOT emulated here
  // yet; note NEMO IDE claims #C0/#C1 via its lo&6==0 decode, a clash to
  // remember if OPLL ever lands.)
  if (snChip) {
    uint8_t sn_lo = address & 0xFF;
    if (sn_lo == 0xC3 || sn_lo == 0xC9 || sn_lo == 0xC2) {
      LED::touchW(LED::AY); // music-note glyph
      if (Tape::tapeStatus != TAPE_LOADING) ESPectrum::SNGetSample();
      snChip->write(sn_lo == 0xC2 ? 1 : 0, data);
      ioContentionLate(MemESP::busContended[rambank]);
      return;
    }
  }
  // Timex TC2068: the SCLD horizontal MMU (#F4) and the AY-3-8912 (#F5/#F6), and
  // the machine's FULL ULA decode. Both #F4 and #F6 are EVEN, so this has to come
  // before the ULA branch or the generic A0=0 decode repaints the border with a
  // paging byte (the trap OPL3 and NEMO are placed above the same branch for).
  if (Z80Ops::isTc2068) {
    if (tc2068PortWrite(address, data)) {
      ioContentionLate(MemESP::busContended[rambank]);
      return;
    }
    if ((address & 0x0001) == 0 && (address & 0xFF) != 0xFE) {
      ioContentionLate(MemESP::busContended[rambank]);   // decodes nowhere on this machine
      return;
    }
  }
  // ULA =======================================================================
  if ((address & 0x0001) == 0) {
    // KR580VI53 (8253 PIT) at #8E/#AE/#CE (data) / #EE (control) — the Byte's
    // synthesizer. The Byte fully decodes its I/O ports (unlike the ZX ULA's bare
    // A0=0 decode), so timer writes must NOT fall through to the border/beeper
    // latch: the built-in ROM test's melody phase reprograms the timer per note.
    // The Byte fully decodes its output ports: only #FE reaches the
    // border/beeper latch (that full decode is a documented Byte trait). The
    // built-in test relies on it — its OUT (0),A phase markers and the RAM-
    // error loop's OUT (C),A to #0F must not repaint the border: the page
    // documents the border staying yellow through the RAM test after a
    // successful ROM checksum.
    if (Z80Ops::isByte && a8 != 0xFE) {
      Byte::portWrite(a8, data);   // PIT or swallowed, flash (machines/Byte.cpp)
      return;
    }
    // ATM-Turbo decodes #FE tighter than A0: ATM1 %XXXnX1n0 (A2=1), 2+ %nnnnX110
    // (A2=A1=1) — so OUT (#FA), the external bus, must not repaint the border
    // nor, on the ATM1, relatch the CP/M/video bits (atmdscr.htm).
    // ZX-Evo (zports.v portfe_wr): exactly #FE, #F6 and #FC.
    if (Z80Ops::isAtm && (Atm::evo ? (a8 != 0xFE && a8 != 0xF6 && a8 != 0xFC)
                                   : (address & (Atm::atm1 ? 0x04 : 0x06)) != (Atm::atm1 ? 0x04 : 0x06))) {
      VIDEO::Draw(3, false);
      return;
    }
    port254 = data;
    // BX0 (blue LSB of the 3:3:3 palette) is port #FE bit7 — latched here for
    // profiPaletteWrite() and for the PAL_DETECT read-back self-test (Ports::input).
    if (PROFI)
      VIDEO::profi_bx0_latch = (data >> 7) & 1;
    // Border color
#if FDD_PORT_TRACE
    // Red border (=2) is a classic ZX error indicator. If PQDOS/TRDBOOT sets it
    // from an error handler, this PC pinpoints WHICH error the boot hits. Log
    // every distinct border-colour change on Profi so we see the error signal.
    if (PROFI) {
      static uint8_t prevBorder = 0xFF;
      if ((data & 0x07) != prevBorder) {
        prevBorder = data & 0x07;
        Debug::log("[BORDER] col=%u pc=%04X romU=%u", data & 0x07, Z80::getRegPC(), (unsigned)MemESP::romInUse);
      }
    }
#endif
    // TS-Conf: OUT (#FE) mirrors the low 3 bits into the Border register's
    // ZX bank — reference io.cpp:628 `ts.border = (val & 7) | 0xF0`.
    if (Z80Ops::isTsconf) TsConf::r.border = (data & 0x07) | 0xF0;
    // ATM-Turbo: the border is 4 bits — BRIGHT is address line A3, inverted (Unreal
    // io.cpp `new_border += (port & 8) ^ 8`) — and the ATM1 latches the whole low
    // address byte (CP/M mode + video mode, Atm::feWrite).
    uint8_t newBorder = data & 0x07;
    if (Z80Ops::isAtm) {
      newBorder |= (address & 0x08) ? 0 : 0x08;
      Atm::feWrite(address);
    }
    // Compare the 3-bit colour only: borderColor stores data & 0x07, so an
    // unmasked compare fires on every beeper/MIC bit change (bits 3-4) and on
    // OTIR/OTDR garbage bytes — each false hit runs a full DrawBorder catch-up
    // and re-arms brdChange (whole-border repaint) for no visual change.
    // Found via FPGA48_2026.tap: its OTDR section writes arbitrary bytes to #FE.
    if (VIDEO::borderColor != newBorder) {
#if PERF_TRACE
      // Anchor for comparing machines: the T-state of the FIRST border change
      // of each frame. A frame-synced border demo puts it at a fixed T, so the
      // same title on two machines must report the same number — that is how
      // "Across the Edge" was pinned to 8 T late on TS-Conf against Pentagon.
      { extern uint32_t g_brd_first_t; extern bool g_brd_first_set;
        extern uint32_t g_int_last_t; extern uint32_t g_brd_delta;
        if (!g_brd_first_set) { g_brd_first_t = CPU::tstates; g_brd_first_set = true;
            // Time the guest itself spent between taking the interrupt and this
            // OUT. Same code on both machines, so this MUST match; if it does,
            // any brdT difference is the interrupt's raster position, not us.
            g_brd_delta = CPU::tstates - g_int_last_t; } }
#endif
      VIDEO::brdChange = true;
      if (g_ula_io_contend)
        // VIDEO::Draw(0, false); // Flush video rendering without adding contention
        VIDEO::Draw(0, true); // Apply contention to align border change with ULA character cell
      VIDEO::DrawBorder();
#if PERF_TRACE
      { extern void video_perf_border_mark(); video_perf_border_mark(); }
#endif
      VIDEO::borderColor = newBorder;
      if (VIDEO::ulaplus_enabled)
        VIDEO::ulaPlusUpdateBorder();
      else
        VIDEO::updateBorderBrd();
    }
    if (Config::tape_player)
      Audiobit = Tape::tapeEarBit ? 255 : 0; // For tape player mode
    else
      // Beeper Audio
      Audiobit = speaker_values[((data >> 2) & 0x04) | (Tape::tapeEarBit << 1) |
                                ((data >> 3) & 0x01)];
    if (Audiobit != ESPectrum::lastaudioBit) {
      ESPectrum::BeeperGetSample();
      ESPectrum::lastaudioBit = Audiobit;
      LED::touchW(LED::BEEPER);
    }
    // AY
    // ========================================================================
    if ((ESPectrum::AY_emu) && ((address & 0x8002) == 0x8000)) {
      LED::touchW(LED::AY);
      ayPortWrite(address, data, true);     // A8 decode: old-TS second chip
      VIDEO::Draw(3, g_ula_io_contend); // I/O Contention (Late)
      return;
    }
    VIDEO::Draw(3, g_ula_io_contend); // I/O Contention (Late)
  } else {
    // Leningrad-1/-2: the board's #FE latch is clocked by odd ports too (L1: every
    // one, L2: A5=0), on top of whatever card the port also reaches (Leningrad.h).
    if (__builtin_expect(g_len_fe != 0, 0) && (g_len_fe == 1 || !(address & 0x20)) && !PROFI)
      leningradFe(data);
    // ZX Next ports (machines/Next/NextPorts.cpp, flash)
    if (Z80Ops::isNext && NextPorts::output(address, data)) {
      ioContentionLate(false);
      return;
    }
    // ULA+ ports (odd addresses: 0xBF3B register select, 0xFF3B data)
    if (Config::ulaplus && NextReg::portOn(NextReg::PE_ULAP)) {
      if (address == 0xBF3B) {
        LED::touchW(LED::ULAPLUS);
        VIDEO::ulaplus_reg = data;
        ioContentionLate(MemESP::busContended[rambank]);
        return;
      }
      if (address == 0xFF3B) {
        LED::touchW(LED::ULAPLUS);
        uint8_t reg = VIDEO::ulaplus_reg;
        if ((reg & 0xC0) == 0x00) {
          // Palette group write
          VIDEO::ulaplus_palette[reg & 0x3F] = data;
          if (VIDEO::ulaplus_enabled) {
            VIDEO::ulaPlusUpdatePaletteEntry(reg & 0x3F);
            if ((reg & 0x3F) == (8 + VIDEO::borderColor))
              VIDEO::ulaPlusUpdateBorder();
          }
        } else if ((reg & 0xC0) == 0x40) {
          // Mode group write
          bool new_on = data & 0x01;
          if (new_on && !VIDEO::ulaplus_enabled) {
            VIDEO::ulaplus_enabled = true;
            VIDEO::flashing = 0;
            // Defer heavy AluByte/palette rebuild to EndFrame so it runs during
            // HDMI blanking and not from inside Z80 port-write context
            VIDEO::ulaplus_alubytes_dirty = true;
            VIDEO::ulaPlusUpdateBorder();
          } else if (!new_on && VIDEO::ulaplus_enabled) {
            VIDEO::ulaPlusDisable();
          }
        }
        ioContentionLate(MemESP::busContended[rambank]);
        return;
      }
    }
    // Covox #FB: on real Profi this is an external DAC decoding only A7:0=#FB,
    // NOT gated by CPM — Profi CP/M games (Single Warrior) stream samples to #FB
    // with DFFD bit5 set. (Karabas-Pro gates its internal Covox by DOS=0&CPM=0,
    // but that manual doesn't apply to Profi.)
    int covox = Config::covox;
    if ((covox == 1 && a8 == 0xFB) || (covox == 2 && a8 == 0xDD)) {
      LED::touchW(LED::COVOX);
      ESPectrum::lastCovoxVal = data;
      ESPectrum::lastCovoxValR = data;
      ESPectrum::CovoxGetSample();
    }
    // SounDrive: five 8-bit DAC latches — #0F/#1F/#3F mix left, #4F/#5F right,
    // #FB both (Karabas-Pro manual p.36). Config::soundrive: 1=On, 2=Auto
    // (Profi only). The ports are shared with the WD1793: real hardware gates
    // SounDrive CS by DOS=0, and Profi CP/M periphery mode (DFFD bit5) decodes
    // the FDC there too — so the ports act as DACs only outside both modes.
    // Single Warrior loads its disk with CPM=1, then streams 7.6 kHz menu PCM
    // to #3F/#5F with CPM=0 and trdos=0. Stereo: left/right latch groups go to
    // the L/R covox buffers; return so the writes never reach the FDC block
    // (out_has_raw_disk would route them to WD1793 regs).
    else if ((Config::soundrive == 1 ||
              (Config::soundrive == 2 && PROFI)) &&
             !ESPectrum::trdos && !(PROFI && (portDFFD & 0x20))) {
      int8_t slot = -1;
      switch (a8) {
        case 0x0F: slot = 0; break;
        case 0x1F: slot = 1; break;
        case 0x3F: slot = 2; break;
        case 0x4F: slot = 3; break;
        case 0x5F: slot = 4; break;
        case 0xFB: slot = 5; break;
      }
      if (slot >= 0) {
        sndriveLatch[slot] = data;
        sndriveUsed |= (1 << slot);
        // Model the analog summing amplifier: each rail is the average of the
        // DACs actually driven on it, not their raw sum. Summing alone clips at
        // 255 even at rest (two idle DACs sit at ~128 each → ~256), which is the
        // harsh distortion 4-channel SounDrive music exhibits. Averaging over
        // the *used* DAC count keeps one-DAC-per-side programs at full scale
        // (no regression for Single Warrior: #3F left + #5F right) while two
        // DACs/side mix cleanly. The result can never exceed 255, so no clip.
        const uint8_t leftMask = (1 << 0) | (1 << 1) | (1 << 2) | (1 << 5);
        const uint8_t rightMask = (1 << 3) | (1 << 4) | (1 << 5);
        int ln = __builtin_popcount(sndriveUsed & leftMask);
        int rn = __builtin_popcount(sndriveUsed & rightMask);
        if (ln < 1) ln = 1;
        if (rn < 1) rn = 1;
        int l = (sndriveLatch[0] + sndriveLatch[1] + sndriveLatch[2] + sndriveLatch[5]) / ln;
        int r = (sndriveLatch[3] + sndriveLatch[4] + sndriveLatch[5]) / rn;
        if (l > 255) l = 255;
        if (r > 255) r = 255;
        LED::touchW(LED::COVOX);
        ESPectrum::lastCovoxVal = l;
        ESPectrum::lastCovoxValR = r;
        ESPectrum::CovoxGetSample();
        ioContentionLate(MemESP::busContended[rambank]);
        return;
      }
    }
    // ShamaZX MIDI Interface (SAM2695)
    // 0xA0CF = control port: TX data byte here
    // 0xA1CF = data port: write 0xFF/0x3F for init, read status (bit 6 = receiver full)
    if (Midi::enabled >= 2 && address == 0xA0CF) {
      Midi::send(data);
      return;
    }
    // General Sound — host-side data/command ports
    if (GS::enabled && !DivMMC::divide_mode) {
      if (a8 == 0xB3 || a8 == 0xBB) {
        LED::touchW(LED::GS);
        if (a8 == 0xB3) GS::hostWriteB3(data);
        else            GS::hostWriteBB(data);
        ioContentionLate(MemESP::busContended[rambank]);
        return;
      }
      // NeoGS control port GSCTR (#33): reset / NMI / LED
      if (GS::neogs && a8 == 0x33) {
        LED::touchW(LED::GS);
        GS::hostWriteCtrl(data);
        ioContentionLate(MemESP::busContended[rambank]);
        return;
      }
    }
    // Z80 DMA / zxnDMA port write: listen on both 0x0B and 0x6B
    // (Next always has its DMA on both: #0B Zilog mode, #6B zxn mode)
    if ((Config::dma_mode && (a8 == 0x0B || a8 == 0x6B)) ||
        (Z80Ops::isNext && ((a8 == 0x6B && NextReg::portOn(NextReg::PE_DMA6B)) ||
                            (a8 == 0x0B && NextReg::portOn(NextReg::PE_DMA0B))))) {
      Z80DMA::nextZ80Mode = (a8 == 0x0B);   // the mode latch (zxnext.vhd 1817); read only on Next / zxnDMA
      LED::touchW(LED::DMA);
      Z80DMA::writePort(data);
      ioContentionLate(MemESP::busContended[rambank]);
      return;
    }
    // Next: port 0xFF is the Timex/SCLD register, decoded on the full low
    // byte. bit6 disables the ULA frame interrupt; bits 5:0 mirror into
    // nextreg 0x69 (NEXTVID's screen-mode source).
    if (Z80Ops::isNext && a8 == 0xFF) {
      if (NextReg::portOn(NextReg::PE_FF)) NextReg::writePortFF(data);
      else nextPortFFOverride(data);  // VHDL drops it; we do not (see the helper)
      ioContentionLate(MemESP::busContended[rambank]);
      return;
    }
    // Timex SCLD video mode register (port 0x00FF, bit 8 clear)
    // Skip when TR-DOS is active — port 0xFF is the Beta-128 system register
    if (Config::timex_video && !ESPectrum::trdos && a8 == 0xFF &&
        (g_timex_machine || !(address & 0x0100))) {   // low-byte decode on a real Timex
      LED::touchW(LED::TIMEX);
      const uint8_t prev_mode = VIDEO::timex_mode;
      const uint8_t prev_ink  = VIDEO::timex_hires_ink;
      // Read-back is the WHOLE byte: "reading 0xFF on the Timex returns the last
      // byte sent to the port" (WoS reference) — and TS2068 code round-trips it
      // (IN / SET 7 / OUT) to flip the DOCK<->EX-ROM select in bit 7, so masking
      // to the six video bits silently broke that read-modify-write.
      VIDEO::timex_port_ff = data;
      // Bit 7 picks what the #F4 window shows for the WHOLE map — DOCK (0) or
      // EX-ROM (1); bit 6 inhibits the 50 Hz interrupt. Both exist only on the
      // TC2068 (a TC2048 has neither an EX-ROM nor a cartridge port); on it the
      // register the two halves share is one latch, which is why they are read
      // out of the same byte here.
      if (Z80Ops::isTc2068) {
          Timex::decWrite(data);
          TMX_TRACE('w', 0xFF, data);
          // Bit 6 is the SCLD's interrupt inhibit. Fuse's scld_dec_write calls
          // z80_interrupt() when the bit is cleared, because ITS interrupt is an
          // event at a point in time and would otherwise be lost. Ours is a LEVEL
          // (Z80Ops::isActiveINT answers "are we inside the window"), so clearing
          // the bit inside the window is picked up at the next instruction boundary
          // by itself — which is what the real gate does. Calling Z80::checkINT()
          // here would instead acknowledge the interrupt in the middle of this OUT.
          VIDEO::timex_int_inhibit = (data & 0x40) != 0;
      }
      VIDEO::timex_mode = data & 0x07;
      VIDEO::timex_hires_ink = (data >> 3) & 0x07;
      // Hi-res (%110) renders through the packed-pair framebuffer; the driver's
      // colour tables may only be rewritten in vblank, so request and let
      // VIDEO::EndFrame apply (the DS80/GMX rule).
      if ((VIDEO::timex_mode == 6) != (prev_mode == 6))
          VIDEO::timexHiresRequest(VIDEO::timex_mode == 6);
      else if (VIDEO::timex_hires_ink != prev_ink && VIDEO::timex_hires_live) {
          // Colour change inside hi-res is beam-exact and costs no driver
          // rewrite (see VIDEO::timexHiresColour) — flush paper and border up
          // to this T-state in the old pair first, the way OUT (#FE) does.
          VIDEO::Draw(0, false);
          VIDEO::DrawBorder();
          VIDEO::timexHiresColour();
      }
      ioContentionLate(MemESP::busContended[rambank]);
      return;
    }
    // SAA1099 Sound Chip — the #FF family, register select on A8:
    //   single chip (Config::SAA1099, 8 MHz Karabas/SAM convention):
    //     0x00FF/0x01FF (original), 0x04FF/0x05FF (Light/Middle revisions)
    //   CMS pair (Config::cms, 7.159 MHz Game Blaster): A9 selects the chip —
    //     chip 1 = 0x00FF data / 0x01FF addr, chip 2 = 0x02FF data / 0x03FF
    //     addr (the VGM-plugin map, supplied by the author 2026-09-01).
    // With BOTH features on, the CMS pair owns the family: same physical
    // ports, one card at a time on real hardware too. Note chip 1's ports are
    // exactly the classic single-SAA ports, so single-chip software still
    // plays with CMS on — at the CMS clock (~12% lower pitch).
    // Accessible only when TR-DOS ROM is NOT mapped (DOS/ = 1).
    // Karabas-Pro manual: gate is "DOS=0" — for Profi this is the extended
    // periphery mode (CPM=1 AND ROM14=1). Other archs keep the TR-DOS gate.
    if ((a8 == 0xFF) && !ESPectrum::trdos &&
        !(PROFI && (portDFFD & 0x20) && MemESP::romLatch)) {
      if (cmsChip[0] && cmsChip[1]) {
        LED::touchW(LED::SAA);
        SAASound* chip = cmsChip[(address >> 9) & 1];
        // catch up first — selectRegister can tick the external envelope clock
        if (Tape::tapeStatus != TAPE_LOADING) ESPectrum::CMSGetSample();
        if (address & 0x0100) chip->selectRegister(data);
        else                  chip->setRegisterData(data);
        return;
      }
      if (ESPectrum::SAA_emu && saaChip) {
        LED::touchW(LED::SAA);
        if (address & 0x0100) {
          // Register select (bit 8 set): 0x01FF, 0x05FF, etc.
          // Generate samples before selectRegister — it advances external envelope clock
          if (Tape::tapeStatus != TAPE_LOADING) ESPectrum::SAAGetSample();
          saaChip->selectRegister(data);
          return;
        } else {
          // Data write (bit 8 clear): 0x00FF, 0x04FF, etc.
          if (Tape::tapeStatus != TAPE_LOADING) ESPectrum::SAAGetSample();
          saaChip->setRegisterData(data);
          return;
        }
      }
    }
    // AY
    // ========================================================================
    // TurboSound Next: decoded in NextPorts::ayWrite (NextPorts.cpp)
    if ((ESPectrum::AY_emu) && Config::twoAyChips() && address == 0xFFFD) {
      // NedoPC way: chip latched by the DATA written to #FFFD. The full family
      // is #F8..#FF, not just #FF/#FE — TurboSound FM is 2 × YM2203 (an AY plus
      // an FM half each), and its manual (nedopc.com/TURBOSOUND/tfm-prg.zip,
      // §5.1) defines the "pseudo-registers" as %11111frc:
      //   c = chip number
      //   r = ready-poll mode, 0 = ON  → IN #FFFD returns the OPN STATUS byte
      //                                  (bit 7 = BUSY) instead of a register
      //   f = FM synthesis,   0 = ON
      // Classic TurboSound only ever writes #FF/#FE, i.e. r=1, which is why
      // plain-TS software never sees the status register. Xpeccy's
      // libxpeccy/sound/ayym.c TS_NEDOPC decodes the same `(val & 0xF8)==0xF8`.
      //
      // Without the status path a TSFM driver hangs the machine outright: its
      // register write is "wait for BUSY to clear, write the register number,
      // wait again, write the data" (manual §5.1), and IN #FFFD with the latch
      // parked at #F8 returned 0xFF — BUSY forever (hw 2026-08-07, TheLink
      // stuck at ZX PC C0BC in `IN (C) / JP M` initialising the FM chips).
      //
      // "Выбор псевдорегистра обрабатывается ПЛИС, до YM2203 он не доходит -
      // текущий регистр не меняется": the select is swallowed by the CPLD, so
      // it must NOT reach selectRegister — hence the early return. (An earlier
      // build let it through on the guess that hardware parks the latch out of
      // range; the manual says the previously selected register survives.)
      //
      // The chip mapping keeps this project's hw-tested #FF → chip 0 / #FE →
      // chip 1 convention (Xpeccy maps bit 0 the other way round); #F8/#F9 only
      // have to stay consistent with it.
      // #FF/#FE are classic TurboSound and stay under Config::turbosound;
      // the rest of the family (#F8..#FD, i.e. FM enable / ready-poll mode)
      // only exists on a TSFM board, so it needs Config::tsfm.
      if ((data & 0xF8) == 0xF8 && (data >= 0xFE || Config::tsfm)) {
        AySound::selected_chip  = (data & 0x01) ? 0 : 1;
        AySound::ts_status_read = !(data & 0x02);
        // The `f` bit is the CPLD's FM_DIS latch, one for the whole board. It
        // gates the FM DAC only — the FM registers stay writable either way.
        // The mute itself is applied per frame in the mixer, so catch the FM
        // buffer up first: the samples already generated under the old state
        // then belong to the frame they were produced in.
        if (Config::tsfm) {
          const bool fm_on = !(data & 0x04);
          if (fm_on != AySound::ts_fm_enabled) {
            if (Tape::tapeStatus != TAPE_LOADING) ESPectrum::AYGetSample();
            AySound::ts_fm_enabled = fm_on;
          }
        }
        LED::touchW(LED::AY);
        ioContentionLate(MemESP::busContended[rambank]);
        return;
      }
      // AlexZor VGM-plugin TSFM select: its YM2203 commands write #F0 (first
      // chip, VGM cmd 0x55) / #F1 (second chip, cmd 0xA5) to #FFFD before
      // every register/data pair — a different family from NedoPC's %11111frc
      // (which starts at #F8 and which the plugin never writes). Verified by
      // disassembling the plugin binary (0x80C8: LD A,#F1 / LD A,#F0 →
      // OUT (C),A on #FFFD). Treated like the CPLD select: latch the chip,
      // un-gate the FM DAC, and swallow the byte (a real AY register #F0
      // select is meaningless — the latch would just park out of range).
      if (Config::tsfm && (data & 0xFE) == 0xF0) {
        AySound::selected_chip  = data & 0x01;
        AySound::ts_status_read = false;
        if (!AySound::ts_fm_enabled) {
          if (Tape::tapeStatus != TAPE_LOADING) ESPectrum::AYGetSample();
          AySound::ts_fm_enabled = true;
        }
        LED::touchW(LED::AY);
        ioContentionLate(MemESP::busContended[rambank]);
        return;
      }
    }
    if ((ESPectrum::AY_emu) && ((address & 0x8002) == 0x8000)) {
      LED::touchW(LED::AY);
      ayPortWrite(address, data, true);
      ioContentionLate(MemESP::busContended[rambank]);
      return;
    }
    // MB-02+ ports: FDC (#0F/#2F/#4F/#6F), floppy control (#13), memory paging (#17)
    if (MB02::enabled) {
      uint8_t lo = address & 0xFF;
      if ((lo & 0x9F) == 0x0F) { // WD2797 registers
        FDDStep_MB02(false);
        uint8_t reg = (lo >> 5) & 3;
        rvmWD1793Write(&ESPectrum::mb02_fdd, reg, data);
        // If command register written and DMA transfer is pending, execute it now.
        // On real hardware DMA waits for DRQ from FDC; here we run the whole
        // sector transfer synchronously after the Read/Write Sector command.
        if (reg == 0 && Z80DMA::mb02_deferred && Z80DMA::transfer_active) {
            Z80DMA::executeTransfer();
        }
        ioContentionLate(MemESP::busContended[rambank]);
        return;
      }
      if (lo == 0x13) { // Floppy control (motor/drive select — housekeeping)
        MB02::writePort13(data);
        return;
      }
      if (lo == 0x17) { // Memory paging (not disk access)
        MB02::writePort17(data);
        return;
      }
    }

    if (DivMMC::enabled) {
      uint8_t lo = address & 0xFF;
      if (lo == 0xE3 && NextReg::portOn(NextReg::PE_DIVMMC)) {   // paging, not the card: no LED::SD
        if (!(Z80Ops::isNext && NextPorts::divE3Fast(data))) {
          DivMMC::bank = data & (DivMMC::banks() - 1);
          if (data & 0x40) DivMMC::mapram = true;
          DivMMC::conmem = (data & 0x80) != 0;
          DivMMC::applyMapping();
        }
#if NEXT_TRACE
        { extern uint16_t g_nmi_trace_left;
          if (g_nmi_trace_left) next_trace_ev('E', 0xE3, data); }
#endif
        return;
      }
      if (DivMMC::divide_mode) {
        if ((lo & 0xE3) == 0xA3) {   // DivIDE: the IDE indicator comes from DivMMC's sector moves
          uint8_t reg = (lo >> 2) & 0x07;
          DivMMC::ide_write(reg, data);
          return;
        }
      } else {
        if (lo == 0xEB && NextReg::portOn(NextReg::PE_SPI)) {
          LED::touchR(LED::SD);   // activity; "write" = a stored sector (DivMMC::storeSector)
          DivMMC::mmc_write(data);
          return;
        }
        if (lo == 0xE7 && NextReg::portOn(NextReg::PE_SPI)) {
          LED::touchR(LED::SD);
          DivMMC::mmc_cs(Z80Ops::isNext ? NextPorts::e7Select(data) : data);
          return;
        }
      }
    }

    if (DivMMC::zc_enabled) {
      uint8_t lo = address & 0xFF;
      if (lo == 0x77) { LED::touchR(LED::ZCTRL); DivMMC::zc_write_config(data); return; }
      if (lo == 0x57) { LED::touchR(LED::ZCTRL); DivMMC::zc_write_data(data); return; }
    }

#if IDE_PORT_TRACE
    // Unconditional probe — see the matching read-side comment above.
    if (PROFI && ((address & 0xFF) & 0x9F) == 0x8B) {
      Debug::log("[IDE OUT probe] addr=%04X data=%02X scheme=%d/%d cpm=%d rom14=%d trdos=%d pc=%04X",
                 address, data, (int)IDE::scheme, (int)IDE::portScheme,
                 (portDFFD & 0x20) != 0, MemESP::romLatch,
                 ESPectrum::trdos, Z80::getRegPC());
    }
#endif
    // IDE/HDD — PROFI scheme, per UnrealSpeccy MM_PROFI modified-ports section:
    //   Gate: ROM14=1 AND CPM=1 (same as UnrealSpeccy: p7FFD&0x10 && pDFFD&0x20).
    //   Port decode: (p1 & 0x9F)==0x8B; CS1=A6=1 for data/registers.
    //   16-bit latch: #xxCB(A5=0) → store HIGH byte in write_latch;
    //                 #xxEB(A5=1, reg=0) → write 16-bit: data|(latch<<8).
    //   CS3: #xxAB(A6=0,A5=1, reg=6) → ATA control register (SRST/nIEN).
    if (IDE::portScheme == IDE::PROFI && PROFI) {
      if (Profi::ideWrite(address, data)) return;
    }

    // PQ-DOS extended config ports #008B/#018B/#028B — see the read-side comment
    // above (Ports::input) for the CS formula (verified against karabas_pro.vhd)
    // and the "not yet wired" caveat. #028B is unconditional; #008B/#018B are
    // CPM/ROM14/DOS-gated.
    if (PROFI) {
      if (Profi::extWrite(address, data)) return;
    }

    // Profi FDC stub: command write to WD1793 reg0 → arm the one-shot busy flag.
    // Only active when no disk at all is mounted; if any disk is present (TRD/SCL
    // included), route to the real FDC so the SYS ROM disk probe can succeed.
    bool out_has_raw_disk = ESPectrum::fdd.disk[ESPectrum::fdd.diskS] &&
        (ESPectrum::fdd.disk[ESPectrum::fdd.diskS]->IsUDIFile ||
         ESPectrum::fdd.disk[ESPectrum::fdd.diskS]->IsFDIFile ||
         ESPectrum::fdd.disk[ESPectrum::fdd.diskS]->IsMBDFile ||
         ESPectrum::fdd.disk[ESPectrum::fdd.diskS]->IsTD0File ||
         ESPectrum::fdd.disk[ESPectrum::fdd.diskS]->IsProFile);
    bool out_has_any_disk = ESPectrum::fdd.disk[ESPectrum::fdd.diskS] != nullptr;
    if (PROFI && MemESP::romInUse == 0 && !out_has_any_disk
        && (address & 0xE3) == 0x03) {
      profi_fdc_busy = 1;
      ioContentionLate(MemESP::busContended[rambank]);
      return;
    }

    // Profi CP/M mode: no-disk CMD write detection (must be BEFORE the
    // out_has_raw_disk gate below, which is skipped when no disk is present).
    //
    // When no disk is in the selected drive, out_has_raw_disk=false and the
    // FDC output block is never entered.  But DSKKE9A still issues CMD writes
    // and spins in the re-issue loop (CALL 0x40EA → JR 0x40D9 → OUT 0x1F)
    // at CPU speed, overflowing the stack into code and crashing.
    //
    // Fix: count consecutive no-disk CMD writes here.  After 4 we walk the
    // Z80 stack to find the original non-0x40DE return address, restore SP
    // and redirect PC to 0x40E1 (EI; RET) for a clean error return.
    if (PROFI && (portDFFD & 0x20) &&
        !out_has_raw_disk &&
        (address & 0xE3) == 0x03 && ((address >> 5) & 0x3) == 0) {
      ++profi_nodisk_reissue_cnt;
      if (profi_nodisk_reissue_cnt >= 4) {
        profi_nodisk_reissue_cnt = 0;
        uint16_t sp = Z80::getRegSP();
        uint16_t found_addr = 0;
        for (int i = 0; i < 256 && sp < 0xFF00; i++, sp += 2) {
          uint16_t lo = MemESP::romPeek(sp >> 13, MemESP::ramCurrent[sp >> 13], sp);
          uint16_t hi = MemESP::romPeek((sp+1) >> 13, MemESP::ramCurrent[(sp+1) >> 13], sp+1);
          uint16_t frame = lo | (hi << 8);
          if (frame != 0x40DE) {
            found_addr = frame;
            break;
          }
        }
        if (found_addr) {
          ESPectrum::fdd.status = kRVMWD177XStatusNotReady | kRVMWD177XStatusSeek;
          ESPectrum::fdd.control |= kRVMWD177XINTRQ | kRVMWD177XFINTRQ;
          ESPectrum::fdd.stepState = kRVMWD177XStepIdle;
          Z80::setRegSP(sp);
          Z80::setRegPC(0x40E1);
          Debug::log("[FDC] Profi no-disk loop break (gate): drv=%d found_ret=0x%04X new_sp=0x%04X",
                     ESPectrum::fdd.diskS, found_addr, sp);
        } else {
          Debug::log("[FDC] Profi no-disk (gate): no non-0x40DE frame, sp=0x%04X",
                     Z80::getRegSP());
        }
      }
      ioContentionLate(MemESP::busContended[rambank]);
      return;
    }

    // Check if TRDOS Rom is mapped, or a raw disk is loaded. Scorpion SYSEN
    // (1FFD D1, the service monitor) opens the FDC ports too — see the
    // matching read-side comment (ZXMAK2: "Ports active when DOSEN=1 or
    // SYSEN=1").
    if (ESPectrum::trdos || out_has_raw_disk ||
        (Z80Ops::isScorpion && !g_scorp_kay && (port1FFD & 0x02)) ||
        (Z80Ops::isAtm && Atm::shaden)) {   // ATM3 #BF D0

      // Profi CP/M mode: FDC data registers shift to 0x83/0xA3/0xC3/0xE3
      // UnrealSpeccy decode: (addr & 0x9F) == 0x83 → reg index = (addr >> 5) & 3
      //   0x83 → reg0 (CMD/STATUS), 0xA3 → reg1 (TRACK),
      //   0xC3 → reg2 (SECTOR),     0xE3 → reg3 (DATA)
      // 0xBF & 0x9F == 0x9F ≠ 0x83, so SYS port 0xBF falls through to switch below.
      // Profi CP/M shifted FDC (see matching read path): enable on CPM=1 alone,
      // not gated by ROM14. The Dos5 5.30 CP/M driver writes Type-I commands to
      // 0x83 (e.g. OUT (0x83),0x0C/0x1C at 0x864F/0x866C) with ROM14=1.
      // Same DOS&&!ROM14 boot-context OR-gate as the read path above (self-test
      // FDC register check at ROM 0x140C runs before CPM is ever toggled on).
      bool cpm83o = (portDFFD & 0x20), rom14_83o = MemESP::romLatch, dos83o = ESPectrum::trdos;
      uint8_t fr83o = (address >> 5) & 0x3;
      // ALL FOUR shifted registers are the WD1793 in the DOS&&!ROM14 SYS-ROM
      // context too — see the matching read-side comment for the full story
      // (the old fr 0/2 restriction came from misreading ROM 0x148D as an
      // #A3 write; it is OUT (0x3F),A. The restriction misrouted the boot
      // loader's OUT (#A3),track / OUT (#E3),seek-target into the SYS decode
      // below → spurious WD reset → track=0xFF → RDSEC RecordNotFound loop,
      // hw log 2026-07-09).
      if (PROFI && ((address & 0x9F) == 0x83) &&
          (cpm83o || (dos83o && !rom14_83o))) {
        FDDStep(false);
        uint8_t fr = fr83o;
        // CMD write via shifted 0x83 → activate shifted-scheme status for IN(0x3F)
        if (fr == 0) profi_shifted_fdc = true;
        rvmWD1793Write(&ESPectrum::fdd, fr, data);
        // MUST return here (mirrors the read-side's early return): falling
        // through reaches the #EFF7 decode further down, which for Profi is
        // (address & 0xF008) == 0xE000 — a mask that all four shifted-FDC low
        // bytes (0x83/A3/C3/E3, bit3=0) satisfy whenever the Z80 accumulator
        // (which is BOTH the port's high byte AND the OUT data, since this is
        // OUT (n),A) has its top nibble = 0xE. The self-test's FDC round-trip
        // loop (ROM 0x140C) walks A=0xFF..0x01, so it hits e.g. 0xEFC3 —
        // spuriously matching #EFF7 too and clobbering page0ram from data
        // bit3, paging RAM#0 (zeroed) into the low 16K mid-self-test. Since
        // the self-test code itself lives in that page0 ROM, the CPU then
        // fetches all-zero NOPs from PC onward forever (hw-confirmed
        // 2026-07-08: PAGE0->RAM#0, PC stuck executing NOPs at ~0x1263).
        return;
      } else if (PROFI && (address & 0xFF) == 0x3F &&
                 (((portDFFD & 0x20) && MemESP::romLatch) ||
                  (ESPectrum::trdos && !MemESP::romLatch && !(portDFFD & 0x20)))) {
        // Per manual "Порты FDD": in the ROM14=1 & CPM=1 (MBOOTHDD) scheme the
        // WD93 SYS register (RQ93) is at #3F — NOT the track register. The
        // MBOOTHDD loader selects drive/side/reset via OUT(#3F) (e.g. 0x1C=side0,
        // 0x0C=side1). #3F&0xe3==0x23 would otherwise land in the track-register
        // case and silently drop the side select → fdd.side stuck → side-compare
        // rejects the catalog on track0/side0 → "FDD Read Error".
        // Third OR-term (DOS=1, ROM14=0, CPM=0): the SYS-ROM self-test's own
        // FDD0:/FDD1: drive-detect routine (ROM 0x1432/0x1478, see matching
        // read-side comment above) writes drive/side/reset bits to #3F in
        // this exact state, before CP/M is ever toggled on — hw-confirmed
        // 2026-07-09 by disassembling karabas-pro's bios_pqdos.hex.
        // SYS register write (drive/side select) — housekeeping, not counted.
        FDDStep(true);
        profiFdcSysWrite(data);
      } else if (PROFI &&
                 ((address & 0xFF) == 0x67 || (address & 0xFF) == 0x87 ||
                  (address & 0xFF) == 0xA7 || (address & 0xFF) == 0xC7 ||
                  (address & 0xFF) == 0xE7)) {
        // SPI-flash ports (#C7/#87/#A7/#E7/#67 per Karabas-Pro dev manual) —
        // reserved for the on-board flash chip regardless of CPM/ROM14/DS80.
        // #A7 aliases #BF (case 0xa3) and #67 aliases #7F DATA reg (case
        // 0x63) in the mask below; #E7 aliases #FF (case 0xe3). PQDOS's own
        // SPI-flash driver (bank0 ROM ~0x28xx) got its control/data writes
        // misrouted into the WD1793 (spurious drive/side/reset pulses) — hw
        // log 2026-07-09. Nothing to actually emulate here (no real SPI-flash
        // chip backing), just don't let it hit the FDC.
      } else if (Z80Ops::isAtm && Atm::evo && (address & 0x1F) != 0x1F) {
        // ZX-Evo: full low-byte decode of the WD1793 (see the read side) —
        // EvoProfROM's OUT (#2F),#FF at driver init must not reach the track
        // register.
      } else switch (address & 0xe3) {

      case 0x03:
      case 0x23:
      case 0x43:
      case 0x63:
        FDDStep(false);
        // CMD write via normal path → deactivate shifted-scheme status
        if (((address >> 5) & 0x3) == 0) profi_shifted_fdc = false;
        // Profi CP/M: detect the DSKKE9A re-issue loop (CALL 0x40EA → JR 0x40D9).
        // The DSKKE9A disk driver uses an infinite re-issue loop: after issuing a
        // Seek command it immediately calls CALL 0x40EA which JRs back to re-issue
        // the OUT. On real Profi hardware the Z80 WAIT pin stretches each OUT until
        // the WD1793 finishes (or the head is at target), so only a handful of
        // iterations occur. Without WAIT emulation, the loop spins at CPU speed
        // (~85 K iterations/second), quickly overflowing the stack into code.
        //
        // FIX: when a no-disk CMD write is issued consecutively (re-issue loop),
        // count the re-issues. After MAX_REISSUES we:
        //  1. Walk the Z80 stack to find the first return address that is NOT 0x40DE
        //     (the CALL 0x40EA return address) — this is the frame that called the
        //     Seek path originally (e.g. 0x40AB, which checks SEEK_ERROR status).
        //  2. Restore SP to just below that frame so RET returns to it.
        //  3. Set PC = 0x40E1 (EI; RET) so interrupts are re-enabled and the
        //     original caller resumes.
        //  4. Leave WD status = NOT_READY | SEEK_ERROR so the caller detects failure.
        if (PROFI && (portDFFD & 0x20) && Profi::fdcNoDiskBreak(address))
          break;  // skip rvmWD1793Write (CP/M no-disk re-issue loop broken)
        rvmWD1793Write(&ESPectrum::fdd, ((address >> 5) & 0x3), data);
        break;
      case 0xa3:
        // Profi: port 0xBF (address & 0xe3 == 0xa3) is the RQ93 SYS register
        // only in ROM14=0 & CPM=1 (the BOOTFDD scheme). When ROM14=1 the address
        // #BF is reassigned to extended periphery, and the SYS register moves to
        // #3F (the ROM14=1 & CPM=1 / MBOOTHDD scheme, handled before this switch).
        // DOS=1 & ROM14=0 & CPM=0 (PQDOS / the SYS-ROM state): #BF/#FF are the
        // RTC AS register there (karabas_pro.vhd cs_rtc_as; RT_F2_2 needs
        // DOS=0), the SYS register is #3F only. PQDOS's clock driver writes
        // RTC indexes 0A/09/08/07/04/02/00 to #BF every few frames — routed
        // here they flipped the drive select and pulsed the WD reset (bench
        // 2026-11-19, docs/notes/boards.md "Karabas PQDOS").
        // Karabas romsets only: the stock Profi ROM (classic Profi decode) sets
        // the drive/side through #FF in that same state — see case 0xe3.
        if (!PROFI || MemESP::romLatch
            || (ESPectrum::trdos && !(portDFFD & 0x20) && isKarabasRomset(Config::romSet)))
          break;
        // SYS register write — housekeeping, not counted as disk access.
        FDDStep(true);
        profiFdcSysWrite(data);
        break;
      case 0xe3:
        // Port #FF (and the #FF-family: #E7/#EB/#EF/#F3/#F7/#FB that also satisfy
        // address&0xe3==0xe3) is the WD93 SYS register ONLY in the standard scheme
        // (CPM=0). Per manual "Порты FDD", in CP/M the SYS register moves to #BF
        // (ROM14=0) or #3F (ROM14=1), and the #FF-family belongs to extended
        // periphery — notably the PROFI IDE/HDD ports (#xxEB) probed by the HDD22
        // driver. Routing those to the FDC here issued a spurious soft-reset
        // (SYS bit2=0 → rvmWD1793Reset → track=0xFF), which corrupted the floppy
        // track register mid-boot and made MBOOTHDD mis-seek (530.pro hang).
        // So gate out CP/M mode: only the standard TR-DOS scheme uses #FF as SYS.
        // Nor with DOS=1 & ROM14=0: RT_F2_3 (#FF -> SYS) needs ROM14=1; in the
        // PQDOS state #FF is RTC AS (see case 0xa3). That is the Karabas-Pro RTL:
        // the stock Profi ROM's "Запуск с FDD" loader (SYS ROM, DOS=1 ROM14=0)
        // writes #3F=00 (track) then #FF=1C (side 0); with #FF dropped the
        // head stayed on side 1 and T0 S9 (the .pro boot sector) was never found.
        if (PROFI && ((portDFFD & 0x20)
            || (ESPectrum::trdos && !MemESP::romLatch && isKarabasRomset(Config::romSet))))
          break;
        // SYS register write (#FF: drive/side/motor select) — housekeeping,
        // recurs continuously while TR-DOS is paged in; not counted as access.
        FDDStep(true);
        profiFdcSysWrite(data);
        break;
      }
    }
    // Karabas-Pro's OWN native RTC ports (#FF/#BF AS, #DF/#9F DS) — placed here,
    // after the Beta-128/FDC write switch above, so FDC gets first refusal on
    // these addresses (same reasoning as the read-side handler in Ports::input;
    // see that comment for the full CS formula and the real-hardware trace that
    // showed the DOS=1&&ROM14=0 branch is required for PQDOS's boot-time RTC
    // format patch to ever reach these ports).
#if RTC_PORT_TRACE
    if (PROFI) {
      uint8_t lo8t = address & 0xFF;
      if ((lo8t | 0x40) == 0xFF || (lo8t | 0x40) == 0xDF) {
        static uint32_t pout_n = 0;
        if (++pout_n <= 150 || (pout_n & 0x3FF) == 0)
          Debug::log("[RTC-AS/DS OUT probe] addr=%04X lo=%02X data=%02X cpm=%d rom14=%d trdos=%d pc=%04X n=%u",
                     address, lo8t, data, (portDFFD & 0x20) != 0, MemESP::romLatch,
                     ESPectrum::trdos, Z80::getRegPC(), (unsigned)pout_n);
      }
    }
#endif
    if (PROFI) {
      bool cpm = (portDFFD & 0x20), rom14 = MemESP::romLatch, dos = ESPectrum::trdos;
      if ((cpm && rom14) || (dos && !rom14)) {
        uint8_t lo8 = address & 0xFF;
        if ((lo8 | 0x40) == 0xFF) { // #FF/#BF (AS)
          // Latch the register index even when the RTC is off (the FDC already
          // had its refusal in the switch above) so a following read returns the
          // right static value; the data write below is what's gated on enabled.
          RTC::selectReg(data);
#if RTC_PORT_TRACE
          Debug::log("[RTC-AS OUT] sel<-%02X pc=%04X", data, Z80::getRegPC());
#endif
          ioContentionLate(MemESP::busContended[rambank]);
          return;
        }
        if ((lo8 | 0x40) == 0xDF) { // #DF/#9F (DS)
          if (Config::rtc_enabled) RTC::writeData(data); // off = swallow (no clock/NVRAM)
#if RTC_PORT_TRACE
          Debug::log("[RTC-DS OUT] sel=%02X <-%02X pc=%04X", RTC::dbgSel(), data, Z80::getRegPC());
#endif
          ioContentionLate(MemESP::busContended[rambank]);
          return;
        }
      }
    }
    ioContentionLate(MemESP::busContended[rambank]);
  }
  // Pentagon #EFF7 (page0ram/notMore128). The old loose Pentagon decode
  // (address & 0x1008)==0 (= A12=0 & A3=0) COLLIDES with low ports whose bit3
  // is 0 — hw-hit twice:
  //  - Profi CP/M FDC command port #83 (RDSEC 0x82/0x86 → OUT(0x83),A gives
  //    address 0x8283/0x8683) — clobbered page0ram mid-RDSEC, MBOOTHDD stack
  //    in page0 → wild jump (NOP-slide crash);
  //  - Z-Controller SD ports #0057/#0077 (Neo8Tracker's FAT driver runs FROM
  //    page0 RAM and streams sectors with OUT (C),A to BC=0x0057 — every data
  //    byte's bit3 flapped page0ram under the executing code → crash into
  //    screen memory).
  // Real Pentagon-1024SL software addresses the port as a full 16-bit #EFF7
  // (LD BC,#EFF7), so require the #EFF7 family on Pentagon too (same fix as
  // Profi's: A15-A12=0xE, A3=0 — keeps mirror decodes like #EFF7/#EFFF-#xEF7).
  bool eff7_decode = ((address & 0xF008) == 0xE000);
  if ((Z80Ops::isPentagon || PROFI) && eff7_decode) { // EFF7
    Pentagon::eff7Paging(data);
  }

  // Scorpion #1FFD (write-only): D0=1 → RAM page 0 at 0x0000 (r/w), D1=1 → service
  // monitor ROM (bank2) override, D4 → +8 on the 0xC000 RAM page (256K = 16 pages);
  // D3 (RS-232) and D5 (Centronics strobe) are ignored. Decode per MAME's PAL mask
  // (1FFD = 00xxxxxxxx1xxx01): A15=A14=0, A1=0, plus A5=1 so small-port OUT (n),A
  // probes with n<0x20 can't land here; the #7FFD side below stays as loose as the
  // rest of the codebase (A14=1 separates them — see the extracker note there).
  // NEVER gated by pagingLock: the 7FFD D5 lock freezes only the 7FFD latch on
  // real hardware, #1FFD stays live until reset.
  // Nemo KAY #1FFD = 00xxxxxx xxxxxx01 (A15=A14=0, A1=0, A0=1 — UnrealSpeccy's
  // (port & 0xC003) == 0x0001 for MM_KAY; the board's README says the same). D0 RAM
  // page 0 at 0x0000, D2 turbo OFF (JP3 closed), D3 ROM pair, D4/D7 page bits; D1,
  // D5, D6 are Centronics lines (Phoenix: D1 service page, D6 a page bit). Not gated
  // by the 7FFD lock (Unreal).
  if (Z80Ops::isScorpion && g_scorp_kay && ((address & 0xC003) == 0x0001)) {
    Scorpion::kay1FFDWrite(data);
    return;
  }
  if (Z80Ops::isScorpion && !g_scorp_kay && ((address & 0xC002) == 0) && (address & 0x0020)) {
    Scorpion::write1FFD(address, data);
    return;
  }
  // ZX Spectrum +3
  // ==================================================================
  // Both paging latches live here and RETURN, because the loose 128K decode below
  // (A15=0 & A1=0) would also swallow #1FFD. The +2A/+3 decodes are tight — from
  // Fuse's own port table, machines/machines_periph.c plus3_memory_ports:
  //   #7FFD  (address & 0xC002) == 0x4000      #1FFD  (address & 0xF002) == 0x1000
  // The paging lock (#7FFD D5) gates BOTH ports, and a locked write is dropped whole
  // (spec128_memoryport_write / specplus3_memoryport2_write).
  // The late 3 T of the I/O cycle are owed here like on every other early return
  // (uncontended: the +3 has no port contention).
  if (Z80Ops::isP3 && Plus3::portWrite(address, data)) { VIDEO::Draw(3, false); return; }
  // 128K, Pentagon
  // ==================================================================
  // ALF shares the 128K codepath but uses port #5F (A7=0, A0=1) for its ROM-bank
  // latch, handled earlier and returned. #7FFD RAM paging (A7=1) does not collide
  // with that, and 128K-only cart games need it (else they abort with "requires
  // 128K RAM"). The cart ROM in page0 is preserved: romInUse is gated by !ia below,
  // so recoverPage0() keeps it. Require A7=1 for ALF so the loose #7FFD decode
  // (which ignores A7) can't catch the A7=0 port region used by ALF peripherals.
  // The decode is deliberately the loose 128K/Pentagon one (A15=0 & A1=0),
  // i.e. exactly what the paging latch's clock gate does on those machines.
  // It means `OUT (n),A` with a small A pages the machine — ExTracker 3.07's
  // device probe at 0x6FAA/0x6FDE (`LD A,B / OUT (0x88),A`) drives #0188 and
  // does just that. That is honest Pentagon behaviour, not a bug here; see
  // the extracker-7ffd-loose-decode note before "fixing" it with A14.
  if (Z80Ops::isNext) {
    // zxnext.vhd 2578-2599: port_fd = A1:0 = "01"; port_7ffd = A15=0 and
    // (A14=1 or NOT +3 timing) and port_fd and not port_1ffd. A14 is decoded
    // only in +3 timing (NextZXOS); the 48K/128K/Pentagon personalities have
    // the machines' own loose decode. EYEACHE's IM2 handler pages its player
    // in with LD A,#16 / OUT (#FD),A = port #16FD — dropped by the old
    // always-A14 decode, so CALL #F403 ran bank 0 (hw 2026-10-08).
    // port_1ffd (A15:12 = 0001, enabled) took the write in NextPorts already.
    if ((address & 0x8003) == 0x0001 &&
        ((address & 0x4000) || NextReg::machineTiming() != 3) &&
        NextReg::portOn(NextReg::PE_7FFD))
      NextReg::write7FFDPort(data);
    return;
  }
  // TS-Conf #7FFD: LCK128-dependent paging into Page3, SCR into VPage —
  // its own handler; the generic bankLatch/videoLatch machinery below must
  // not run (TS-Conf banks are Page0..3, not the 128K latches).
  if (Z80Ops::isTsconf && ((address & 0x8002) == 0)) {
    ++Ports::port7ffd_cnt;
    LED::touchW(LED::RAM);
    TsConf::write7ffd(data);
    return;
  }

  if ((!Z80Ops::is48) && ((address & 0x8002) == 0) &&
      (!Z80Ops::isScorpion || g_scorp_kay || (address & 0x4000)) && // Scorpion: A14=1 → 7FFD, A14=0 is the 1FFD family (handled above); KAY: the loose 128K decode (Unreal)
      (!Z80Ops::isALF || (address & 0x0080))) { // 8002 !-> 7FFD
    ++Ports::port7ffd_cnt;
#if MC7FFD_TRACE
    mc7ffdTrace(data);
#endif
    LED::touchW(LED::RAM);
#if FDD_PORT_TRACE
    // Profi-only: normal 128K screen-flip demos legitimately hammer 7FFD from a
    // fixed PC forever, which would false-positive the watchdog on non-Profi.
    if (PROFI) checkPagingStuck(Z80::getRegPC());
#endif
#if PROFI_PORT_TRACE
    if (PROFI) {
      static uint8_t prev_7ffd = 0xFE;
      if (prev_7ffd != data) {
        Debug::log("[7FFD] new=0x%02X bank=%d videoLatch=%d romLatch=%d lock=%d pc=%04X",
                   data, data & 7, (data >> 3) & 1, (data >> 4) & 1, (data >> 5) & 1,
                   Z80::getRegPC());
        prev_7ffd = data;
      }
    }
#endif
    // 48K paging-lock gate (7FFD bit5). Mirror UnrealSpeccy io.cpp set_banks
    // entry: the lock is RE-EVALUATED on every write, not a sticky flag.
    // Pentagon-1024 (not notMore128) and Profi with NOROM(DFFD.4) bypass the
    // lock entirely, so a CP/M bank-switch routine that writes 7FFD with bit5
    // set is never silently dropped (caused level-load freezes / wrong banks).
    bool blocked = MemESP::pagingLock;
    if (blocked) {
      if (Z80Ops::is1024 && !MemESP::notMore128)
        blocked = false; // Pentagon-1024 unlocked
      else if (PROFI && (portDFFD & 0x10))
        blocked = false; // Profi NOROM → paging always live
    }
    if (!blocked) {
      uint8_t D5 = bitRead(data, 5);
      if (Z80Ops::is1024) {
        MemESP::pagingLock = MemESP::notMore128 ? D5 : 0;
      } else {
        MemESP::pagingLock = D5;
      }
      uint32_t page = (data & 0x7);
      // Scorpion: page = (GMX #DFFD bits << 4) | ((1FFD D4) >> 1) | (7FFD bits
      // 0-2) — the extended-RAM bits live in the OTHER ports' latches,
      // recombined on every write of any of them.
      if (Z80Ops::isScorpion) {
        kay7FFDd7 = data & 0x80;           // (KAY 1 MB bit; unused elsewhere)
        page = Scorpion::c000Page(data & 0x07);
      }
      if ((Z80Ops::is512 || Z80Ops::is1024) && !MemESP::notMore128 &&
          !MemESP::pagingLock) {
        uint8_t D6 = bitRead(data, 6);
        uint8_t D7 = bitRead(data, 7);
        if (D6)
          page += 8;
        if (D7)
          page += 16;
        if (Z80Ops::is1024 && D5)
          page += 32;
      }
      if (MEM_PG_CNT > 64) {
        uint32_t pPlus = page + portAFF7 * extendedZxRamPages();
        uint32_t pages = ram_pages + butter_pages + psram_pages + swap_pages;
        if (pPlus <
            pages) { // W/A: protection of incorrect page selection logic
          page = pPlus;
        }
      }
      // For Profi: combine 0x7FFD bits[2:0] with 0xDFFD group (bits[2:0]<<3)
      if (PROFI) {
        uint32_t profi_page = (page & 0x7) + ((portDFFD & 0x7) << 3);
        uint32_t profi_pages = ram_pages + butter_pages + psram_pages + swap_pages;
        if (profi_page < profi_pages) page = profi_page;
      }
      if (MemESP::bankLatch != page) {
        C16_BANK();
        MemESP::bankLatch = page;
        MemESP::ramContended[6] = MemESP::ramContended[7] =
            (Z80Ops::isPentagon || PROFI || Z80Ops::isScorpion) ? false : (page & 0x01 ? true : false);
      }
      // Profi SCO (DFFD bit3): bank1=ramPage (full 0..63), bank3=page7; else bank3=ramPage
      if (PROFI && (portDFFD & 0x08)) {
        MemESP::plugPtr16(1, MemESP::ram[MemESP::bankLatch].sync(1));
        MemESP::plugPtr16(3, MemESP::ram[7].sync(3));
      } else {
        MemESP::plugPtr16(3, MemESP::ram[MemESP::bankLatch].sync(3));
      }
      if (__builtin_expect(Z80Ops::isElm, 0)) Elm::remap();   // URAM stays over the page
#if PROFI_PORT_TRACE
      if (PROFI && (portDFFD & 0x80)) {
        uint32_t bl = MemESP::bankLatch;
        if (bl == 4 || bl == 6 || bl == 56 || bl == 58) {
          bool vl = MemESP::videoLatch; // current (not yet updated for bit3)
          bool sco = portDFFD & 0x08;
          char slot = sco ? '1' : '3';
          bool disp = (!vl && (bl == 4 || bl == 56)) || (vl && (bl == 6 || bl == 58));
          Debug::log("[7FFD] bl=%u slot%c vl=%u %s PC=%04X",
              bl, slot, vl, disp ? "DISPLAY-PAGE!" : "write-buf", Z80::getRegPC());
        }
      }
#endif
      { MemESP::romLatch = bitRead(data, 4);
        if (PROFI) {
          // Profi/Karabas: the ROM bank is a LIVE 2-bit function of
          // (DOS, ROM14) — FPGA memory.vhd: rom_page <= not(TRDOS) & ROM_BANK:
          //   DOS=1: ROM14=0 → bank0 (SYS),  ROM14=1 → bank1 (TR-DOS/PQDOS)
          //   DOS=0: ROM14=0 → bank2 (128K), ROM14=1 → bank3 (SOS/48K)
          // It used to be frozen while trdos=1 ("trdos path handled in
          // check_trdos"), which broke PQDOS's RST8 trampoline: bank1 code at
          // 0x3D38 writes 7FFD with ROM14=0 and expects the very next fetch
          // (0x3D40) to come from bank0 (SYS: POP AF; JP 0x0008 → the ROM
          // service dispatcher). We kept fetching bank1's bytes instead (an
          // LDIR that treats the service-call registers as copy params) →
          // garbage copy → boot fell into the 128K menu (hw-traced
          // 2026-07-09, [DOS MAP+] HL=0200 DE=0009 BC=0019).
          MemESP::romInUse = ESPectrum::trdos ? (MemESP::romLatch ? 1 : 0)
                                              : (MemESP::romLatch ? 3 : 2);
          MemESP::recoverPage0();
        } else if (Z80Ops::isScorpion) {
          // Live recompute like Profi's: the 1FFD D1 service override outranks
          // D4, and TR-DOS stays mapped while trdos is true.
          scorpionRomUpdate();
        } else if (!ia && !ESPectrum::trdos) {
          MemESP::romInUse = MemESP::romLatch;
        }
      }
      if (!ESPectrum::trdos) MemESP::recoverPage0();
      if (MemESP::videoLatch != bitRead(data, 3)) {
        C16_FLIP();
        MemESP::videoLatch = bitRead(data, 3);
        if (PROFI && (portDFFD & 0x80)) {
          VIDEO::grmem = MemESP::videoLatch ? MemESP::ram[6].direct() : MemESP::ram[4].direct();
          uint32_t clrPage = MemESP::videoLatch ? 58 : 56;
          uint32_t totPages = ram_pages + butter_pages + psram_pages + swap_pages;
          VIDEO::profi_clrmem = (clrPage < totPages) ? MemESP::ram[clrPage].direct() : nullptr;
#if PROFI_PORT_TRACE
          Debug::log("[DS80 FLIP] vl=%u dispPx=%u dispClr=%u PC=%04X",
              MemESP::videoLatch, MemESP::videoLatch ? 6u : 4u, clrPage, Z80::getRegPC());
          ds80_dbg_wr_cnt = 0;
          ds80_dbg_grmem  = VIDEO::grmem;
          ds80_dbg_clrmem = VIDEO::profi_clrmem;
#endif
        } else {
          VIDEO::grmem = MemESP::videoLatch ? MemESP::ram[7].direct() : MemESP::ram[5].direct();
          if (PROFI) VIDEO::profi_clrmem = nullptr;
        }
        VIDEO::gigascreenAutoFlip();          // Gigascreen Auto: the displayed page changed
        if (VIDEO::mode16col_enabled) VIDEO::mode16colUpdatePlanes();
      }
    }
#if PAGE_TRACE
    // Every 7FFD write with the state it LANDS IN. D4 (ROM select) is the one
    // that matters here: TR-DOS software that EI/HALTs needs ROM 1's
    // self-contained 0x0038 handler, and a write that fails to make romU
    // follow rom14 hands it the 128K ROM instead — whose handler trampolines
    // through a RAM stub at 0x5B00 the guest is entitled to have overwritten.
    // "BLOCKED" means pagingLock swallowed the write whole. Bounded so a
    // screen-flip demo hammering 7FFD cannot flood the UART.
    { static uint16_t pgw = 0;
      if (pgw < 300) { pgw++;
        Debug::log("[7FFD] w=%02X %s bank=%u rom14=%u romU=%u lock=%u dos=%u pc=%04X",
                   data, blocked ? "BLOCKED" : "ok", (unsigned)MemESP::bankLatch,
                   (unsigned)MemESP::romLatch, (unsigned)MemESP::romInUse,
                   (unsigned)MemESP::pagingLock, (unsigned)ESPectrum::trdos,
                   Z80::getRegPC()); } }
#endif
  }
}

__attribute__((noinline)) void Ports::outputProfi(uint16_t address, uint8_t data) { outputImpl<true>(address, data); }

#if HOST_BUILD
uint32_t g_host_outs[256], g_host_out_n;   // host bench: OUTs per low port byte (PICOSPECCY_PCLOG)
#endif
IRAM_ATTR void Ports::output(uint16_t address, uint8_t data) {
#if HOST_BUILD
  g_host_outs[address & 0xFF]++; g_host_out_n++;
#endif
  if (__builtin_expect(Z80Ops::isProfi, 0)) { outputProfi(address, data); return; }
  if (__builtin_expect(Z80Ops::isSam, 0)) { Sam::portOut(address, data); return; }
  if (__builtin_expect(Z80Ops::isEnt, 0)) { Ep::portOut(address, data); return; }
  if (__builtin_expect(Z80Ops::isLynx, 0)) { Lynx::portOut(address, data); return; }
  if (nxRegPort(address) && Config::numPortWriteBP == 0) {
    VIDEO::Draw(1, MemESP::ramContended[address >> 13]);
    p_states = CPU::tstates;
#if NEXT_TRACE
    const uint32_t t0 = timer_hw->timerawl;
#endif
    if (address == 0x243B) NextReg::selected = data;
    else if (!NEXTVID::nrHot(NextReg::selected, data)) NextReg::write(NextReg::selected, data);
    ioContentionLate(false);
#if NEXT_TRACE
    nxIoNote(address, timer_hw->timerawl - t0, true);
#endif
    return;
  }
  // Next DAC ports with no other decode ahead of them (NextPorts::dacFastMask):
  // a CTC sample player writes four of them per interrupt (NXModPlayer: 2546
  // OUTs a frame, ~3 ms of core0 through the generic decode, hw 2026-10-10).
  if (Z80Ops::isNext && (address & 3) == 3 && Config::numPortWriteBP == 0) {
    const uint8_t m = NextPorts::dacFastMask((uint8_t)address);
    if (m) {
      VIDEO::Draw(1, MemESP::ramContended[address >> 13]);
      p_states = CPU::tstates;
#if NEXT_TRACE
      const uint32_t t0 = timer_hw->timerawl;
#endif
      NextPorts::dacOut((uint8_t)address, m, data);
      ioContentionLate(false);
#if NEXT_TRACE
      nxIoNote(address, timer_hw->timerawl - t0, true);
#endif
      return;
    }
    // divMMC control 0xE3, bank-only change (NextPorts::divE3Fast): enNxtmmc's
    // byte-at-a-time bank copy writes it twice per byte (~1600 a frame while
    // NextZXOS boots). The generic decode reaches the same handler only after
    // ~40 other machines' tests; nothing ahead of it claims 0xE3 on the Next.
    // The bank swap has no time-stamped effect, so it may go before the I/O
    // cycle's T-states.
    if ((uint8_t)address == 0xE3 && DivMMC::enabled && NextReg::portOn(NextReg::PE_DIVMMC) &&
        NextPorts::divE3Fast(data)) {
      VIDEO::Draw(1, MemESP::ramContended[address >> 13]);
      p_states = CPU::tstates;
      ioContentionLate(false);
      return;
    }
    // zxnDMA port 0x6B: a demo that fills polygon spans with the DMA sends a
    // 13-byte program per span through OTIR (STNICCC Filled8bit: ~540 spans,
    // ~7000 OUTs a frame — 11% of core0 in the generic decode chain, hw
    // 2026-10-15). Same handler and the same I/O timing as the generic block
    // (which also keeps the late contention of the slot), reached directly.
    if ((uint8_t)address == 0x6B && NextReg::portOn(NextReg::PE_DMA6B)) {
      const bool c = MemESP::ramContended[address >> 13];
      VIDEO::Draw(1, c);
      p_states = CPU::tstates;
#if NEXT_TRACE
      const uint32_t t0 = timer_hw->timerawl;
#endif
      Z80DMA::nextZ80Mode = false;
      LED::touchW(LED::DMA);
      Z80DMA::writePort(data);
      ioContentionLate(c);
#if NEXT_TRACE
      nxIoNote(address, timer_hw->timerawl - t0, true);
#endif
      return;
    }
  }
#if NEXT_TRACE
  {   // one call site, see Ports::input
    const bool nx = Z80Ops::isNext;
    const uint32_t t0 = nx ? timer_hw->timerawl : 0;
    outputImpl<false>(address, data);
    if (nx) nxIoNote(address, timer_hw->timerawl - t0, true);
  }
#else
  outputImpl<false>(address, data);
#endif
}


// KR580VI53 (8253 PIT) square wave generator
// PIT clock = CPU clock = 3.5 MHz (verified: divisor 5602 → 624.7 Hz)
// Mode 3: output toggles every count_value/2 PIT clock ticks
// Optimized: analytical high_count instead of tick-by-tick simulation
IRAM_ATTR void Ports::pitGenSound(uint8_t *bufL, uint8_t *bufR, int bufsize) {
  const int TICKS = ESPectrum::audioAYDivider; // ~112 (3.5 MHz / 31.25 kHz)
  const int AMP = 28;

  while (bufsize-- > 0) {
    int mix = 0;
    for (int ch = 0; ch < 3; ch++) {
      PIT8253Channel &pit = pitChannels[ch];
      if (!pit.active || pit.count_value < 2)
        continue;

      int half = pit.count_value >> 1;
      int ticks_left = TICKS;
      int high = 0;

      // Advance analytically: loop only runs once per output toggle
      // (typically 1-2 times vs old 112 iterations)
      while (ticks_left > 0) {
        int until_toggle = half - pit.counter;
        if (until_toggle > ticks_left) {
          // No toggle in remaining ticks
          if (pit.output)
            high += ticks_left;
          pit.counter += ticks_left;
          ticks_left = 0;
        } else {
          // Toggle happens
          if (pit.output)
            high += until_toggle;
          ticks_left -= until_toggle;
          pit.counter = 0;
          pit.output ^= 1;
        }
      }
      mix += high * AMP / TICKS;
    }
    uint32_t t = (uint32_t)*bufL + (uint8_t)mix; *bufL++ = t > 255u ? 255u : (uint8_t)t;
    t = (uint32_t)*bufR + (uint8_t)mix;          *bufR++ = t > 255u ? 255u : (uint8_t)t;
  }
}

// The ULA's own port contention (even ports, the border-change alignment): on
// for the Sinclair-ULA machines, off for Pentagon / Profi / Scorpion / TS-Conf /
// ATM, on for a ZX-Evo 48K/128K raster at 3.5 MHz (g_evo_contend) and for a
// Spectrum Next in 48K/128K timing at 3.5 MHz (NEXTVID::contend bit 1 — the +3
// timing stretches memory only). One flag the hot decoders read, re-derived by
// whoever moves an input: CPU::reset, EvoBase::contendApply,
// NextReg::contendRecalc.
bool g_ula_io_contend = true;
void Ports::ulaIoContendRecalc() {
    g_ula_io_contend = !(Z80Ops::isPentagon || Z80Ops::isProfi || Z80Ops::isScorpion ||
                         Config::isLeningrad() || Config::isQuorum64() || Config::isHobbit() ||
                         Z80Ops::isTsconf || (Z80Ops::isAtm && !g_evo_contend) ||
                         (Z80Ops::isNext && !(NEXTVID::contend & 2)) ||
                         Z80Ops::isP3);   // +2A/+3: no I/O contention at all (MemESP.h busContended)
}

IRAM_ATTR void Ports::ioContentionLate(bool contend) {
  if (contend) {
    VIDEO::Draw(1, true);
    VIDEO::Draw(1, true);
    VIDEO::Draw(1, true);
  } else {
    VIDEO::Draw(3, false);
  }
}

// DMA I/O: no contention, only side effects (border, AY, beeper)
IRAM_ATTR void Ports::dmaOutput(uint16_t address, uint8_t data) {
    // Spectrum Next: the DMA is how Next software feeds its video hardware —
    // sprite patterns (#5B) and attributes (#57), nextreg data (#253B: palettes,
    // copper), DACs. This path used to know only the ULA and the AY, so every
    // such byte was DROPPED (hw: TX-1696's sprites were whatever the pattern
    // RAM held, its patterns go memory -> #5B by DMA). The hot ports are
    // handled here; anything else goes through the full decoder (which also
    // charges 3 I/O T-states on top of the DMA's own cycle — a small
    // over-count on rare ports, accepted).
    if (Z80Ops::isNext) {
        const uint8_t a8 = address & 0xFF;
        if (a8 == 0x5B && NextReg::portOn(NextReg::PE_SPRITE)) { NEXTVID::spritePatternWrite(data); return; }
        if (a8 == 0x57 && NextReg::portOn(NextReg::PE_SPRITE)) { NEXTVID::spriteAttrWrite(data); return; }
        if (address == 0x253B) { NextReg::writeHot(NextReg::selected, data); return; }
        if (address == 0x243B) { NextReg::selected = data; return; }
        if (address & 0x0001) { output(address, data); return; }
    }
    // eLeMeNt ZX: its DACs, SD and ZXi ports are all odd and claimed in output() -
    // except the MB-02+ WD2797 (divSD + MB02+), which needs the DRQ-paced path below
    // (hw 2026-11-04: BS-DOS's sector reads never completed on the eLeMeNt).
    if (Z80Ops::isElm && (address & 0x0001) && !(MB02::enabled && (address & 0x9F) == 0x0F)) { output(address, data); return; }
    if ((address & 0x0001) == 0) {
        // ULA port (0xFE): border + beeper
        port254 = data;
        if (VIDEO::borderColor != (data & 0x07)) {
            VIDEO::brdChange = true;
            VIDEO::DrawBorder();
            VIDEO::borderColor = data & 0x07;
            if (VIDEO::ulaplus_enabled)
                VIDEO::ulaPlusUpdateBorder();
            else
                VIDEO::updateBorderBrd();
        }
        int Audiobit;
        Audiobit = speaker_values[((data >> 2) & 0x04) | (Tape::tapeEarBit << 1) |
                                    ((data >> 3) & 0x01)];
        if (Audiobit != ESPectrum::lastaudioBit) {
            ESPectrum::BeeperGetSample();
            ESPectrum::lastaudioBit = Audiobit;
        }
    } else if ((ESPectrum::AY_emu) && ((address & 0x8002) == 0x8000)) {
        // AY. Same NedoPC-latch / old-TS-address decode as Ports::output, minus
        // the #FFFD latch write itself (a DMA burst to the register port is a
        // register stream, not a chip-select sequence).
        ayPortWrite(address, data, false);
    }
    // MB-02+ FDC: DMA writes to WD2797 data port (#6F)
    if (MB02::enabled) {
        uint8_t lo = address & 0xFF;
        if ((lo & 0x9F) == 0x0F) {
            for (int i = 0; i < 1000; i++) {
                rvmWD1793Step(&ESPectrum::mb02_fdd, 1);
                if (ESPectrum::mb02_fdd.control & kRVMWD177XDRQ) break;
            }
            rvmWD1793Write(&ESPectrum::mb02_fdd, (lo >> 5) & 3, data);
        }
    }
}

IRAM_ATTR uint8_t Ports::dmaInput(uint16_t address) {
    // DMA read from I/O: return port value without contention
    // Spectrum Next: every port the DMA can read goes through the full decoder
    // — above all the SD card's SPI data port #EB, which NextZXOS streams
    // sectors from with the DMA once it finds one answering (since #0B is
    // decoded). This path used to return 0xFF there: every file read by DMA
    // came in as 0xFF (hw: TX-1696 died loading its level after PLAY).
    // eLeMeNt ZX the same: PF2026's SD driver reads every sector from #EB with the
    // Z80 DMA, and got 512 x #FF (an MBR with partition LBA -1, the card then
    // dropped by the host after a read past its end, 2026-11-02).
    // The MB-02+ WD2797 data port is DRQ-paced (the block below) on the eLeMeNt too:
    // the plain input() read handed the DMA 1023 bytes before the controller had
    // them - "lost data", BS-DOS's loader re-read sector 1 forever (2026-11-04).
    // esxDOS's SPI data port #EB the same on every machine: an esxDOS driver that
    // streams sectors with the Z80 DMA (the MB03+SD build, beside MB-02+) got 512 x #FF
    // here (from the eLeMeNt ZX, 2026-11-02).
    if (Z80Ops::isNext || (DivMMC::enabled && (address & 0xFF) == 0xEB) ||
        (Z80Ops::isElm && !(MB02::enabled && (address & 0x9F) == 0x0F))) return input(address);
    if ((address & 0x0001) == 0) {
        // ULA port: keyboard + ear
        return 0xFF; // no keys pressed
    }
    // MB-02+ FDC: DMA reads from WD2797 data port (#6F)
    if (MB02::enabled) {
        uint8_t lo = address & 0xFF;
        if ((lo & 0x9F) == 0x0F) {
            // Step FDC until DRQ is set or timeout/command complete
            bool got_drq = false;
            for (int i = 0; i < 1000; i++) {
                rvmWD1793Step(&ESPectrum::mb02_fdd, 1);
                if (ESPectrum::mb02_fdd.control & kRVMWD177XDRQ) { got_drq = true; break; }
                // If FDC command completed (INTRQ set, not busy) → no more data
                if ((ESPectrum::mb02_fdd.control & kRVMWD177XINTRQ) &&
                    !(ESPectrum::mb02_fdd.status & kRVMWD177XStatusBusy)) break;
            }
            if (!got_drq) {
                // No more data — abort DMA transfer
                Z80DMA::transfer_active = false;
                return 0xFF;
            }
            return rvmWD1793Read(&ESPectrum::mb02_fdd, (lo >> 5) & 3);
        }
    }
    return 0xFF;
}
