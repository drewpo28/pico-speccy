// pico-speccy — Camputers Lynx tapes. See LynxTape.h. FLASH code.

#include "LynxTape.h"
#include "LynxFdc.h"
#include "speccy/core/ArchRom.h"

#if LYNX_ROM

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/Config.h"
#include "app/Debug.h"
#include "app/ESPectrum.h"
#include "app/MachineSwitch.h"
#include "app/TryAlloc.h"
#include "app/WarmBoot.h"
#include "fs/FileUtils.h"
#include "speccy/core/MemESP.h"
#include "speccy/devices/disk/DiskSlots.h"
#include "speccy/devices/tape/Tape.h"
#include "speccy/z80/CPU.h"
#include "speccy/z80/z80.h"
#include "ui/LEDIndicators.h"
#include "ui/OSDMain.h"
#include "hardware/structs/watchdog.h"

namespace LynxTape {

static inline bool is128() { return Config::romSet == R_LYNX128; }

// ---------------------------------------------------------------------------
// The file

static constexpr int MAX_PARTS = 16;            // a name and its data are two parts
struct Part { uint32_t off, len; };
static Part     s_part[MAX_PARTS];
static int      s_parts = 0;
static char     s_name[32];                     // the first file: its name, type and
static char     s_type = 0;                     // whether the ROM runs it by itself
static bool     s_autorun = false;
static uint32_t s_total = 0;                    // data bytes in all parts

static bool readAt(FIL& f, uint32_t off, void* p, UINT n) {
    UINT got = 0;
    return f_lseek(&f, off) == FR_OK && f_read(&f, p, n, &got) == FR_OK && got == n;
}

// Parse from the start; `out` = keep what is found. True when the first file is a
// Lynx one: a printable name or none, and a length that fits the image.
static bool scan(FIL& f, bool keep) {
    const uint32_t size = f_size(&f);
    uint32_t at = 0;
    int parts = 0;
    bool first = true;
    if (keep) { s_parts = 0; s_name[0] = 0; s_type = 0; s_autorun = false; s_total = 0; }
    while (at < size && parts + 2 <= MAX_PARTS) {
        uint8_t b;
        while (at < size && readAt(f, at, &b, 1) && b == 0xA5) at++;       // stray syncs
        char name[34];
        const uint32_t nameAt = at;
        uint32_t nameLen = 0;
        memset(name, 0, sizeof(name));
        const UINT want = size - at < sizeof(name) - 1 ? size - at : sizeof(name) - 1;
        if (!want || !readAt(f, at, name, want)) break;
        if (name[0] == '"') {
            unsigned n = 1;
            while (n < want && name[n] != '"') {
                if (name[n] < 0x20 || name[n] > 0x7E) return !first;
                n++;
            }
            if (n >= want) return !first;
            name[n] = 0;
            nameLen = n + 1;
            at += nameLen;
            while (at < size && readAt(f, at, &b, 1) && b == 0xA5) at++;   // some dumps keep it here
        } else name[0] = 0;
        uint8_t h[5] = {0, 0, 0, 0, 0};
        if (size - at < 5 || !readAt(f, at, h, 5)) return !first;
        uint32_t len;
        if (h[0] == 'A') len = 5u + (h[3] | h[4] << 8) + 12u;
        else if (h[0] == 'B') len = 3u + (h[1] | h[2] << 8) + 3u;
        else if (h[0] == 'M') len = 3u + (h[1] | h[2] << 8) + 7u;
        else return !first;
        // Some dumps lack their last byte. A tape without a name has nothing else to
        // be told from another machine's .tap by: only on a Lynx, with a close length.
        if (at + len > size + 8) return !first;
        if (first && !name[0] && (Config::arch != A_LYNX || at + len + 8 < size)) return false;
        if (keep) {
            if (name[0]) { s_part[parts++] = {nameAt, nameLen}; s_total += nameLen; }
            s_part[parts++] = {at, len};
            s_total += len;
            if (first) {
                strncpy(s_name, name[0] ? name + 1 : "", sizeof(s_name) - 1);
                s_type = (char)h[0];
                // B: the word after the program is the autostart offset, 0 = none.
                uint8_t w[2] = {0, 0};
                if (s_type == 'B') readAt(f, at + len - 3, w, 2);
                s_autorun = w[0] | w[1];
            }
            s_parts = parts;
        }
        first = false;
        if (!keep) return true;
        at += len;
        while (at < size && readAt(f, at, &b, 1) && b == 0) at++;          // padding
    }
    return !first;
}

bool probe(FIL& f) { return scan(f, false); }

// ---------------------------------------------------------------------------
// The signal

static int      s_cur = 0;                      // part being sent, s_parts = the tail
static uint32_t s_pos = 0;                      // byte in it, the leader and A5 included
static uint32_t s_lead = 0;                     // its leader length
static uint32_t s_done = 0;                     // data bytes sent
static uint8_t  s_byte = 0, s_bits = 0;
static uint16_t s_half0 = 0, s_half1 = 0;       // half cycles of a 0 and a 1
static uint16_t s_half = 0;                     // of the current bit
static bool     s_low = false;                  // its low half comes next

static constexpr uint32_t TAIL = 8;             // zero bytes after the last part: its last bit needs an end

// The leader is what the ROM writes; with fast load on, twice what it needs (40).
static void partStart() { s_pos = 0; s_lead = Tape::fastLoadEnabled() ? 80 : 555; }

void rewind() {
    s_cur = 0; s_done = 0; s_bits = 0; s_low = false;
    partStart();
}

bool open(FIL& f) {
    if (!scan(f, true)) return false;
    rewind();
    return true;
}

// The widths follow the guest's TAPE setting: a 0 at 0.7 of the threshold, a 1 at 1.4.
// At the 48K's power-on value that is the usual 4000 Hz tape (2000 and 4000 T).
static void widths() {
    const bool x = is128();
    uint32_t thr = Config::arch == A_LYNX ? MemESP::readbyte(0x629C) : 0;
    if (thr < 0x10 || thr > 0x90) thr = x ? 0x6B : 0x50;
    // The counting loop is 36 T of 4 MHz or 35 T of 6 MHz, here in 1/64 T of 3.5 MHz.
    const uint32_t loop = x ? 1307 : 2016;
    s_half0 = (uint16_t)(thr * loop * 7 / 640);
    s_half1 = (uint16_t)(s_half0 * 2);
}

void close() { s_type = 0; }

bool covers(FIL& f) { return open(f) && s_total >= f_size(&f); }

static bool nextByte(FIL& f) {
    if (s_cur >= s_parts) {
        if (s_pos >= TAIL) return false;
        s_byte = 0; s_pos++;
        return true;
    }
    const Part& p = s_part[s_cur];
    if (s_pos < s_lead) s_byte = 0;
    else if (s_pos == s_lead) { s_byte = 0xA5; f_lseek(&f, p.off); }
    else {
        UINT got = 0;
        s_byte = 0;                             // past the end of a short dump
        f_read(&f, &s_byte, 1, &got);
        s_done++;
    }
    if (++s_pos > s_lead + p.len) { s_cur++; partStart(); }
    return true;
}

uint32_t pulse(FIL& f, uint8_t& level) {
    if (s_low) { s_low = false; level = 0; return s_half; }
    if (!s_bits) {
        if (!nextByte(f)) return 0;
        s_bits = 8;
        widths();
    }
    s_half = (s_byte & 0x80) ? s_half1 : s_half0;
    s_byte <<= 1;
    s_bits--;
    s_low = true;
    level = 1;
    return s_half;
}

std::string row() {
    char b[64];
    snprintf(b, sizeof(b), "0001 Lynx %s \"%s\" %3u%%", s_type == 'M' ? "MLOAD" : s_type == 'B' ? "LOAD" : "data",
             s_name, (unsigned)(s_total ? (uint64_t)s_done * 100 / s_total : 0));
    return b;
}

// ---------------------------------------------------------------------------
// Motor and tape input

static void recEnd();

static bool s_motorRan = false;                 // since the launch looked; a short load is over in a frame

void motor(bool on) {
    Debug::log("[LYNXTAPE] motor %d at part %d/%d, byte %u/%u", (int)on, s_cur, s_parts, (unsigned)s_done, (unsigned)s_total);
    if (on) {
        s_motorRan = true;
        if (Tape::tapeFileType != TAPE_FTYPE_EMPTY && Tape::tapeStatus != TAPE_LOADING) Tape::motorOn();
    } else {
        if (Tape::tapeStatus == TAPE_LOADING) Tape::motorOff();
        recEnd();
    }
}

static bool sig(uint16_t a, const uint8_t* p, int n) {
    for (int i = 0; i < n; i++) if (MemESP::readbyte((uint16_t)(a + i)) != p[i]) return false;
    return true;
}

// Fast load. The ROM waits for the ear to go low and counts loops until it is high
// again. At the first read of the wait the deck is run to the end of the low half
// without guest time and D gets the count; the ROM's own loop then ends at its next
// read. Told by the code around the read, so another loader runs in real time. When
// the caller is the ROM's byte reader, all bits but the last are taken here as well.
static bool fastBit() {
    static const uint8_t w48[]  = {0xCB, 0x3B, 0x38, 0xFA, 0xCB, 0x6B, 0x28};      // SRL E; JR C; BIT 5,E; JR Z
    static const uint8_t w128[] = {0xCB, 0x57, 0x20, 0xF3, 0xDB, 0x82, 0x14};      // BIT 2,A; JR NZ; IN A,(82); INC D
    static const uint8_t byteLoop[] = {0xC1, 0x10, 0xF9, 0xD1, 0xC1, 0xC9};        // POP BC; DJNZ; POP DE; POP BC; RET
    const bool x = is128();
    if (!sig(Z80::getRegPC(), x ? w128 : w48, 7)) return false;
    // A count is 35 T of 6 MHz or 36 T of 4 MHz: 20.4 or 31.5 T of 3.5 MHz.
    const auto count = [&]() -> uint32_t {      // the loop count of the next low half, 0 = none came
        if (Tape::tapeEarBit && !Tape::fastEdge()) return 0;
        if (Tape::tapeEarBit) return 0;         // a long silence
        const uint32_t dt = Tape::fastEdge();
        if (!Tape::tapeEarBit) return 0;
        const uint32_t n = x ? dt * 49 / 1000 : dt * 2 / 63;
        return n < 1 ? 1 : n > 254 ? 254 : n;
    };
    uint32_t n = count();
    if (!n) return false;
    const uint16_t sp = Z80::getRegSP();
    const uint16_t ret = (uint16_t)(MemESP::readbyte(sp) | MemESP::readbyte((uint16_t)(sp + 1)) << 8);
    if (sig(ret, byteLoop, 6)) {
        uint8_t left = MemESP::readbyte((uint16_t)(sp + 3));                       // the B it pushed
        if (left >= 1 && left <= 8) {
            const uint8_t thr = MemESP::readbyte(0x629C);
            uint8_t acc = x ? Z80::getRegE() : Z80::getRegA();
            while (left > 1) {
                acc = (uint8_t)(acc << 1 | (n > thr ? 1 : 0));
                left--;
                n = count();
                if (!n) break;
            }
            MemESP::writebyte((uint16_t)(sp + 3), left);
            if (x) Z80::setRegE(acc); else Z80::setRegA(acc);
            if (!n) return false;
        }
    }
    Z80::setRegD((uint8_t)(n - 1));
    return true;
}

bool ear() {
    if (Tape::tapeStatus != TAPE_LOADING) return true;
    LED::touchR(LED::TAPE);
    Tape::Read();
    if (Tape::fastLoadEnabled() && fastBit()) return false;
    return Tape::tapeStatus != TAPE_LOADING || Tape::tapeEarBit;
}

// ---------------------------------------------------------------------------
// SAVE: the ROM draws one cycle a bit on the DAC, low half first (a sine on the 48K /
// 96K, a square on the 128K), after 555-odd zero bytes and an A5. The bits are told by
// the cycle length against the leader's, and written back as the .tap parts.

struct Rec {
    FIL      f;
    char     path[48];
    uint8_t  buf[256];
    uint32_t n, total;
    uint32_t fallT, riseT;                      // when the current cycle began, and its high half
    uint32_t zeroT;                             // a leader cycle, T x 16
    uint32_t cycles;                            // of the leader so far
    uint32_t got, len;                          // of the part being read; len 0 = not known yet
    uint8_t  acc, bits, high, type, h[5];
    enum { LEADER, SYNC, DATA } st;
};
static Rec*     s_rec = nullptr;
static uint32_t s_frameT = 0;                   // T at the start of this frame
static int      s_recIdle = 0;
static bool     s_recFail = false;              // no card or no heap: until the next motor on
static bool     s_wrote = false;                // the DAC moved this frame

static void recFlush() {
    UINT put = 0;
    if (s_rec->n) f_write(&s_rec->f, s_rec->buf, s_rec->n, &put);
    s_rec->n = 0;
}

static void recPut(uint8_t b) {
    s_rec->buf[s_rec->n++] = b;
    s_rec->total++;
    if (s_rec->n == sizeof(s_rec->buf)) recFlush();
}

static bool recOpen() {                         // at the first data byte, not before
    f_mkdir("/pico-speccy");
    f_mkdir("/pico-speccy/tapes");
    for (int i = 1; i < 10000; i++) {
        snprintf(s_rec->path, sizeof(s_rec->path), "/pico-speccy/tapes/LYNX%04d.tap", i);
        FILINFO fi;
        if (f_stat(s_rec->path, &fi) == FR_OK) continue;
        if (f_open(&s_rec->f, s_rec->path, FA_WRITE | FA_CREATE_NEW) != FR_OK) break;
        OSD::notify(" Recording tape ", LEVEL_INFO, 1500);
        return true;
    }
    Debug::log("[LYNXREC] cannot create %s", s_rec->path);
    return false;
}

static void recClose() {
    if (!s_rec) return;
    if (s_rec->total) {
        recFlush();
        f_close(&s_rec->f);
        Debug::log("[LYNXREC] closed %s: %u bytes", s_rec->path, (unsigned)s_rec->total);
        const char* base = strrchr(s_rec->path, '/');
        OSD::notify((std::string(" Saved ") + (base + 1) + " ").c_str(), LEVEL_INFO, 2500);
    }
    free(s_rec);
    s_rec = nullptr;
}

static void recLeader() { s_rec->st = Rec::LEADER; s_rec->cycles = 0; s_rec->zeroT = 0; }

static void recByte(uint8_t b) {
    Rec& r = *s_rec;
    if (!r.got) {
        if (b != '"' && b != 'A' && b != 'B' && b != 'M') { recLeader(); return; }
        if (!r.total && !recOpen()) { s_recFail = true; free(s_rec); s_rec = nullptr; return; }
        r.type = b;
        r.len = 0;
    }
    if (r.got < 5) r.h[r.got] = b;
    r.got++;
    recPut(b);
    if (r.type == '"') { if (r.got > 1 && b == '"') r.len = r.got; }
    else if (r.type == 'A') { if (r.got == 5) r.len = 5u + (r.h[3] | r.h[4] << 8) + 12u; }
    else if (r.got == 3) r.len = 3u + (r.h[1] | r.h[2] << 8) + (r.type == 'B' ? 3u : 7u);
    if (r.len && r.got >= r.len) recLeader();
}

static void recCycle(uint32_t t) {
    Rec& r = *s_rec;
    if (r.st == Rec::LEADER) {
        // Any run of 64 like cycles is a leader; its mean is the length of a 0.
        const uint32_t m = r.zeroT / 16;
        if (r.cycles && (t < m * 3 / 4 || t > m * 5 / 4)) r.cycles = 0;
        if (!r.cycles) r.zeroT = t * 16;
        else r.zeroT += t - m;
        if (++r.cycles < 64) return;
        if (Tape::tapeStatus == TAPE_LOADING) Tape::Stop(true);     // the motor started the mounted tape
        r.st = Rec::SYNC;
        r.acc = 0;
        return;
    }
    // In half zeros: a 1 is 2 zeros long on the 48K / 96K, 3 on the 128K.
    uint32_t q = t * 32 / r.zeroT;
    // A gap. The last bit of a part may run into it: its low half tells it.
    if (q >= 9 && r.st == Rec::DATA && r.bits == 7) q = (r.riseT - r.fallT) * 64 / r.zeroT;
    if (q >= 9) { recLeader(); return; }
    r.acc = (uint8_t)(r.acc << 1 | (q >= 3 ? 1 : 0));
    if (r.st == Rec::SYNC) {
        if (r.acc == 0xA5) { r.st = Rec::DATA; r.bits = 0; r.got = 0; }
        return;
    }
    if (++r.bits == 8) { r.bits = 0; recByte(r.acc); }
}

static void recFall(uint32_t now) {
    Rec& r = *s_rec;
    uint32_t t = now - r.fallT;
    if (t > 1000000) t = 1000000;
    r.high = 0;
    recCycle(t);
    if (s_rec) s_rec->fallT = now;
}

void dac(uint8_t v) {
    if (s_recFail) return;
    s_wrote = true;
    if (!s_rec) {
        if (!FileUtils::fsMount || !(s_rec = (Rec*)tryCalloc(sizeof(Rec)))) { s_recFail = true; return; }
        recLeader();
    }
    const bool high = v > 0x22, low = v < 0x1E;
    const uint32_t now = s_frameT + CPU::tstates;
    if (high && !s_rec->high) { s_rec->high = 1; s_rec->riseT = now; }
    if (!low || !s_rec->high) return;
    recFall(now);
    if (s_rec) LED::touchW(LED::TAPE);
}

// The motor stops with the DAC still high after the last bit of a 128K SAVE.
static void recEnd() {
    if (s_rec && s_rec->high && s_rec->st == Rec::DATA) recFall(s_rec->fallT + 1000000);
}

// ---------------------------------------------------------------------------
// The launch: LOAD / MLOAD typed at the prompt, as with the other machines without a
// loader snapshot. The ROM matches the name, so it is the tape's own.

uint8_t inj[10] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

enum Phase : uint8_t { IDLE, PROMPT, TYPE, WAIT_ON, WAIT_OFF, PROMPT_RUN, TYPE_RUN, DISK_XROM, DISK_XROM_TYPE, DISK_CMD };
static Phase   s_phase = IDLE;
static uint8_t s_tick = 0, s_quiet = 0, s_typed = 0, s_wait = 0;
static char    s_line[48];

// The key of a character: row * 8 + bit, + 0x80 with SHIFT; 0xFF = none. Unshifted
// letters are capitals.
static uint8_t keyOf(char c) {
    static const char plain[] =
        "1       " "34EXDC  " "2QWZSA  " "5RTVGF  " "6YH NB  " "78UM\x01J  " "9IO,\x01K  " "0PL.\x01;  " "-@[/\x01:  " "\x01]\x01\r    ";
    static const char shift[] =
        "!       " "#$exdc  " "\"qwzsa  " "%rtvgf  " "&yh nb  " "'(um\x01j  " ")io<\x01k  " "_pl>\x01+  " "=`^?\x01*  " "        ";
    if (c == ' ') return 4 * 8 + 3;
    for (int i = 0; i < 80; i++) {
        if (plain[i] == c) return (uint8_t)i;
        if (shift[i] == c) return (uint8_t)(i | 0x80);
    }
    return 0xFF;
}

static void typeStart(const char* s) {
    snprintf(s_line, sizeof(s_line), "%s\r", s);
    s_typed = 0;
    s_tick = 0;
}

// One character takes 8 frames: 4 down, 4 up; SHIFT goes down one frame ahead.
static bool typeTick() {
    memset(inj, 0xFF, sizeof(inj));
    const char c = s_line[s_typed];
    if (!c) return true;
    const uint8_t k = keyOf(c);
    if (k != 0xFF && s_tick < 5) {
        if (k & 0x80) inj[0] &= 0x7F;
        if (s_tick) inj[(k & 0x7F) >> 3] &= (uint8_t)~(1u << (k & 7));
    }
    if (++s_tick >= 8) { s_tick = 0; s_typed++; }
    return false;
}

void launchAbort() {
    s_phase = IDLE;
    memset(inj, 0xFF, sizeof(inj));
}

static bool s_motorOn = false;                  // as of the last frame

void launch() {
    if (!s_type) {                              // a recording: a LOAD that is waiting gets it
        if (Config::arch == A_LYNX && s_motorOn && Tape::tapeStatus != TAPE_LOADING) Tape::Play();
        return;
    }
    if (Config::arch != A_LYNX) {
        OSD::notify(" Lynx tape: select a Camputers Lynx ", LEVEL_WARN, 2500);
        return;
    }
    if (!s_name[0] || (s_motorOn && s_phase != WAIT_OFF)) {
        // A program is reading, or this is a part that only a program can load.
        if (s_motorOn) Tape::Play();
        OSD::notify(" Tape inserted ", LEVEL_INFO, 1500);
        return;
    }
    ESPectrum::resetForLoad();                  // mounts the same tape again, rewound
    char l[48];
    snprintf(l, sizeof(l), "%s \"%s\"", s_type == 'M' ? "MLOAD" : "LOAD", s_name);
    typeStart(l);
    s_phase = PROMPT;
    s_quiet = 0;
    OSD::notify((std::string(" ") + l + " ").c_str(), LEVEL_INFO, 2000);
}

// XROM starts the DOS ROM, EXT hands it a command. BOOT is CP/M's, on the 128K only.
static void diskArm() {
    launchAbort();
    typeStart("XROM");
    s_phase = DISK_XROM;
    s_quiet = 0;
}

static constexpr uint32_t DISK_SCRATCH = 1, DISK_TAG = 0x4C444B31;     // shares the P3BT / SAMB register

bool launchDisk(const std::string& path) {
    DiskSlots::slotMount(IFACE_LYNX, 0, path);
    if (!LynxFdc::mounted(0)) return false;
    Config::ram_file = NO_RAM_FILE;
    Config::last_ram_file = NO_RAM_FILE;
    const RomsetIdx want = Config::arch == A_LYNX ? Config::romSet : Config::romSetLynx;
    const RomsetIdx rs = want == R_LYNX48 || LynxFdc::isCpm(0) ? R_LYNX128 : want;
    const bool sw = Config::arch != A_LYNX || Config::romSet != rs;
    Config::lxKeepTmp = sw;                     // a switch may reboot: every save until then keeps a /tmp path
    if (sw) {
        // The mount above was made on another machine: a save there would not take it from the drives.
        Config::save();
        watchdog_hw->scratch[DISK_SCRATCH] = DISK_TAG;
        MachineSwitch::commit(A_LYNX, rs);      // resets, or reboots and never returns
        watchdog_hw->scratch[DISK_SCRATCH] = 0;
        Config::lxKeepTmp = false;
    } else {
        Config::save();
        ESPectrum::resetForLoad();
    }
    diskArm();
    return true;
}

void launchResume() {
    Config::lxKeepTmp = false;
    if (watchdog_hw->scratch[DISK_SCRATCH] != DISK_TAG) return;
    watchdog_hw->scratch[DISK_SCRATCH] = 0;
    if (board_soft_boot() && LynxFdc::mounted(0)) diskArm();
}

void frameEnd(uint32_t keyReads, bool motorOn) {
    s_frameT += CPU::statesInFrame;
    s_motorOn = motorOn;
    if (s_rec) {
        if (motorOn && s_wrote) s_recIdle = 0;
        else if (++s_recIdle >= 100) recClose();
    }
    if (!motorOn) s_recFail = false;
    s_wrote = false;

    if (s_phase == IDLE) return;
    // BASIC waiting for a key scans the whole matrix again and again.
    if (keyReads >= 10 && !motorOn) { if (s_quiet < 255) s_quiet++; } else s_quiet = 0;
    switch (s_phase) {
    case PROMPT:     if (s_quiet >= 15) { s_phase = TYPE; s_motorRan = false; } break;
    case TYPE:       if (typeTick()) { s_phase = WAIT_ON; s_wait = 0; } break;
    case WAIT_ON:    if (s_motorRan) s_phase = WAIT_OFF; else if (++s_wait == 250) s_phase = IDLE; break;
    case WAIT_OFF:
        if (motorOn) break;
        if (s_type != 'B' || s_autorun) { s_phase = IDLE; break; }
        s_phase = PROMPT_RUN;
        s_quiet = 0;
        break;
    case PROMPT_RUN:
        if (motorOn) s_phase = WAIT_OFF;
        else if (s_quiet >= 25) { typeStart("RUN"); s_phase = TYPE_RUN; }
        break;
    case TYPE_RUN:   if (typeTick()) s_phase = IDLE; break;
    case DISK_XROM:  if (s_quiet >= 15) s_phase = DISK_XROM_TYPE; break;
    case DISK_XROM_TYPE: if (typeTick()) { s_phase = DISK_CMD; s_quiet = 0; } break;
    case DISK_CMD:
        if (s_quiet < 25) break;
        typeStart(LynxFdc::isCpm(0) ? "EXT BOOT" : "EXT DIR");
        s_phase = TYPE_RUN;
        break;
    default: break;
    }
}

#if HOST_BUILD
void hostPoll() {
    static const char* e = getenv("PICOSPECCY_LYNX_TAPE");
    static uint32_t n = 0;
    if (!e || ++n != strtoul(e, nullptr, 10)) return;
    const char* c = strchr(e, ':') + 1;
    const char* next = strchr(c, ';');
    const std::string p = next ? std::string(c, next - c) : std::string(c);
    e = next ? next + 1 : nullptr;
    if (FileUtils::getLCaseExt(p) == "ldf") { launchDisk(p); return; }
    const size_t slash = p.rfind('/');
    FileUtils::TAP_Path = p.substr(0, slash + 1);
    Tape::LoadTape("R" + p.substr(slash + 1));
    launch();
}
#endif

} // namespace LynxTape

#endif // LYNX_ROM
