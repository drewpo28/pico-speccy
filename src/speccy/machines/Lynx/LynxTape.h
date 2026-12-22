// pico-speccy — Camputers Lynx tapes: the .tap reader and pulse generator (behind the
// deck's EPTE type, Tape_EPTE.cpp), the motor, fast load, the typed LOAD, and SAVE.
//
// File (Pale / Jynx / TOSEC): the tape's bytes without the leaders, one file after
// another: "NAME" in quotes (may be missing), then a type letter with its data:
//   A  xx xx len16 ... : 5 + len + 12 bytes      B  len16 ... : 3 + len + 3
//   M  len16 ...       : 3 + len + 7
// On the tape every such part has 555 zero bytes and an A5 before it. MSB first; a bit is
// one cycle and the ROM measures its low half against the threshold at 629C (TAPE n).
#pragma once

#include <stdint.h>
#include <string>
#include "ff.h"

namespace LynxTape {
    // ---- the file, called by Tape_EPTE.cpp ----
    bool probe(FIL& f);              // is this a Lynx .tap (moves the file pointer)
    bool open(FIL& f);               // index the parts and rewind
    void close();
    bool covers(FIL& f);             // open(), and the parts take up the whole file
    // A .tzx of ROM-format recordings as a .tap in /tmp: its path, or nullptr (LynxTzx.cpp).
    // The tape the deck has open must be closed first: it may be that file.
    const char* fromTzx(const std::string& path);
    void rewind();
    // The next half cycle, in 3.5 MHz T; 0 = the end of the tape. level = its ear level.
    uint32_t pulse(FIL& f, uint8_t& level);
    std::string row();               // the tape browser's one line

    // ---- the machine, called by Lynx.cpp ----
    extern uint8_t inj[10];          // keys the launch holds down, active low, by matrix row
    void motor(bool on);
    bool ear();                      // the tape input bit; 1 = high, also with no tape running
    void dac(uint8_t v);             // port 84 while the motor runs
    void frameEnd(uint32_t keyReads, bool motorOn);

    // ---- the UI ----
    void launch();                   // F5 on a tape: type LOAD / MLOAD, or feed a waiting LOAD
    bool launchDisk(const std::string& path);   // F5 on an .ldf: drive 0, a 96K / 128K, EXT DIR or EXT BOOT
    void launchResume();             // setup(): the disk launch whose machine switch rebooted
    void launchAbort();              // the user's reset
#if HOST_BUILD
    void hostPoll();                 // PICOSPECCY_LYNX_TAPE="frame:/path[;frame:/path]" = F5 on a tape
#endif
}
