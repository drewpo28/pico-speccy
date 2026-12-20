// Spec256: what the loader / renderer (Spec256.cpp) and the executor (Spec256Cpu.cpp) share.
#pragma once
#include <stdint.h>

// Code that runs per guest instruction or per pixel. It is linked into flash (.s256hot,
// rp2350-memmap.ld); load() copies the section into an SRAM heap block and points frame /
// renderLine there, stop() frees it - so a session without a .256 game pays nothing. It works
// at any address because branches inside the section are relative and every call out of it is
// absolute (-mlong-calls for these files, cmake/source-flags.cmake). Check after a change of
// compiler or flags: tools/check_s256hot.sh.
#if HOST_BUILD
#define S256_HOT
#else
#define S256_HOT __attribute__((section(".s256hot")))
#endif
#define S256_INLINE static inline __attribute__((always_inline))

namespace Spec256 {

extern uint64_t* g_planes[8];             // per 16 KB bank, 16384 words; nullptr = bank not used
extern bool g_monoArith;                  // RUL1 flag 1: A follows the master after arithmetic
extern bool g_check;                      // host: planes start as copies of the master and must stay so

// RUL1 read windows: in these pages each plane reads at the address in its OWN registers, so a
// table that only rearranges bits (a sprite mirror) is looked up with the colour. nullptr = none.
struct ReadRules {
    int n;
    uint8_t table[3];                     // Karabas files: pages of bit-mirror tables, 0 = none (rdRuled)
    bool noIndex;                         // ... and (IX+d) / (IY+d) always at the master's address
    struct { uint8_t lo, hi, op, mask, neg, xorv; } rule[8];
};
extern const ReadRules* g_rules;

// The coloured ROM by MemESP::romInUse, words like a bank's from address g_romFrom up. MiSTer
// files colour 3D00-3FFF of the 48K ROM (GRX1), Karabas ones both ROMs whole; there a word of 0
// means "not coloured" (g_romHoles). nullptr = none.
extern const uint64_t* g_rom[2];
extern uint16_t g_romFrom;
extern bool g_romHoles;

void bgSelect();                          // the scene's background, once a frame
void dropModes();                         // frame end: no Timex modes, no ULA+

// Cells to repaint: a word a line, a bit a column. The executor marks every store to a screen
// bank, renderLine takes a line's word. SRAM, inside the loader's State.
extern uint32_t* g_dirty;
S256_INLINE void markScreen(uint16_t off) {   // offset in the bank, < 0x1B00
    const uint32_t bit = 1u << (off & 31);
    if (off < 0x1800) {
        g_dirty[((off >> 8) & 7) | ((off >> 2) & 0x38) | ((off >> 5) & 0xC0)] |= bit;
    } else {
        uint32_t* d = g_dirty + ((off - 0x1800) >> 5) * 8;
        for (int i = 0; i < 8; i++) d[i] |= bit;
    }
}

void frameHot();                          // what frame / renderLine point at, in flash or in SRAM
void renderLineHot(uint32_t* dst, uint32_t line);

void cpuReset();                          // the planes take the master's registers
enum { CPU_REGS = 22 };
void cpuRegs(uint64_t* v, bool set);      // the planes' registers, for a .pss

S256_INLINE uint64_t bcast(uint8_t v) { return v * 0x0101010101010101ull; }

} // namespace Spec256
