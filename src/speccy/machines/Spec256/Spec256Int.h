// Spec256: what the loader / renderer (Spec256.cpp) and the executor (Spec256Cpu.cpp) share.
#pragma once
#include <stdint.h>

namespace Spec256 {

extern uint64_t* g_planes[8];             // per 16 KB bank, 16384 words; nullptr = bank not used
extern bool g_monoArith;                  // RUL1 flag 1: A follows the master after arithmetic
extern bool g_check;                      // host: planes start as copies of the master and must stay so

// RUL1 read windows: in these pages each plane reads at the address in its OWN registers, so a
// table that only rearranges bits (a sprite mirror) is looked up with the colour. nullptr = none.
struct ReadRules {
    int n;
    struct { uint8_t lo, hi, op, mask, neg, xorv; } rule[8];
};
extern const ReadRules* g_rules;

// Cells to repaint: a word a line, a bit a column. The executor marks every store to a screen
// bank, renderLine takes a line's word. SRAM, inside the loader's State.
extern uint32_t* g_dirty;
static inline void markScreen(uint16_t off) {   // offset in the bank, < 0x1B00
    const uint32_t bit = 1u << (off & 31);
    if (off < 0x1800) {
        g_dirty[((off >> 8) & 7) | ((off >> 2) & 0x38) | ((off >> 5) & 0xC0)] |= bit;
    } else {
        uint32_t* d = g_dirty + ((off - 0x1800) >> 5) * 8;
        for (int i = 0; i < 8; i++) d[i] |= bit;
    }
}

void cpuReset();                          // the planes take the master's registers

static inline uint64_t bcast(uint8_t v) { return v * 0x0101010101010101ull; }

} // namespace Spec256
