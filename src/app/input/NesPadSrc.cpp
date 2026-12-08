// Input layer 1 for the NES / SNES pads on the DB9. See NesPadSrc.h.
#if USE_NESPAD
#include "NesPadSrc.h"
#include "InputPhys.h"
#include "PadBits.h"
#include "app/Config.h"
#include "app/ESPectrum.h"
#include "speccy/video/Video.h"
#include "drivers/nespad/nespad.h"

using fabgl::VirtualKey;

namespace NesPadSrc {

bool active = false;

// Its own previous state, not gamepad1_bits: the USB decoders write that one too, so
// every tick would have seen their bits as releases (ghost releases, stuck buttons).
static uint32_t s_prev = 0;

void tick1() {
    if (!active) return;
    nespad_read();
    const uint32_t cur = nespad_state;
    const uint32_t ch = cur ^ s_prev;
    s_prev = cur;
    if (!ch) return;
    JoySrcScope src(JSRC_NES);
    const uint8_t dev = InputLogic::padDev(JSRC_NES, 0);
    // Select held = the second layer of "Joy to cursor" (and Select+Start = F1).
    // Fixed at each press: the release lets go of what the press gave.
    const bool sel = (cur & DPAD_SELECT) != 0;
    const bool j2c = Config::joy2cursor;
    const bool osdKeys = (VIDEO::OSD & 0x04) != 0;   // Left / Right are F9 / F10 there
    auto edge = [&](uint32_t bit, uint8_t ctl, VirtualKey menu, VirtualKey extra) {
        if (ch & bit) InputPhys::padEx(dev, ctl, (cur & bit) != 0, menu, extra);
    };
    // The Joy to cursor key of a control, unless the profile gives that control a key
    // of its own: then the profile's key alone. Both at once was two ZX keys (Left
    // mapped to 0 gave CS+5 and 0: KEY-SCAN drops it, nothing in BASIC; owner
    // 2026-12-08), the same rule as the keyboard overlays.
    auto jc = [&](uint8_t ctl, VirtualKey v) {
        return (j2c && !Config::joyKeyTarget(ctl)) ? v : fabgl::VK_NONE;
    };
    edge(DPAD_SELECT, InputPhys::PC_SELECT, fabgl::VK_NONE, fabgl::VK_NONE);
    edge(DPAD_A, InputPhys::PC_A, fabgl::VK_NONE,
         jc(InputPhys::PC_A, sel ? fabgl::VK_0 : fabgl::VK_RETURN));
    edge(DPAD_B, InputPhys::PC_B, fabgl::VK_MENU_ENTER,
         jc(InputPhys::PC_B, sel ? fabgl::VK_1 : fabgl::VK_SPACE));
    edge(DPAD_START, InputPhys::PC_START, fabgl::VK_NONE,
         sel ? fabgl::VK_F1 : jc(InputPhys::PC_START, fabgl::VK_R));
    edge(DPAD_UP, InputPhys::PC_UP, fabgl::VK_NONE,
         jc(InputPhys::PC_UP, sel ? fabgl::VK_PAGEUP : fabgl::VK_UP));
    edge(DPAD_DOWN, InputPhys::PC_DOWN, fabgl::VK_NONE,
         jc(InputPhys::PC_DOWN, sel ? fabgl::VK_PAGEDOWN : fabgl::VK_DOWN));
    edge(DPAD_LEFT, InputPhys::PC_LEFT, osdKeys ? fabgl::VK_F9 : fabgl::VK_NONE,
         jc(InputPhys::PC_LEFT, sel ? fabgl::VK_BACKSPACE : fabgl::VK_LEFT));
    edge(DPAD_RIGHT, InputPhys::PC_RIGHT, osdKeys ? fabgl::VK_F10 : fabgl::VK_NONE,
         jc(InputPhys::PC_RIGHT, sel ? fabgl::VK_K : fabgl::VK_RIGHT));
    // SNES pad on the same DB9: the PIO reads 16 clocks, so its 4 extra buttons are in
    // nespad_state (a plain NES pad never sets them). DPAD_Y is the SNES "A" button,
    // DPAD_X its "X". Same controls as the USB pads, so profiles can bind them.
    edge(DPAD_X,  InputPhys::PC_X, fabgl::VK_NONE, fabgl::VK_NONE);
    edge(DPAD_Y,  InputPhys::PC_Y, fabgl::VK_NONE, fabgl::VK_NONE);
    edge(DPAD_LT, InputPhys::PC_Z, fabgl::VK_NONE, fabgl::VK_NONE);
    edge(DPAD_RT, InputPhys::PC_C, fabgl::VK_NONE, fabgl::VK_NONE);
}

void tick2() {
    if (!active) return;
    if (Config::secondJoy == 3) return;   // NUMPAD is joystick 2 (InputLogic O_JOY2)
    gamepad2_bits.a = (nespad_state2 & DPAD_A) != 0;
    gamepad2_bits.b = (nespad_state2 & DPAD_B) != 0;
    gamepad2_bits.select = (nespad_state2 & DPAD_SELECT) != 0;
    gamepad2_bits.start = (nespad_state2 & DPAD_START) != 0;
    gamepad2_bits.up = (nespad_state2 & DPAD_UP) != 0;
    gamepad2_bits.down = (nespad_state2 & DPAD_DOWN) != 0;
    gamepad2_bits.left = (nespad_state2 & DPAD_LEFT) != 0;
    gamepad2_bits.right = (nespad_state2 & DPAD_RIGHT) != 0;
}

} // namespace NesPadSrc
#endif
