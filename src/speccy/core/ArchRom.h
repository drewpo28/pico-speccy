// pico-speccy — the machine identity as two enums.
//
// Arch and romset used to live in Config as free-form std::strings compared with
// literals at ~400 sites; the strings survive only at the edges (NVS key=value file,
// .esp snapshot sidecars, OSD text). Both index spaces come from an X-macro, so an
// index can never drift from its on-disk spelling.
//
// Sentinels:
//  * A_LAST / R_LAST  — the "Last used" preference. Placed at COUNT so a table whose
//    final row is "Last used" can be indexed by the enum directly (the new-UI pref
//    tables and the classic menus both end with that row).
//  * A_NONE / R_NONE  — "not specified": requestMachine(arch, R_NONE) derives the
//    arch's default romset (the old empty-string argument), LoadSnapshot(.., A_NONE,
//    R_NONE) forces nothing. Never persisted.

#pragma once

#include <stdint.h>
#include <string>

#define NM_ARCH_TABLE(X) \
    X(A_48K,        "48K")    \
    X(A_128K,       "128K")   \
    X(A_PENT,       "Pentagon") \
    X(A_P512,       "P512")   \
    X(A_P1024,      "P1024")  \
    X(A_PROFI,      "Profi")  \
    X(A_KARABAS,    "Karabas")  \
    X(A_SCORP,      "Scorpion") \
    X(A_ALF,        "ALF")      \
    X(A_TSCONF,     "TSconf")   \
    X(A_ATM,        "ATM")      \
    X(A_NEXT,       "Next")     \
    X(A_SAM,        "SAM")      \
    X(A_ENT,        "EP")       \
    X(A_ELM,        "Element") \
    X(A_LYNX,       "Lynx")

// Third column = the human label. The second column is an on-disk spelling that
// must never change (NVS, .esp sidecars); the third is what a user reads, kept
// here rather than in UiStrings.h so the classic menus and the info pages get it
// too, and so a new romset cannot be added without one.
#define NM_ROMSET_TABLE(X)                                        \
    X(R_48K,            "48K",              "48K")                \
    X(R_48K_ES,         "48Kes",            "48K Spanish")        \
    X(R_48K_CS,         "48Kcs",            "Custom 48K")         \
    X(R_48K_BY,         "48Kby",            "Byte 48K")           \
    X(R_TC2048,         "TC2048",           "TC2048")             \
    X(R_TC2068,         "TC2068",           "TC2068")             \
    X(R_48K_DG89,       "48Kdg89",          "48K (Gama 89)")      \
    X(R_128K,           "128K",             "128K")               \
    X(R_128K_ES,        "128Kes",           "128K Spanish")       \
    X(R_PLUS2,          "+2",               "+2")                 \
    X(R_PLUS2_ES,       "+2es",             "+2 Spanish")         \
    X(R_ZX81P,          "ZX81+",            "ZX81+")              \
    X(R_128K_CS,        "128Kcs",           "Custom 128K")        \
    X(R_128K_BY,        "128Kby",           "Byte 128K")          \
    X(R_128K_BY_GLUK,   "128Kbg",           "Byte 128K+Gluk")     \
    X(R_PENT,           "128Kp",            "128K")               \
    X(R_PENT_GLUK,      "128Kpg",           "128K + Mr Gluk")     \
    X(R_PROFI,          "Profi",            "Original")           \
    X(R_PROFI_KAR,      "ProfiKarabas",     "ROMain")             \
    X(R_PROFI_PQ,       "ProfiPQ",          "PQDOS")              \
    X(R_PROFI_FT,       "ProfiKarabasFT",   "Flash Tool")         \
    X(R_PROFI_FDI,      "ProfiKarabasFDI",  "FDImage")            \
    X(R_SCORP,          "Scorp",            "ZS-256 Turbo (Yellow)")      \
    X(R_SCORP_GR,       "ScorpGr",          "ZS-256 Turbo+ (Green)")      \
    X(R_SCORP_GMX,      "ScorpGMX",         "ZS-256 Turbo+ & GMX")        \
    X(R_SCORP_1024,     "Scorp1024",        "ZS-1024 Turbo+")             \
    X(R_SCORP_PROF,     "ScorpProf",        "ZS-1024 + ProfROM")          \
    X(R_ALF1,           "ALF1",             "ALF cartridge")      \
    X(R_P3,             "P3",               "+3 v4.0")             \
    X(R_P3E,            "P3e",              "+3 (IDEDOS)")           \
    X(R_P3DIV,          "P3div",            "+3 (DivIDE)")      \
    X(R_TSCONF,         "TS-Conf",          "TS-BIOS + 128")              \
    X(R_TSCONF_GLUK,    "TS-Gluk",          "TS-BIOS + Mr Gluk")          \
    X(R_ATM1,           "ATM1",             "ATM-Turbo 1 (BIOS 1.04rs)")  \
    X(R_ATM2,           "ATM2",             "ATM-Turbo 2+ (BIOS 1.07.13)") \
    X(R_ATM2X,          "ATM2x",            "ATM-Turbo 2+ (xBIOS 1.37)")  \
    X(R_KAY256,         "Kay256",           "KAY256 Turbo")               \
    X(R_KAY1024,        "Kay1024",          "KAY1024")                    \
    X(R_KAY2010,        "Kay2010",          "KAY1024 v2010/v2018")        \
    X(R_PHOENIX,        "Phoenix",          "ZXM-Phoenix 2 MB")           \
    X(R_ATM2_106,       "ATM2v106",         "ATM-Turbo 2 (BIOS 1.06.02)") \
    X(R_ATM3,           "ATM3",             "ATM-Turbo 3 (xBIOS 1.37 + test)") \
    X(R_ATM3_107,       "ATM3v107",         "ATM-Turbo 3 (BIOS 1.07.13EC)") \
    X(R_EVO_BASE,       "EvoBase",          "BaseConf (EVO Reset Service)") \
    X(R_SCORP_EVO,      "ScorpEvo",         "ScorpEvo (ZX-Evo, ProfROM 4.44)")  \
    X(R_NEXT,           "Next",             "NextZXOS")  \
    X(R_SAM256,         "SAM256",           "256K")      \
    X(R_SAM512,         "SAM512",           "512K")      \
    X(R_SAM512_1M,      "SAM512_1M",        "512K + 1 MB") \
    X(R_SAM512_2M,      "SAM512_2M",        "512K + 2 MB") \
    X(R_SAM512_4M,      "SAM512_4M",        "512K + 4 MB") \
    X(R_48K_LEN1,       "48Klen1",          "Leningrad-1")  \
    X(R_48K_LEN2,       "48Klen2",          "Leningrad-2")  \
    X(R_48K_QU64,       "48Kqu64",          "Quorum 64")    \
    X(R_QU128,          "Quorum128",        "Quorum 128")   \
    X(R_QU128P,         "Quorum128p",       "Quorum 128+")  \
    X(R_QU256,          "Quorum256",        "Quorum 256")   \
    X(R_QU1024,         "Quorum1024",       "Quorum 1024")  \
    X(R_48K_QU64O,      "48Kqu64o",         "Quorum 64 (original)") \
    X(R_EP64,           "EP64",             "Enterprise 64")  \
    X(R_EP128,          "EP128",            "Enterprise 128") \
    X(R_NAV256,         "Navigator256",     "Navigator 256")        \
    X(R_48K_HBMAIN,     "48Khbmain",        "Hobbit 4.4")           \
    X(R_48K_HBBASIC,    "48Khbbasic",       "Hobbit 2.9")           \
    X(R_48K_HBFORTH,    "48Khbforth",       "Hobbit FORTH")        \
    X(R_ELM,            "Element",          "eLeMeNt ZX") \
    X(R_LYNX48,         "Lynx48",           "Lynx 48K") \
    X(R_LYNX96,         "Lynx96",           "Lynx 96K") \
    X(R_LYNX128,        "Lynx128",          "Lynx 128K")

#define NM_X_IDX(id, str) id,
#define NM_XR_IDX(id, str, ui) id,
enum ArchIdx   : uint8_t { NM_ARCH_TABLE(NM_X_IDX)    ARCH_COUNT,
                           A_LAST = ARCH_COUNT,
                           A_NONE = 0xFF };
enum RomsetIdx : uint8_t { NM_ROMSET_TABLE(NM_XR_IDX) ROMSET_COUNT,
                           R_LAST = ROMSET_COUNT,
                           R_NONE = 0xFF };
#undef NM_X_IDX
#undef NM_XR_IDX

#define NM_X_STR(id, str) str,
#define NM_XR_STR(id, str, ui) str,
#define NM_XR_UI(id, str, ui) ui,
inline constexpr const char* kArchName    [ARCH_COUNT]   = { NM_ARCH_TABLE(NM_X_STR)    };
inline constexpr const char* kRomsetName  [ROMSET_COUNT] = { NM_ROMSET_TABLE(NM_XR_STR) };
inline constexpr const char* kRomsetUiName[ROMSET_COUNT] = { NM_ROMSET_TABLE(NM_XR_UI)  };
#undef NM_X_STR
#undef NM_XR_STR
#undef NM_XR_UI

// *_LAST serializes as "Last" (the NVS pref value); *_NONE has no spelling — it is an
// argument sentinel, never persisted.
inline const char* archToStr(ArchIdx a) {
    if (a < ARCH_COUNT) return kArchName[a];
    return a == A_LAST ? "Last" : "";
}
inline const char* romsetToStr(RomsetIdx r) {
    if (r < ROMSET_COUNT) return kRomsetName[r];
    return r == R_LAST ? "Last" : "";
}

// For anything a user reads. romsetToStr() is the serialization spelling and
// leaks internals ("ProfiKarabasFDI", "128Kbg") — never show it in the UI.
inline const char* romsetDisplay(RomsetIdx r) {
    if (r < ROMSET_COUNT) return kRomsetUiName[r];
    return r == R_LAST ? "Last used" : "";
}

// Unknown/garbage input returns `def`, so a hand-edited NVS line can never put a
// non-table value into Config.
inline ArchIdx archFromStr(const std::string& s, ArchIdx def) {
    for (int i = 0; i < ARCH_COUNT; i++)
        if (s == kArchName[i]) return (ArchIdx)i;
    if (s == "Last") return A_LAST;
    if (s == "P3")   return A_128K;  // the +3 was briefly an arch of its own (never released)
    return def;
}
inline RomsetIdx romsetFromStr(const std::string& s, RomsetIdx def) {
    for (int i = 0; i < ROMSET_COUNT; i++)
        if (s == kRomsetName[i]) return (RomsetIdx)i;
    if (s == "Last") return R_LAST;
    if (s == "ALF")  return R_ALF1;  // legacy spelling written by older firmware
    return def;
}

inline RomsetIdx defaultRomsetFor(ArchIdx a) {
    switch (a) {
        case A_48K:     return R_48K;
        case A_128K:    return R_128K;
        case A_PROFI:   return R_PROFI;
        case A_KARABAS: return R_PROFI_KAR;
        case A_SCORP:   return R_SCORP;
        case A_ALF:     return R_ALF1;
        case A_TSCONF:  return R_TSCONF;
        case A_ATM:     return R_ATM2;
        case A_NEXT:    return R_NEXT;
        case A_SAM:     return R_SAM512;
        case A_ENT:     return R_EP128;
        case A_ELM:     return R_ELM;
        case A_LYNX:    return R_LYNX48;
        default:        return R_PENT;   // Pentagon / P512 / P1024
    }
}

// Karabas is Profi hardware — it exists as a separate arch only so the Machine menu
// can offer "Profi" (stock ROM) and "Karabas" (the real board's four ROMSET slots) as
// two rows, the same way Byte is a romset over 48K/128K. The emulator core and Config
// only ever see A_PROFI: archCanon() folds the alias at every commit boundary, and
// archDisplay() recovers the UI-facing arch from the running romset.
inline ArchIdx archCanon(ArchIdx a) {
    return a == A_KARABAS ? A_PROFI : a;
}
inline bool isKarabasRomset(RomsetIdx r) {
    return r == R_PROFI_KAR || r == R_PROFI_PQ || r == R_PROFI_FT || r == R_PROFI_FDI;
}
inline ArchIdx archDisplay(ArchIdx a, RomsetIdx r) {
    return (a == A_PROFI && isKarabasRomset(r)) ? A_KARABAS : a;
}

// The +2A/+3 is a 128K-family machine and is offered exactly the way the +2 is: a
// romset under A_128K, not an arch. Everything that differs (four ROMs, #1FFD, the
// uPD765, the contention pattern, no floating bus) hangs off this romset — see
// Config::isPlus3() / Z80Ops::isP3.
// Timex TC2048: a ROMSET of the 48K machine, not an arch. MAME's tc2048_io is
// only #FE and #FF and its memory map is plain ROM 0000-3FFF / RAM 4000-FFFF at
// spec48 timing, so the only hardware difference from a 48K is the SCLD — which
// is why the whole machine costs a 37-byte ROM overlay and one forced flag.
inline bool isTc2048Romset(RomsetIdx r) { return r == R_TC2048; }
// Timex TC2068: the SAME 48K frame timing (224 T/line, 312 lines, 3.5 MHz — the
// TS2068's 60 Hz/262-line/3.528 MHz set is the only thing that separates the two
// machines, libspectrum timings.c), the same SCLD video, and on top of it the
// machine's own 16 KB HOME ROM, an 8 KB EX-ROM, the eight-slot horizontal MMU on
// port #F4 (src/speccy/machines/Timex.cpp) and an AY-3-8912 on #F5/#F6. Still a romset of A_48K,
// because none of that changes the arch's timing or its RAM layout.
inline bool isTc2068Romset(RomsetIdx r) { return r == R_TC2068; }
// "Is the SCLD the machine's own ULA?" — both Timex romsets force Config::timex_video
// on and the SAA1099 off, and both take the SCLD #FF register unconditionally.
inline bool isTimexRomset(RomsetIdx r) { return r == R_TC2048 || r == R_TC2068; }

// Didaktik Gama 89 (Czechoslovak clone): a 48K machine whose ROM is the Sinclair one
// with a Czech character set and a Centronics driver written into its 0xFF tail — so
// it is a ROMSET of A_48K and nothing here keys on it yet. It has a predicate all the
// same, because "is this the Didaktik" is the question any future difference (its
// printer ports #1F/#5F, or the Gama's 80 KB of RAM) would have to ask, and a literal
// spread over five files is how the +3e's IDE scheme went wrong.
inline bool isDidaktikRomset(RomsetIdx r) { return r == R_48K_DG89; }

// Leningrad (ZS Research, S. Zonov, 1988) and Leningrad-2: Soviet 48K clones on the
// stock Sinclair 48K ROM, so ROMSETS of A_48K (appended at the END of the table:
// Pss writes the romset index). Same 224 T x 312-line frame as the 48K, but none of
// the Ferranti ULA's behaviour: no contention, no floating bus, partial port decode,
// and a /WAIT that aligns RAM reads to the 2 T memory slot. Everything that differs
// is in src/speccy/machines/Leningrad.{h,cpp}; the numbers come from the boards'
// schematics (micklab.ru) — see the header there.
inline bool isLeningrad1Romset(RomsetIdx r) { return r == R_48K_LEN1; }
inline bool isLeningrad2Romset(RomsetIdx r) { return r == R_48K_LEN2; }
inline bool isLeningradRomset(RomsetIdx r)  { return r == R_48K_LEN1 || r == R_48K_LEN2; }

// Quorum (Kvorum, Kamil Karimov, Sverdlovsk/Yekaterinburg): Quorum 64 is a ROMSET of
// A_48K (a 48K with 16 KB of shadow RAM at #0000 and its own disk controller on
// #80-#85), Quorum 128 / 128+ are romsets of A_PENT (uncontended 128K on a ULA-M gate
// array; the 128+ adds the AY and an internal drive). Appended at the END of the
// table (Pss writes the index). Everything that differs is src/speccy/machines/
// Quorum.{h,cpp}.
inline bool isQuorum64Romset(RomsetIdx r)  { return r == R_48K_QU64 || r == R_48K_QU64O; }
// The original Quorum 64: BASIC-48 only (quorum48.rom), no TR-DOS ROM and no DOS
// signal; the OS is loaded from disk into the shadow RAM, the WD1793 is on #80-#85.
inline bool isQuorum64OrigRomset(RomsetIdx r) { return r == R_48K_QU64O; }
inline bool isQuorum128Romset(RomsetIdx r) {
    return r == R_QU128 || r == R_QU128P || r == R_QU256 || r == R_QU1024 || r == R_NAV256;
}
// Navigator 256 (NOVA, 1998): a Quorum-style machine — port #00 and a service ROM —
// with the Beta 128 on its stock ports and 256 KB by #7FFD D7. Quorum.h.
inline bool isNavigatorRomset(RomsetIdx r) { return r == R_NAV256; }
// RAM pages (16 KB) of a Quorum 128-family romset: 128/128+ 8, 256 16, 512 32, 1024 64.
inline uint8_t quorumRamPages(RomsetIdx r) {
    return r == R_QU1024 ? 64 : (r == R_QU256 || r == R_NAV256) ? 16 : 8;
}

// PK Hobbit (InterCompex): romsets of A_48K, one per ROM dump (machines/Hobbit.h):
// main1 (V4.4, LOGO), basic = w3 (V2.9, TR-DOS 5.03), forth. The w1 / w2 / w4 / bk31
// dumps are in the tree but not built (tools/rom_pack.py HOBBIT_IMAGES).
// Appended at the END of the table (Pss writes the index).
inline bool isHobbitRomset(RomsetIdx r) { return r >= R_48K_HBMAIN && r <= R_48K_HBFORTH; }
// No esxDOS (DivMMC/DivIDE/DivSD) on the Quorum family (Navigator included) and the
// Hobbit: their machine module owns window 0 (Quorum::remap / Hobbit) and check_trdos
// leaves before the DivMMC branch, the Quorum disk board decodes #E3 as the WD1793
// DATA register ((port & 0x9C) == 0x80, ahead of DivMMC), Quorum's NMI clears #00 and
// the Hobbit takes an NMI on every IN (#FE) into SHADOW-A #0066 — the automap's entry.
// hw 2026-11-26 (owner): Quorum / Navigator + esxDOS do not start.
inline bool isNoEsxdosRomset(RomsetIdx r) {
    return isQuorum64Romset(r) || isQuorum128Romset(r) || isHobbitRomset(r);
}

// "Is the GMX firmware live?" — one romset today (ProfRom GMX v5.44), but the question
// is asked from a dozen places (CPU::reset's g_scorp_gmx, the butter/traded fallbacks
// and the 128-page boundary in requestMachine, wantedPages, the boot check in
// ESPectrum::setup, resolveConstraints, Snapshot), so it stays a predicate: a second
// image of this family is a romset beside it, not a change to any of them. The v6.44
// build — the same tools drawn on the GMX extended 640x200x16 screen — shipped as
// R_SCORP_GMX6 for a day (2026-09-20) and was removed again; only requestMachine and
// gmxLiveBankTable() ever cared WHICH.
inline bool isScorpGmxRomset(RomsetIdx r) {
    return r == R_SCORP_GMX;
}

// Nemo KAY (St. Petersburg): romsets of the SCORPION arch, not an arch of their own —
// the ROM holds the same four roles in the same rom[] order (0 BASIC-128, 1 BASIC-48,
// 2 service, 3 TR-DOS, "DOS with the 128 ROM selected shows the service page"), the
// frame is the uncontended 48K one and TR-DOS is the machine's own bank 3. What
// differs is small and lives behind g_scorp_kay (Ports.cpp): the #1FFD decode
// (00xxxxxx xxxxxx01), the ROM select (1FFD D3 XORs the DOS bit instead of D1
// overriding it), the page bits (1FFD D4 = 256K, D7 = 512K, 7FFD D7 = 1 MB) and
// 1FFD D2 = turbo off. UnrealSpeccy MM_KAY; github.com/z00m128/kay1024. The ZXM-Phoenix
// (R_PHOENIX, UnrealSpeccy MM_PHOENIX) — not a KAY, there was never a "KAY2048", but the
// same paging family grown to 2 MB, hence modelled here (menu: Machine > Other): two more
// page bits (1FFD D6, and the order moves) and 1FFD D1 forcing the service page.
inline bool isKayRomset(RomsetIdx r) {
    return r == R_KAY256 || r == R_KAY1024 || r == R_KAY2010 || r == R_PHOENIX;
}
// The Yellow-PCB frame (224 T x 312 lines = 69888 T): plain Scorpion and every KAY.
// Green / GMX / 1024 / ProfROM take the 316-line Turbo+ frame.
inline bool isScorpYellowTiming(RomsetIdx r) {
    return r == R_SCORP || isKayRomset(r);
}

inline bool isPlus3Romset(RomsetIdx r) {
    return r == R_P3 || r == R_P3E || r == R_P3DIV;
}
// The +3e (Garry Lancaster's replacement ROM) is the same +3 hardware with IDEDOS in
// ROM, so it is a romset of the romset: everything above stays true, and on top of it
// the machine carries the "simple 8-bit" IDE interface on #xxEF (see Ports.cpp).
inline bool isPlus3eRomset(RomsetIdx r) {
    return r == R_P3E;
}
// The SAME IDEDOS ROM built for a divIDE card instead (the `div` build of p3eroms):
// still a +3 in every other respect, but the disk is reached over divIDE's #A3..#BF
// taskfile (DivideIde.h) on a 16-BIT bus — so its .hdf images are full-sector ones,
// where the +3e's 8-bit interface wants half-sector images. Kept separate from
// isPlus3eRomset() because the two differ in exactly that: which interface is fitted,
// and therefore which ports are claimed (the +3e's window collides with ZiFi, divIDE's
// with General Sound and the Profi CP/M FDC).
inline bool isPlus3DivRomset(RomsetIdx r) {
    return r == R_P3DIV;
}

// The ZX-Evo BIOS images are one romset family over the same machine: pages 0 and 1
// are byte-identical and only the 128 service ROM at page 2 changes (stock 128.rom
// or Mr Gluk). Anything that asks "is this TS-Conf?" by romset must accept both —
// the machine is identical in every other respect.
inline bool isTsconfRomset(RomsetIdx r) {
    return r == R_TSCONF || r == R_TSCONF_GLUK;
}

// MicroART ATM-Turbo. One arch, three romsets: the ATM-Turbo 1 (a different memory
// manager — #FE address-line latch, #FDFD, #7DFD palette) and two BIOS images of the
// ATM-Turbo 2+ (#xx77 system port, eight #xxF7 page registers, #FF palette). Both
// boards share the 48K frame (224 T x 312 lines, uncontended) and the video modes;
// see src/Atm.h. isAtm1Romset() is the one question that separates the two boards.
inline bool isAtmRomset(RomsetIdx r)  { return r == R_ATM1 || r == R_ATM2_106 || r == R_ATM2 || r == R_ATM2X || r == R_ATM3 || r == R_ATM3_107 || r == R_EVO_BASE; }
// ZX Evolution with the BaseConf FPGA configuration (svn.zxevo.ru pentevo/fpga/baseconf):
// an ATM-Turbo 2+ memory manager extended to 4 MB, on the ATM arch (src/speccy/machines/
// Atm.cpp `evo`). Its other configuration, TS-Conf, is A_TSCONF; the Machine menu shows
// both under one "ZX Evolution" row.
inline bool isEvoBaseRomset(RomsetIdx r) { return r == R_EVO_BASE; }
// ScorpEvo: the ZX-Evo FPGA configuration that is a Scorpion ZS-1024 Turbo+ with
// ProfROM on the Pentagon raster (romset of the Scorpion arch).
// SCORPEVO_ROM: its ROM (50 KB) ships on 16 MB images only (owner 2026-12-20). On a 4 MB one
// the romset keeps its index, a stored pick becomes the ZS-1024 (Config::requestMachine).
#ifndef FLASH_16MB
#define FLASH_16MB 0
#endif
#define SCORPEVO_ROM FLASH_16MB
// SCORPPROF_ROM: ProfROM 4.44s (R_SCORP_PROF, ~225 KB) ships on 16 MB images only (owner
// 2026-12-22: its room went to the Lynx). On a 4 MB one the romset keeps its index, a stored
// pick becomes the ZS-1024 (Config::requestMachine). ScorpEvo overlays its banks, so
// SCORPEVO_ROM needs it.
#define SCORPPROF_ROM FLASH_16MB
// Camputers Lynx (src/speccy/machines/Lynx): 46K of ROM (the 96K / 128K as overlays,
// tools/rom_pack.py lynx), on every image since 2026-12-22.
#define LYNX_ROM 1
inline bool isScorpEvoRomset(RomsetIdx r) { return r == R_SCORP_EVO; }
// ATM-Turbo 3 v8.0: the whole ATM-Turbo 2+ plus 4 MB through #x7F7 / #xxE7 and the
// #BF configuration port (see src/Atm.h).
// Two BIOS images, as on the 2+: xBIOS 1.37 (+ MSD888's test in the lower 128 KB) and
// MicroART BIOS 1.07.13EC — the "Evo Compatible" build whose #xFF7 writes carry A11 = 1
// (the stock 1.07.13 initialises the manager with OUTI through short addresses, which
// the #x7F7 port answers on a 4 MB board).
inline bool isAtm3Romset(RomsetIdx r) { return r == R_ATM3 || r == R_ATM3_107; }
inline bool isAtm1Romset(RomsetIdx r) { return r == R_ATM1; }
// The on-board IDE (IDE::ATM) is a 2+ feature: the ATM1 has none, and neither does the
// plain ATM-Turbo 2 (BIOS 1.06.02 carries no HDD code) — same #xx77/#xxF7 manager otherwise.
inline bool atmHasIde(RomsetIdx r)    { return r == R_ATM2 || r == R_ATM2X || isAtm3Romset(r); }
// The ZX Evolution's own IDE is NEMO-style (zports.v IS_NIDE_REGS), not the ATM xx0F one.
// The plain ATM-Turbo 2 runs a 316-line frame (224 x 316 = 70784 T, the Scorpion Green
// one): BIOS 1.06.02 times an INC HL / JR NC loop (18 T) between two frame INTs at
// #3DBC and its boot menu's ISR (#813D) NOPs out the menu's exit (#80D9) unless the
// count lands in #0F4B..#0F4F — i.e. a frame of ~70740..70800 T. 69888 gives #0F1C.
inline bool atmFrame316(RomsetIdx r)  { return r == R_ATM2_106; }

// MGT SAM Coupe (A_SAM, src/speccy/machines/Sam/). One arch; the romsets are the
// memory fitted — 256K or 512K internal, plus 0/1/2/4 MB external — over the one
// ROM 3.0. Internal pages 0..31 are ram[0..31], external page n is ram[32 + n].
inline bool isSamRomset(RomsetIdx r) {
    return r == R_SAM256 || r == R_SAM512 || r == R_SAM512_1M || r == R_SAM512_2M || r == R_SAM512_4M;
}
inline uint32_t samIntPages(RomsetIdx r) { return r == R_SAM256 ? 16 : 32; }
inline uint32_t samExtPages(RomsetIdx r) {
    return r == R_SAM512_1M ? 64 : r == R_SAM512_2M ? 128 : r == R_SAM512_4M ? 256 : 0;
}

// Enterprise 64/128 (A_ENT, src/speccy/machines/Enterprise/). EP64 = EXOS 2.0 +
// BASIC 2.0 with 64K (segments FC..FF), EP128 = EXOS 2.1 + BASIC 2.1 with 128K
// (F8..FF); RAM segment F8 + n is ram[n].
inline bool isEpRomset(RomsetIdx r) { return r == R_EP64 || r == R_EP128; }

// Camputers Lynx (A_LYNX): three models, three memory maps. The 48K's 16K of user RAM is
// ram[0]; the video banks are ram[4..5] (128K: ram[4..7]), the 128K's third bank ram[8..11].
inline bool isLynxRomset(RomsetIdx r) { return r == R_LYNX48 || r == R_LYNX96 || r == R_LYNX128; }
