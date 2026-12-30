// eLeMeNt ZX Enhanced Interrupts (eINT, core 20261203; g_zxi_050 / 051).
//
// A register page (default #5F00): the table h00-h07 says which source drives the NMI
// (h00) and the seven IM2 slots (h01 = vector #FF, h02 = #FD ... two down per slot), the
// definitions h40-h51 set the sources up. With eINT on the frame runs in its own loop
// (CPU::elmEintFrameLoop, flash): unchecked slices to the next source event, the taken
// interrupt at an instruction boundary. The classic frame INT then exists only as source
// #01 in the table. docs/notes/other-machines.md, "Core 20261203".
#pragma once
#include <stdint.h>

namespace ElmEint {
#if ELEMENT_ZX
extern bool on;                       // g_zxi_050 bit 0: CPU::loop takes the eINT frame loop
void reset();
void control(uint8_t g050);           // a write of g_zxi_050
void write(uint8_t off, uint8_t v);   // a store into the register page
void frameStart();                    // the frame's line events, the once-a-frame sources
uint32_t poll(uint32_t t);            // raise what is due at t; the T of the next event (or ~0)
bool pending();
bool deliver();                       // take the best pending interrupt; false: none can be taken now
#if HOST_BUILD
void dump();
#endif
#else
constexpr bool on = false;
inline void reset() {}
inline void control(uint8_t) {}
inline void write(uint8_t, uint8_t) {}
inline void frameStart() {}
inline uint32_t poll(uint32_t) { return ~0u; }
inline bool pending() { return false; }
inline bool deliver() { return false; }
#endif
}
