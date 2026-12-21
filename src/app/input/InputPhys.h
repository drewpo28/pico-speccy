#pragma once
// Input layer 1: physical events (docs/input-layers-plan.md). The device drivers
// report edges here and know nothing else: no virtual keys, no options, no menu twins.
// Everything after this is the rules layer (InputRules.cpp) and the logical layer
// (InputLogic.h). Core0 main loop only (tuh_task, the PS/2 tick, NESPAD, BT).
#include <stdint.h>
#include "drivers/input/fabutils.h"
#include "InputLogic.h"

namespace InputPhys {

// A pad control, in joydef slot order (Config::joydef, the Keyboard mapping page).
enum PadCtl : uint8_t {
    PC_LEFT, PC_RIGHT, PC_UP, PC_DOWN, PC_START, PC_SELECT, PC_A, PC_B,
    PC_C, PC_X, PC_Y, PC_Z, PC_L2, PC_R2, PC_COUNT
};

// A keyboard key: its HID usage (the modifiers as 0xE0..0xE7). All keyboards are one
// (USB, PS/2 through its HID reports, Bluetooth): a ZX has one keyboard.
void key(uint8_t usage, bool down);

// A pad control. dev = InputLogic::padDev(JoySrc, instance): two pads never release
// each other's controls.
void pad(uint8_t dev, uint8_t ctl, bool down);
// The same with the menu twin replaced (VK_NONE = the default one; VK_ASCII = none)
// and one extra key (the NESPAD's "Joy to cursor"); both are fixed at the press.
void padEx(uint8_t dev, uint8_t ctl, bool down, fabgl::VirtualKey menu, fabgl::VirtualKey extra);
// A pad is gone (unplugged): let go of everything it held.
void padGone(uint8_t dev);

// HID usage -> the plain VK (KbdHid.cpp). VK_NONE for an unmapped usage.
fabgl::VirtualKey hidToVk(uint8_t usage);

} // namespace InputPhys

namespace InputRules {
// The nm:: UI / the debugger owns the input (OSD::do_OSD, OSD::osdDebug). Rules that
// are for the guest only (cursor-as-joystick taking the arrows over, Q1) are off then.
bool uiFocus();
// The nm:: menu, not the debugger: WASD + K/L walk it in game mode (uiMenuNav).
bool uiMenuNav();
// Joystick > Test is on: pad B is a control to light, not Back (no Esc twin).
void padTest(bool on);
// Keyboard game mode on / off (ScrollLock, Ctrl+J): Config::kbdJoy, the Scroll Lock
// LED, saved, and a notify naming the overlays it turns on.
void setKbdJoy(bool on);
struct UiFocusScope {
    bool prev, prevNav;
    explicit UiFocusScope(bool menuNav = true);
    ~UiFocusScope();
};
} // namespace InputRules
