// pico-speccy — the joystick keyboard-mapping page of the new UI (see UiJoy.cpp).
#pragma once

#include <stdint.h>
#include "UiModel.h"
#include "drivers/input/fabutils.h"   // fabgl::VirtualKeyItem


namespace nm {

// The spatial pad-mapping page: 14 cells laid out like a real pad, Enter assigns
// a ZX key to the focused control, Del clears it, JoyTest lights the physical
// buttons live. Replaces OSD::joyDialog while the new UI is up.
void joyMappingPage();

// Joystick > Setup mode. joySetupToggle is the menu action (turning it on closes the
// menu, back to the game); joySetupShow(slot, src) is called from the main loop
// (ESPectrum.cpp) on every pad press while the mode is on and puts "pad control -> what it does" in
// the top border (src = JoySrc, ESPectrum.h; it also remembers the control for the
// Mapping page); joySetupLabel is the row's On/Off value.
void        joySetupToggle();
void        joySetupShow(int slot, uint8_t src);
const char* joySetupLabel();
// Setup mode learn (hold a control 1 s): joyLearnFeed sees every queued event while
// the mode is on and returns true when it took it (the game and the hot keys must
// not); joyLearnTick runs once per frame. Both from ESPectrum::processKeyboard.
bool        joyLearnFeed(const fabgl::VirtualKeyItem& k);
void        joyLearnTick();

// Joystick > Profile (a K_PICK list): named type + map sets in joystick.cfg.
const Option* joyprof_rows(uint8_t& cnt);
void          joyprof_key(int32_t tag, uint8_t key);
const char*   joyprof_vlabel();
int32_t       joyprof_current();          // row of the live profile, -1 = none
void          joyProfilesSessionBegin();  // the list is cached per menu session
void          joyProfilesSessionEnd();

} // namespace nm

