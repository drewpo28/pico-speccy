// pico-speccy — Multiface 128 (see Multiface.h for the model and its source).
// Flash code: every entry is a button press or an access to the interface's own ports.

#include "Multiface.h"

#include <string.h>

#include "app/Buffer.h"
#include "app/Config.h"
#include "app/Debug.h"
#include "app/SnapPack.h"
#include "speccy/core/ArchRom.h"
#include "speccy/core/MemESP.h"
#include "speccy/devices/disk/If1.h"
#include "speccy/devices/disk/Opus.h"
#include "speccy/devices/disk/PlusD.h"
#include "speccy/roms/mf128.h"
#include "speccy/z80/z80.h"

namespace Multiface {

bool enabled = false;
bool paged   = false;
bool active  = false;

static uint8_t* s_ram = nullptr;     // 8K, heap or butter PSRAM
static bool s_hidden  = true;        // ports dead until the button
static bool s_pending = false;       // button latch, until a write to #BF / #3F
static bool s_ackDue  = false;       // the NMI of that press is not taken yet: an Opus DRQ
                                     // NMI (Opus::nmiTick) must not page the Multiface in

static void sync() { active = enabled && (paged || !s_hidden); }

static void pageIn() {
    if (!enabled) return;
    paged = true;
    g_opus_io = 0;                   // the Opus I/O window is under ours (Opus::paged keeps its state)
    MemESP::page0_lo = const_cast<uint8_t*>(gb_rom_mf128);
    MemESP::page0_hi = s_ram;
    MemESP::divmmc_lo_rom   = true;      // writes to the ROM half are dropped
    MemESP::divmmc_lo_dirty = nullptr;
    MemESP::divmmc_hi_dirty = nullptr;
    MemESP::mb02_write_gate = true;
    MemESP::mb02_page_dirty = nullptr;
    MemESP::divmmc_mapped   = true;
    sync();
}

static void pageOut() {
    if (!paged) return;
    paged = false;
    MemESP::divmmc_mapped = false;
    if (PlusD::paged) PlusD::pageIn();       // what was under the window
    else if (Opus::paged) Opus::remap();
    else if (If1::paged) If1::remap();
    sync();
}

bool portIn(uint8_t lo, uint8_t& v) {
    if (!(lo & 0x80)) { pageOut(); return false; }       // #3F: the data bus is not driven
    if (s_hidden) return false;
    // The board latches D3 of its own copy of #7FFD; videoLatch is that bit (and stays
    // right after a paging lock). A 48K never sets it.
    const bool scr7 = Config::arch != A_48K && MemESP::videoLatch;
    v = (uint8_t)(0x7F | (scr7 ? 0x80 : 0));
    pageIn();
    return true;
}

void portOut(uint8_t lo) {
    if (!(lo & 0x80)) s_hidden = true;                   // #3F
    s_pending = false;
    sync();
}

bool busy() { return s_pending || paged; }

bool request() {
    if (!enabled || busy()) return false;
    s_hidden = false;
    s_pending = true;
    s_ackDue = true;
    sync();
    Z80::triggerNMI();
    return true;
}

void nmiAck() {
    if (!s_ackDue) return;
    s_ackDue = false;
    pageIn();
}

// The Opus's gate: a 48K or a 128K / grey +2 bus, not the +2A/+3, Timex, Hobbit, Quorum.
bool machineOk(uint8_t arch, uint8_t romset) { return Opus::machineOk(arch, romset); }

bool init() {
    const bool want = Config::multiface != 0 && machineOk(Config::arch, Config::romSet)
                      && !Config::esxdos && !Config::mb02;
    if (!want) {
        pageOut();
        enabled = false;
        s_hidden = true; s_pending = s_ackDue = false;
        sync();
        if (s_ram) { Buffer::pfree(s_ram); s_ram = nullptr; }
        return true;
    }
    if (!s_ram) {
        s_ram = (uint8_t*)Buffer::palloc(8192, Buffer::NEED_POINTER | Buffer::PREFER_PSRAM);
        if (!s_ram) {
            Debug::log("[MF128] no memory for the 8K RAM: interface off");
            enabled = false;
            sync();
            return false;
        }
        memset(s_ram, 0, 8192);
    }
    enabled = true;
    sync();
    Debug::log("[MF128] on");
    return true;
}

void powerOn() { if (s_ram) memset(s_ram, 0, 8192); }

void reset() {
    pageOut();
    s_hidden = true;
    s_pending = s_ackDue = false;
    sync();
}

// PSMF v1: u8 ver, u8 flags (bit 0 paged, 1 hidden, 2 pending, 3 NMI not taken), 8K RAM.
uint32_t snapSave(uint8_t* out) {
    SnapOut o(out);
    o.u8(1);
    o.u8((uint8_t)((paged ? 1 : 0) | (s_hidden ? 2 : 0) | (s_pending ? 4 : 0) | (s_ackDue ? 8 : 0)));
    if (s_ram) o.raw(s_ram, 8192); else { memset(out + o.n, 0, 8192); o.n += 8192; }
    return o.n;
}

bool snapLoad(const uint8_t* in, uint32_t n) {
    SnapIn i(in, n);
    if (!s_ram || n < SNAP_MAX || i.u8() < 1) return false;
    const uint8_t f = i.u8();
    i.raw(s_ram, 8192);
    pageOut();
    s_hidden = f & 2; s_pending = f & 4; s_ackDue = f & 8;
    if (f & 1) pageIn();
    sync();
    if (s_ackDue) Z80::triggerNMI();
    return true;
}

} // namespace Multiface
