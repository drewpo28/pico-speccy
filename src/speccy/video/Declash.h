#pragma once
// Video > Clash fix: a sprite keeps its own colour where it crosses a cell whose
// attribute belongs to the background (Manic Miner: Willy's head under the red ledge),
// and the background keeps its colour where the game painted the cell in the sprite's
// (Chuckie Egg: the ladder under a hen). Classic ZX screen only.
//
// Two halves: frameEnd() learns the background and decides, per 8x8 cell, the sprite's
// ink (once a frame, from VIDEO::EndFrame, in flash); line() repaints one paper line
// right after the renderer drew it (VIDEO::blExpandLine), from the live screen memory
// and the last frame's decisions. State (~31 KB) is on the heap only while the option
// is on and a classic machine runs.
#include <cstdint>

namespace Declash {

extern bool g_wanted;            // read by VIDEO::EndFrame (RAM) every frame: no call
void setWanted(bool on);         // the menu / config; frees the state when off
inline bool wanted() { return g_wanted; }
// Once a frame: false = nothing to do this frame (off, machine or mode not classic,
// no memory). `scr` = the displayed screen (bitmap + attributes).
bool frameEnd(const uint8_t* scr, bool classic);
// One paper line (0..191): row = its 256 palette-index pixels as the renderer wrote
// them (byte x at index x ^ 2), scr = the screen it was drawn from.
void line(uint8_t* row, const uint8_t* scr, int line);
uint32_t fixedCells();           // last frame's count (diagnostics)

}  // namespace Declash
