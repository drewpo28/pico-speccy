// pico-speccy — Romantic Robot Multiface 128 (1987, the 87.2 board: ports #BF / #3F).
//
// Model: MAME bus/spectrum/mface.cpp, spectrum_mface128_device (BSD-3, Nigel Barnes).
//   - 8K ROM at 0x0000-0x1FFF and 8K RAM at 0x2000-0x3FFF while paged.
//   - The red button makes the interface visible and raises the NMI; the ROM pages in for
//     the M1 at 0x0066. Here that is the NMI acknowledge itself (nmiAck, Z80::doNMI), so
//     the fetch loops carry no trap for it.
//   - Ports, decode (A & #F4): read #BF (#B4) pages in and gives D7 = the screen bit of
//     #7FFD, unless hidden; read #3F (#34) pages out; a write to either drops the NMI
//     request; a write to #3F also hides the interface until the next button press.
//   - Its window beats the Opus / Plus D one: their traps are off while it is paged, and
//     what they had paged comes back when it leaves.
// The window is MemESP's page-0 window (page0_lo/hi), so the interfaces that own it
// all the time (esxDOS, MB-02+) exclude the Multiface. 48K, 128K, grey +2; the +2A/+3 took
// another model (Multiface 3).
#pragma once

#include <stdint.h>

namespace Multiface {
    extern bool enabled;        // on the bus (Config::multiface and the RAM landed)
    extern bool paged;          // ROM + RAM visible at 0x0000-0x3FFF
    extern bool active;         // paged, or visible to its ports: the one test in Ports.cpp

    static inline bool portHit(uint8_t lo) { return (lo & 0x74) == 0x34; }
    // Returns true when the interface drives the bus (value in v).
    bool portIn(uint8_t lo, uint8_t& v);
    void portOut(uint8_t lo);

    bool request();             // the red button; false = ignored (still in its menu)
    bool busy();                // from the button press until its menu is left
    void nmiAck();              // Z80::doNMI, after the PC went to the stack

    bool init();                // Config::multiface -> the interface (ROM + 8K RAM)
    void reset();               // machine reset: paged out, hidden (the RAM stays)
    void powerOn();             // power cycle (machine switch): the 8K RAM zeroed
    bool machineOk(uint8_t arch, uint8_t romset);

    static constexpr uint32_t SNAP_MAX = 2 + 8192;
    uint32_t snapSave(uint8_t* out);
    bool     snapLoad(const uint8_t* in, uint32_t n);
}
