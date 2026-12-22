// pico-speccy — a Camputers Lynx tape in a .tzx, turned into the bytes of a Lynx .tap
// (LynxTape.h), so that it gets the typed LOAD, fast load and the guest's own TAPE speed.
// FLASH code; the state is on the heap for the time of the conversion only.
//
// The known .tzx (RetroConvert) are one block 15 at 316 T a sample, recorded at TAPE 5: a 0
// is 1 low + 2 high samples, a 1 is 3 + 4. The speed is taken from the leader, not assumed,
// and a bit is told by one of its halves: which half comes first then does not matter.
// Anything that is not wholly ROM format is refused; the caller plays its pulses instead.

#include "LynxTape.h"
#include "speccy/core/ArchRom.h"

#if LYNX_ROM

#include <stdlib.h>
#include <string.h>

#include "app/Debug.h"
#include "app/TryAlloc.h"

namespace LynxTape {

static const char TMP_TAP[] = "/tmp/lynxtzx.tmp";

namespace {

static constexpr uint32_t STRAY_MAX = 256;     // runs outside the parts: clicks, not another format

struct Conv {
    FIL      in, out;
    uint8_t  ib[256], ob[256];
    uint32_t ibAt, ibN, pos, size;              // the input window and the read position
    uint32_t on, total;                         // bytes in ob, bytes written in all
    bool     bad;                               // short file, failed write, not Lynx data

    // the signal
    uint8_t  pick;                              // the level whose runs are the bits
    uint8_t  level;                             // of the run being collected
    uint32_t run;                               // its length, T
    uint32_t other;                             // the run before it
    // the bits
    enum { LEADER, SYNC, DATA } st;
    uint32_t cycles, zero16, other16;           // leader: like runs so far, mean of both halves x 16
    uint32_t stray;                             // runs that belong to nothing
    uint32_t got, len;                          // of the part; len 0 = not known yet
    uint8_t  acc, bits, type, h[5];
    int      parts;

    // ---- input ----
    uint8_t u8() {
        if (pos >= size) { bad = true; return 0; }
        if (pos < ibAt || pos >= ibAt + ibN) {
            UINT n = 0;
            ibAt = pos;
            if (f_lseek(&in, pos) != FR_OK || f_read(&in, ib, sizeof(ib), &n) != FR_OK || !n) { ibN = 0; bad = true; return 0; }
            ibN = n;
        }
        return ib[pos++ - ibAt];
    }
    uint32_t le(int n) {
        uint32_t v = 0;
        for (int i = 0; i < n; i++) v |= (uint32_t)u8() << (8 * i);
        return v;
    }

    // ---- output ----
    void flush() {
        UINT put = 0;
        if (on && (f_write(&out, ob, on, &put) != FR_OK || put != on)) bad = true;
        on = 0;
    }
    void put(uint8_t b) {
        ob[on++] = b;
        total++;
        if (on == sizeof(ob)) flush();
    }

    // ---- bits to parts ----
    void leader() { st = LEADER; cycles = 0; }

    void byte(uint8_t b) {
        if (!got) {
            if (b != '"' && b != 'A' && b != 'B' && b != 'M') { bad = true; return; }
            type = b;
            len = 0;
        }
        if (got < 5) h[got] = b;
        got++;
        put(b);
        if (type == '"') { if (got > 1 && b == '"') len = got; else if (got > 33) bad = true; }
        else if (type == 'A') { if (got == 5) len = 5u + (h[3] | h[4] << 8) + 12u; }
        else if (got == 3) len = 3u + (h[1] | h[2] << 8) + (type == 'B' ? 3u : 7u);
        if (len && got >= len) { parts++; leader(); }
    }

    // Silence or the end of the tape. Dumps often lack the last byte of a part.
    void gap() {
        if (st == DATA) {
            if (!len || len - got > 8) { bad = true; return; }
            while (st == DATA) byte(0);
        }
        leader();
    }

    void bit(uint32_t t) {
        const uint32_t z = zero16 / 16;
        if (st == LEADER) {
            // Any 64 like runs are a leader, their mean the length of a 0. Within 1.4 of it:
            // at 1.5 a mix of 0s and 1s (1 : 2) passes, with the mean between them.
            if (cycles && (t * 7 < z * 5 || t * 5 > z * 7)) { stray += cycles; cycles = 0; if (stray >= STRAY_MAX) bad = true; }
            if (!cycles) { zero16 = t * 16; other16 = other * 16; }
            else { zero16 += t - z; other16 += other - other16 / 16; }
            if (++cycles == 64) { st = SYNC; acc = 0; }
            return;
        }
        uint8_t b = t * 2 >= z * 3;             // a 1 is 2 to 4 zeros long
        if (t >= z * 8) {
            // The last bit may run into the silence: the half before it tells.
            if (st != DATA || bits != 7) { gap(); return; }
            b = other * 2 >= other16 / 16 * 3;
        }
        acc = (uint8_t)(acc << 1 | b);
        if (st == SYNC) {
            if (acc == 0xA5) { st = DATA; bits = 0; got = 0; len = 0; }
            else if (acc & 0x80) { stray += 8; leader(); }     // eight bits since the first 1
            return;
        }
        if (++bits == 8) { bits = 0; byte(acc); }
        if (t >= z * 8 && !bad) gap();
    }

    // ---- pulses to runs ----
    void endRun() {
        if (!run) return;
        if (level == pick) bit(run);
        other = run;
        run = 0;
    }
    void add(uint8_t lv, uint32_t t) {
        if (!t) return;
        if (lv != level) { endRun(); level = lv; }
        run += t;
        if (run > 100000000u) run = 100000000u;
    }
    void pause(uint32_t ms) { if (ms) { add(level ^ 1, 3500); if (level) add(0, 1); add(0, ms * 3500); } }

    void data(uint32_t z, uint32_t o, uint32_t last, uint32_t ms, uint32_t n) {
        while (n-- && !bad) {
            const uint8_t b = u8();
            for (int k = 7, stop = n || !last || last > 8 ? 0 : 8 - (int)last; k >= stop; k--) {
                const uint32_t t = b >> k & 1 ? o : z;
                add(level ^ 1, t);
                add(level ^ 1, t);
            }
        }
        pause(ms);
    }

    // The whole file with one choice of `pick`. False = not a Lynx tape, or not only that.
    bool pass(uint8_t which) {
        pick = which;
        pos = 10;
        on = total = stray = 0;
        bad = false;
        level = 0; run = other = 0;
        parts = 0;
        leader();
        uint32_t loopAt = 0, loops = 0;
        while (pos < size && !bad) {
            const uint8_t id = u8();
            switch (id) {
            case 0x10: {
                const uint32_t ms = le(2), n = le(2);
                for (int i = 0; i < 3223; i++) add(level ^ 1, 2168);
                add(level ^ 1, 667); add(level ^ 1, 735);
                data(855, 1710, 8, ms, n);
                break;
            }
            case 0x11: {
                const uint32_t pilot = le(2), s1 = le(2), s2 = le(2), z = le(2), o = le(2);
                uint32_t cnt = le(2);
                const uint32_t last = u8(), ms = le(2), n = le(3);
                while (cnt--) add(level ^ 1, pilot);
                add(level ^ 1, s1); add(level ^ 1, s2);
                data(z, o, last, ms, n);
                break;
            }
            case 0x12: {
                const uint32_t t = le(2);
                for (uint32_t n = le(2); n; n--) add(level ^ 1, t);
                break;
            }
            case 0x13:
                for (uint32_t n = u8(); n && !bad; n--) { const uint32_t t = le(2); add(level ^ 1, t); }
                break;
            case 0x14: {
                const uint32_t z = le(2), o = le(2), last = u8(), ms = le(2), n = le(3);
                data(z, o, last, ms, n);
                break;
            }
            case 0x15: {
                const uint32_t t = le(2), ms = le(2), last = u8();
                for (uint32_t n = le(3); n && !bad; n--) {
                    const uint8_t b = u8();
                    for (int k = 7, stop = n > 1 || !last || last > 8 ? 0 : 8 - (int)last; k >= stop; k--) add(b >> k & 1, t);
                }
                pause(ms);
                break;
            }
            case 0x18: {                        // CSW: plain RLE only
                const uint32_t end = le(4) + pos;
                const uint32_t ms = le(2), rate = le(3), rle = u8();
                le(4);
                if (rle != 1 || !rate) return false;
                while (pos < end && !bad) {
                    uint32_t n = u8();
                    if (!n) n = le(4);
                    add(level ^ 1, (uint32_t)((uint64_t)n * 3500000u / rate));
                }
                pause(ms);
                break;
            }
            case 0x20: pause(le(2)); break;     // 0 = stop the tape: the motor does that
            case 0x21: case 0x30: pos += u8(); break;
            case 0x22: break;
            case 0x24: loops = le(2); loopAt = pos; break;
            case 0x25: if (loops > 1) { loops--; pos = loopAt; } break;
            case 0x2A: le(4); break;
            case 0x2B: le(4); endRun(); level = u8() ? 0 : 1; break;    // the next pulse is the other one
            case 0x31: u8(); pos += u8(); break;
            case 0x32: pos += le(2); break;
            case 0x33: pos += 3 * u8(); break;
            case 0x35: { pos += 16; const uint32_t n = le(4); if (n > size) bad = true; else pos += n; break; }
            case 0x5A: pos += 9; break;
            default: return false;              // 19 and the jumps: as pulses
            }
        }
        if (bad) return false;
        endRun();
        gap();
        flush();
        return !bad && parts > 0 && stray + cycles < STRAY_MAX;
    }
};

} // namespace

const char* fromTzx(const std::string& path) {
    Conv* c = (Conv*)tryCalloc(sizeof(Conv));
    if (!c) return nullptr;
    bool ok = false;
    if (f_open(&c->in, path.c_str(), FA_READ) == FR_OK) {
        c->size = f_size(&c->in);
        UINT n = 0;
        if (f_read(&c->in, c->ib, 10, &n) == FR_OK && n == 10 && !memcmp(c->ib, "ZXTape!\x1a", 8)) {
            f_mkdir("/tmp");
            for (uint8_t lv = 0; lv < 2 && !ok; lv++) {
                if (f_open(&c->out, TMP_TAP, FA_READ | FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) break;
                ok = c->pass(lv) && covers(c->out);
                if (f_close(&c->out) != FR_OK) ok = false;
            }
        }
        f_close(&c->in);
    }
    Debug::log("[LYNXTZX] %s: %s, %d part(s), %u bytes, stray %u", path.c_str(), ok ? "Lynx tape" : "played as pulses",
               c->parts, (unsigned)c->total, (unsigned)c->stray);
    free(c);
    if (!ok) close();
    return ok ? TMP_TAP : nullptr;
}

} // namespace LynxTape

#endif // LYNX_ROM
