// Input layer 3: the logical keyboard and joysticks. See InputLogic.h and
// docs/input-layers-plan.md.
#include "InputLogic.h"
#include "app/ESPectrum.h"
#include "app/Debug.h"
#include "drivers/input/keyboard.h"
#include "PadBits.h"

void kbdTypematic(fabgl::VirtualKey vk, bool down);   // ESPectrum.cpp

namespace InputLogic {

struct Held {
    uint16_t code;
    uint8_t  dev;
    uint8_t  src;          // JoySrc of the press, stamped on its events
    Press    p;
};
static Held     s_held[MAX_HELD];
static uint8_t  s_n = 0;
static uint32_t s_dropped = 0;

static fabgl::Keyboard* kbd() { return ESPectrum::PS2Controller.keyboard(); }

static int find(uint8_t dev, uint16_t code) {
    for (int i = 0; i < s_n; i++)
        if (s_held[i].dev == dev && s_held[i].code == code) return i;
    return -1;
}

bool outHeld(uint16_t o) {
    for (int i = 0; i < s_n; i++)
        if (s_held[i].p.has(o)) return true;
    return false;
}

static void joy2Set(fabgl::VirtualKey vk, bool d) {
    switch (vk) {
        case fabgl::VK_DPAD_FIRE:    gamepad2_bits.a = d; break;
        case fabgl::VK_DPAD_ALTFIRE: gamepad2_bits.b = d; break;
        case fabgl::VK_DPAD_UP:      gamepad2_bits.up = d; break;
        case fabgl::VK_DPAD_DOWN:    gamepad2_bits.down = d; break;
        case fabgl::VK_DPAD_LEFT:    gamepad2_bits.left = d; break;
        case fabgl::VK_DPAD_RIGHT:   gamepad2_bits.right = d; break;
        case fabgl::VK_DPAD_START:   gamepad2_bits.start = d; break;
        case fabgl::VK_DPAD_SELECT:  gamepad2_bits.select = d; break;
        default: break;
    }
}

// Re-derive the state one output stands for, from the entries still held.
static void derive(fabgl::Keyboard* k, uint16_t o) {
    const OutKind kind = outKind(o);
    const fabgl::VirtualKey vk = outVk(o);
    if (kind == O_EVENT || kind == O_JOY1) return;   // O_JOY1: read by joy1Mask()
    if (kind == O_JOY2) { joy2Set(vk, outHeld(o)); return; }
    // O_KEY and O_STATE share the key bit: either kind holding it keeps it down.
    const bool d = outHeld(out(O_KEY, vk)) || outHeld(out(O_STATE, vk));
    k->setVKState(vk, d);
}

static void events(fabgl::Keyboard* k, const Held& h, bool down) {
    for (int i = 0; i < h.p.n; i++) {
        const OutKind kind = outKind(h.p.out[i]);
        if (kind == O_KEY || kind == O_EVENT) k->postEvent(outVk(h.p.out[i]), down, h.src);
    }
}

bool press(uint8_t dev, uint16_t code, const Press& p, uint8_t joySrc) {
    if (find(dev, code) >= 0) return false;
    if (s_n >= MAX_HELD) {
        if (!s_dropped++) Debug::log("Input: %d keys/controls held at once, press dropped (dev=%u code=%u)",
                                     MAX_HELD, (unsigned)dev, (unsigned)code);
        return false;
    }
    fabgl::Keyboard* k = kbd();
    Held& h = s_held[s_n++];
    h.dev = dev; h.code = code; h.src = joySrc; h.p = p;
    if (!k) return true;
    // State first, events after: a consumer woken by the first event sees the whole press.
    for (int i = 0; i < p.n; i++) derive(k, p.out[i]);
    events(k, h, true);
    if (p.typematic != fabgl::VK_NONE) kbdTypematic(p.typematic, true);
    return true;
}

void release(uint8_t dev, uint16_t code) {
    const int i = find(dev, code);
    if (i < 0) return;
    const Held h = s_held[i];
    s_held[i] = s_held[--s_n];
    fabgl::Keyboard* k = kbd();
    if (!k) return;
    for (int j = 0; j < h.p.n; j++) derive(k, h.p.out[j]);
    events(k, h, false);
    if (h.p.typematic != fabgl::VK_NONE) kbdTypematic(h.p.typematic, false);
}

bool held(uint8_t dev, uint16_t code) { return find(dev, code) >= 0; }

uint8_t joy1Mask() {
    uint8_t m = 0;
    for (int i = 0; i < s_n; i++)
        for (int j = 0; j < s_held[i].p.n; j++)
            if (outKind(s_held[i].p.out[j]) == O_JOY1) m |= (uint8_t)(1u << ((outVk(s_held[i].p.out[j]) - 1) & 7));
    return m;
}

void synth(fabgl::VirtualKey vk, bool down) {
    if (vk == fabgl::VK_NONE) return;
    if (down) {
        if (held(DEV_SYNTH, (uint16_t)vk)) { synthEvent(vk, true); return; }   // a re-press: event only
        Press p;
        p.add(O_KEY, vk);
        press(DEV_SYNTH, (uint16_t)vk, p, 0);
    } else if (held(DEV_SYNTH, (uint16_t)vk)) {
        release(DEV_SYNTH, (uint16_t)vk);
    } else {
        synthEvent(vk, false);   // nothing to let go: the event still goes out (old injectVirtualKey)
    }
}

void synthEvent(fabgl::VirtualKey vk, bool down) {
    fabgl::Keyboard* k = kbd();
    if (k && vk != fabgl::VK_NONE) k->postEvent(vk, down, g_joySrc);
}

void releaseDev(uint8_t dev) {
    for (int i = s_n - 1; i >= 0; i--)
        if (s_held[i].dev == dev) release(dev, s_held[i].code);
}

void releaseAll() {
    while (s_n) release(s_held[s_n - 1].dev, s_held[s_n - 1].code);
}

uint32_t dropped() { return s_dropped; }

} // namespace InputLogic
