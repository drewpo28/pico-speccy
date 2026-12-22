// pico-speccy — Camputers Lynx disk interface. See LynxFdc.h. FLASH code.

#include "LynxFdc.h"
#include "speccy/core/ArchRom.h"

#if LYNX_ROM

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/Buffer.h"
#include "app/Debug.h"
#include "app/SnapPack.h"
#include "fs/FileUtils.h"

namespace LynxFdc {

// ---------------------------------------------------------------------------
// Drives

static constexpr uint8_t SPT = 10;

struct Drive {
    FIL*        f = nullptr;
    std::string name;
    bool        wp = false, ro = false;        // ro: the file itself is read-only
    bool        unsynced = false;
    uint8_t     tracks = 0, sides = 0;
    uint8_t     head = 0;                      // the track it stands on
};
static Drive    s_drv[DRIVES];
static uint8_t* s_buf = nullptr;               // the sector in transfer, from the first mount on

static uint8_t  s_ctl = 0;                     // port 58
static inline uint8_t side() { return (s_ctl >> 2) & 1; }
static Drive* cur() {                          // the selected drive, if it is ready
    const uint8_t n = s_ctl & 3;
    return !(s_ctl & 8) && n < DRIVES && s_drv[n].f ? &s_drv[n] : nullptr;
}

static bool geometry(uint32_t size, uint8_t& tracks, uint8_t& sides) {
    if (size == 40u * SPT * 512) { tracks = 40; sides = 1; return true; }
    if (size == 160u * SPT * 512) { tracks = 80; sides = 2; return true; }
    return false;
}

void eject(uint8_t d) {
    if (d >= DRIVES) return;
    Drive& dr = s_drv[d];
    if (dr.f) fclose2(dr.f);
    dr.f = nullptr;
    dr.name.clear();
    dr.unsynced = false;
}

bool mount(uint8_t d, const std::string& path) {
    if (d >= DRIVES) return false;
    eject(d);
    if (!s_buf && !(s_buf = (uint8_t*)Buffer::pcold(512))) return false;
    Drive& dr = s_drv[d];
    dr.ro = false;
    FIL* f = fopen2(path.c_str(), FA_READ | FA_WRITE);
    if (!f) { f = fopen2(path.c_str(), FA_READ); dr.ro = true; }
    if (!f) return false;
    if (!geometry((uint32_t)f_size(f), dr.tracks, dr.sides)) {
        Debug::log("[LYNXFDC] %s: %u bytes is not an .ldf", path.c_str(), (unsigned)f_size(f));
        fclose2(f);
        return false;
    }
    dr.f = f;
    dr.name = path;
    Debug::log("[LYNXFDC] drive %u: %s, %u x %u%s", (unsigned)d, path.c_str(), dr.tracks, dr.sides, dr.ro ? ", read-only" : "");
    return true;
}

bool mounted(uint8_t d) { return d < DRIVES && s_drv[d].f; }
bool anyMounted() { return mounted(0) || mounted(1); }
const std::string& fname(uint8_t d) { static const std::string e; return d < DRIVES ? s_drv[d].name : e; }
void setWriteProtect(uint8_t d, bool wp) { if (d < DRIVES) s_drv[d].wp = wp; }

bool isCpm(uint8_t d) {
    uint8_t h[3];
    UINT got = 0;
    return mounted(d) && f_lseek(s_drv[d].f, 0) == FR_OK && f_read(s_drv[d].f, h, 3, &got) == FR_OK && got == 3 &&
           h[0] == 0 && h[1] == 0 && h[2] == 0x18;
}

// ---------------------------------------------------------------------------
// FD1793

enum : uint8_t { BUSY = 0x01, DRQ = 0x02, LOST = 0x04, RNF = 0x10, FAULT = 0x20, PROT = 0x40, NOTREADY = 0x80 };
enum Xfer : uint8_t { NONE, READ, WRITE, ADDR, TRACK };

static uint8_t  s_cmd = 0, s_status = 0, s_track = 0, s_sector = 1, s_data = 0;
static bool     s_typeI = true, s_stepIn = true;
static Xfer     s_xfer = NONE;
static uint16_t s_pos = 0;                     // byte in the transfer
static uint8_t  s_idSec = 0;                   // READ ADDRESS: the last ID passed
static uint8_t  s_idle = 0;                    // frames since the guest touched the data phase
static uint8_t  s_act = 0, s_syncIn = 0, s_frames = 0;
static bool     s_wrote = false;

// WRITE TRACK: the stream is searched for ID fields and their data.
enum : uint8_t { WT_GAP, WT_ID, WT_DATA };
static uint8_t  s_wtSt = WT_GAP, s_wtPrev = 0, s_id[4];
static uint16_t s_wtN = 0;
static constexpr uint16_t TRACK_BYTES = 6250;  // 250 kbit/s, 300 rpm

static void done(uint8_t err) {
    s_xfer = NONE;
    s_status = err;
}

static bool seekSector(Drive& d, uint8_t sec) {
    const uint32_t lba = ((uint32_t)d.head * d.sides + side()) * SPT + sec - 1;
    return f_lseek(d.f, lba * 512) == FR_OK;
}

static bool exists(const Drive& d, uint8_t sec) {
    return d.head < d.tracks && side() < d.sides && sec >= 1 && sec <= SPT;
}

static bool putSector(Drive& d, uint8_t sec) {
    UINT put = 0;
    if (!seekSector(d, sec) || f_write(d.f, s_buf, 512, &put) != FR_OK || put != 512) return false;
    d.unsynced = true;
    s_syncIn = 50;
    return true;
}

static void sectorStart() {                    // READ / WRITE SECTOR, each sector of a run
    Drive* d = cur();
    if (!d) { done(NOTREADY); return; }
    if (s_track != d->head || !exists(*d, s_sector)) { done(RNF); return; }
    s_pos = 0;
    if (!(s_cmd & 0x20)) {
        UINT got = 0;
        if (!seekSector(*d, s_sector) || f_read(d->f, s_buf, 512, &got) != FR_OK || got != 512) { done(RNF); return; }
        s_xfer = READ;
    } else s_xfer = WRITE;
    s_status = BUSY | DRQ;
}

static void sectorEnd() {
    if (s_cmd & 0x10) { s_sector++; sectorStart(); }     // until there is no such sector
    else done(0);
}

static void command(uint8_t v) {
    if ((v & 0xF0) == 0xD0) {                  // FORCE INTERRUPT
        if (s_xfer == NONE) s_typeI = true;    // idle: the status turns into a type I one
        done(s_xfer == NONE ? 0 : s_status & ~(BUSY | DRQ));
        return;
    }
    if (s_status & BUSY) return;
#if HOST_BUILD
    static const bool lg = getenv("PICOSPECCY_LYNXFDC") != nullptr;
    if (lg) fprintf(stderr, "[LYNXFDC] cmd %02X trk %u sec %u data %u ctl %02X\n", v, s_track, s_sector, s_data, s_ctl);
#endif
    s_cmd = v;
    s_act = 8;
    s_idle = 0;
    Drive* d = cur();
    s_typeI = !(v & 0x80);
    if (s_typeI) {
        s_status = 0;
        // The drive steps whether it is ready or not; an empty one keeps its head too.
        Drive* w = (s_ctl & 3) < DRIVES ? &s_drv[s_ctl & 3] : nullptr;
        const auto step = [&](int n) {
            if (!w) return;
            n += w->head;
            // FORMAT tells a 40-track drive from an 80 one by the steps it takes back to track 0.
            const int last = w->tracks == 40 ? 41 : 83;
            w->head = (uint8_t)(n < 0 ? 0 : n > last ? last : n);
        };
        if (!(v & 0xF0)) { step(-255); s_track = 0; }                    // RESTORE
        else if (!(v & 0xE0)) { step((int)s_data - s_track); s_track = s_data; }   // SEEK
        else {
            if (v & 0x40) s_stepIn = !(v & 0x20);
            step(s_stepIn ? 1 : -1);
            if (v & 0x10) s_track += s_stepIn ? 1 : -1;
        }
        if ((v & 0x04) && d && (s_track != d->head || !exists(*d, 1))) s_status = RNF;
        return;
    }
    if (!d) { done(NOTREADY); return; }
    const bool wr = (v & 0xE0) == 0xA0 || (v & 0xF0) == 0xF0;
    if (wr) {
        s_wrote = true;
        if (d->wp || d->ro) { done(PROT); return; }
    }
    if (!(v & 0x40)) { sectorStart(); return; }
    s_pos = 0;
    if ((v & 0xF0) == 0xC0) {                  // READ ADDRESS
        if (!exists(*d, 1)) { done(RNF); return; }
        s_idSec = s_idSec % SPT + 1;
        s_xfer = ADDR;
    } else if ((v & 0xF0) == 0xF0) {
        s_wtSt = WT_GAP; s_wtPrev = 0;
        s_xfer = TRACK;
    } else { done(RNF); return; }              // READ TRACK: an .ldf has no gaps to read
    s_status = BUSY | DRQ;
}

static uint16_t crc16(const uint8_t* p, int n, uint16_t c) {
    while (n--) {
        c ^= (uint16_t)(*p++ << 8);
        for (int b = 0; b < 8; b++) c = (uint16_t)(c & 0x8000 ? c << 1 ^ 0x1021 : c << 1);
    }
    return c;
}

static uint8_t readData() {
    s_idle = 0;
    if (s_xfer == READ) {
        s_data = s_buf[s_pos];
        if (++s_pos == 512) sectorEnd();
    } else if (s_xfer == ADDR) {
        Drive* d = cur();
        const uint8_t id[4] = {d ? d->head : s_track, side(), s_idSec, 2};
        const uint16_t c = crc16(id, 4, 0xB230);      // the CRC of A1 A1 A1 FE
        s_data = s_pos < 4 ? id[s_pos] : s_pos == 4 ? (uint8_t)(c >> 8) : (uint8_t)c;
        if (!s_pos) s_sector = id[0];
        if (++s_pos == 6) done(0);
    }
    return s_data;
}

static void trackByte(Drive& d, uint8_t v) {
    switch (s_wtSt) {
    case WT_GAP:
        if (s_wtPrev == 0xF5 && v == 0xFE) { s_wtSt = WT_ID; s_wtN = 0; }
        else if (s_wtPrev == 0xF5 && (v == 0xFB || v == 0xF8)) { s_wtSt = WT_DATA; s_wtN = 0; }
        break;
    case WT_ID:
        s_id[s_wtN] = v;
        if (++s_wtN == 4) s_wtSt = WT_GAP;
        break;
    default:
        s_buf[s_wtN] = v;
        if (++s_wtN < 512) break;
        s_wtSt = WT_GAP;
        if (s_id[0] == d.head && s_id[1] == side() && s_id[3] == 2 && exists(d, s_id[2]) && !putSector(d, s_id[2]))
            done(FAULT);
        break;
    }
    s_wtPrev = v;
    s_pos += v == 0xF7 ? 2 : 1;                // F7 writes both CRC bytes
    if (s_xfer == TRACK && s_pos >= TRACK_BYTES) done(0);
}

static void writeData(uint8_t v) {
    s_data = v;
    s_idle = 0;
    Drive* d = cur();
    if (s_xfer == WRITE) {
        s_buf[s_pos] = v;
        if (++s_pos < 512) return;
        if (!d || !putSector(*d, s_sector)) done(FAULT);
        else sectorEnd();
    } else if (s_xfer == TRACK) {
        if (d) trackByte(*d, v); else done(FAULT);
    }
}

static uint8_t status() {
    const Drive* d = cur();
    uint8_t st = s_status;
    if (!d) st |= NOTREADY;
    if (s_typeI) {
        const Drive& w = s_drv[(s_ctl & 3) < DRIVES ? s_ctl & 3 : 0];
        if ((s_ctl & 3) < DRIVES && !w.head) st |= 0x04;
        if (d) {
            st |= 0x20;                                       // the head is down
            if (d->wp || d->ro) st |= 0x40;
            if (s_frames % 10 == 0) st |= 0x02;               // index: once in 200 ms
        }
    }
    return st;
}

uint8_t in(uint8_t reg) {
    if (s_ctl & 8) return 0xFF;                // the board holds the chip with the motor
    switch (reg & 3) {
    case 0:  return status();
    case 1:  return s_track;
    case 2:  return s_sector;
    default: return readData();
    }
}

void out(uint8_t reg, uint8_t v) {
    switch (reg & 3) {
    case 0:  command(v); break;
    case 1:  s_track = v; break;
    case 2:  s_sector = v; break;
    default: writeData(v); break;
    }
}

void control(uint8_t v) { s_ctl = v; }

void reset() {
    s_ctl = 0;
    s_cmd = s_status = s_track = s_data = 0;
    s_sector = 1;
    s_typeI = s_stepIn = true;
    s_xfer = NONE;
    for (Drive& d : s_drv) d.head = 0;
}

void sync() {
    for (Drive& d : s_drv) if (d.f && d.unsynced) { f_sync(d.f); d.unsynced = false; }
    s_syncIn = 0;
}

void frameEnd() {
    s_frames++;
    if (s_act && !--s_act) s_wrote = false;
    if (s_xfer != NONE && ++s_idle > 10) {
        s_status &= ~DRQ;
        done(s_status & ~BUSY | LOST);
    }
    if (s_syncIn && !--s_syncIn) sync();
}

bool active() { return s_act || s_xfer != NONE; }
bool wroteRecently() { return s_wrote; }

// ---------------------------------------------------------------------------

// .pss: the chip, the heads and the sector in transfer; the image is the file's.
uint32_t snapSave(uint8_t* out) {
    SnapOut o(out);
    o.u8(1);
    o.u8(s_ctl); o.u8(s_cmd); o.u8(s_status); o.u8(s_track); o.u8(s_sector); o.u8(s_data);
    o.u8((uint8_t)(s_typeI | s_stepIn << 1)); o.u8(s_xfer); o.u16(s_pos); o.u8(s_idSec);
    o.u8(s_wtSt); o.u8(s_wtPrev); o.raw(s_id, 4); o.u16(s_wtN);
    for (Drive& d : s_drv) o.u8(d.head);
    if (s_xfer != NONE && s_buf) o.raw(s_buf, 512);
    return o.n;
}

bool snapLoad(const uint8_t* in, uint32_t n) {
    SnapIn i(in, n);
    reset();
    if (i.u8() < 1) return false;
    s_ctl = i.u8(); s_cmd = i.u8(); s_status = i.u8(); s_track = i.u8(); s_sector = i.u8(); s_data = i.u8();
    const uint8_t fl = i.u8();
    s_typeI = fl & 1; s_stepIn = fl & 2;
    const uint8_t x = i.u8();
    s_pos = i.u16(); s_idSec = i.u8();
    s_wtSt = i.u8(); s_wtPrev = i.u8(); i.raw(s_id, 4); s_wtN = i.u16();
    for (Drive& d : s_drv) d.head = i.u8();
    if (!i.ok || x > TRACK || s_wtSt > WT_DATA || (s_wtSt == WT_DATA && s_wtN >= 512) || (s_wtSt == WT_ID && s_wtN >= 4) ||
        ((x == READ || x == WRITE) && s_pos >= 512) || (x == ADDR && s_pos >= 6)) { reset(); return false; }
    if (x != NONE) {
        if (!s_buf) { done(LOST); return true; }           // the disk is gone
        i.raw(s_buf, 512);
        if (!i.ok) { reset(); return false; }
        s_xfer = (Xfer)x;
    }
    return true;
}

// ---------------------------------------------------------------------------

// A 40-track single-sided disk as EXT FORMAT leaves it (compared with the DOS ROM's own):
// the header with a random id, the bitmaps, four system files of 12 blocks, an empty directory.
bool createEmpty(const std::string& path) {
    static const char sign[] = "Lynx disks, Copyright Intelligent Software";
    static const uint8_t head[13] = {1, 0, 0, 0, 0, 0x81, 0, 0x1B, 4, 0, 0, 0, 0x20};
    struct File { uint8_t attr, len, block, blocks; };
    static const File files[] = {{0x00, 2, 0, 2}, {0x00, 0, 0, 0}, {0x00, 2, 2, 2}, {0x00, 4, 4, 4}, {0x80, 4, 8, 4}, {0x00, 0, 0, 0}};
    FIL* f = fopen2(path.c_str(), FA_WRITE | FA_CREATE_ALWAYS);
    if (!f) return false;
    uint8_t sec[512];
    bool ok = true;
    for (int s = 0; ok && s < 40 * SPT; s++) {
        memset(sec, s < 6 ? 0 : 0xE5, sizeof(sec));
        if (s == 0) {
            memcpy(sec, head, sizeof(head));
            sec[13] = 3;                                   // 0x320 blocks of 256
            const uint32_t id = time_us_32() * 2654435761u;
            memcpy(sec + 16, &id, 4);
            memcpy(sec + 20, sign, sizeof(sign));
        } else if (s == 1) {
            sec[0] = 0xFF; sec[1] = 0x0F;                  // blocks 0..11 are taken
        } else if (s == 2 || s == 3) {                     // 32-byte file entries, block numbers from +16
            for (int e = 0; e < 16; e++) {
                uint8_t* p = sec + e * 32;
                const int n = (s - 2) * 16 + e;
                const File fl = n < 6 ? files[n] : File{0, 0, 0, 0};
                p[0] = n < 6 ? 0xFF : 0;
                p[1] = fl.attr;
                p[9] = fl.len;
                memset(p + 16, 0xFF, 16);
                for (int b = 0; b < fl.blocks; b++) {
                    memset(p + 16 + b * 4, 0, 4);
                    p[16 + b * 4] = (uint8_t)(fl.block + b);
                }
            }
        } else if (s == 4) {
            memset(sec, ' ', 28);
            sec[0] = '.';
            sec[30] = 4;
        }
        UINT put = 0;
        ok = f_write(f, sec, 512, &put) == FR_OK && put == 512;
    }
    fclose2(f);
    if (!ok) f_unlink(path.c_str());
    return ok;
}

} // namespace LynxFdc

#endif // LYNX_ROM
