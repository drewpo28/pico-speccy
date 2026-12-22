// pico-speccy — Camputers Lynx 48K / 96K / 128K (A_LYNX). 16 MB images only (LYNX_ROM).
//
// Plan and status: docs/lynx-plan.md. Model: the board schematics as the MiSTer
// Lynx48 core has them (lynx_48k.v, lynx_128k.v), cross-checked with MAME and zx84.
//
// Timing: Z80 at 4 MHz (48K, 96K) or 6 MHz (128K), no waits. The emulator frame is the
// 48K one (19.968 ms, 624 audio samples): 79872 T or 119808 T. The raster is the 6845's
// own: a character is 16/3 T or 4 T, so its frame (the ROMs program 314 lines of 256 T
// on the 48K / 96K, 312 of 384 T on the 128K) runs free of the emulator's.
//
// /INT is the 6845 CURSOR output through a 40 us one-shot: the ROMs put the cursor on
// the last character of the last displayed line, one interrupt a frame. The BREAK key
// (not in the matrix) holds the same line down.
//
// Memory: a read has one source, a write goes to every enabled bank, which need not be
// the one the read shows. A 16K window whose writes land exactly in the page it shows
// is mapped directly; any other has its g_atm_ro bit set and its writes come to
// memWrite() from the cold end of the RAM write path.
//
// Video: one bit plane per primary, 8 colours = the ZX bright ones (fb 8..15). Lines
// are rendered when the CPU passes their end; 128K lines are 512 px through the
// packed-pair driver (VIDEO::samPairSync), half width where the output has none.
#pragma once

#include <stdint.h>

namespace Lynx {
    // Keyboard matrix rows 0..9, active low; written by ESPectrum::processKeyboard.
    extern uint8_t keys[10];
    extern bool    brk;              // the BREAK key is down
    extern uint8_t joy[2];           // ports 7A / 7B, active low

    static constexpr uint32_t T_FRAME_4 = 79872, T_FRAME_6 = 119808;

    void bindRoms();                 // Config::requestMachine
    void reset();                    // CPU::reset

    uint8_t portIn(uint16_t address);
    void portOut(uint16_t address, uint8_t data);
    bool memWrite(uint16_t address, uint8_t value);   // a window whose g_atm_ro bit is set; always true

    bool intLine();                  // Z80Ops::isActiveINT
    void intEnable();                // EI / RETI / RETN set IFF1: end the slice if INT is up
    uint32_t nextEventT();           // frame T of the next line end or INT start
    void catchUp();                  // run the lines whose end CPU::tstates has passed
    void frameEnd();                 // EndFrame (before the frame's T are subtracted)

    // The DAC for the frame that just ended, 0..252, unipolar; nullptr = no heap for it.
    const uint8_t* audio();

    void draw(unsigned int n, bool contended);        // VIDEO::Draw / Draw_Opcode
    void drawOpcode(bool contended);

    static constexpr uint32_t SNAP_MAX = 128;
    uint32_t snapSave(uint8_t* out);
    bool snapLoad(const uint8_t* in, uint32_t n);
}
