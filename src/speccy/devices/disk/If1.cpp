// pico-speccy — ZX Interface 1 + Microdrives (see If1.h for the model and its source).
// Flash code except m1Late, which the Z80 loops reach.

#include "If1.h"

#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/Config.h"
#include "app/Debug.h"
#include "app/ESPectrum.h"
#include "app/MachineSwitch.h"
#include "app/SnapPack.h"
#include "app/TryAlloc.h"
#include "fs/FileUtils.h"
#include "speccy/core/MemESP.h"
#include "speccy/devices/Multiface.h"
#include "speccy/devices/disk/DiskSlots.h"
#include "speccy/devices/disk/MB02.h"
#include "speccy/devices/disk/Opus.h"
#include "speccy/devices/disk/PlusD.h"
#include "speccy/devices/storage/DivMMC.h"
#include "speccy/machines/If2.h"
#include "speccy/roms/if1.h"

#define IF1_HOT __attribute__((noinline)) __not_in_flash("if1")

namespace If1 {

bool enabled = false;
bool paged   = false;

static constexpr uint16_t SEC = 543, HEAD = 15, REC = SEC - HEAD;
static constexpr uint16_t PREAMBLE = 12;        // 10 x 00, 2 x FF: written, never stored
static constexpr uint8_t  GAP_READS = 15, SYNC_READS = 15;
static constexpr uint8_t  IDLE_FRAMES = 25;     // dirty sector to the card after this

struct Drive {
    FIL*        f;
    std::string name;
    uint8_t     sectors;
    bool        hasFlag, wp;                    // the file's last byte: present / set
    bool        dirty, unsynced;
    int16_t     cur;                            // the sector in buf, -1 = none
    uint8_t     sector;                         // the head: sector and offset in it
    uint16_t    off;
    uint16_t    done;                           // bytes passed in this block
    uint16_t    len;                            // its length: HEAD or REC
    uint8_t     gap, sync, last;
    uint8_t     buf[SEC];
};

static Drive*   s_drv[DRIVES] = {};             // allocated while a cartridge is in
static uint8_t  s_motor  = 0;                   // the 8-drive shift register, bit 0 = drive 1
static uint8_t  s_clk    = 0, s_data = 0, s_net = 0;
static uint8_t  s_idle   = 0, s_wrote = 0;
static uint8_t  s_shown  = 0;                   // the drive of the F8 line: the last one that moved data
static const std::string s_none;

// ---------------------------------------------------------------------------
// Page 0

static IF1_HOT void pageIn() {
    if (If2::romcs) return;                     // a cartridge in the Interface 2 disables our ROM
    paged = true;
    MemESP::page0_lo = const_cast<uint8_t*>(gb_rom_if1);
    MemESP::page0_hi = const_cast<uint8_t*>(gb_rom_if1);
    MemESP::divmmc_lo_rom   = true;
    MemESP::divmmc_lo_dirty = nullptr;
    MemESP::divmmc_hi_dirty = nullptr;
    MemESP::mb02_write_gate = false;            // ROM in the upper half too
    MemESP::mb02_page_dirty = nullptr;
    MemESP::divmmc_mapped   = true;
}

static IF1_HOT void pageOut() {
    paged = false;
    MemESP::divmmc_mapped = false;
}

IF1_HOT void m1Late(uint16_t pc) {
    if (pc == 0x0700) { if (paged) pageOut(); }
    else if (!paged && (pc == 0x0008 || pc == 0x1708)) pageIn();
}

void remap() { if (paged) pageIn(); }

// ---------------------------------------------------------------------------
// The tape

static void flush(Drive& d) {
    if (!d.dirty) return;
    d.dirty = false;
    UINT bw = 0;
    if (f_lseek(d.f, (FSIZE_t)d.cur * SEC) != FR_OK || f_write(d.f, d.buf, SEC, &bw) != FR_OK || bw != SEC)
        Debug::log("[IF1] write error, sector %d of %s", (int)d.cur, d.name.c_str());
    d.unsynced = true;
}

static void load(Drive& d) {
    if (d.cur == d.sector) return;
    flush(d);
    UINT br = 0;
    if (f_lseek(d.f, (FSIZE_t)d.sector * SEC) != FR_OK || f_read(d.f, d.buf, SEC, &br) != FR_OK || br != SEC)
        memset(d.buf, 0xFF, SEC);               // unreadable: the ROM's checksums refuse it
    d.cur = d.sector;
}

static void commit(Drive& d) {
    flush(d);
    if (d.unsynced) { f_sync(d.f); d.unsynced = false; }
}

void sync() { for (Drive* d : s_drv) if (d) commit(*d); }

static inline void advance(Drive& d) {
    if (++d.off >= SEC) { d.off = 0; if (++d.sector >= d.sectors) d.sector = 0; }
}

// Every access to #EF / #F7 ends the block under the head: on to the next header or record.
static void restart() {
    for (Drive* p : s_drv) {
        if (!p) continue;
        Drive& d = *p;
        if (d.off && d.off < HEAD) d.off = HEAD;
        else if (d.off > HEAD) { d.off = 0; if (++d.sector >= d.sectors) d.sector = 0; }
        d.done = 0;
        d.len  = d.off ? REC : HEAD;
    }
}

// The drives with the motor on, as `d`.
#define FOR_RUNNING(d) \
    for (uint8_t m_ = s_motor, i_ = 0; m_; m_ >>= 1, i_++) \
        if (Drive* d = (m_ & 1) ? s_drv[i_] : nullptr)

static uint8_t dataIn() {
    uint8_t v = 0xFF;
    FOR_RUNNING(d) {
        s_shown = i_;                           // not at the motor: a stop walks the whole chain
        if (d->done < d->len) { load(*d); d->last = d->buf[d->off]; advance(*d); d->done++; }
        v &= d->last;                           // past the end: the latch keeps the last byte
    }
    s_idle = 0;
    return v;
}

static void dataOut(uint8_t v) {
    FOR_RUNNING(d) {
        s_shown = i_;
        if (d->done >= PREAMBLE && d->done < d->len + PREAMBLE) {
            if (!d->wp) { load(*d); d->buf[d->off] = v; d->dirty = true; }
            advance(*d);
        }
        if (d->done < 0xFFFF) d->done++;
    }
    s_idle = 0;
    s_wrote = 10;
}

static uint8_t statusIn() {
    uint8_t v = 0xFF & ~0x18;                   // DTR low: no RS232 device; never BUSY
    FOR_RUNNING(d) {
        if (d->gap) d->gap--;
        else {
            v &= ~0x06;
            if (d->sync) d->sync--;
            else { d->gap = GAP_READS; d->sync = SYNC_READS; }
        }
        if (d->wp) v &= ~0x01;
    }
    return v;
}

uint8_t portIn(uint8_t lo) {
    uint8_t v;
    if (lo == 0xE7) return dataIn();
    if (lo == 0xEF) v = statusIn();
    else            v = (uint8_t)(0x7E | s_net);    // #F7: our own network line, RS232 idle
    restart();
    return v;
}

void portOut(uint8_t lo, uint8_t v) {
    if (lo == 0xE7) { dataOut(v); return; }
    if (lo == 0xEF) {
        const uint8_t clk = (v >> 1) & 1;
        if (s_clk && !clk) {
            s_motor = (uint8_t)((s_motor << 1) | ((v & 1) ^ 1));
            if (!s_motor) sync();               // stopped: everything on the card
        }
        s_clk = clk;
        s_data = v & 1;
    } else if (!s_data) s_net = (v & 1) ^ 1;    // #F7 with COMMS DATA low = the network
    restart();
}

// ---------------------------------------------------------------------------
// Cartridges

bool mounted(uint8_t i) { return i < DRIVES && s_drv[i]; }
const std::string& fname(uint8_t i) { return mounted(i) ? s_drv[i]->name : s_none; }
bool writeProtected(uint8_t i) { return mounted(i) && s_drv[i]->wp; }

void eject(uint8_t i) {
    if (!mounted(i)) return;
    commit(*s_drv[i]);
    fclose2(s_drv[i]->f);
    s_drv[i]->~Drive();
    free(s_drv[i]);
    s_drv[i] = nullptr;
}

bool mount(uint8_t i, const std::string& path) {
    if (i >= DRIVES) return false;
    eject(i);
    for (uint8_t k = 0; k < DRIVES; k++)
        if (mounted(k) && s_drv[k]->name == path) eject(k);          // one file, one drive
    FIL* f = fopen2(path.c_str(), FA_READ | FA_WRITE);
    const bool ro = !f;
    if (!f) f = fopen2(path.c_str(), FA_READ);
    if (!f) return false;
    const FSIZE_t size = f_size(f);
    const uint32_t n = (uint32_t)(size / SEC), rest = (uint32_t)(size % SEC);
    if (n < 10 || n > 254 || rest > 1) {
        Debug::log("[IF1] %s: %u bytes is not a cartridge", path.c_str(), (unsigned)size);
        fclose2(f);
        return false;
    }
    void* mem = tryCalloc(sizeof(Drive));
    if (!mem) { fclose2(f); return false; }
    Drive* d = new (mem) Drive();
    d->f = f;
    d->name = path;
    d->sectors = (uint8_t)n;
    d->hasFlag = rest != 0;
    uint8_t flag = 0;
    UINT br;
    if (rest && f_lseek(f, size - 1) == FR_OK) f_read(f, &flag, 1, &br);
    d->wp = ro || flag != 0;
    d->cur = -1;
    d->len = HEAD;
    d->gap = GAP_READS; d->sync = SYNC_READS;
    d->last = 0xFF;
    s_drv[i] = d;
    Debug::log("[IF1] drive %u: %s, %u sectors%s", i + 1, path.c_str(), (unsigned)n, d->wp ? ", protected" : "");
    return true;
}

void toggleWP(uint8_t i) {
    if (!mounted(i)) return;
    Drive& d = *s_drv[i];
    commit(d);
    const uint8_t flag = d.wp ? 0 : 1;
    UINT bw = 0;
    if (f_lseek(d.f, (FSIZE_t)d.sectors * SEC) != FR_OK || f_write(d.f, &flag, 1, &bw) != FR_OK || bw != 1) return;
    f_sync(d.f);
    d.hasFlag = true;
    d.wp = flag != 0;
}

static uint8_t sum255(const uint8_t* p, uint32_t n) {
    uint32_t s = 0;
    while (n--) s += *p++;
    return (uint8_t)(s % 255);
}

// What FORMAT leaves on a perfect tape: 254 free sectors, numbered down.
bool createBlank(const std::string& path, const char* label) {
    FIL* f = fopen2(path.c_str(), FA_WRITE | FA_CREATE_NEW);
    if (!f) return false;
    uint8_t* b = (uint8_t*)tryCalloc(SEC);
    bool ok = b != nullptr;
    UINT bw;
    if (ok) {
        b[0] = 1;
        memset(b + 4, ' ', 10);
        for (int i = 0; i < 10 && label[i]; i++) b[4 + i] = (uint8_t)label[i];
        memset(b + 19, ' ', 10);
        b[29] = sum255(b + 15, 14);
    }
    for (int s = 254; ok && s > 0; s--) {
        b[1] = (uint8_t)s;
        b[14] = sum255(b, 14);
        ok = f_write(f, b, SEC, &bw) == FR_OK && bw == SEC;
    }
    const uint8_t flag = 0;
    ok = ok && f_write(f, &flag, 1, &bw) == FR_OK && bw == 1;
    free(b);
    fclose2(f);
    if (!ok) f_unlink(path.c_str());
    return ok;
}

// ---------------------------------------------------------------------------
// The interface

bool machineOk(uint8_t arch, uint8_t romset) { return Opus::machineOk(arch, romset); }

bool init() {
    const bool want = Config::if1 != 0 && machineOk(Config::arch, Config::romSet)
                      && !Config::esxdos && !Config::mb02 && !Config::plusd && !Config::opus;
    if (!want) {
        if (paged) pageOut();
        enabled = false;
        s_motor = 0;
        sync();
        return true;
    }
    if (!enabled) Debug::log("[IF1] on");
    enabled = true;
    return true;
}

void reset() {
    if (paged) pageOut();
    s_motor = 0;
    s_clk = s_data = s_net = 0;
    sync();
    for (Drive* d : s_drv)
        if (d) { d->gap = GAP_READS; d->sync = SYNC_READS; }
    restart();
}

void frameEnd() {
    if (s_wrote) s_wrote--;
    if (s_idle < IDLE_FRAMES && ++s_idle == IDLE_FRAMES) sync();
}

bool active() { return s_motor != 0; }
bool wroteRecently() { return s_wrote != 0; }

void statLine(char* out, unsigned len) {
    const Drive* d = s_drv[s_shown];
    snprintf(out, len, "MDV%u %-5sSEC:%03u/%03u    ", s_shown + 1, s_motor ? "RUN" : "STOP",
             d ? d->sector : 0, d ? d->sectors : 0);
}

bool launchCart(const char* path) {
    DiskSlots::slotMount(IFACE_MDV, 0, path);
    if (!mounted(0)) return false;
    if (enabled) return true;                   // a cartridge change
    Config::ram_file = NO_RAM_FILE;
    Config::last_ram_file = NO_RAM_FILE;
    Config::if1 = 1;                            // one disk interface at a time
    Config::opus = 0;
    Config::plusd = 0;
    Config::esxdos = 0;
    Config::mb02 = 0;
    Config::betadisk = false;
    Config::save();
    Opus::init();
    PlusD::init();
    if (DivMMC::enabled) DivMMC::init();
    if (MB02::enabled) MB02::init();
    if (!machineOk(Config::arch, Config::romSet)) {
        const RomsetIdx r = machineOk(A_48K, Config::romSet48) ? Config::romSet48 : R_48K;
        MachineSwitch::commit(A_48K, r);        // resets (init runs there)
    } else {
        init();
        ESPectrum::resetForLoad();
    }
    return enabled;
}

// PSI1 v1: u8 ver, flags (bit 0 paged, 1 clk, 2 data, 3 net), motor, 2 spare; per drive
// u8 sector, u16 offset, u16 done, u8 record (not header), gap, sync, last, 3 spare.
uint32_t snapSave(uint8_t* out) {
    SnapOut o(out);
    o.u8(1);
    o.u8((uint8_t)((paged ? 1 : 0) | (s_clk << 1) | (s_data << 2) | (s_net << 3)));
    o.u8(s_motor); o.u8(0); o.u8(0);
    for (const Drive* d : s_drv) {
        if (!d) { for (int i = 0; i < 12; i++) o.u8(0); continue; }
        o.u8(d->sector); o.u16(d->off); o.u16(d->done); o.u8(d->len == REC);
        o.u8(d->gap); o.u8(d->sync); o.u8(d->last); o.u8(0); o.u8(0); o.u8(0);
    }
    return o.n;
}

bool snapLoad(const uint8_t* in, uint32_t n) {
    SnapIn i(in, n);
    if (n < 5 || i.u8() < 1) return false;
    const uint8_t f = i.u8();
    s_motor = i.u8(); i.u8(); i.u8();
    s_clk = (f >> 1) & 1; s_data = (f >> 2) & 1; s_net = (f >> 3) & 1;
    uint32_t have = (n - 5) / 12;                       // a file with fewer drives
    for (Drive* d : s_drv) {
        if (!have) break;
        have--;
        const uint8_t sector = i.u8();
        const uint16_t off = i.u16(), done = i.u16();
        const bool rec = i.u8() != 0;
        const uint8_t gap = i.u8(), syn = i.u8(), last = i.u8();
        i.u8(); i.u8(); i.u8();
        if (!d) continue;
        d->sector = sector < d->sectors ? sector : 0;   // another cartridge: shorter
        d->off = off < SEC ? off : 0;
        d->done = done; d->len = rec ? REC : HEAD;
        d->gap = gap; d->sync = syn; d->last = last;
    }
    if (f & 1) pageIn(); else if (paged) pageOut();
    return true;
}

} // namespace If1
