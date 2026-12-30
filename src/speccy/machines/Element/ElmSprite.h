// eLeMeNt ZX hardware sprites (Programmer's Reference, "Sprites"; g_zxi_070..074).
// The four Z80 windows and their memory: while a window is enabled it is on top of the
// RAM at its address, a write goes to the sprite memory and never lands in the RAM below
// (WOLF2026 keeps code at #A000 under its pattern and palette windows).
// The draw: over the HGFX picture's rows (ElmHgfx renderFrame), inside the framebuffer.
// Not done: a read of a window (returns the RAM below), collisions,
// the Copper, sprites over the ZX / HRC / HAM pictures.
#pragma once
#include <stdint.h>

namespace ElmSprite {

enum { REG_BYTES = 0x40, SDT_BYTES = 0x800, PAL_BYTES = 0x300, PAT_BANK = 0x2000, PAT_BANKS = 4 };
enum { K_REG, K_SDT, K_PAT, K_PAL };

void reset();                                  // the table is cleared; patterns and palette stay
void write(uint8_t kind, uint16_t off, uint8_t v);
uint8_t reg(uint8_t r);
const uint8_t* sdt();
const uint8_t* palette();
#if HOST_BUILD
void dump(uint8_t g70);                        // bench: registers, visible sprites, first colours
#endif
void control(uint8_t g70);                     // g_zxi_070 as written
uint32_t gen();                                // moves with every write the draw depends on
uint32_t palGen();                             // ... with a palette write
void latch();                                  // core0, the frame end that posts the draw: the table of this frame
// The draw, on the core that renders. frame(): the table as this frame shows it, the
// picture's corner in framebuffer pixels; false = nothing to draw and nothing to erase.
bool frame(int pictX, int pictY);
bool rowNeeds(int fy);                         // the row has (or had) a sprite and the sprites changed
// Sprites over one framebuffer row: out[0..n) are palette slots at (fx, fy), bg the
// picture's indices there (nullptr: unknown, "behind background" then draws), cmap the
// slot of each sprite colour.
void row(int fx, int fy, uint8_t* out, const uint8_t* bg, int n, const uint8_t* cmap);
const uint8_t* patterns();                     // 32 KB, nullptr until the first pattern write

}
