// Spec256: ZX Spectrum games recoloured by hand in 256 colours (Spec256 v1.2, EmuZWin).
//
// The game runs unchanged on the ordinary Z80 ("master"). Beside it eight imaginary Z80s
// ("planes") execute the same instructions on a recoloured copy of the memory, one colour
// bit each: PC, SP, I, R and every flag but Carry are the master's, and so are the data
// addresses. Here the eight are one executor on 64-bit registers (byte i = plane i), run
// after each master instruction on a capture of the master's registers from before it.
//
// Input: the `.256` container of github.com/albconde/SPEC256_MISTER (tools/README.md there
// describes it; tools/make256.py builds the files from the original games).
// Needs butter PSRAM: 384 KB (48K game) or 1 MB (128K) of planes. 16 MB images only.
//
// STAGE 1 (2026-12-19, runs on the board; speed in docs/notes/spec256.md): executor, loader, both renderers.
// RUL1 read windows are in (2026-12-20). Not here yet: master opcodes, background scene rules (BGX1),
// the coloured ROM font (GRX1), ZX-Poly modes. load() logs what a game asks for of these.
#pragma once
#include <stdint.h>
#include <string>

#ifndef FLASH_16MB
#define FLASH_16MB 0
#endif

namespace Spec256 {

#if FLASH_16MB
extern bool active;                       // a .256 game is running

bool load(const std::string& path);       // shows its own message on failure
void stop();                              // ESPectrum::reset: planes freed, plain ZX again

// The instructions of one frame, master and planes (CPU::loopSpec256). A pointer: the code is
// copied to SRAM for the time a game runs (Spec256Int.h, S256_HOT).
extern void (*frame)();
void frameEnd();                          // host self-check report; nothing else

// Paper line 0..191 into the framebuffer (VIDEO::col16DrawTick).
extern void (*renderLine)(uint32_t* dst, uint32_t line);
void repaintAll();                        // the framebuffer no longer holds our picture
void paletteLost();                       // VIDEO::applyPalette rewrote the slots
#else
constexpr bool active = false;
inline bool load(const std::string&) { return false; }
inline void stop() {}
inline void frame() {}
inline void frameEnd() {}
inline void renderLine(uint32_t*, uint32_t) {}
inline void repaintAll() {}
inline void paletteLost() {}
#endif

} // namespace Spec256
