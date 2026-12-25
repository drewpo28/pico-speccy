/*

ESPectrum, a Sinclair ZX Spectrum emulator for Espressif ESP32 SoC

Copyright (c) 2023, 2024 Víctor Iborra [Eremus] and 2023 David Crespo [dcrespo3d]
https://github.com/EremusOne/ZX-ESPectrum-IDF

Based on ZX-ESPectrum-Wiimote
Copyright (c) 2020, 2022 David Crespo [dcrespo3d]
https://github.com/dcrespo3d/ZX-ESPectrum-Wiimote

Based on previous work by Ramón Martinez and Jorge Fuertes
https://github.com/rampa069/ZX-ESPectrum

Original project by Pete Todd
https://github.com/retrogubbins/paseVGA

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <https://www.gnu.org/licenses/>.

To Contact the dev team you can write to zxespectrum@gmail.com or 
visit https://zxespectrum.speccy.org/contacto

*/

#ifndef Config_h
#define Config_h

#include <stdio.h>
#include <inttypes.h>
#include <string>
#include <vector>
#include "fatfs/ff.h"
#include "speccy/core/ArchRom.h"
#include "Debug.h"

// eLeMeNt ZX: the personality (e_zxi_000) as it was armed at the last reset
// (Element.cpp, Elm::armPersonality) — read by the Config::isElm*Raster() predicates.
#if ELEMENT_ZX
extern uint8_t g_elm_personality;
extern uint8_t g_elm_ff_off;        // Element.cpp: the SetUp switched the #FF (Timex) read off
#else
constexpr uint8_t g_elm_personality = 0, g_elm_ff_off = 0;   // ELEMENT_ZX=0: no eLeMeNt (cmake/board.cmake)
#endif

namespace JoyProf { struct Profile; }
struct NvsWriter;   // Config.cpp

uint32_t butter_psram_size();   // MemESP.h / main.cpp — used by wantedPages()

using namespace std;

#define JOY_CURSOR 0
#define JOY_KEMPSTON 1
#define JOY_SINCLAIR1 2
#define JOY_SINCLAIR2 3
#define JOY_FULLER 4
#define JOY_CUSTOM 5
#define JOY_NONE 6

// sys_clk 630 MHz is offered only on a PIO HDMI/VGA build without PIO-USB (Config::CPU_630_MHZ).
// (The universal image has the PIO-USB port on a ZERO2 only: Config.cpp refuses 630 there.)
#if defined(VGA_HDMI) && (!defined(ZERO2_PIO_USB_HOST) || defined(PIO_USB_OVERLAY))
#define CPU_630_OFFERED 1
#else
#define CPU_630_OFFERED 0
#endif

class Config
{
public:

    static void load();           // load main settings before emulator init
    static void loadDiskMounts(); // mount disks from storage.nvs after FDD/MB02 init
    static void loadMb02DiskMounts(); // (re)mount only MB-02+ disks (on enable at runtime)
    static void save(const char* path = nullptr, const char* profileName = nullptr);
                                  // nullptr path = STORAGE_NVS (normal path)

    // ── snapshot settings (.pss, src/speccy/core/Pss.cpp) ──────────────────────
    // The full key dump save() writes, into an already open file (the CFG block).
    static bool saveKeysTo(FIL* f);
    // Which class a `key=value` line of a snapshot belongs to: 0 = not applied,
    // 1 = the machine (arch/romsets), 2 = reboot-class hardware, 3 = media mounted
    // live (Beta / +3 disks, tape), 4 = the board's own settings (overclock, video
    // and audio output, PSRAM), applied only on request.
    static int  snapKeyClass(const char* line, size_t len);
    // Compares the snapshot's applied lines with storage.nvs (save() first). When a
    // reboot-class line differs, writes storage.nvs with every one of them merged in
    // and ram=<ramFile>, and returns true: the caller reboots. Otherwise touches
    // nothing and returns false.
    static bool snapMergeForReboot(const std::vector<std::string>& lines, const std::string& ramFile);
    // The keys of class 2 and 4 whose value in `lines` differs from the live config
    // (save() first) — what the load asks the user about.
    static void snapDiffKeys(const std::vector<std::string>& lines, std::vector<std::string>& out);
    static const char* snapKeyLabel(const std::string& key);   // the menu's name for it
    static void writeKeys(NvsWriter& buf);   // save()'s body; Config.cpp only

    // ── named config profiles (Options > Save/Load my settings) ────────────────
    // A profile is a full copy of storage.nvs under CONFIG_DIR_PROFILES, named by
    // slot number; its display name is the file's first line. Loading one is a
    // reboot by definition (most of the config is reboot-class), so profileLoad
    // only stages the file — the caller reboots.
    static std::string profileName(uint8_t slot);   // "" = empty slot
    static bool profileSave(uint8_t slot, const std::string& name);
    static bool profileRename(uint8_t slot, const std::string& name);
    static bool profileLoad(uint8_t slot);          // copies over storage.nvs
    static void profileDelete(uint8_t slot);

    // ── reboot class: warm restart vs full reboot (OSD::esp_settings_reboot) ─────
    // The keys of storage.nvs a warm restart must not change under the running chip:
    // the video ones and the overclock (clock, voltage, flash / PSRAM / TFT frequency).
    // hwKeysSnapshot() records them at the end of setup(); hwKeysChanged() rereads
    // storage.nvs (callers save() or rewrite it first) — true also when unreadable.
    static void hwKeysSnapshot();
    static bool hwKeysChanged();
    static bool loaded;  // true after successful load() from file/RAM
    // Set when save() refused to write because this session never loaded the
    // card's config (see the guard in save()). ESPectrum::loop turns it into a
    // toast: the refusal is right, but it used to happen in silence and read as
    // "the menu forgot my setting".
    static bool save_blocked;

    // newRomSet == R_NONE resets the arch to its default romset (the old "" argument).
    static void requestMachine(ArchIdx newArch, RomsetIdx newRomSet);

    // The default pad map of a joystick type. No UI, nothing saved.
    static void joyDefaults(uint8_t joy_type, uint16_t out[14]);

    // ── joystick profiles (Joystick > Profile) ───────────────────────────────
    // Named (type + pad map) sets in ONE file, CONFIG_DIR "/joystick.cfg" — beside
    // wifi.cfg, shared by every board and firmware version (format: JoyProfiles.h).
    // The LIVE pad is still Config::joystick + joydef (persisted in storage.nvs as
    // before); joy_profile names the profile they were last loaded from or saved to,
    // "" = an unsaved map. The file is only the library: nothing reads it at boot.
    static std::string joy_profile;
    static int  joyProfilesLoad(JoyProf::Profile* out, int cap);  // fills cap slots; returns used
    static bool joyProfilesSave(const JoyProf::Profile* list, int n);

    // arch/romSet* always hold a real table index after load(); only the pref_*
    // members may additionally hold A_LAST/R_LAST ("Last used") — and pref_arch may
    // hold A_ALF/A_PROFI as a boot pin (ALF cart / Profi reboot continuity).
    static ArchIdx   arch;
    static RomsetIdx romSet;
    static RomsetIdx romSet48;
    static RomsetIdx romSet128;
    static RomsetIdx romSetPent;
    static RomsetIdx romSetP512;
    static RomsetIdx romSetP1M;
    static RomsetIdx romSetProfi;
    static RomsetIdx romSetScorp;
    static RomsetIdx romSetTsconf;
    static RomsetIdx romSetAtm;
    static RomsetIdx romSetLynx;  // Camputers Lynx: 48K / 96K / 128K (isLynxRomset)
    static RomsetIdx romSetEp;    // Enterprise: EP64 / EP128 (ArchRom.h isEpRomset)
    static RomsetIdx romSetSam;   // SAM Coupe: the memory fitted (ArchRom.h isSamRomset)
    static ArchIdx   pref_arch;
    static RomsetIdx pref_romSet_48;
    static RomsetIdx pref_romSet_128;
    static RomsetIdx pref_romSetPent;
    static RomsetIdx pref_romSetP512;
    static RomsetIdx pref_romSetP1M;
    static RomsetIdx pref_romSetProfi;
    static RomsetIdx pref_romSetScorp;
    static RomsetIdx pref_romSetTsconf;
    static RomsetIdx pref_romSetAtm;
    static string   ram_file;
    static string   last_ram_file;
    static string   tape_file;       // full path of remembered tape, re-mounted after F11/reboot like a disk
    // Provenance of a loaded/mounted file. Transient sources (TMP/REMOTE/WEB) are
    // never pinned as a reload reference (the file is gone after reboot); LOCAL is a
    // real SD path that persists. Old configs lack the tag → default LOCAL.
    enum FileOrigin { ORIGIN_LOCAL = 0, ORIGIN_TMP = 1, ORIGIN_REMOTE = 2, ORIGIN_WEB = 3 };
    static uint8_t  ram_file_origin;
    static uint8_t  esp32rev;
    static bool     slog_on;
    static bool     ledIndicators;
    static bool     rzx_loop;       // Snapshots > RZX loop: restart a recording when it ends
    static uint8_t  led_style;      // Interface > LED indicators > Icons: 0 = Classic (1-bit glyphs), 1 = Colour
    static bool     ide_led;        // Interface > SD / HDD / CD icon: SD + HDD/CD icons in the top-right corner (LED::drawCornerIcons)
    static bool     led_panel;      // indicators on a solid panel beside the F8 box (carved out of every renderer)
    static bool     sdLedBlink;     // blink onboard GPIO LED on physical SD card access (no-op on *_W: LED is on the radio)
    static bool     sdHighSpeed;    // Additional hardware > Overclock > SD high speed: CMD6 + up to 50 MHz SCK (PIO-SD boards); default on
    // Chip temperature calibration, whole °C added to the ADC sensor reading.
    // The RP2350 sensor is uncalibrated and per-chip offsets are real: one z0p2
    // unit reads ~55-60 C low (Vbe 0.78 V vs the typical 0.706 @27 C) with a
    // verified-good 3.28 V ADC_AVDD, while other RP2350B units read fine.
    static int8_t   temp_offset;
    // Pico-Scwong (the built-in game, src/ui/UiGame.cpp): indices into its own
    // option tables — field colour, paddle colour, paddle width (0..2), paddle
    // size/length (0..2), ball colour, ball size (0..2), player paddle speed
    // (0..2). The game clamps by modulo, so a stale value can never index out
    // of a table.
    static uint8_t  gm_field;
    static uint8_t  gm_pad;
    static uint8_t  gm_padw;
    static uint8_t  gm_padh;
    static uint8_t  gm_ballc;
    static uint8_t  gm_ball;
    static uint8_t  gm_pspd;
    static bool     AY48;
    static bool     SAA1099;
    // 0=Off, 1=AY bitbang, 2=ShamaZX, 4=GM.DLS wavetable. 3 was "Software MIDI" (the
    // procedural SoftSynth) — removed; the value is retired and demoted to 0 on load.
    static uint8_t  midi;
    static string   midi_bank;    // GM.DLS wavetable: chosen bank .bin path on SD ("" = default gm_bank.bin)
    static bool     timex_video;  // Timex SCLD video modes (port 0xFF)
    static uint8_t  dma_mode;     // 0=Off, 1=Port #0B (Z80 DMA), 2=Port #6B (zxnDMA)
    static bool     mode16col_onoff; // Pentagon 16col video mode (port #EFF7 D0)
    static uint16_t cpu_mhz;   // 252, 378, 504
    static uint16_t max_flash_freq; // MHz, default 66
    static uint16_t max_psram_freq; // MHz, default 166
    static uint16_t max_tft_freq;   // MHz, default 126
    static uint8_t  vreq_voltage;  // vreg_voltage_t enum value, default VREG_VOLTAGE_1_60
    static bool     Issue2;
    // Murmuzavr extended page count as CHOSEN/PERSISTED (64..2048; 64 = mode off). The
    // live count the emulator runs on is the global MEM_PG_CNT, read once from this in
    // ESPectrum::setup() — and deliberately NOT kept in step afterwards: MemESP indexes
    // ROM as ram[MEM_PG_CNT + romLatch], so bumping the live count while a machine runs
    // sends every ROM read past the end of the page strip. save() serialises THIS field,
    // never the live one; that is what makes the pick survive a machine switch, whose
    // MachineSwitch::commit() runs its own Config::save() after the menu's (hw
    // 2026-07-29: "MZ does not turn on the first time" — that second save re-wrote the
    // stale live value over the fresh pick).
    static uint16_t mem_pg_cnt;
    // TS-Conf RAM is FIXED at 4 MB = 256 pages: every ZX-Evo ever built has 4 MB,
    // so there is no pick (the 1/2 MB configurations were removed 2026-09-21). A
    // board whose butter budget cannot hold the whole strip runs degraded — the
    // tail pages are SD-swap and TsConf::pagePtr() answers nullptr for them
    // (see the boot check in ESPectrum::setup).
    // tsconf_clk_cap bounds the guest's SysConfig ZCLK (0/1/2 = 3.5/7/14 MHz)
    // for boards that cannot keep up with 14 MHz.
    static constexpr uint16_t TSCONF_PAGES = 256;
    static uint8_t  tsconf_clk_cap;
    // ZX Evolution BaseConf raster: 0 Pentagon / 1 60 Hz / 2 48K / 3 128K. On the real
    // board the AVR keeps it in the PCF8583 NVRAM and Scroll Lock cycles it.
    static uint8_t  evo_raster;
    // Video > Screen position (720x576 modes, Pentagon raster only): 0/1/2 = 48/60/64
    // rows of top border in the 288-row window (bottom 48/40/32). A real Pentagon shows
    // 64 top + 48 bottom lines; 288 rows cannot hold both. VIDEO::screenTopRows().
    static uint8_t  screen_top;
    // Machine > Profi/Karabas > Options > DS80 edges (720x576): what the window shows
    // where a Karabas-Pro blanks (profi_video.vhd: 12 T of border each side and 16 lines
    // above/below the paper = 152 T x 272; our window is 180 T x 288 rows, Video.h DS80_VIS_*).
    // 0 = Timed (default): every tact and row as the machine outputs it; 1 = Black
    // where a Karabas blanks, as the Karabas GO shows it. VIDEO::ds80EdgesApply().
    static uint8_t  ds80_edges;
    // VDAC2 (FT812) video board on the Z-Controller SPI (Ft812.h). Reboot-class:
    // its 1 MB RAM_G is carved out of the butter PSRAM at boot (Buffer::pageBudget).
    static bool     tsconf_vdac2;
    // Boot-only: setup() switched VDAC2 off because the butter budget could not hold it
    // (ESPectrum.cpp, VDAC2 budget guard). save() writes the user's "on" back, so the
    // board returns once GS / MoonSound leave it room.
    static bool     vdac2BootOff;
    // VDAC2 renderer: true = 2x2 box filter for 2:1 cells (Ft812Render RenderCfg::smooth)
    static bool     tsconf_vdac2_smooth;
    // VDAC2 renderer: true = per-frame adaptive palette (median cut) instead of the fixed RGB cube
    static bool     tsconf_vdac2_adapt;
    // next_clk_cap bounds the guest's nextreg 0x07 speed (0/1/2/3 = 3.5/7/14/
    // 28 MHz). Fixed at 3 (no cap): the menu row is gone and it is not persisted.
    static uint8_t  next_clk_cap;
    // Spectrum Next board (NextBoard.h): 0 = KS1 (Issue 2), 1 = KS2 (Issue 4),
    // 2 = KS3 (Issue 5: +2 MB config-mode SRAM carved in buildNextRam). Reboot-class.
    static uint8_t  next_board;
    // The page-strip length the NEXT boot of `a` needs. The single source for
    // the live MEM_PG_CNT (ESPectrum::setup) and for the boot-layout reboot
    // boundary in requestMachine()/MachineSwitch::commit() — the two must
    // never disagree, or a snapshot load across the boundary walks off the
    // page strip.
    // `rs` is the romset being requested (R_NONE = the arch's persisted slot):
    // Scorpion GMX is a 2 MB machine and needs the 128-page strip, so its rule
    // lives here too — setup() and both reboot guards must see the same number,
    // or a GMX boot reboots itself for ever (setup raises the strip to 128 and
    // then calls requestMachine, which compares against this).
    static uint32_t wantedPages(ArchIdx a, RomsetIdx rs = R_NONE) {
        if (a == A_TSCONF) return TSCONF_PAGES;
        if (a == A_ELM) return (elm_aasram && butter_psram_size() > 0) ? 256 : 128;   // the board's 2 MB URAM, 4 MB with the AA-SRAM pack (e_zxi_038)
        // SAM Coupe: 32 internal 16K pages + the external megabytes (samExtPages),
        // never fewer than the 64 the rest of the firmware assumes exist.
        if (a == A_SAM) {
            const RomsetIdx r = (rs == R_NONE) ? romSetSam : rs;
            const uint32_t n = 32 + samExtPages(r);
            return n < 64 ? 64 : n;
        }
        uint32_t n = mem_pg_cnt;
        if (n > 64 && !(a == A_PENT || a == A_P512 || a == A_P1024)) n = 64;
        // Quorum 128/256/1024 are romsets of A_PENT without the #AFF7 latch: their
        // RAM is quorumRamPages() <= 64, a Murmuzavr pick only grew the strip.
        if (n > 64 && a == A_PENT && isQuorum128Romset(rs == R_NONE ? romSetPent : rs)) n = 64;
        // GMX requires live QSPI (butter) PSRAM — without it requestMachine falls
        // the pick back to Yellow, so the strip must not grow either.
        if (a == A_SCORP && isScorpGmxRomset(rs == R_NONE ? romSetScorp : rs) &&
            n < 128 && butter_psram_size() > 0)
            n = 128;
        // ZXM-Phoenix pages 2 MB = 128 pages. Unlike GMX it reads them only
        // through the ordinary page machinery, so SD-swap backing is enough.
        if (a == A_SCORP && (rs == R_NONE ? romSetScorp : rs) == R_PHOENIX && n < 128)
            n = 128;
        // ATM-Turbo 3: 4 MB = 256 pages (#x7F7 takes a full 8-bit page number).
        if (a == A_ATM && (isAtm3Romset(rs == R_NONE ? romSetAtm : rs) ||
                           isEvoBaseRomset(rs == R_NONE ? romSetAtm : rs)) && n < 256)
            n = 256;
        return n;
    }
    static bool     rtc_enabled;  // Pentagon/Profi Mr Gluk MC146818 RTC + CMOS NVRAM (RP2350)
    // Devices > Mouse sensitivity: a Q8 multiplier on the raw HID counts before they
    // reach the Kempston X/Y counters (256 = 1 count per count). 64 — a quarter — is
    // what the divisor in mouse_apply() always was, so it is the default. The serial
    // (COM) mouse has its own scaling at packet-build time and is not affected.
    static uint16_t mouse_sens;
    // Devices > Mouse > Swap buttons: 0 Off, 1 On (left/right exchanged at the source),
    // 2 Auto — the first button pressed in the session is LEFT (hid_app.cpp).
    static uint8_t  mouse_swap;
    // Debug > PSRAM. Read once at boot (ESPectrum::setup, right after load()): false
    // makes the firmware behave as if the board had no PSRAM — the runtime twin of the
    // CMake set(PSRAM OFF) kill-switch. See board_psram_disable() in main.cpp.
    static bool     psram_enabled;
    // Debug > UART console: TX-only 115200 log on DBG_UART_TX_PIN (Debug::uart*).
    // Reboot-class — the peripherals it displaces yield only at boot. Mirrored into
    // a watchdog scratch tag so a warm reboot logs from main() entry.
    static bool     dbg_uart;
    static bool     flashload;
    static bool     tape_player;
    static volatile bool real_player;
    static bool     profi_ext_keys;  // Profi extended keyboard mode (default false)
    static bool     next_ext_keys;   // Spectrum Next PS/2 layout: Alt = EXTEND/GRAPH, Tab/\\ = video keys (Alt+~)
    static bool     tape_timing_rg;
    static bool     tape_autostart;  // auto-play tape on load + after F11/boot re-mount (default true)
    // Storage > Tape > Tape wear: 0 off, 1 light, 2 medium, 3 heavy. Emulates a
    // stretched/chewed cassette — wow, speed lurches and head dropouts, which end
    // in the ROM's own "R Tape loading error". Non-zero IGNORES flashload (a fast
    // load never generates a pulse, so it could never go wrong). See Tape.cpp.
    static uint8_t  tape_wear;
    // Pico-Zx-Player, tracks with a loop point (VGM, AY/FM tracker modules, MOD/XM,
    // TurboFM; VGMPlay's LoopCount / FadeTime): player_loops = how many times the
    // song plays to its loop point (0 = forever), player_fade = seconds of
    // fade-out over one more pass (0 = cut at the end).
    static uint8_t  player_loops;
    static uint8_t  player_fade;
    static bool     rightSpace;
    // Keyboard joystick overlays: in game mode (kbdJoy) these keys are pad controls only
    // and go through the pad profile like a real pad (InputRules.cpp key()).
    static bool     wasd;       // W A S D + L (fire) K (fire 2)
    static bool     kjArrows;   // arrows + LCtrl (fire) RCtrl (fire 2)
    static bool     kjNumpad;   // numpad 1-9, 0 / + . fire, * Start, - Select
    enum BPType : uint8_t { BP_PC=0, BP_PORT_READ=1, BP_PORT_WRITE=2, BP_MEM_WRITE=3, BP_MEM_READ=4, BP_NONE=0xFF };
    struct BreakPoint { uint16_t addr = 0xFFFF; BPType type = BP_NONE; };
    static constexpr int MAX_BREAKPOINTS = 20;
    static BreakPoint breakPoints[MAX_BREAKPOINTS];
    static int numBreakPoints;
    // Per-type cached counts for fast-path skip
    static int numPcBP;
    static int numPortReadBP;
    static int numPortWriteBP;
    static int numMemWriteBP;
    static int numMemReadBP;
    // PC breakpoints are checked on EVERY instruction; a full scan of the 20
    // slots was 9% of core0 time with one breakpoint set (they persist in NVS,
    // so a forgotten one costs every session — PC profile, Next, 2026-09-25).
    // One bit per low byte of the address, rebuilt by recountBP: the scan runs
    // only on a matching low byte.
    static uint32_t bpPcFilter[8];
    static inline bool pcBreakHit(uint16_t pc) {
        return ((bpPcFilter[(pc >> 5) & 7] >> (pc & 31)) & 1) && hasBreakPoint(pc, BP_PC);
    }
    static void recountBP() {
        numBreakPoints = numPcBP = numPortReadBP = numPortWriteBP = numMemWriteBP = numMemReadBP = 0;
        for (int i = 0; i < 8; i++) bpPcFilter[i] = 0;
        for (int i = 0; i < MAX_BREAKPOINTS; i++) {
            if (breakPoints[i].type == BP_NONE) continue;
            numBreakPoints++;
            switch (breakPoints[i].type) {
                case BP_PC: numPcBP++;
                    bpPcFilter[(breakPoints[i].addr >> 5) & 7] |= 1u << (breakPoints[i].addr & 31);
                    break;
                case BP_PORT_READ: numPortReadBP++; break;
                case BP_PORT_WRITE: numPortWriteBP++; break;
                case BP_MEM_WRITE: numMemWriteBP++; break;
                case BP_MEM_READ: numMemReadBP++; break;
                default: break;
            }
        }
    }
    static bool hasBreakPoint(uint16_t addr, BPType type) {
        for (int i = 0; i < MAX_BREAKPOINTS; i++)
            if (breakPoints[i].addr == addr && breakPoints[i].type == type) return true;
        return false;
    }
    // Legacy: check any BP_PC at addr
    static bool hasBreakPoint(uint16_t addr) { return hasBreakPoint(addr, BP_PC); }
    static bool addBreakPoint(uint16_t addr, BPType type) {
        if (hasBreakPoint(addr, type)) return false;
        for (int i = 0; i < MAX_BREAKPOINTS; i++) {
            if (breakPoints[i].type == BP_NONE) {
                breakPoints[i] = {addr, type};
                recountBP();
                return true;
            }
        }
        return false;
    }
    static bool addBreakPoint(uint16_t addr) { return addBreakPoint(addr, BP_PC); }
    static bool removeBreakPoint(uint16_t addr, BPType type) {
        for (int i = 0; i < MAX_BREAKPOINTS; i++) {
            if (breakPoints[i].addr == addr && breakPoints[i].type == type) {
                breakPoints[i] = {0xFFFF, BP_NONE};
                recountBP();
                return true;
            }
        }
        return false;
    }
    static bool removeBreakPoint(uint16_t addr) { return removeBreakPoint(addr, BP_PC); }
    static void removeBreakPointAt(int idx) {
        if (idx >= 0 && idx < MAX_BREAKPOINTS) {
            breakPoints[idx] = {0xFFFF, BP_NONE};
            recountBP();
        }
    }
    static const char* bpTypeName(BPType t) {
        switch(t) {
            case BP_PC: return "PC";
            case BP_PORT_READ: return "PR";
            case BP_PORT_WRITE: return "PW";
            case BP_MEM_WRITE: return "MW";
            case BP_MEM_READ: return "MR";
            default: return "??";
        }
    }
    static uint8_t  joystick;
    // The joystick type the pad drives NOW: `joystick`, except on the Spectrum
    // Next, where NR 0x05 (set by TBBLUE.FW from config.ini) owns it.
    static uint8_t  joyLive();
    static uint8_t  kempPortLive();
    static uint16_t joydef[14];
    // True when pad control `slot` is assigned a KEYBOARD key (not None, not a
    // joystick action): the control then presses that key and nothing else.
    static bool     joyKeyTarget(int slot);
    // Kempston bit (0..7) a joydef target drives, -1 = none (VK_NONE, Select, a key).
    static int      kempstonBit(uint16_t target);
    // Joystick > Setup mode: every pad press shows what it does in the top border
    // while the game runs. Runtime only, never saved.
    static bool     joySetup;
    static uint8_t  AluTiming;
    static uint8_t  ayConfig;
    static uint8_t  turbosound;
    // TurboSound FM (2 x YM2203). Gates the #F8..#FF pseudo-register family on
    // #FFFD, the OPN status read and the FM synthesis (OpnFm / TsfmSubsys).
    static uint8_t  tsfm;
    // YMF262/OPL3 sound card (AlexZor DivMMC VGM player: address/data pairs on
    // ports #C4/#C5 and #C6/#C7). Gates the port decode and OplFm/OplSubsys.
    static uint8_t  opl3;
    // ZXM-MoonSound (Mick's YMF278B/OPL4 card): the FM half is the OPL3 above
    // (#C4-#C7, brought up with it), the wavetable half answers #7E/#7F outside
    // TR-DOS. Its 2 MB YRW801 ROM (from SD) + 1 MB SRAM live in butter PSRAM,
    // claimed once in setup(), so the switch is reboot-class.
    static bool     moonsound;
    // PI-CARD MUSICA (HRDY) emulation on #63/#67: the esxDOS "Tracker player" /
    // WC plugins hand MOD/S3M/XM/IT/MID files to it over the bus and the
    // Pico-Zx-Player's decoders play them beside the machine. Reboot-class (the
    // ring is claimed in setup()), QSPI PSRAM only.
    static bool     pimusica;
    // Creative Music System (2x SAA1099 @7.159 MHz, #FF family / A9 select)
    // and 2x SN76489 (#C9/#CD) — the same VGM-player card family.
    static uint8_t  cms;
    static uint8_t  sn76489;
    // SN76489 master clock pick: 0 = 3.579545 MHz (SMS/VGM default),
    // 1 = 2 MHz, 2 = 4 MHz. Every dual-SN arcade rip in the wild is 2 or
    // 4 MHz (Sega System 1/2), and a plugin streaming raw register writes
    // cannot rescale 2 MHz periods up (10-bit overflow) — so the clock has
    // to be an emulator setting.
    static uint8_t  sn_clock;
    // YM2413 (OPLL) — the same VGM-player card family, addr #C0 / data #C1.
    static uint8_t  ym2413;
    // Is there a SECOND PSG? A TurboSound FM board is a TurboSound board — it is
    // literally two YM2203s, each an AY plus an FM half — so enabling TSFM has to
    // bring AySound chip1 up too. Without this, ayChipFor()'s "chip1 missing ->
    // use chip0" fallback lands every chip-1 PSG write of a TFM tune on chip 0.
    static bool twoAyChips() { return turbosound != 0 || tsfm != 0 || arch == A_ELM; }
    // The running machine is a +2A/+3: the +3 romset over the 128K arch (like +2).
    static bool isPlus3() { return arch == A_128K && isPlus3Romset(romSet); }
    // ...and it is the +3e: the +3 with IDEDOS, which brings the 8-bit IDE interface.
    static bool isPlus3e() { return arch == A_128K && isPlus3eRomset(romSet); }
    // The running machine is a Timex TC2068: the 2068 romset over the 48K arch. It
    // brings the SCLD horizontal MMU (#F4), the EX-ROM, a DOCK cartridge port and an
    // AY-3-8912 on #F5/#F6 — see src/speccy/machines/Timex.cpp and Z80Ops::isTc2068.
    static bool isTc2068() { return arch == A_48K && isTc2068Romset(romSet); }
    // ...either Timex, i.e. "the SCLD is this machine's ULA".
    static bool isTimex() { return arch == A_48K && isTimexRomset(romSet); }
    // Leningrad-1 / Leningrad-2 (ArchRom.h isLeningradRomset, machines/Leningrad.h).
    static bool isLeningrad() { return arch == A_48K && isLeningradRomset(romSet); }
    // Quorum 64 (ArchRom.h isQuorum64Romset, machines/Quorum.h): a 48K with no ULA.
    static bool isQuorum64() { return arch == A_48K && isQuorum64Romset(romSet); }
    // PK Hobbit (ArchRom.h isHobbitRomset, machines/Hobbit.h): a 48K with no ULA.
    static bool isHobbit() { return arch == A_48K && isHobbitRomset(romSet); }
    // Quorum-1024+ in its "Quorum" raster (timing diagram, machines/Quorum.h): the
    // Pentagon renderer on a 312-line 69888 T frame, INT 8 lines later.
    // Quorum 1024 (the 1024+ board): the "Quorum" raster (its timing diagram) unless the
    // guest set #00 D2 = Pentagon raster (Quorum::pentRaster). Out of line: reads Quorum.
    static bool isQuorumKvRaster();
    static bool trdosBaseOwnedByMachine();
    static bool isAtm1()  { return arch == A_ATM && isAtm1Romset(romSetAtm); }
    // ZX Evolution BaseConf: the ATM arch on the Pentagon raster (71680 T, 48.83 Hz).
    static bool isSam() { return arch == A_SAM; }
    static bool isEp() { return arch == A_ENT; }
    static bool isElm() { return ELEMENT_ZX && arch == A_ELM; }   // constant false with ELEMENT_ZX=0
    static bool isEvoBase() { return arch == A_ATM && isEvoBaseRomset(romSetAtm); }
    static bool isScorpEvo() { return arch == A_SCORP && isScorpEvoRomset(romSetScorp); }
    // Both ZX-Evo configurations that run the Pentagon raster (320 lines x 224 T).
    // ZX Evolution BaseConf raster (Config::evo_raster = the AVR's MODES_RASTER, video_sync_v.v
    // modes_raster): 0 Pentagon (320 x 224 = 71680 T), 1 60 Hz (262 lines = 58688 T),
    // 2 48K (69888 T, contended), 3 128K (311 x 228 = 70908 T, contended).
    static bool isEvoPentRaster() { return (isEvoBase() && evo_raster == 0) || isScorpEvo(); }
    static bool isEvo60Raster()   { return isEvoBase() && evo_raster == 1; }
    static bool isEvo48Raster()   { return isEvoBase() && evo_raster == 2; }
    static bool isEvo128Raster()  { return isEvoBase() && evo_raster == 3; }
    // eLeMeNt ZX personalities (e_zxi_000, armed at reset): 00 ZX48 and 09 Didaktik Gama
    // take the 48K raster and contention, 01 128/+2 and 03 128+2A the 128K ones (+2A with
    // its own INT length, contention pattern and #1FFD paging), 05-08 the Pentagon's.
    static bool isElm48Raster()   { return isElm() && (g_elm_personality == 0 || g_elm_personality == 9); }
    static bool isElm128Raster()  { return isElm() && (g_elm_personality == 1 || g_elm_personality == 3); }
    static bool isElmPentRaster() { return isElm() && !isElm48Raster() && !isElm128Raster(); }
    static bool isElmPlus3()      { return isElm() && g_elm_personality == 3; }
    // ...or the +3 (divIDE): the same IDEDOS ROM built for a divIDE card, so the disk
    // is on divIDE's #A3..#BF taskfile and the bus is 16 bits (DivideIde.h).
    static bool isPlus3Div() { return arch == A_128K && isPlus3DivRomset(romSet); }
    static uint8_t  covox;
    // CPU turbo picked by the user (0..3 = 3.5/7/14/28 MHz), NVS-persisted.
    // Feeds ESPectrum::multUser at setup; the live speed may differ (EFF7 D4).
    static uint8_t  turbo;
    static uint8_t  soundrive;          // 0=Off, 1=On, 2=Auto (Profi only)
    static bool soundriveEnabled();     // resolves Auto against current arch
    static uint8_t  gs_enabled;
    static uint8_t  gs_ram_size;
    static uint8_t  gs_clock;   // 0=12MHz 1=13MHz 2=14MHz 3=20MHz 4=24MHz
    // NeoGS clock override. The card's own firmware selects one of 24/12/20/10 MHz
    // through GSCFG0 CKSEL and normally that is what we emulate (0 = Auto). The
    // emulated GS-Z80 costs ~21 RP2350 cycles per T-state, so 24 MHz needs the
    // whole of core1 at 504 MHz and is out of reach at 378 — forcing a lower clock
    // trades the firmware's per-sample T-state budget (exactly what a real card
    // clocked down has) for an output rate the emulator can actually sustain.
    // The 37.5 kHz DAC tick is a divider of the clock, so pitch/tempo are unaffected.
    static uint8_t  ngs_clock;  // 0=Auto(fw) 1=24MHz 2=20MHz 3=12MHz 4=10MHz
    static uint8_t  joy2cursor;
    static uint8_t  secondJoy;
    static uint8_t  kempstonPort;
    static bool     frame_skip;   // Video > Frame skip (ESPectrum::frameSkipDecide)
    // Frames not drawn in a row before one is drawn whatever the delay (frameSkipDecide and
    // the eLeMeNt frame-end give-up). Was a 4/8/16 menu row; 8 fixed (owner 2026-11-24):
    // 4 cost PF2026 its music at 378 MHz, 8 still keeps the picture at >= ~6 FPS.
    static constexpr uint8_t frame_skip_max = 8;
    static bool kbdJoy;   // keyboard game mode: the overlays above are on (ScrollLock / Ctrl+J)
    static uint8_t scanlines;
    // CRT filter. 0=Off; 1..3 = Soft/Medium/Strong with a soft 4-pixel-pitch mask
    // profile; 4..6 = the same three strengths with a hard 2-pixel-pitch grille.
    // Purely palette-level (gamma + phosphor tint + black lift, plus a mask built
    // from the output pixels each palette index already owns), so it costs zero
    // scanout cycles. Composes with scanlines, which own the vertical axis — the two
    // together give a full dot mask.
    static uint8_t crt_filter;
    // Video > Remaster: 0 Off, 1 Scale2x, 2 Remaster = Scale2x + light and shadow tones
    // (host only: host/host_main.cpp remasterFrame, when the frame is presented), 3 Tones
    // = the board's version (src/speccy/video/Remaster.h; the board shows Off / Tones).
    static uint8_t host_remaster;
    // Video > Clash fix: sprites keep their own colour (src/speccy/video/Declash.h).
    static bool declash;
    // Video > De-dither / TV soft (src/speccy/video/Remaster.h), and the three picture
    // filters as Remaster::setMode takes them (host_remaster 3 = Tones).
    static bool fx_dedither;
    static bool fx_soft;
    static uint8_t pictureFx() { return (uint8_t)((host_remaster == 3 ? 1 : 0) | (fx_dedither ? 2 : 0) | (fx_soft ? 4 : 0)); }
    static uint8_t render;
    // Debug > Paper: false = the paper area is not rendered; the border state
    // machine paints straight through it (per-T-state, like top/bottom border),
    // showing the border colour "under" the paper — for border-timing debugging.
    static bool render_paper;
    // Video > Hide border: the 256x192 paper is scaled up to fill the framebuffer
    // (5/4 at 640x480, 11/8 x 5/4 or 3/2 with an 8-px frame at 720-wide) and the
    // border machine is parked. Applied at the next EndFrame (VIDEO::blRecalc).
    static bool render_border;
    static uint8_t persist_slot;
    // Options > Save/Load my settings: the profile slot this config was last
    // saved to or loaded from (1..CONFIG_PROFILE_SLOTS; 0 = none). Shown on both
    // menu rows and used to focus their lists.
    static uint8_t profile_slot;

    static bool TABasfire1; 

    static bool betadisk;       // TR-DOS interface enabled
    static bool trdosFastMode;
    static bool trdosAutoBoot;  // inject a "boot" file into TRD/SCL images that lack one
    static uint8_t trdosSoundLed; // 0=Off, 1=Led, 2=Sound, 3=Sound+Led
    static uint8_t trdosBios; // 0=5.03, 1=5.04TM, 2=5.05D, 3=Custom (flashable), 4=6.11e, 5=5.04T
    // Point rom[4] at the TR-DOS picked by `v` (a trdosBios value) and register its
    // overlay over the 5.04T base — none for 5.04T itself and Custom, which are whole
    // images in flash and so are never materialised into PSRAM. One place for
    // requestMachine and the menu hook.
    static void bindTrdosRom(uint8_t v);
    // ALF cartridge: 0 = built-in default "Elf-1" (256KB, in flash); >0 = a cartridge
    // loaded into the shared flash region (gm_bank region), value = size in 16K banks.
    static uint8_t alfCartBanks;
    // Pending ALF cartridge to flash into the shared region at next boot (set by the
    // menu, reboot, then early-boot provisioner flashes it and clears this). Empty =
    // nothing pending. Deferred to boot because a large synchronous flash with
    // multicore_lockout deadlocks the HDMI ISR (same reason gm_bank is boot-flashed).
    static string alfCartPath;
    // Timex DOCK cartridge (.dck) mounted in the TC2068's cartridge port. Persisted
    // like a mounted disk, so the cartridge is still in the slot after a reboot —
    // which is what makes it start again (the HOME ROM probes the DOCK at reset).
    static string dckCartPath;
    // ZX Interface 2 ROM cartridge in the 48K (If2.h). Persisted like the DOCK slot,
    // so the cartridge is still plugged in after a reboot.
    static string if2CartPath;
    static bool driveWP[4];   // TR-DOS per-slot write protect (Drive A..D)
    static uint8_t esxdos;   // 0=OFF 1=DivMMC 2=DivIDE 3=DivSD
    // esxDOS ROM release: 0 = 0.9.0, 1 = 0.8.9. The two do not share a card: 0.9.0
    // boots only from a /SYS of its own version. 0.8.9 lives in .psramroms, so
    // DivMMC::init falls back to 0.9.0 when !FlashRoms::romsUsable().
    static uint8_t esxdos_ver;
    // Unified hd0/hd1 image slots — [0]=hd0, [1]=hd1.
    // DivMMC uses hd0 only; DivIDE uses both.
    static string esxdos_hdf_image[2];
    static uint8_t mb02;     // 0=OFF 1=ON (MB-02+ disk interface, mutually exclusive with TR-DOS/DivMMC)
    static bool mb02WP[4];   // MB-02+ per-slot write protect
    static string mb02DiskFile[4]; // remembered MB-02+ disk paths; survive the interface being disabled
    static uint8_t mb02SoundLed;// MB-02+ disk sound & LED: 0=Off, 1=Led, 2=Sound, 3=Sound+Led
    // ZX Spectrum +3 disk interface (uPD765 + .dsk). Drive A: and B: only — the +3
    // decodes US0 alone, so there is no third unit to remember.
    static bool p3WP[2];         // per-drive write protect
    static string p3DiskFile[2]; // remembered paths; survive the machine being switched away
    static uint8_t opus;         // 0=OFF 1=ON: Opus Discovery (48K/128K/+2; drives = the SAM pair, .opd/.opu)
    static uint8_t opus_rom;     // Opus ROM: 0 = 2.22, 1 = QuickDOS 2.31
    static uint8_t if1;          // 0=OFF 1=ON: ZX Interface 1 + Microdrives (48K/128K/+2, If1.h)
    static string mdvFile[8];    // Microdrives 1-8 (If1::DRIVES): remembered .mdr paths
    static uint8_t multiface;    // 0=OFF 1=ON: Multiface 128 (48K/128K/+2; the NMI hot key is its button)
    static uint8_t plusd;        // 0=OFF 1=ON: MGT Plus D (48K/128K; its drives are the SAM pair, samWP/samDiskFile)
    static bool samWP[2];        // SAM Coupe drives 1/2: write protect
    static string samDiskFile[2]; // SAM Coupe drives 1/2: remembered paths
    static bool samKeepTmp;      // a /tmp disk launch must survive the reboot of a machine switch
    static bool epWP[2];         // Enterprise EXDOS A:/B:: write protect
    static string epDiskFile[2]; // Enterprise EXDOS A:/B:: remembered paths
    static bool epKeepTmp;       // the Enterprise twin of samKeepTmp
    static bool lxWP[2];         // Camputers Lynx drives 0/1: write protect
    static string lxDiskFile[2]; // Camputers Lynx drives 0/1: remembered paths
    static bool lxCrt;           // Lynx: pixels 1.25 wide (a PAL CRT), the line stretched 5:4 in half pixels
    static bool lxCasBlank;      // Lynx 48K/96K: a plane goes dark while the CPU has its CAS (as on the board)
    static bool lxTapeSnd;       // Lynx: hear the tape in LOAD / SAVE (the board is silent)
    static uint8_t lxJoy;        // the Lynx socket of pad 1: 0 left (port 7A), 1 right (7B); pad 2 has the other
    static bool lxKeepTmp;       // the Lynx twin of samKeepTmp
    // Speedlock's protection reads one sector twice and expects the reads to differ;
    // the dumps carry a single copy, so the difference is manufactured. On by default,
    // matching Fuse, and self-suppressing on a dump that records the variation for real.
    static bool p3_speedlock;
    // Transfers normally take the real 32 us per byte, which is what lights the drive
    // lamp and keeps timed loaders honest. This collapses that for the impatient.
    static bool p3_fastdisk;
    static bool zcontroller; // Z-Controller SD on ports 0x77/0x57 (its own card beside esxDOS: DivMMC.h)
    // The media of the two SD interfaces, the way an IDE slot is served off the card
    // (ide_raw below): esxDOS's card is the window esx_raw_lba/len of the real card
    // (DivSD always; DivIDE hd0 when esx_raw != 0: 1 = read-only, 2 = writable, 0 =
    // the hd0 image), the Z-Controller's is the image zc_image, or the window
    // zc_raw_lba/len when that is empty. A length of 0 = to the end of the card, 0/0 =
    // the whole card (what both did before the windows existed).
    static uint8_t  esx_raw;
    static uint32_t esx_raw_lba, esx_raw_len;
    static string   zc_image;
    static uint32_t zc_raw_lba, zc_raw_len;
    // Write protect of the IDE / esxDOS / Z-Controller media, F2 on their rows the
    // way a Beta drive has it: bit s of ide_wp / esx_wp = slot s (DivSD: bit 0 = the
    // card), zc_wp = the ZC's image or window. A card window served to an IDE slot or
    // DivIDE hd0 keeps its own ide_raw / esx_raw (1 = read-only, 2 = writable): that
    // one starts read-only and its F2 goes through the raw-write confirmation.
    static uint8_t  ide_wp, esx_wp;
    static bool     zc_wp;
    // The SD partition mounted as the "SD2:" volume (1-8, MBR + EBR numbering), 0 =
    // none. Set from the F5 locations level, remembered so an "SD2:/..." tape or
    // disk image reopens at the next boot (fs/SdVolumes).
    static uint8_t  sd2_part;
    // eLeMeNt ZX: the personality picked in Machine > eLeMeNt ZX while ANOTHER machine
    // was running (the FRAM is not loaded then); Elm::bootSettings writes it into the
    // FRAM e_zxi_000 at the next eLeMeNt boot and clears it. 0xFF = none.
    static uint8_t  elm_pers_req;
    static bool elm_aasram;  // eLeMeNt ZX: the AA-SRAM 2 MB expansion is fitted (e_zxi_038 bit 0, read at boot for the page strip)
    static uint8_t ide_scheme;   // IDE/HDD: 0=OFF 1=NEMO 2=PROFI (mutually exclusive with esxDOS DivMMC/DivIDE)
    static string ide_image[2];  // IDE hd0/hd1 image paths ([0]=master, [1]=slave)
    static uint16_t ide_chs[2][3]; // per-slot geometry override [C,H,S]; 0,0,0 = auto-detect
    // Where an IDE slot's sectors come from: 0 = the .hdf in ide_image[],
    // 1 = the SD card itself, read-only, 2 = the SD card with writes. Sectors
    // go straight to the card the way DivSD serves esxDOS (raw sector reads /
    // writes on the FatFs drive), through a WINDOW of the card: [ide_raw_lba,
    // +ide_raw_len) in CARD sectors, and the guest's LBA 0 is the first of them.
    // A window rather than the whole card, and read-only rather than writable,
    // because writing to a card at the wrong sector destroys the firmware's own
    // files — a raw slot writes only what the user asked for, and only after
    // they said so. ide_raw_len == 0 means "to the end of the card".
    static uint8_t ide_raw[2];
    static uint32_t ide_raw_lba[2];
    static uint32_t ide_raw_len[2];
    // Guest-visible serial port: the ZiFi FIFO window (#xxEF), the 16550 window and
    // the ZX UNO pair (#FC3B/#FD3B), all bridged to the ESP link. Independent of
    // wifi_enabled — with WiFi off this is a PLAIN UART the guest owns end to end
    // (nothing in the firmware then writes AT commands into it), which is how an
    // Arduino or any other serial device is talked to from the emulated machine.
    static uint8_t zifi_enabled; // 0=Off, 1=ZiFi NIC
    // ZiFi UART pins: 0xFF = OFF (the default), else explicit TX/RX; 0xFE = "board default"
    // of the cards saved up to 1.1.8, gone after load() (BoardPins::migrateDefaultPins)
    // (resolved via BoardPins). See BoardPins.h / Network → GPIO picker.
    static uint8_t zifi_tx_pin;
    static uint8_t zifi_rx_pin;
    // ESP-01 transport: 0=GPIO UART (zifi_tx_pin/rx_pin), 1=USB-CDC (CH340/CP210x/
    // FTDI dongle on the USB host port). RP2350 + KBDUSB only. See Network→ESP01.
    static uint8_t zifi_transport;
    static uint32_t zifi_baud;  // ESP-01S UART rate (115200 default; raised via AT+UART_CUR)
    static string wifi_ssid;
    static string wifi_pass;
    // WiFi master switch: owns host networking (FTP/SSH/WEB) and, with a saved SSID,
    // triggers the boot auto-connect. Fully independent of the NIC in BOTH
    // directions — the NIC never brings WiFi up, and WiFi is not a prerequisite for
    // the NIC. Persisted in wifi.cfg under the legacy key "autoconnect" so
    // pre-existing configs migrate for free.
    static bool wifi_enabled;
    static signed char wifi_tz; // SNTP timezone offset in hours (wifi.cfg key "tz")
    // Boot-time SNTP: the only thing in the firmware that talks to the link on its
    // own after the join. Off leaves the ESP joined but never asks it the time —
    // the setting exists because that poll is AT traffic on a UART the user may be
    // sharing with something else. wifi.cfg key "sntp"; absent = on (legacy).
    static bool sntp_auto;
    // Network file-transfer client (Network → File transfer). Stored in wifi.cfg.
    // Passwords are NOT persisted (re-prompted each session).
    static string   net_host;   // last remote host
    static string   net_user;   // last username
    static uint16_t net_port;   // last port (0 = protocol default: 21 FTP / 22 SFTP)
    static uint8_t  net_proto;  // 0 = FTP, 1 = SFTP
    static string   net_dl_dir; // last SD folder a file was downloaded into
    static string   snap_export_dir; // last folder a snapshot was converted into (storage.nvs "snap_exp")
    static string   net_ul_dir; // last SD folder a file was uploaded from
    // Archive download catalog (Network → Download archive). Either a bare
    // "host"/"host:port" → dynamic /v1 server over plain HTTP, or a base URL with
    // a path (e.g. "drewpo28.github.io/pico-spec-catalog", https assumed) → static
    // GitHub-Pages tree fetched over TLS. See HttpCatalogFs. Empty = unset.
    static string   catalog_host;
    static uint16_t catalog_port; // dynamic mode only (0 = 80)
    // Last F5 browse location across ALL sources (so F5 reopens where you left off,
    // like the SD ALL_Path does). One global value, tab-separated:
    //   "L"                                   → Local (SD); path is ALL_Path
    //   "W\t<siteId>\t<path>"                  → Web catalog source + cur_path
    //   "R\t<host>\t<port>\t<proto>\t<user>\t<path>" → remote (match a saved remote)
    // Empty → none (F5 opens Local SD). Stored in wifi.cfg.
    static string   last_loc;
    static void loadWifiConfig();
    static void saveWifiConfig();
    static bool audioDriverOnBoard(uint8_t drv);   // Audio > Driver value this board has pins for

    // Saved FTP/SFTP connections (Network → F5 → Remote). Stored in
    // CONFIG_DIR/remotes.tsv, one tab-separated line per connection:
    //   proto \t host \t port \t user \t savepass \t pass \t alias \t path
    // The password is only written when savepass=1 (else re-prompted at connect). `alias`
    // is an optional display name (shown instead of user@host:port). `path` is an optional
    // start directory — on connect the browser cd's straight into it. (path is the last
    // field so older 7-field lines stay readable.)
    struct Remote {
        string   host, user, pass, alias, path;
        uint16_t port;
        uint8_t  proto;     // 0 = FTP, 1 = SFTP
        bool     savepass;
    };
    static const int MAX_REMOTES = 16;
    // Load saved remotes into `out` (array of `cap` entries). Returns count loaded.
    static int  loadRemotes(Remote* out, int cap);
    // Persist `count` remotes from `list` to remotes.tsv (overwrites).
    static void saveRemotes(const Remote* list, int count);
    
    static signed char aud_volume;
    static uint8_t audio_boost;

    // Video mode enum.  The value IS the NVS byte, so entries are APPEND ONLY and
    // nothing may be inferred from the ordering (isFullBorder*() used to compare
    // with >= and had to be rewritten as explicit tests when 4..7 arrived).
    enum {
        VM_640x480_60  = 0,  // 640x480@60Hz (default)
        VM_640x480_50  = 1,  // 640x480@50Hz (arch-dependent timing)
        VM_720x480_60  = 2,  // 720x480@60Hz half border
        VM_720x576_50  = 3,  // 720x576@50Hz full border
        // "Fast" set: the four above at a 37.8 MHz pixel clock instead of
        // 25.2 MHz — same geometry, x1.5 the refresh.  Needs sys_clk 378 MHz
        // (the only clock where the PIO divider comes out a clean 1.0), and
        // forces V-Sync off, since the emulated frame rate would follow the
        // display's.  See the table in src/drivers/graphics/graphics.c.
        VM_640x480_90  = 4,  // 640x480@90Hz   (90.17)
        VM_640x480_75  = 5,  // 640x480@75Hz   (73.37 Pentagon / 75.24 48K / 75.12 128K)
        VM_720x480_90  = 6,  // 720x480@90Hz   half border (90.17)
        VM_720x576_75  = 7,  // 720x576@75Hz   full border, arch-dependent as above
        // 1024x768@59.04 (54 MHz pixel), HDMI only, sys_clk 540 only: the centre
        // 256x192 of the 320x240 framebuffer at x4 (no border). Forces V-Sync off.
        VM_1024x768_59 = 8,
        // The same 1024x768@59 at x3: the whole 320x240 framebuffer (border too) as
        // 960x720 centred. The HDMI converter runs one byte per output pixel.
        VM_1024x768_59X3 = 9,
        // 800x600 @50 per machine, HDMI only: x3 at CPU 378 (the centre 264x200 of
        // the 320x240 framebuffer, i.e. the paper and a thin border) and x2 at CPU
        // 504 (the 360x288 full-border framebuffer, centred).
        VM_800x600_X3  = 10,
        VM_800x600_X2  = 11,
        // 720x576 @50 with a 16:9 AVI InfoFrame (VIC 18 where the timing is CEA 576p,
        // i.e. at 540): the 360x288 fb x1.5 in the centre 540 px, bars either side —
        // a 4:3 picture the sink shows with the right shape on a 16:9 screen. HDMI on
        // HSTX (TMDS expander) only for now; same timing as VM_720x576_50.
        VM_720x576_169 = 12,
        // 1280x720 (16:9): the 320x240 fb x3 = 960x720 in the centre, 160-px bars.
        // HDMI on HSTX (TMDS expander) only, CPU 378 (75.6 MHz, 1980-px CEA 720p50
        // line) or 540 (54 MHz, 1440-px line). One of the "big" modes.
        VM_1280x720_X3 = 13,
        // 1440x576 (16:9, CEA VIC 30 timing at 540): the 360x288 fb x3 across (1080
        // px in the centre, 180-px bars) and x2 down. PIO and HSTX, CPU 504 / 540.
        VM_1440x576_X3 = 14,
        // The 60 Hz twins, for sinks that refuse 50 Hz (V-Sync off: the machine is still
        // 50 Hz). 1280x720 @60 x3: HSTX @378 only. 1440x480 @60 x3 (CEA VIC 15 at 540):
        // the 360x240 fb x3 across, x2 down, PIO and HSTX @504/540.
        VM_1280x720_60 = 15,
        VM_1440x480_60 = 16,
        VM_LAST        = VM_1440x480_60,
    };

    // sys_clk the "fast" modes need; anything else cannot give the PIO a clean
    // divider for a 378 MHz TMDS clock.
    static const uint16_t VM_FAST_CPU_MHZ = 378;

    static constexpr bool isFastVideoMode(uint8_t vm) { return vm >= VM_640x480_90 && vm <= VM_720x576_75; }
    // sys_clk 540 MHz: every standard mode switches to its 27 MHz twin, and the
    // 1024x768 x4 mode exists only there. Needs ~1.80 V on the boards tried.
    static const uint16_t CPU_540_MHZ = 540;
    // sys_clk 630 MHz (PLL VCO 1260 / 2 / 1). HDMI on PIO runs the standard 25.2 MHz
    // modes at divider 2.5 (half-integer, like 1.5 at 378), VGA on PIO at 25 / 30
    // exactly. HDMI on HSTX cannot make clk_hstx 126 (630 / 5, the field stops at 4):
    // it runs 31.5 MHz twins at clk_hstx 157.5 = 630 / 4 (graphics_630_mode); VGA on
    // HSTX the same twins' 26.25 MHz VGA timing (157.5 / 6). Not offered with PIO-USB (630 / 48 is
    // not whole) nor on SOFTTV / TV / TFT. Needs ~1.90-2.00 V. No big modes and no
    // 90/75 Hz set at 630.
    static const uint16_t CPU_630_MHZ = 630;
    static constexpr bool isXgaVideoMode(uint8_t vm) { return vm == VM_1024x768_59 || vm == VM_1024x768_59X3; }
    static constexpr bool isXga3VideoMode(uint8_t vm) { return vm == VM_1024x768_59X3; }
    // The HDMI-only "big" modes and the CPU clocks that run them (a clean PIO divider):
    // 1024x768 at 540 (59 Hz) or 504 (50 Hz per machine), 800x600 x3 at 378, x2 at 504.
    static constexpr bool isBigVideoMode(uint8_t vm) { return (vm >= VM_1024x768_59 && vm <= VM_800x600_X2) || vm == VM_1280x720_X3 || vm == VM_1440x576_X3
                                                                     || vm == VM_1280x720_60
                                                                     || vm == VM_1440x480_60; }
    // HSTX (TMDS expander only): clk_hstx = pixel x 5 = clk_sys / 1..4, and an ODD
    // divider has no 50% duty here. 1024x768: 50.4 MHz pixel (clk_hstx 252) at 252 /1
    // and 504 /2, 75.6 MHz at 378 /1, 54 MHz at 540 /2. 800x600: 50.4 MHz at 252 /1
    // and 504 /2, 37.8 MHz at 378 /2, 54 MHz at 540 /2. The RAW back-end offers none.
    static constexpr bool bigModeClockOkHstx(uint8_t vm, uint16_t mhz) {
        return vm == VM_1440x576_X3 ? (mhz == 252 || mhz == 504 || mhz == 540)
             : vm == VM_1280x720_60 ? mhz == 378
             : vm == VM_1440x480_60 ? (mhz == 252 || mhz == 504 || mhz == 540)
             : isBigVideoMode(vm) ? (mhz == 252 || mhz == 378 || mhz == 504 || mhz == 540)
             : true;
    }
    // PIO: 1024x768 at 504 (50.4 MHz, 1.0) / 540 (54 MHz, 59 Hz); 800x600 x3 / x2 at
    // 378 (37.8 MHz, 1.0), 504 (33.6 MHz, 1.5) and 540 (36 MHz, 1.5).
    static constexpr bool bigModeClockOkPio(uint8_t vm, uint16_t mhz) {
        return isXgaVideoMode(vm) ? (mhz == 540 || mhz == 504)
             : (vm == VM_1280x720_X3 || vm == VM_1440x576_X3) ? (mhz == 504 || mhz == 540)
             : vm == VM_1280x720_60 ? false
             : vm == VM_1440x480_60 ? (mhz == 504 || mhz == 540)
             : isBigVideoMode(vm) ? (mhz == 378 || mhz == 504 || mhz == 540)
             : true;
    }
    static constexpr uint16_t bigModePrefClockHstx(uint8_t vm) { return (vm == VM_800x600_X3 || vm == VM_800x600_X2 || vm == VM_1280x720_X3 || vm == VM_1280x720_60) ? 378 : 504; }
    static constexpr uint16_t bigModePrefClockPio(uint8_t vm) { return vm == VM_800x600_X3 ? 378 : 504; }
#if defined(BOARD_UNIVERSAL) && BOARD_UNIVERSAL
    // Universal image: the back-end is picked per board at boot (HDMI_HSTX_RT).
    static bool bigModeClockOk(uint8_t vm, uint16_t mhz) {
        return HDMI_HSTX_RT == 2 ? bigModeClockOkHstx(vm, mhz) : bigModeClockOkPio(vm, mhz);
    }
    static uint16_t bigModePrefClock(uint8_t vm) {
        return HDMI_HSTX_RT == 2 ? bigModePrefClockHstx(vm) : bigModePrefClockPio(vm);
    }
#elif defined(HDMI_HSTX) && HDMI_HSTX
    static constexpr bool bigModeClockOk(uint8_t vm, uint16_t mhz) {
        return HDMI_HSTX != 2 && isBigVideoMode(vm) ? false : bigModeClockOkHstx(vm, mhz);
    }
#else
    static constexpr bool bigModeClockOk(uint8_t vm, uint16_t mhz) { return bigModeClockOkPio(vm, mhz); }
#endif
    // The clock the menu bumps to when a big mode is picked at a clock that cannot run it.
#if defined(BOARD_UNIVERSAL) && BOARD_UNIVERSAL
#elif defined(HDMI_HSTX) && HDMI_HSTX == 2
    static constexpr uint16_t bigModePrefClock(uint8_t vm) { return bigModePrefClockHstx(vm); }
#else
    static constexpr uint16_t bigModePrefClock(uint8_t vm) { return bigModePrefClockPio(vm); }
#endif
    // The display refresh is not the machine's (59 Hz): V-Sync pacing must be off.
    static constexpr bool forcesVsyncOff(uint8_t vm, uint16_t mhz) {
        return (isXgaVideoMode(vm) && mhz == 540) || vm == VM_1280x720_60 || vm == VM_1440x480_60;
    }
    // ...and on VGA (PIO) every big mode is a VESA 60 Hz timing (see video_mode_table.h).
    // HDMI-only: the 16:9 modes (13..17).
    static constexpr bool isHdmiOnlyVideoMode(uint8_t vm) { return vm >= VM_1280x720_X3 && vm <= VM_1440x480_60; }
    static constexpr bool forcesVsyncOffVga(uint8_t vm) { return isBigVideoMode(vm) && !isHdmiOnlyVideoMode(vm); }
    // The 25.2 MHz twin of a fast mode (identity for the standard ones): what a
    // fast pick degrades to when the CPU clock is not 378 MHz.
    static uint8_t baseVideoMode(uint8_t vm) {
        switch (vm) {
            case VM_640x480_90: return VM_640x480_60;
            case VM_640x480_75: return VM_640x480_50;
            case VM_720x480_90: return VM_720x480_60;
            case VM_720x576_75: return VM_720x576_50;
            default:            return vm;
        }
    }

    static uint8_t hdmi_video_mode;
    static uint8_t vga_video_mode;

    static bool v_sync_enabled;
    // Does the frame loop wait for a V-Sync tick? On the board only with V-Sync on;
    // on the host always - its tick thread (or, with V-Sync on, the window following
    // the monitor) paces the loop either way, and v_sync_enabled picks which.
#if HOST_BUILD
    static bool loopVsync() { return true; }
#else
    static bool loopVsync() { return v_sync_enabled; }
#endif
    static bool gigascreen_enabled;
    static uint8_t gigascreen_onoff; // 0=Off, 1=On, 2=Auto
    static bool ulaplus;
    static uint8_t hdmi_clock_drive;  // HDMI clock pair: 0 = Normal (12 mA fast), 1 = Soft (8 mA slow)
    // Video > Capture-safe colours: snap every runtime palette colour (TS-Conf CRAM,
    // ULA+, Gigascreen blends) to the nearest per-channel level whose doubled TMDS
    // pair is one repeated symbol — what a USB capture card needs (monitors do not
    // care). <= 5 code units of error per channel (112 of 256 levels qualify after the clamp). HDMI only.
    static bool hdmi_snap;
    // Video > VGA > Guest palette. The VGA DAC is 2 bits per channel (0/85/170/255 =
    // 64 colours); vga_bayer4() dithers an off-grid colour inside its own 2x2 output
    // block, which at 320x240 -> 640x480 is exactly one source pixel, for 13 levels
    // per channel (~2197 perceived colours) at no cost in sharpness. true = arbitrary
    // GUEST palettes (TS-Conf CRAM) take that path; false = they are snapped to the
    // 2:2:2 grid like the 16 flat ZX colours, which never dither. VGA only.
    static bool vga_dither;
    // Video > VGA > Colour: four PWM sub-samples per output pixel instead of the
    // 2-bit DAC code plus a Bayer 2x2 block. Reboot-class — it decides how wide a
    // palette entry and a line-buffer pixel are (2 vs 8 bytes a pair), and those
    // are sized once at boot.
    //
    // ON by default on every back-end (owner, 2026-09-23). On HSTX that is free —
    // a pixel is a 32-bit FIFO word whatever it carries. On the PIO it is not: the
    // SM runs at 4x the pixel clock, the line DMA goes 21 -> 84 MB/s and the heap
    // pays ~21 KB. Two consequences that follow from it being a DEFAULT rather than
    // a choice: a monitor that has not been AUTO ADJUSTED shows wrong colours until
    // it is (see the VGA PWM section of CLAUDE.md), and the 16 KB line-template
    // block can fail on a thin heap — graphics_set_mode() drops the width rather
    // than the picture when it does.
    static bool vga_pwm;
    // Video > VGA > PWM phase (0..3): rotate the four sub-samples of every pixel by
    // that many phases. For a ladder + monitor that do NOT integrate the phases (the
    // monitor's ADC takes one point per pixel and reads whichever sub-sample it
    // lands on — m1p2, 2026-09-23/28) this moves the sample point onto a different
    // phase of the same pattern: it is what turns "every colour BRIGHT" (the sample
    // sits on a 3 of a 3,2,3,2 pixel) into the intended level. Where the sample
    // point lands depends on the mode's pixel clock and the monitor's Auto Adjust,
    // so it is a user knob, not a derivation. Live (a palette repack), VGA only.
    static uint8_t vga_pwm_phase;
    // New-menu look preferences. ui_vga_solid: on VGA output the menu uses its on-grid
    // 2:2:2 palette twin (solid fills, no Bayer texture); off = the full-depth scheme,
    // dithered. ui_rounded: window/dialog corners rounded vs square.
    // ui_theme: 0 = Slate (the cool neutral scheme), 1 = ZX Spectrum (the classic
    // pico-spec menu colours: black ink on bright-white paper, cyan selection).
    static bool ui_vga_solid;
    static bool ui_rounded;
    static uint8_t ui_theme;
    // ui_click_vol: the menu's own click/key sound, 0 = Off, 1 = Low, 2 = Normal,
    // 3 = Loud. The click is written at full scale on top of whatever the machine's
    // volume is (OSD::click), so it needs an attenuation of its own; Loud is what
    // the firmware always did.
    static uint8_t ui_click_vol;
    // kbd_rep_delay: software auto-repeat delay, 0..3 = 250/500/750/1000 ms.
    static uint8_t kbd_rep_delay;
    // Palette: 0=Default, 1=Grayscale
    static uint8_t palette;
    static uint8_t audio_driver;
    // Does the sound go out over HDMI? Only with Driver HDMI (4). Auto stays analog
    // only (PCM5122 / I2S DAC / PWM): data islands blank some DVI monitors, and the
    // board cannot tell DVI from HDMI without DDC (2026-12-09, owner; Auto + HDMI of
    // 7b5252d1 rolled back).
#if defined(VGA_HDMI)
    static bool hdmiAudio() { return audio_driver == 4; }
#else
    static bool hdmiAudio() { return false; }
#endif
    // Audio > Driver shows this value while a Bluetooth A2DP sink is connected
    // (PICOSPECCY_WIFI). It is a RUNTIME state, never stored in audio_driver: the
    // wired driver stays configured underneath and comes back on disconnect.
    static constexpr uint8_t AUDIO_DRIVER_BT = 6;
    static bool byte_cobmect_mode;

    // «Байт» доп. ПЗУ (DD71) flip-flop: any access to the Kempston-decoded port
    // (#1F/#9F) toggles the DD66 substitution map between native and test state
    // (2 blocks at #3A00-#3AFF). Used by the built-in ROM memory test's switch
    // stub at #387A (IN A,(#9F); RET). Reset returns the machine to native.
    static void byteTestRomToggle();
    static void byteTestRomReset();

    static void savePendingVideoMode();
    static bool loadPendingVideoMode(uint8_t &hdmi_vm, uint8_t &vga_vm);
    static void clearPendingVideoMode();
    // Boot-time half of the rollback, called right after load() and BEFORE the video
    // init: the first boot into a pending mode marks the record "armed"; a boot that
    // finds it already armed knows the previous one never reached ESPectrum::loop's
    // confirm dialog (crashed/hung in setup) and reverts the mode here. True = reverted.
    static bool armPendingVideoMode();

    // Hotkey indices
    enum HotkeyId {
        HK_MAIN_MENU    =  0,
        HK_LOAD_SNA     =  1,
        HK_PERSIST_LOAD =  2,
        HK_PERSIST_SAVE =  3,
        HK_LOAD_ANY     =  4,
        HK_TAPE_PLAY    =  5,
        HK_TAPE_BROWSER =  6,
        HK_STATS        =  7,
        HK_VOL_DOWN     =  8,
        HK_VOL_UP       =  9,
        HK_HARD_RESET   = 10,
        HK_REBOOT       = 11,
        HK_MAX_SPEED    = 12,
        HK_PAUSE        = 13,
        HK_HW_INFO      = 14,
        HK_TURBO        = 15,
        HK_DEBUG        = 16,
        HK_UNUSED_17    = 17,  // was HK_DISK (Alt+F6); slot kept so NVS hkVKnn keys stay aligned
        HK_NMI          = 18,
        HK_RESET_TO     = 19,
        HK_USB_BOOT     = 20,
        HK_GIGASCREEN   = 21,
        HK_LED_TOGGLE   = 22,
        HK_POKE         = 23,
        HK_UNUSED_24    = 24,  // was HK_VIDMODE_60 (Ctrl+Alt+Home); slot kept so NVS hkVKnn keys stay aligned
        HK_UNUSED_25    = 25,  // was HK_VIDMODE_50 (Ctrl+Alt+End)
        HK_QUICK_LOAD   = 26,
        HK_QUICK_SAVE   = 27,
        HK_FAST_MENU    = 28,  // Alt+F7: the fast menu popup (0-9)
        HK_POWER_CYCLE  = 29,  // Alt+F12: power-cycle the machine without rebooting the RP2350 (MachineSwitch::powerCycle)
        HK_COUNT        = 30
    };

    struct HotkeyBinding {
        uint16_t vk;       // fabgl::VirtualKey cast to uint16_t; 0 = unassigned (VK_NONE)
        bool     alt;
        bool     ctrl;
        bool     readonly; // true = shown in dialog but not editable
    };
    static HotkeyBinding hotkeys[HK_COUNT];

    static void initHotkeys();  // fill hotkeys[] with compiled-in defaults
};

#endif // Config.h