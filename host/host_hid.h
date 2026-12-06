// The HID keyboard report for the host bench (src/app/input/KbdHid.cpp): SDL
// scancodes ARE USB HID usage ids, so the SDL front end builds boot reports and
// hands them to process_kbd_report, the firmware's own.
#pragma once
#include <cstdint>
#include "host_hid_keys.h"   // generated: the HID_KEY_* usage ids from TinyUSB's hid.h

typedef struct { uint8_t modifier; uint8_t reserved; uint8_t keycode[6]; } hid_keyboard_report_t;
typedef enum {
    KEYBOARD_MODIFIER_LEFTCTRL = 1 << 0, KEYBOARD_MODIFIER_LEFTSHIFT = 1 << 1,
    KEYBOARD_MODIFIER_LEFTALT = 1 << 2, KEYBOARD_MODIFIER_LEFTGUI = 1 << 3,
    KEYBOARD_MODIFIER_RIGHTCTRL = 1 << 4, KEYBOARD_MODIFIER_RIGHTSHIFT = 1 << 5,
    KEYBOARD_MODIFIER_RIGHTALT = 1 << 6, KEYBOARD_MODIFIER_RIGHTGUI = 1 << 7,
} hid_keyboard_modifier_bm_t;
