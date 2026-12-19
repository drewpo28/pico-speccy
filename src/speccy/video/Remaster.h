#pragma once
// The picture filters of Video > Picture on the board, for the plain ZX screen. Three
// of them, any together (setMode):
//  - Tones (Video > Remaster = Tones, Config::host_remaster 3; the host's own Scale2x /
//    Remaster live in host/host_main.cpp): every paper pixel gets one of five tones of
//    its own colour from its diagonal neighbours - light on the upper-left edge of a
//    shape, shade on the lower-right, a drop shadow under a brighter shape. The host
//    filter's rule in SOURCE pixels (no Scale2x: the HDMI line plays twice).
//  - De-dither (Config::fx_dedither): a checkerboard of two colours, at least 3x2 or
//    2x3 pixels of it, becomes their mean - the colour the artist was faking.
//  - TV soft (Config::fx_soft): a pixel whose left neighbour is another colour becomes
//    the mean of the two - the horizontal smear of a composite picture.
// Where two apply to a pixel: De-dither, then TV soft, then Tones (a mean has no tones).
//
// Palette: tones in slots 17..80 (4 x 16), the 120 means of two ZX colours in 81..151
// and 184..232. 17..136 are the Gigascreen blend slots: Gigascreen is suspended while
// any filter is on (VIDEO::gigascreenModeIncompatible).
//
// The renderer draws every paper line into a stage (VIDEO::ovRecalc), line() takes it
// and gives back the line two above, filtered from the five lines around it, for
// VIDEO to copy into the framebuffer: the row never sits there unfiltered for the beam
// to catch, and all five lines are this frame's.
#include <cstdint>

namespace Remaster {

constexpr uint8_t kSlot0 = 17;      // tone k (0..3 = +2,+1,-1,-2) of colour c = kSlot0 + 16k + c
constexpr uint8_t kMixSlot0 = 81;   // the first 71 means, then kMixSlot1..
constexpr uint8_t kMixSlot1 = 184;
enum : uint8_t { kTones = 1, kDedither = 2, kSoft = 4 };

extern bool g_wanted;            // read by VIDEO (RAM) every frame: no call
void setMode(uint8_t mode);      // kTones | kDedither | kSoft, 0 = off (frees the tables)
inline bool wanted() { return g_wanted; }
// Once a frame from EndFrame: `ok` = a plain ZX screen in the bordered framebuffer this
// frame. Programs the slots when needed (first live frame, mode or palette changed).
// Returns whether line() runs this frame.
bool frame(bool ok, uint8_t paletteGen);
// One paper line as drawn: y = 0..191 with cur = its 256 pixels (pixel x at x ^ 2), then
// y = 192 and 193 with cur = nullptr to get the last two out. Returns the 256 pixels of
// line y - 2, or nullptr (none yet, or that line went out directly). *direct: cur holds
// other things than ZX colours and is to be copied to its row as it is.
const uint8_t* line(int y, const uint8_t* cur, bool* direct);

}  // namespace Remaster
