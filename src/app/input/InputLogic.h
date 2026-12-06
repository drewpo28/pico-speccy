#pragma once
// Input layer 3: the LOGICAL keyboard and joysticks (docs/input-layers-plan.md).
//
// Every held source (a keyboard key, a pad control, a synthetic key a machine helper
// injects) is one HELD ENTRY, holding the logical outputs its press produced. A
// logical key / joystick bit is down iff some held entry has it among its outputs: it
// is DERIVED, never set or cleared by a single event. So a release always takes back
// exactly what its press gave, whatever the options say by then, two sources sharing
// a key do not release each other, and the event queue is a notification only.
//
// State lands where the consumers already read it: the fabgl key bitmap (isVKDown:
// the ZX matrix, the machine key maps, the Kempston / Fuller loops, JoyTest) and
// gamepad2_bits (joystick 2, the ALF port). Core0 only, main loop only.
#include <stdint.h>
#include "drivers/input/fabutils.h"

namespace InputLogic {

// What a press produced. Packed: the VK in bits 0..9, the kind in 12..14.
enum OutKind : uint16_t {
    O_KEY   = 0x0000,   // key state + a queued event (a typed key, a VK_MENU_* twin, VK_DPAD_*)
    O_STATE = 0x1000,   // key state only (a ZX key a pad control stands for, VK_JOY_*)
    O_EVENT = 0x2000,   // a queued event only (no state)
    O_JOY2  = 0x3000,   // joystick 2 (gamepad2_bits): the VK is the VK_DPAD_* action
    O_JOY1  = 0x4000,   // joystick 1 straight, no joydef: the "VK" is Kempston bit + 1 (0 = VK_NONE)
};
static inline uint16_t out(OutKind k, fabgl::VirtualKey vk) { return (uint16_t)(k | (uint16_t)vk); }
static inline fabgl::VirtualKey outVk(uint16_t o) { return (fabgl::VirtualKey)(o & 0x03FF); }
static inline OutKind outKind(uint16_t o) { return (OutKind)(o & 0x7000); }

// Physical devices (layer 1). Pads: DEV_PAD + (JoySrc << 2) + instance.
enum : uint8_t { DEV_KBD = 0, DEV_SYNTH = 1, DEV_PAD = 0x10 };
static inline uint8_t padDev(uint8_t joySrc, uint8_t instance) {
    return (uint8_t)(DEV_PAD + (joySrc << 2) + (instance & 3));
}

constexpr int MAX_OUT  = 6;
constexpr int MAX_HELD = 24;

struct Press {
    uint16_t out[MAX_OUT];
    uint8_t  n = 0;
    fabgl::VirtualKey typematic = fabgl::VK_NONE;   // the key that auto-repeats, if any
    void add(OutKind k, fabgl::VirtualKey vk) { if (n < MAX_OUT && vk != fabgl::VK_NONE) out[n++] = InputLogic::out(k, vk); }
    bool has(uint16_t o) const { for (int i = 0; i < n; i++) if (out[i] == o) return true; return false; }
};

// A new press of (dev, code). False if it is already held (a typematic make code,
// a pad report that repeats its state): nothing happens then. The events go out in
// the order of p.out, stamped with joySrc (Joystick > Setup mode tells the pad by it).
bool press(uint8_t dev, uint16_t code, const Press& p, uint8_t joySrc);
// Its release: the events go out in the same order, then the state is re-derived.
// A release of something not held does nothing (its press was dropped or refused).
void release(uint8_t dev, uint16_t code);
bool held(uint8_t dev, uint16_t code);

// Is a logical output held by anyone (another source may hold the same key)?
bool outHeld(uint16_t o);

// A synthetic key with the old injectVirtualKey semantics (+3 / TS-Conf boot keys,
// the software typematic's repeats): down = a held entry keyed by the VK, up = its
// release. Events only for a VK that is already held (a typematic repeat).
void synth(fabgl::VirtualKey vk, bool down);
void synthEvent(fabgl::VirtualKey vk, bool down);   // an event, no state change

// The Kempston bits (0 R, 1 L, 2 D, 3 U, 4 fire, 5 fire 2, 6 Select, 7 Start) the held
// O_JOY1 outputs stand for: the keyboard acting as joystick 1 (WASD, numpad, cursor-
// as-joystick, Ctrl, Tab), which never goes through the pad profile.
uint8_t joy1Mask();

// Drop every held entry of a device (a pad unplugged) or of all devices.
void releaseDev(uint8_t dev);
void releaseAll();

// How many presses were refused for a full table (logged once).
uint32_t dropped();

} // namespace InputLogic
