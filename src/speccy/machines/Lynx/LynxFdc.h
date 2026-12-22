// pico-speccy — Camputers Lynx disk interface (96K / 128K): FD1793 + two drives.
//
// Ports 50-53 read, 54-57 write (command/status, track, sector, data); port 58 selects
// the drive (bits 0-1), the side (bit 2) and stops the motor (bit 3); its bit 4, the DOS
// ROM, is Lynx.cpp's. DRQ and INTRQ are not wired to the Z80: the DOS polls the status.
//
// A command runs to completion inside the port write except for its data phase, which
// the guest drains at its own pace; a phase it leaves alone ends as lost data.
//
// Media: .ldf, raw 512-byte sectors, 10 a track: 200 KB = 40 tracks x 1 side, 800 KB =
// 80 x 2, side 0 and side 1 of a track one after the other.
#pragma once

#include <stdint.h>
#include <string>

namespace LynxFdc {
    static constexpr int DRIVES = 2;

    uint8_t in(uint8_t reg);                   // reg 0..3
    void    out(uint8_t reg, uint8_t v);
    void    control(uint8_t v);                // port 58
    void    reset();
    void    frameEnd();

    bool    mount(uint8_t drive, const std::string& path);   // false = not an .ldf
    void    eject(uint8_t drive);
    bool    mounted(uint8_t drive);
    bool    anyMounted();
    const std::string& fname(uint8_t drive);
    void    setWriteProtect(uint8_t drive, bool wp);
    bool    isCpm(uint8_t drive);              // a CP/M system disk, not a Lynx DOS one
    bool    createEmpty(const std::string& path);

    // Lamp: a command ran recently; wrote = it was a write.
    bool    active();
    bool    wroteRecently();

    void     sync();                           // the files' sizes and dates to the card
    static constexpr uint32_t SNAP_MAX = 32 + 512;
    uint32_t snapSave(uint8_t* out);
    bool     snapLoad(const uint8_t* in, uint32_t n);
}
