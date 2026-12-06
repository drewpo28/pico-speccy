#pragma once
// Input layer 1 for the NES / SNES pads on the DB9 (src/drivers/nespad): edges of
// pad 1 into InputPhys::padEx, pad 2 straight into gamepad2_bits. Moved from main.cpp.
#if USE_NESPAD
namespace NesPadSrc {
extern bool active;   // false until nespad_begin(); stays false if yielded to ZiFi
void tick1();         // pad 1, every other 60 Hz input tick
void tick2();         // pad 2, the ticks between
}
#endif
