// pico-speccy — Profi / Karabas-Pro: the Profi-only port blocks that used to sit
// inline in the shared Ports::input/output decode, plus the К580ВВ51 serial mouse
// and the PQ-DOS serial-keyboard queue.
//
// Placement is unchanged by the move: these are called only from the <true>
// instance of Ports::inputImpl/outputImpl, which already lives in FLASH (see the
// comment above Ports::inputImpl), so everything here is flash too. The Profi DS80
// renderer (Update_Border_DS80, the DS80 branches of MainScreen) stays in Video.cpp
// and in SRAM. The decode ORDER is still Ports.cpp's — each call sits exactly where
// its block was.
#pragma once
#include <stdint.h>

namespace Profi {

// OUT #DFFD: extended paging, NOROM, SCO/SCR, DS80 on/off (deferred to vblank).
void writeDFFD(uint8_t data);

// ── DS80 clock (docs/notes/video-hdmi-vga.md "DS80 clock") ──────────────────────
// Karabas-Pro: DS80 switches the whole bus from 28 to 24 MHz (karabas_pro.vhd
// clk_ctrl), so the CPU runs 3.0 MHz, the AY 1.5 MHz (ena_div16 of the bus) and
// the frame is 312 x 192 = 59904 T (profi_video.vhd) — the same 19968 us as the
// 69888 T / 3.5 MHz ZX frame. Taken for every Profi romset (owner 2026-11-30).
// The frame-length / audio / WD byte-time state follows the DS80 GEOMETRY, i.e.
// it switches at the vblank where DS80 is applied (VIDEO applyDS80BorderGeometry).
extern bool ds80Clock;                 // read by CPU::updateStatesInFrame
// on = DS80 geometry on (Profi only; any other machine forces off).
// frameEnd = called inside VIDEO::EndFrame before the CPU loop's tstates wrap:
// the frame-length change is folded into tstates (as ESPectrum::nextRasterApply).
void clockSet(bool on, bool frameEnd);
// Audio dividers, AY clock(s), WD byte time for the current ds80Clock. Called by
// clockSet and after anything that re-inits the audio / the AY chips.
void clockAudio();

// PROFI IDE scheme (#xxCB/#xxEB data + regs, #06AB control/altstatus), gated on
// CPM/ROM14/DOS. Return true when the access was claimed.
bool ideRead(uint16_t address, uint8_t* out);
bool ideWrite(uint16_t address, uint8_t data);

// PQ-DOS config ports #008B/#018B/#028B (TURBO_MODE, ONROM) and the #F3/#D3
// serial channel (VV51 mouse or the PQ-DOS keyboard), #B3/#93 INT enable.
bool extRead(uint16_t address, uint8_t* out);
bool extWrite(uint16_t address, uint8_t data);

// CP/M DSKKE9A no-disk re-issue loop on a WD1793 command write: after a few
// re-issues, unwind to the original caller. True = the caller must skip the
// rvmWD1793Write.
bool fdcNoDiskBreak(uint16_t address);

// The Doctor Max tool romsets (Flash Tool, FDImage) have an empty bank1: 16 KB of
// 0xFF. It is not kept in flash (the 4 MB image is at the GM.DLS floor) but taken
// from Buffer::palloc (butter or heap) while such a romset is live. No memory: the
// shared zero page (gb_rom_Alf_ep) stands in and the failure is logged. Called from
// Config::requestMachine; release when the romset is left (idempotent).
const uint8_t* emptyBank();
void releaseEmptyBank();
// ── .pss snapshot (src/speccy/core/Pss.cpp) ─────────────────────────────────
// #DFFD, the Karabas #008B/#018B/#028B, the DS80 palette and its BX0/GX0 latches,
// the VV51 mouse control: the PSPR block. The DS80 colour memory is RAM pages
// 56/58 and travels with the pages.
constexpr uint32_t SNAP_MAX = 96;
uint32_t snapSave(uint8_t* out);
void     snapLoad(const uint8_t* in, uint32_t n);
// After the MemESP latches: #DFFD rebuilds the windows (and requests DS80 at the
// next vblank), #028B the clock, the DOS/ROM14 pair the ROM bank.
void     snapRemap();

#if FDD_PORT_TRACE
// Unconditional FDC-port probes (trace builds only).
void fdcInProbe(uint16_t address);
void fdcOutProbe(uint16_t address, uint8_t data);
#endif

}
