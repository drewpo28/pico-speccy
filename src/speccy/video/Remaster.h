#pragma once
// Video > Remaster on the board (Config::host_remaster != 0; the host's own Scale2x /
// Remaster filters live in host/host_main.cpp, its "Tones" = 3 is this code): every
// paper pixel gets one of five tones of its own colour from its diagonal neighbours —
// light on the upper-left edge of a shape, shade on the lower-right, a drop shadow
// under a brighter shape. The host filter's rule in SOURCE pixels (no Scale2x: the
// HDMI line plays twice and a pair table has no room for 80 colours).
//
// The tones are palette slots 17..80 (4 tones x 16 colours), the Gigascreen blend
// slots: Gigascreen is suspended while this is on (VIDEO::gigascreenModeIncompatible).
// line() tones one paper row of the framebuffer in place right after the renderer
// (and Declash) wrote it; the rows above are this frame's, the rows below still the
// last frame's — a tone slot decodes back to its colour, so re-toning is idempotent.
#include <cstdint>

namespace Remaster {

constexpr uint8_t kSlot0 = 17;   // tone k (0..3 = +2,+1,-1,-2) of colour c = kSlot0 + 16k + c

extern bool g_wanted;            // read by VIDEO (RAM) every frame: no call
void setWanted(bool on);
inline bool wanted() { return g_wanted; }
// Once a frame from EndFrame: `ok` = a plain ZX screen in the bordered framebuffer this
// frame. Programs the tone slots when needed (first live frame, palette rebuilt).
// Returns whether line() runs this frame.
bool frame(bool ok, uint8_t paletteGen);
// One paper line: fb = the framebuffer row table, frow = its row, off = the paper's
// uint32_t offset in a row, line = 0..191, cur = the line's 256 pixels as drawn (the
// row itself or a stage that is copied into it afterwards): toned in place.
void line(uint8_t** fb, int frow, unsigned off, int line, uint8_t* cur);

#if HOST_BUILD
void lineChecked(uint8_t** fb, int frow, unsigned off, int line, uint8_t* cur);   // PICOSPECCY_RMCHECK
#endif

}  // namespace Remaster
