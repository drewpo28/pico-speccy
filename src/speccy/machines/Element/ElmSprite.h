// eLeMeNt ZX hardware sprites (Programmer's Reference, "Sprites"; g_zxi_070..074).
// The four Z80 windows and their memory: while a window is enabled it is on top of the
// RAM at its address, a write goes to the sprite memory and never lands in the RAM below
// (WOLF2026 keeps code at #A000 under its pattern and palette windows).
// The draw: over the HGFX picture's rows (ElmHgfx renderFrame), inside the framebuffer.
// Collisions: Status, map and index written at the frame end (latch); eINT #07 is not raised.
// Over the ZX screen (mode 00) and the border of the 256 x 192 pictures too (ElmHgfx).
// The table is read on every line: its writes carry the beam row, and an entry whose
// sprite is already drawn above the beam gets a second version from that row down
// (multiplexing; latch() says why not every write is split at its row).
// Over the pair frames too (HRC / HRXC, HGFX 2-5), in the frame's 16 colours (ElmHgfx renderFrame).
// Not done: the Copper.
#pragma once
#include <stdint.h>

namespace ElmSprite {

enum { REG_BYTES = 0x40, SDT_BYTES = 0x800, PAL_BYTES = 0x300, PAT_BANK = 0x2000, PAT_BANKS = 4 };
enum { K_REG, K_SDT, K_PAT, K_PAL };

void reset();                                  // the table is cleared; patterns and palette stay
void write(uint8_t kind, uint16_t off, uint8_t v);
void sdtWrite(uint16_t off, uint8_t v, int row);   // a table write with the beam at HDMI-area row `row` (0-287 the picture)
void frameEnd();                               // core0, every frame end, after latch(): the per-line log starts again
uint8_t read(uint8_t kind, uint16_t off);      // a Z80 read of an open window (the RAM below is hidden)
uint8_t reg(uint8_t r);
const uint8_t* sdt();
const uint8_t* palette();
#if HOST_BUILD
void dump(uint8_t g70);                        // bench: registers, visible sprites, first colours
#endif
void control(uint8_t g70);                     // g_zxi_070 as written
bool collided();                               // the last latched frame reported a collision (Status h0F bit 0)
uint32_t gen();                                // moves with every write the draw depends on
uint32_t palGen();                             // ... with a palette write
// core0, the frame end that posts the draw: the table of this frame. pictRow: the mode
// picture's first row in the 288-row HDMI area (48 for the 256 x 192 pictures, 0 full screen).
void latch(int pictRow);
// The draw, on the core that renders. frame(): the table as this frame shows it, the
// picture's corner in framebuffer pixels; false = nothing to draw and nothing to erase.
bool frame(int pictX, int pictY, bool fullScreen);
bool rowNeeds(int fy);
bool outside(int x0, int y0, int w, int h);     // a sprite of this frame reaches out of the rectangle (framebuffer pixels)
bool rowOn(int fy);                            // the row has a sprite in this frame
bool changed();                                // the sprites (or the origin) changed since the last drawn frame
bool rowHas(int fy);                           // the row has a sprite now or had one in the last drawn frame
bool visible();                                // sprites on and at least one visible entry at the last latch                         // the row has (or had) a sprite and the sprites changed
// Sprites over one framebuffer row: out[0..n) are palette slots at (fx, fy), bg the
// picture's indices there (nullptr: unknown, "behind background" then draws), cmap the
// slot of each sprite colour.
void row(int fx, int fy, uint8_t* out, const uint8_t* bg, int n, const uint8_t* cmap);
const uint8_t* patterns();                     // 32 KB, nullptr until the first pattern write

}
