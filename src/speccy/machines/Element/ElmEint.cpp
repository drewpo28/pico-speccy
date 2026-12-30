// eLeMeNt ZX Enhanced Interrupts: see ElmEint.h. All of it is flash, core0.
#include "ElmEint.h"
#if ELEMENT_ZX
#include <string.h>
#include "ElmHgfx.h"
#include "ElmSprite.h"
#include "speccy/z80/CPU.h"
#include "speccy/z80/z80.h"
#include "speccy/core/MemESP.h"
#include "speccy/video/Video.h"
#include "speccy/machines/TsConf/ZxEvoAvr.h"
#include "app/ESPectrum.h"
#include "app/Debug.h"
#if HOST_BUILD
#include <stdio.h>
#include <stdlib.h>
#endif

namespace ElmEint {

bool on;

enum { T_LEGACY = 1, T_LINE1, T_LINE2, T_TIMER1, T_TIMER2, T_KBD, T_COLLIDE, T_COPPER };
enum { NONE = 0xFFFFFFFFu };
// The timers count the core's 114.6875 MHz clock: this many steps in a 50 Hz frame.
enum : uint32_t { FRAME_UNITS = 2293750 };

static uint8_t s_reg[0x80];
static uint8_t s_pend;                // bit n: table slot n waits (the Reference's "backup" of a lost interrupt)
static uint32_t s_lineT[2];           // this frame's T of Video Line 1 / 2, NONE: not in this frame
static bool s_lineDone[2], s_lineDirty;
static uint64_t s_tmrLeft[2];         // timer steps from the frame start to the next expiry
static uint32_t s_tmrT[2];            // the same as a T of this frame
static bool s_kbdWas;
static uint32_t s_frameT;             // CPU::statesInFrame the T values above were made for
#if HOST_BUILD
static uint32_t s_stat[9], s_taken[8];
#endif

static void raise(uint8_t type) {
#if HOST_BUILD
    s_stat[type]++;
#endif
    for (int s = 0; s < 8; s++) if (s_reg[s] == type) s_pend |= (uint8_t)(1u << s);
}

static uint32_t period(int i) {
    const uint8_t* p = s_reg + (i ? 0x4B : 0x47);
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint32_t unitsToT(uint64_t u) {
    const uint64_t t = u * CPU::statesInFrame / FRAME_UNITS;
    return t > 0x7FFFFFFFu ? 0x7FFFFFFFu : (uint32_t)t;
}

// A line source's T in the frame. Absolute: the HDMI line counted from the first visible
// one, 576 lines of picture (two to a ZX line), 576-624 the blank before line 0. Mode
// lines: the lines of g_zxi_001's picture, wherever it sits on those 576.
static uint32_t lineT(int i) {
    const uint8_t* p = s_reg + (i ? 0x44 : 0x41);
    int h = p[1] | p[2] << 8;
    if (p[0] & 1) {
        const uint8_t m = Hgfx::mode;
        const int top = m <= 5 ? 96 : m == 6 ? 15 : 0;
        const int step = m == 5 || m == 6 || m == 7 ? 1 : 2;
        h = top + h * step;
    }
    if (h >= 625) return NONE;
    if (h >= 576) h -= 625;
    const int pl = VIDEO::tStatesPerLine;
    const int frame = (int)(CPU::statesInFrame >> ESPectrum::multiplicator);
    const int first = (VIDEO::tStatesScreen + pl / 2) / pl - 48;   // the ZX line of HDMI line 0
    int t = first * pl + h * pl / 2;
    while (t < 0) t += frame;
    if (t >= frame) return NONE;
    return (uint32_t)t << ESPectrum::multiplicator;
}

static void linesSet(uint32_t now) {
    s_lineDirty = false;
    for (int i = 0; i < 2; i++) {
        s_lineT[i] = lineT(i);
        s_lineDone[i] = s_lineT[i] == NONE || s_lineT[i] < now;
    }
}

void reset() {
    on = false;
    memset(s_reg, 0, sizeof s_reg);
    s_pend = 0;
    s_tmrLeft[0] = s_tmrLeft[1] = 0;
    s_kbdWas = false;
}

void control(uint8_t g050) {
    const bool want = g050 & 1;
    if (want == on) return;
    on = want;
    s_pend = 0;
    if (want) {
        for (int i = 0; i < 2; i++) s_tmrLeft[i] = (uint64_t)FRAME_UNITS * (uint32_t)(CPU::tstates > 0 ? CPU::tstates : 0) / CPU::statesInFrame + period(i);
        s_lineDirty = true;
        s_kbdWas = ZxEvoAvr::scanAvail();
    }
    Debug::log("[ELM] eINT %s", want ? "on" : "off");
}

void write(uint8_t off, uint8_t v) {
    if (off >= sizeof s_reg || s_reg[off] == v) return;
    s_reg[off] = v;
    if (off >= 0x41 && off <= 0x46) s_lineDirty = true;
    else if (off >= 0x47 && off <= 0x4E) {
        // A new period counts from the write.
        const int i = off >= 0x4B;
        const uint32_t now = CPU::tstates > 0 ? (uint32_t)CPU::tstates : 0;
        s_tmrLeft[i] = (uint64_t)FRAME_UNITS * now / CPU::statesInFrame + period(i);
        s_tmrT[i] = unitsToT(s_tmrLeft[i]);
    }
#if HOST_BUILD
    if (getenv("PICOSPECCY_EINTLOG")) Debug::log("[EINT] h%02X = %02X", off, v);
#endif
}

void frameStart() {
    s_frameT = CPU::statesInFrame;
    linesSet(0);
    for (int i = 0; i < 2; i++) {
        // What the last frame did not reach is due at once.
        s_tmrLeft[i] = s_tmrLeft[i] >= FRAME_UNITS ? s_tmrLeft[i] - FRAME_UNITS : 0;
        s_tmrT[i] = unitsToT(s_tmrLeft[i]);
    }
    raise(T_LEGACY);
    const bool kbd = ZxEvoAvr::scanAvail();
    if (kbd && !s_kbdWas) raise(T_KBD);
    s_kbdWas = kbd;
    if (ElmSprite::collided()) raise(T_COLLIDE);   // the frame that just ended found one
}

uint32_t poll(uint32_t t) {
    if (s_frameT != CPU::statesInFrame) {          // the CPU clock changed inside the frame (e_zxi_030)
        s_frameT = CPU::statesInFrame;
        s_lineDirty = true;
        for (int i = 0; i < 2; i++) s_tmrT[i] = unitsToT(s_tmrLeft[i]);
    }
    if (s_lineDirty) linesSet(t);
    uint32_t next = NONE;
    for (int i = 0; i < 2; i++) {
        if (s_lineDone[i]) continue;
        if (s_lineT[i] <= t) { s_lineDone[i] = true; raise((uint8_t)(T_LINE1 + i)); }
        else if (s_lineT[i] < next) next = s_lineT[i];
    }
    for (int i = 0; i < 2; i++) {
        const uint32_t per = period(i);
        if (!per) continue;
        if (s_tmrT[i] <= t) {
            raise((uint8_t)(T_TIMER1 + i));
            // The expiries the machine did not look at in between are one interrupt.
            const uint64_t nowU = (uint64_t)FRAME_UNITS * t / CPU::statesInFrame;
            const uint64_t k = nowU >= s_tmrLeft[i] ? (nowU - s_tmrLeft[i]) / per + 1 : 1;
            s_tmrLeft[i] += k * per;
            s_tmrT[i] = unitsToT(s_tmrLeft[i]);
            if (s_tmrT[i] <= t) s_tmrT[i] = t + 1;
        }
        if (s_tmrT[i] < next) next = s_tmrT[i];
    }
    return next;
}

bool pending() { return s_pend != 0; }

bool deliver() {
    if (!s_pend || !Z80::atInstrBoundary() || Z80::isPendingEI()) return false;
    if (s_pend & 1) {
        s_pend &= (uint8_t)~1u;
#if HOST_BUILD
        s_taken[0]++;
#endif
        Z80::doNMI();
        return true;
    }
    if (!Z80::isIFF1()) return false;
    const int slot = __builtin_ctz(s_pend);
    s_pend &= (uint8_t)~(1u << slot);
#if HOST_BUILD
    s_taken[slot]++;
#endif
    Z80::takeINT();                    // the acknowledge with the bus at #FF: slot h01's vector
    if (slot > 1 && Z80::getIM() == Z80::IntMode::IM2) {
        const uint16_t a = (uint16_t)(Z80::getRegI() << 8 | (0xFF - 2 * (slot - 1)));
        Z80::setRegPC((uint16_t)(MemESP::readbyte(a) | MemESP::readbyte((uint16_t)(a + 1)) << 8));
    }
    return true;
}

#if HOST_BUILD
void dump() {
    fprintf(stderr, "[EINT] on %d table", (int)on);
    for (int i = 0; i < 8; i++) fprintf(stderr, " %02X", s_reg[i]);
    fprintf(stderr, " | line1 opt %02X n %u T %d | line2 opt %02X n %u T %d | timers %u %u\n", s_reg[0x41], s_reg[0x42] | s_reg[0x43] << 8, (int)s_lineT[0],
            s_reg[0x44], s_reg[0x45] | s_reg[0x46] << 8, (int)s_lineT[1], (unsigned)period(0), (unsigned)period(1));
    fprintf(stderr, "[EINT] raised:");
    for (int i = 1; i < 9; i++) fprintf(stderr, " #%d %u", i, (unsigned)s_stat[i]);
    fprintf(stderr, " | taken: NMI %u, IM2", (unsigned)s_taken[0]);
    for (int i = 1; i < 8; i++) fprintf(stderr, " %u", (unsigned)s_taken[i]);
    fprintf(stderr, "\n");
}
#endif

}
#endif
