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
static bool s_nav = false;
static bool s_padTest = false;
bool uiFocus() { return s_ui; }
void padTest(bool on) { s_padTest = on; }
bool uiMenuNav() { return s_ui && s_nav; }
UiFocusScope::UiFocusScope(bool menuNav) : prev(s_ui), prevNav(s_nav) { s_ui = true; s_nav = menuNav; }
UiFocusScope::~UiFocusScope() { s_ui = prev; s_nav = prevNav; }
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

// A keyboard key acting as a pad control (an overlay in game mode, or the numpad as
// joystick 2): toJoy2 = Second joystick = NUMPAD (was JPAD).
static void kbdPad(Press& p, int slot, bool toJoy2) {
    if (toJoy2) p.add(O_JOY2, kSlotDpad[slot]);
    else        padCtl(p, slot);
}

// HID usages the hot keys look at. They are read from the PHYSICAL keys held (the
// held entries), not from the logical key bits: in game mode Ctrl is a fire button
// and never sets VK_LCTRL, and Ctrl+J must still leave game mode.
enum : uint8_t {
    U_J = 0x0D, U_DELETE = 0x4C, U_KP_PERIOD = 0x63,
    U_LCTRL = 0xE0, U_LALT = 0xE2, U_RCTRL = 0xE4, U_RALT = 0xE6,
};
static bool physDown(uint8_t usage) { return held(DEV_KBD, usage); }

} // namespace InputPhys

// ── Keyboard game mode (ScrollLock, Ctrl+J): the overlays on or off ───────────
void InputRules::setKbdJoy(bool on) {
    Config::kbdJoy = on;
    if (fabgl::Keyboard* k = ESPectrum::PS2Controller.keyboard()) k->setLEDs(false, false, on);
    Config::save();
    // The Scroll Lock LED was the only feedback, and USB keyboards often have none.
    char msg[64];
    if (!on) {
        snprintf(msg, sizeof msg, " Keyboard joystick: OFF ");
    } else {
        int n = snprintf(msg, sizeof msg, " Keyboard joystick: ON");
        const char* sep = " (";
        auto part = [&](bool en, const char* name) {
            if (!en || n >= (int)sizeof msg) return;
            n += snprintf(msg + n, sizeof msg - n, "%s%s", sep, name);
            sep = ", ";
        };
        part(Config::kjArrows, "arrows");
        part(Config::wasd, "WASD");
        part(Config::kjNumpad, "numpad");
        part(Config::TABasfire1, "Tab");
        if (n < (int)sizeof msg)
            snprintf(msg + n, sizeof msg - n, "%s ", *sep == ',' ? ")" : " - no keys chosen");
    }
    OSD::notify(msg);
}

namespace InputPhys {

// ── Rule set: the keyboard (was kbdExtraMapping + kbdPushData) ─────────────────
// Game mode (Config::kbdJoy, outside the menu and the debugger): the keys of the
// chosen overlays are a PAD, nothing else. They go through the pad profile like a
// real pad's controls (Keyboard mapping Down = 8: the Down arrow gives 8), and their
// own meaning is gone (W is Joy Up, not 'w'; the arrow is not CS+5..8), so a key
// never presses two ZX keys at once (KEY-SCAN drops that: Down was dead in 128 BASIC).
// Out of game mode the keyboard is a keyboard: a profile with pad buttons on keys
// (Goblins on the ATM) no longer fires them from K, L, WASD or the numpad (owner
// report 2026-12-06).
void key(uint8_t usage, bool down) {
    if (!down) { release(DEV_KBD, usage); return; }
    if (held(DEV_KBD, usage)) return;           // a PS/2 typematic make code
    fabgl::Keyboard* k = kbd();
    const VirtualKey vk = hidToVk(usage);
    if (vk == fabgl::VK_NONE || !k) return;

    const bool ctrl = physDown(U_LCTRL) || physDown(U_RCTRL);
    if (usage == U_J && ctrl) {                 // Ctrl+J: game mode on/off; J goes nowhere
        InputRules::setKbdJoy(!Config::kbdJoy);
        return;
    }

    const bool jpad2 = Config::secondJoy == 3;
    const bool game = Config::kbdJoy && !InputRules::uiFocus();
    const bool arrows = game && Config::kjArrows;
    const bool wasd = game && Config::wasd;
    const bool numpad = game && Config::kjNumpad;
    // In the nm:: menu with game mode + WASD on, WASD walk the menu and L / K are
    // Enter / Esc (owner 2026-12-08; VK_MENU_BS is not "back" in nm::), never in a
    // text field. Out of game mode a letter
    // is a letter there (jump-to-letter; the "ma" -> "am" swap, ui.md).
    const bool wasdMenu = Config::kbdJoy && Config::wasd && InputRules::uiMenuNav() &&
                          !g_ui_text_entry;
    Press p;
    VirtualKey raw = k->manageCAPSLOCK(vk);
    VirtualKey rep = fabgl::VK_NONE;            // auto-repeat when raw is dropped
    // The letter becomes a menu key only: no letter jump behind it. W / S repeat as
    // the arrows do (repeat_handler derives the VK_MENU_* twin from VK_UP / VK_DOWN;
    // a VK_MENU_* itself never repeats).
    auto menuKey = [&](VirtualKey m, VirtualKey repeat) {
        p.add(O_KEY, m); raw = fabgl::VK_NONE; rep = repeat;
    };
    // A key an overlay takes: a pad control and nothing else.
    auto take = [&](int slot, bool toJoy2) { kbdPad(p, slot, toJoy2); raw = fabgl::VK_NONE; };
    // The numpad: joystick 2 when Second joystick = NUMPAD (always, its own setting,
    // the key stays a key as before), else joystick 1 in game mode (overlay).
    auto kp = [&](int slot) {
        if (jpad2) kbdPad(p, slot, true);
        else if (numpad) take(slot, false);
    };
    switch (vk) {
        case fabgl::VK_UP: case fabgl::VK_DOWN: case fabgl::VK_LEFT: case fabgl::VK_RIGHT: {
            const int slot = vk == fabgl::VK_LEFT ? 0 : vk == fabgl::VK_RIGHT ? 1 : vk == fabgl::VK_UP ? 2 : 3;
            static const VirtualKey menu[4] = { fabgl::VK_MENU_LEFT, fabgl::VK_MENU_RIGHT, fabgl::VK_MENU_UP, fabgl::VK_MENU_DOWN };
            if (arrows) take(slot, false);
            p.add(O_KEY, menu[slot]);
            break;
        }
        case fabgl::VK_RCTRL:     if (arrows) take(7, false); break;   // fire 2
        case fabgl::VK_LCTRL:     if (arrows) take(6, jpad2); break;   // fire
        case fabgl::VK_HOME:      p.add(O_KEY, fabgl::VK_MENU_HOME); break;
        // WASD add no VK_MENU_* twins outside game mode: in the nm:: UI a letter is a
        // letter then (text fields, type-to-search; "ma" came out as "am", hw report z0p2).
        case fabgl::VK_W: case fabgl::VK_w: if (wasd) take(2, false); else if (wasdMenu) menuKey(fabgl::VK_MENU_UP, fabgl::VK_UP); break;
        case fabgl::VK_A: case fabgl::VK_a: if (wasd) take(0, false); else if (wasdMenu) menuKey(fabgl::VK_MENU_LEFT, fabgl::VK_NONE); break;
        case fabgl::VK_S: case fabgl::VK_s: if (wasd) take(3, false); else if (wasdMenu) menuKey(fabgl::VK_MENU_DOWN, fabgl::VK_DOWN); break;
        case fabgl::VK_D: case fabgl::VK_d: if (wasd) take(1, false); else if (wasdMenu) menuKey(fabgl::VK_MENU_RIGHT, fabgl::VK_NONE); break;
        case fabgl::VK_L: case fabgl::VK_l: if (wasd) take(6, false); else if (wasdMenu) menuKey(fabgl::VK_MENU_ENTER, fabgl::VK_NONE); break;
        case fabgl::VK_K: case fabgl::VK_k: if (wasd) take(7, false); else if (wasdMenu) menuKey(fabgl::VK_ESCAPE, fabgl::VK_NONE); break;
        case fabgl::VK_KP_ENTER:  raw = Config::rightSpace ? fabgl::VK_SPACE : fabgl::VK_RETURN; break;
        case fabgl::VK_BACKSPACE: p.add(O_KEY, fabgl::VK_MENU_BS); break;
        // Space doubles as Enter in menus, but inside a line editor it is a character:
        // uiEditLine confirms on VK_MENU_ENTER, queued BEFORE the raw VK_SPACE.
        case fabgl::VK_SPACE:     if (!g_ui_text_entry) p.add(O_KEY, fabgl::VK_MENU_ENTER); break;
        case fabgl::VK_TAB:       if (game && Config::TABasfire1) take(6, jpad2); break;
        case fabgl::VK_RETURN:    p.add(O_KEY, fabgl::VK_MENU_ENTER); break;
        case fabgl::VK_KP_MULTIPLY: kp(4); break;
        case fabgl::VK_KP_MINUS:  kp(5); break;
        case fabgl::VK_KP_PLUS:
        case fabgl::VK_KP_PERIOD: kp(6); break;
        case fabgl::VK_KP_0:      kp(7); break;
        case fabgl::VK_KP_1:      kp(0); kp(3); break;
        case fabgl::VK_KP_2:
        case fabgl::VK_KP_5:      kp(3); break;
        case fabgl::VK_KP_3:      kp(1); kp(3); break;
        case fabgl::VK_KP_4:      kp(0); break;
        case fabgl::VK_KP_6:      kp(1); break;
        case fabgl::VK_KP_7:      kp(0); kp(2); break;
        case fabgl::VK_KP_8:      kp(2); break;
        case fabgl::VK_KP_9:      kp(1); kp(2); break;
        default: break;
    }
    // The key itself goes last: the twins are queued before it (UiGame collapses the
    // pair, Setup mode decides on the twin), and it is the one that auto-repeats.
    p.add(O_KEY, raw);
    p.typematic = raw != fabgl::VK_NONE ? raw : rep;
    press(DEV_KBD, usage, p, JSRC_NONE);

    // Ctrl+Alt+Del (or Ctrl+Alt+KP .) on the physical keys, this one included.
    if (ctrl && (physDown(U_LALT) || physDown(U_RALT)) &&
        (physDown(U_DELETE) || physDown(U_KP_PERIOD)))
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
        // B is Back in the nm:: UI, as on every console pad (owner 2026-12-21): Left
        // was the only way out. Esc only while a menu has the input: in the game Esc
        // is a key, and Joystick > Test needs B lit (it leaves on a held B itself).
        if (ctl == PC_B && InputRules::uiMenuNav() && !InputRules::s_padTest)
            menu = fabgl::VK_ESCAPE;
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
    // Select + Start (either order) on one pad = F1, the menu, as the NESPAD always had
    // (owner 2026-12-21): USB / XInput / BT pads had no way into the menu at all.
    // NesPadSrc already passes F1 as its Start extra; it is not doubled.
    if (extra == fabgl::VK_NONE &&
        ((ctl == PC_START && held(dev, PC_SELECT)) || (ctl == PC_SELECT && held(dev, PC_START))))
        extra = fabgl::VK_F1;
    p.add(O_KEY, extra);
    press(dev, ctl, p, g_joySrc);
}

void pad(uint8_t dev, uint8_t ctl, bool down) {
    padEx(dev, ctl, down, fabgl::VK_NONE, fabgl::VK_NONE);
}

void padGone(uint8_t dev) { releaseDev(dev); }

} // namespace InputPhys
