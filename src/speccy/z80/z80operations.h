//
// z80cpp - Z80 emulator core
//
// Copyright (c) 2017, 2018, 2019, 2020 jsanchezv - https://github.com/jsanchezv
//
// Heretic optimizations and minor adaptations
// Copyright (c) 2021 dcrespo3d - https://github.com/dcrespo3d
//

#ifndef Z80OPERATIONS_H
#define Z80OPERATIONS_H

#include <stdint.h>
#include "speccy/core/ArchRom.h"   // LYNX_ROM
///#include "esp_attr.h"

// Class grouping callbacks for Z80 operations
// methods declared here should be defined elsewhere... for example, in CPU.cpp

class Z80Ops
{
public:

    static uint8_t fetchOpcode();

    /* Read/Write byte from/to RAM */
    static uint8_t peek8(uint16_t address);
    static void poke8(uint16_t address, uint8_t value);

    /* Read/Write word from/to RAM */
    static uint16_t peek16(uint16_t adddress);
    static void poke16(uint16_t address, RegisterPair word);

    /* Put an address on bus lasting 'tstates' cycles */
    static void addressOnBus(uint16_t address, int32_t wstates);
    static void addressOnBusIR(int32_t wstates);   // IR on the bus: the pair is built only off the fast path

    /* Callback to know when the INT signal is active */
    static bool isActiveINT(void);

    static bool is48;
    static bool isByte;
    static bool isALF;
    static bool is128;
    static bool isPentagon;
    static bool is512;
    static bool is1024;
    static bool isProfi;
    static bool isScorpion;
    static bool isP3;       // ZX Spectrum +3 (+2A memory map, uPD765, no floating bus)
    static bool isTsconf;
    static bool isAtm;      // MicroART ATM-Turbo 1 / 2+ (src/Atm.cpp owns the memory map)
    static bool isTc2068;   // Timex TC2068 (SCLD MMU on #F4, EX-ROM/DOCK, AY on #F5/#F6)
    static bool isNext;
    static bool isEnt;      // Enterprise 64/128 (src/speccy/machines/Enterprise owns the memory map)
#if ELEMENT_ZX
    static bool isElm;      // eLeMeNt ZX (Pentagon 1024 flags + src/speccy/machines/Element)
#else
    static constexpr bool isElm = false;   // ELEMENT_ZX=0: no eLeMeNt (cmake/board.cmake), every branch folds away
#endif
#if LYNX_ROM
    static bool isLynx;     // Camputers Lynx (src/speccy/machines/Lynx owns the memory map)
#else
    static constexpr bool isLynx = false;  // 16 MB images only (ArchRom.h)
#endif
    static bool isSam;      // MGT SAM Coupe (src/speccy/machines/Sam owns the memory map)
    // isNext || isElm: the memory-poll idle-loop fast-forward (NextIdle.h) is hooked on
    // taken backward JRs - one flag, so the shared decoders pay one load as before.
    static bool idleHook;
};

#endif // Z80OPERATIONS_H
