#pragma once
// The two joysticks' raw button bits. gamepad1_bits: the USB pad decoders' own edge
// state (hid_app.cpp, joy_hid.cpp), also joystick 2 of the ALF port when Second
// joystick = DPAD #1. gamepad2_bits: joystick 2 (NESPAD 2, or the numpad / Tab when
// Second joystick = NUMPAD, InputLogic O_JOY2). Defined in main.cpp (host: host_main.cpp).
struct input_bits_t {
    bool a: true;
    bool b: true;
    bool select: true;
    bool start: true;
    bool right: true;
    bool left: true;
    bool up: true;
    bool down: true;
};
extern input_bits_t gamepad1_bits;
extern input_bits_t gamepad2_bits;
