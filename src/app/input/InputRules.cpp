// Input layer 2: the rules (docs/input-layers-plan.md). A physical press becomes a
// list of logical outputs here, once, at the press; InputLogic holds that list and
// its release takes back exactly it. No option is read on a release.
//
// Moved here from main.cpp (kbdExtraMapping, the dead PS/2 set-1 copy of it), from
// keyboard.cpp (joyMap: the pad profile, which ran when the event was DEQUEUED) and
// from every pad decoder in hid_app.cpp / joy_hid.cpp / the NESPAD tick (the menu
// twins, the `secondJoy != 1` gate).
#include "InputPhys.h"
#include "app/Config.h"
#include "app/ESPectrum.h"
#include "drivers/input/keyboard.h"
#include "ui/OSDMain.h"

using fabgl::VirtualKey;
using namespace InputLogic;

namespace InputRules {
static bool s_ui = false;
bool uiFocus() { return s_ui; }
UiFocusScope::UiFocusScope() : prev(s_ui) { s_ui = true; }
UiFocusScope::~UiFocusScope() { s_ui = prev; }
} // namespace InputRules

namespace InputPhys {

static fabgl::Keyboard* kbd() { return ESPectrum::PS2Controller.keyboard(); }

static const VirtualKey kSlotDpad[8] = {
    fabgl::VK_DPAD_LEFT, fabgl::VK_DPAD_RIGHT, fabgl::VK_DPAD_UP, fabgl::VK_DPAD_DOWN,
    fabgl::VK_DPAD_START, fabgl::VK_DPAD_SELECT, fabgl::VK_DPAD_FIRE, fabgl::VK_DPAD_ALTFIRE
};
// Slots 8..13: the extra buttons' own codes.
static const VirtualKey kSlotRaw[6] = {
    fabgl::VK_JOY_C, fabgl::VK_JOY_X, fabgl::VK_JOY_Y, fabgl::VK_JOY_Z, fabgl::VK_JOY_L2, fabgl::VK_JOY_R2
};

// ── Rule: the pad profile (Joystick > Keyboard mapping, the joystick type) ─────
// What pad control `slot` drives besides its own VK_DPAD_* / VK_JOY_* code. Was
// keyboard.cpp joyMap.
static void profile(Press& p, int slot) {
    const uint16_t target = Config::joydef[slot];
    const uint8_t jt = Config::joyLive();   // NR 0x05 on the Next
    // "Keyboard mapping": a control assigned a key presses that key, on every
    // joystick type; the Kempston / Fuller loops then leave its bit alone
    // (Config::joyKeyTarget). A character key is STATE only: as a queued event it
    // reached the nm:: UI as a typed character (hw report z0p2 2026-10-07). Esc,
    // Enter, F-keys and modifiers stay events, so a pad button on F1 or Esc still
    // opens / closes the menu.
    if (Config::joyKeyTarget(slot)) {
        const bool chr = target >= fabgl::VK_SPACE && target <= fabgl::VK_NEGATION;
        p.add(chr ? O_STATE : O_KEY, (VirtualKey)target);
    }
    if (jt == JOY_KEMPSTON || jt == JOY_FULLER || jt == JOY_CUSTOM) {
        // The VK_JOY_* twin, which the Kempston / Fuller loops and JoyTest read;
        // aliasing a button onto another bit is resolved there from joydef.
        static const VirtualKey slotVk[8] = {
            fabgl::VK_JOY_LEFT, fabgl::VK_JOY_RIGHT, fabgl::VK_JOY_UP, fabgl::VK_JOY_DOWN,
            fabgl::VK_JOY_START, fabgl::VK_JOY_MODE, fabgl::VK_JOY_A, fabgl::VK_JOY_B
        };
        if (slot < 8) p.add(O_STATE, slotVk[slot]);
        return;
    }
    // Sinclair 1 / 2, Cursor: the action is a ZX digit key. State only: a queued
    // VK_9 is a '9' typed into the nm:: UI (hw report z0p2 2026-10-06).
    p.add(O_STATE, fabgl::joyZxKey(slot, jt));
}

// A pad control on joystick 1: its VK_DPAD_* (Setup mode, JoyTest, the learn page)
// and the profile.
static void padCtl(Press& p, int slot) {
    if (slot < 8) p.add(O_KEY, kSlotDpad[slot]);
    profile(p, slot);
}

// ── Rule: the keyboard acting as joystick 1 ──────────────────────────────────
// WASD, K/L, the numpad, Tab, Ctrl and cursor-as-joystick arrows are a joystick, NOT
// the pad: the profile (Joystick > Keyboard mapping) is for the pads only. A profile
// that put pad buttons on keys (Goblins on the ATM) also fired those keys from K, L,
// WASD and the numpad (owner report 2026-12-06: "Fn" from other keys until the
// profile was reset). So a keyboard source gives the slot's own action on the
// joystick type: the Kempston / Fuller bit, the Sinclair / Cursor digit.
static VirtualKey kbdZxKey(int slot) {
    const uint8_t jt = Config::joyLive();
    if (jt != JOY_SINCLAIR1 && jt != JOY_SINCLAIR2 && jt != JOY_CURSOR) return fabgl::VK_NONE;
    return fabgl::joyZxKeyAct(slot, jt);
}

static void kbdJoy(Press& p, int slot) {
    if (slot < 8) p.add(O_KEY, kSlotDpad[slot]);   // Setup mode, JoyTest (the control's name)
    const uint8_t jt = Config::joyLive();
    if (jt == JOY_KEMPSTON || jt == JOY_FULLER) {
        // Kempston bit of the slot's own action, + 1 (the Fuller loop maps them).
        static const uint8_t kBit[8] = { 1, 0, 3, 2, 7, 6, 4, 5 };
        if (slot < 8) p.add(O_JOY1, (VirtualKey)(kBit[slot] + 1));
    } else if (jt == JOY_CUSTOM) {
        static const VirtualKey slotVk[8] = {
            fabgl::VK_JOY_LEFT, fabgl::VK_JOY_RIGHT, fabgl::VK_JOY_UP, fabgl::VK_JOY_DOWN,
            fabgl::VK_JOY_START, fabgl::VK_JOY_MODE, fabgl::VK_JOY_A, fabgl::VK_JOY_B
        };
        if (slot < 8) p.add(O_STATE, slotVk[slot]);
    } else {
        // State only: a queued VK_9 is a '9' typed into the nm:: UI (z0p2 2026-10-06).
        p.add(O_STATE, kbdZxKey(slot));
    }
}

// A keyboard key acting as a pad control (cursor-as-joystick, WASD, Tab, numpad).
// toJoy2: the numpad / Tab go to joystick 2 when Second joystick = NUMPAD (was JPAD).
static void kbdPad(Press& p, int slot, bool toJoy2) {
    if (toJoy2) p.add(O_JOY2, kSlotDpad[slot]);
    else        kbdJoy(p, slot);
}

// ── Rule set: the keyboard (was kbdExtraMapping + kbdPushData) ─────────────────
void key(uint8_t usage, bool down) {
    if (!down) { release(DEV_KBD, usage); return; }
    if (held(DEV_KBD, usage)) return;           // a PS/2 typematic make code
    fabgl::Keyboard* k = kbd();
    const VirtualKey vk = hidToVk(usage);
    if (vk == fabgl::VK_NONE || !k) return;
    const bool jpad2 = Config::secondJoy == 3;
    const bool cj = Config::CursorAsJoy;
    Press p;
    VirtualKey raw = k->manageCAPSLOCK(vk);
    switch (vk) {
        case fabgl::VK_UP: case fabgl::VK_DOWN: case fabgl::VK_LEFT: case fabgl::VK_RIGHT: {
            const int slot = vk == fabgl::VK_LEFT ? 0 : vk == fabgl::VK_RIGHT ? 1 : vk == fabgl::VK_UP ? 2 : 3;
            static const VirtualKey menu[4] = { fabgl::VK_MENU_LEFT, fabgl::VK_MENU_RIGHT, fabgl::VK_MENU_UP, fabgl::VK_MENU_DOWN };
            if (cj) {
                kbdJoy(p, slot);
                // Q1: the joystick turns the arrow into a ZX key (Sinclair / Cursor
                // type): the arrow is the joystick then, not CS+5..8 as well (CS+6+8
                // is three keys: KEY-SCAN dropped them all). The menu and the debugger
                // keep the arrow.
                if (!InputRules::uiFocus() && kbdZxKey(slot) != fabgl::VK_NONE) raw = fabgl::VK_NONE;
            }
            p.add(O_KEY, menu[slot]);
            break;
        }
        case fabgl::VK_RCTRL:     if (cj) kbdPad(p, 7, false); break;   // alt fire
        case fabgl::VK_LCTRL:     if (cj) kbdPad(p, 6, jpad2); break;   // fire (was Left Alt: the hot-key modifier, Next EXTEND)
        case fabgl::VK_HOME:      p.add(O_KEY, fabgl::VK_MENU_HOME); break;
        // WASD ("WASD as Kempston") gives ONLY the joystick twins, never the VK_MENU_*
        // ones: in the nm:: UI a letter is a letter (text fields, type-to-search). Its
        // MENU twin was queued BEFORE the raw VK_A, so uiEditLine moved left and then
        // inserted: "ma" came out as "am" (hw report z0p2).
        case fabgl::VK_W:         if (Config::wasd) kbdPad(p, 2, false); break;
        case fabgl::VK_A:         if (Config::wasd) kbdPad(p, 0, false); break;
        case fabgl::VK_S:         if (Config::wasd) kbdPad(p, 3, false); break;
        case fabgl::VK_D:         if (Config::wasd) kbdPad(p, 1, false); break;
        case fabgl::VK_L:         if (Config::wasd) kbdPad(p, 6, false); break;
        case fabgl::VK_K:         if (Config::wasd) kbdPad(p, 7, false); break;
        case fabgl::VK_KP_ENTER:  raw = Config::rightSpace ? fabgl::VK_SPACE : fabgl::VK_RETURN; break;
        case fabgl::VK_BACKSPACE: p.add(O_KEY, fabgl::VK_MENU_BS); break;
        // Space doubles as Enter in menus, but inside a line editor it is a character:
        // uiEditLine confirms on VK_MENU_ENTER, queued BEFORE the raw VK_SPACE.
        case fabgl::VK_SPACE:     if (!g_ui_text_entry) p.add(O_KEY, fabgl::VK_MENU_ENTER); break;
        case fabgl::VK_TAB:       if (Config::TABasfire1) kbdPad(p, 6, jpad2); break;
        case fabgl::VK_RETURN:    p.add(O_KEY, fabgl::VK_MENU_ENTER); break;
        case fabgl::VK_KP_MULTIPLY: kbdPad(p, 4, jpad2); break;
        case fabgl::VK_KP_MINUS:  kbdPad(p, 5, jpad2); break;
        case fabgl::VK_KP_PLUS:
        case fabgl::VK_KP_PERIOD: kbdPad(p, 6, jpad2); break;
        case fabgl::VK_KP_0:      kbdPad(p, 7, jpad2); break;
        case fabgl::VK_KP_1:      kbdPad(p, 0, jpad2); kbdPad(p, 3, jpad2); break;
        case fabgl::VK_KP_2:
        case fabgl::VK_KP_5:      kbdPad(p, 3, jpad2); break;
        case fabgl::VK_KP_3:      kbdPad(p, 1, jpad2); kbdPad(p, 3, jpad2); break;
        case fabgl::VK_KP_4:      kbdPad(p, 0, jpad2); break;
        case fabgl::VK_KP_6:      kbdPad(p, 1, jpad2); break;
        case fabgl::VK_KP_7:      kbdPad(p, 0, jpad2); kbdPad(p, 2, jpad2); break;
        case fabgl::VK_KP_8:      kbdPad(p, 2, jpad2); break;
        case fabgl::VK_KP_9:      kbdPad(p, 1, jpad2); kbdPad(p, 2, jpad2); break;
        default: break;
    }
    // The key itself goes last: the twins are queued before it (UiGame collapses the
    // pair, Setup mode decides on the twin), and it is the one that auto-repeats.
    p.add(O_KEY, raw);
    p.typematic = raw;
    press(DEV_KBD, usage, p, JSRC_NONE);

    // Hot keys on the logical state (the keys just pressed included).
    const bool ctrl = k->isVKDown(fabgl::VK_LCTRL) || k->isVKDown(fabgl::VK_RCTRL);
    if (vk == fabgl::VK_J && ctrl) Config::CursorAsJoy = !Config::CursorAsJoy;
    if (ctrl && (k->isVKDown(fabgl::VK_LALT) || k->isVKDown(fabgl::VK_RALT)) &&
        (k->isVKDown(fabgl::VK_DELETE) || k->isVKDown(fabgl::VK_KP_PERIOD)))
        OSD::esp_hard_reset();   // single reboot choke point (logs the caller, the 595 latch)
}

// ── Rule set: a pad (was every decoder's tail: hid_app.cpp, joy_hid.cpp, NESPAD) ──
void padEx(uint8_t dev, uint8_t ctl, bool down, VirtualKey menu, VirtualKey extra) {
    if (ctl >= PC_COUNT) return;
    if (!down) { release(dev, ctl); return; }
    if (held(dev, ctl)) return;
    Press p;
    // The menu twin: every pad walks the nm:: UI, whatever the joystick setup.
    if (menu == fabgl::VK_NONE) {
        static const VirtualKey kMenu[8] = {
            fabgl::VK_MENU_LEFT, fabgl::VK_MENU_RIGHT, fabgl::VK_MENU_UP, fabgl::VK_MENU_DOWN,
            fabgl::VK_MENU_HOME, fabgl::VK_MENU_BS, fabgl::VK_MENU_ENTER, fabgl::VK_NONE
        };
        if (ctl < 8) menu = kMenu[ctl];
    }
    if (menu != fabgl::VK_ASCII) p.add(O_KEY, menu);
    if (ctl < 8) {
        // Second joystick = DPAD #1: the USB / BT pads are joystick 2 (the ALF port
        // reads gamepad1_bits), not joystick 1.
        if (Config::secondJoy != 1) padCtl(p, ctl);
    } else {
        p.add(O_KEY, kSlotRaw[ctl - 8]);
        profile(p, ctl);
        p.typematic = kSlotRaw[ctl - 8];   // as before: the extras auto-repeat (Setup mode skips the repeats)
    }
    p.add(O_KEY, extra);
    press(dev, ctl, p, g_joySrc);
}

void pad(uint8_t dev, uint8_t ctl, bool down) {
    padEx(dev, ctl, down, fabgl::VK_NONE, fabgl::VK_NONE);
}

void padGone(uint8_t dev) { releaseDev(dev); }

} // namespace InputPhys
