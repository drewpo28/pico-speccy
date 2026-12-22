// pico-speccy — machine (arch + romset) commit. See MachineSwitch.h.
//
// The body of commit() is the classic Machine branch of do_OSD, moved here unchanged.
// The ONLY edits made while moving it:
//   * OSD:: qualification (it used to sit inside namespace OSD);
//   * the two menu-bookkeeping lines of the gate-declined path (menu_curopt /
//     menu_saverect) became `return false`, which is what they meant;
//   * `Debug::led_blink(); ESPectrum::reset();` moved inside, since every non-declined
//     path in the original ended there.
// Nothing else was touched — least of all the ordering, which is load-bearing.

#include "MachineSwitch.h"

#include "ui/OSDMain.h"
#include "Config.h"
#include "Subsystem.h"
#include "ESPectrum.h"
#include "speccy/core/MemESP.h"
#include "speccy/video/Video.h"
#include "Debug.h"
#include "fs/FileUtils.h"
#include "speccy/machines/Alf.h"
#include "speccy/machines/If2.h"
#include "speccy/devices/storage/DivMMC.h"
#include "speccy/devices/disk/MB02.h"
#include "speccy/devices/disk/PlusD.h"
#include "speccy/devices/disk/Opus.h"
#include "speccy/devices/Multiface.h"
#include "speccy/machines/Sam/SamFdc.h"
#include "Buffer.h"
#include "speccy/devices/zifi/ZiFi.h"
#include "speccy/devices/storage/IDE.h"
#include "net/ZiFiAT.h"
#include "net/ZiFiSock.h"
#include "speccy/machines/Next/NextReg.h"
#include "speccy/machines/Enterprise/Ep.h"
#include "speccy/machines/Element/Element.h"

using std::string;

namespace MachineSwitch {

// A new machine starts at its own clock: every machine here powers up at its native
// speed (multiplicator 0 — 3.5 MHz, SAM's 6, EP's 4) and anything faster is either the
// user's pick or a guest register (EFF7 D4, #028B, ZCLK, NR 07) that reset clears back
// to the pick. So the pick is what has to go: a 14 MHz chosen for one machine must not
// carry into the next (owner 2026-11-18). Persisted by the caller's Config::save();
// the Z80 timing follows at the ESPectrum::reset() / setup() that ends every switch.
static void resetTurbo() {
    if (!Config::turbo && !ESPectrum::multUser && !ESPectrum::multiplicator) return;
    Config::turbo = 0;
    ESPectrum::multUser = 0;
    ESPectrum::multiplicator = 0;
    OSD::osdCenteredMsg("CPU turbo off", LEVEL_INFO, 1000);
}

void commitAlf() {
    resetTurbo();
    Config::romSet = R_ALF1;
    // Leaving Profi's forced-SRAM layout (no butter PSRAM) MUST reboot:
    // ESPectrum::reset() does NOT free the ~96 KB Profi pages + DS80
    // framebuffer (only setup() re-lays out memory), so a soft reset
    // here leaves them allocated and ALF OOMs (SPI-PSRAM thrash → panic).
    // Persist arch=ALF so the reboot lands on ALF, not the old Profi arch.
    if (butter_psram_size() == 0 &&
        MemESP::ram[56].memType() == mem_type_t::POINTER) {
        Config::arch = A_ALF;
        if (Config::pref_arch == A_PROFI) Config::pref_arch = A_LAST;
        Config::save();
        OSD::esp_settings_reboot();   // never returns; setup() re-lays out for ALF
        return;
    }
    Config::save();
    Config::requestMachine(A_ALF, R_ALF1);
    ESPectrum::reset();
}

bool commit(ArchIdx arch, RomsetIdx romset) {
    // Karabas is a UI-level alias of Profi (ArchRom.h) — fold it here so every rule
    // below (budget gate, slot sync, mutual exclusions, reboot boundary) sees Profi.
    arch = archCanon(arch);
    if (arch == A_ALF) { commitAlf(); return true; }
    const ArchIdx prevArch = Config::arch;

    // Entering Next requires the butter PSRAM carve-out (also enforced by the
    // menu predicate and again in setup()).
    if (arch == A_NEXT && prevArch != A_NEXT && butter_psram_size() < (2u << 20)) {
        OSD::osdCenteredMsg("Spectrum Next needs 2MB+ PSRAM", LEVEL_WARN, 2000);
        return false;
    }

    // Leaving ALF for another machine. loadAlfCart() pinned
    // pref_arch="ALF" so the cart machine survives the flash-reboot; that
    // pin also makes setup() force ALF back at every boot and blocks the
    // menu from committing a new Config::arch (it only does so when
    // pref_arch=="Last"). Detect the switch-away here, BEFORE the
    // "did anything change?" gate below — because ALF entered via this
    // menu (the early branch) runs requestMachine() without writing
    // Config::arch, so arch==Config::arch can look unchanged and the gate
    // would skip the un-pin + save, leaving pref_arch="ALF" → F12 = ALF.
    bool leavingAlf = (arch != A_ALF &&
        (Config::pref_arch == A_ALF || Config::alfCartBanks > 0));
    if (arch != Config::arch || romset != Config::romSet || leavingAlf) {
        if (leavingAlf) {
            if (Config::pref_arch == A_ALF) Config::pref_arch = A_LAST;
            Config::alfCartBanks = 0;   // unmount cart (empty drive)
            Config::alfCartPath  = "";
            Alf::Cart::unmount();         // close the SD cart file
        }
        // Entering Profi needs ~96 KB SRAM on butter-less boards.
        // Gate it: the popup frees room (Gigascreen/ZiFi/DivMMC
        // auto-handled by the code below; offers GS) or refuses. A freeing
        // reboot never returns; denied/cancelled stays on current arch.
        if (arch == A_PROFI && Config::arch != A_PROFI &&
            !OSD::featureBudgetGate(Subsystems::FEAT_PROFI)) {
            return false;
        }
        // Entering TS-Conf: ~2 KB of SRAM state (gated) plus 4 MB of butter
        // PSRAM for the page strip (Config::TSCONF_PAGES — the size is fixed).
        // The PSRAM side is only warned about here: a strip that does not fit
        // runs degraded (ESPectrum::setup logs the non-resident tail).
        if (arch == A_TSCONF && Config::arch != A_TSCONF) {
            if (!OSD::featureBudgetGate(Subsystems::FEAT_TSCONF))
                return false;
            if (Buffer::pageBudgetButter() < (size_t)Config::TSCONF_PAGES * MEM_PG_SZ)
                OSD::osdCenteredMsg("TS-Conf: PSRAM short - RAM will be incomplete", LEVEL_WARN, 2000);
        }
        Config::ram_file = "none";
        if (romset != Config::romSet) {
            if (arch == A_48K) {
                if (Config::pref_romSet_48 == R_LAST) {
                    Config::romSet = romset;
                    Config::romSet48 = romset;
                }
            } else if (arch == A_128K) {
                if (Config::pref_romSet_128 == R_LAST) {
                    Config::romSet = romset;
                    Config::romSet128 = romset;
                }
            } else if (arch == A_PENT) {
                if (Config::pref_romSetPent == R_LAST) {
                    Config::romSet = romset;
                    Config::romSetPent = romset;
                }
            } else if (arch == A_P512) {
                if (Config::pref_romSetP512 == R_LAST) {
                    Config::romSet = romset;
                    Config::romSetP512 = romset;
                }
            } else if (arch == A_P1024) {
                if (Config::pref_romSetP1M == R_LAST) {
                    Config::romSet = romset;
                    Config::romSetP1M = romset;
                }
            } else if (arch == A_PROFI) {
                if (Config::pref_romSetProfi == R_LAST) {
                    Config::romSet = romset;
                    Config::romSetProfi = romset;
                }
            } else if (arch == A_SCORP) {
                if (Config::pref_romSetScorp == R_LAST) {
                    Config::romSet = romset;
                    Config::romSetScorp = romset;
                }
            } else if (arch == A_TSCONF) {
                if (Config::pref_romSetTsconf == R_LAST) {
                    Config::romSet = romset;
                    Config::romSetTsconf = romset;
                }
            } else if (arch == A_ATM) {
                if (Config::pref_romSetAtm == R_LAST) {
                    Config::romSet = romset;
                    Config::romSetAtm = romset;
                }
            } else if (arch == A_SAM) {
                Config::romSet = romset;
                Config::romSetSam = romset;
            } else if (arch == A_ENT) {
                Config::romSet = romset;
                Config::romSetEp = romset;
            } else if (arch == A_LYNX) {
                Config::romSet = romset;
                Config::romSetLynx = romset;
            } else if (arch == A_ELM) {
                Config::romSet = romset;
                if (!Config::dma_mode) Config::dma_mode = 1;   // part of the board
            } else {
                Config::romSet = romset;
            }
        }
        if (arch != Config::arch) {
            if (Config::pref_arch == A_LAST) {
                Config::arch = arch;
            }
        }
        // The per-arch romset slot above is only written when the
        // romset itself changed. Switching arch while the same romset
        // stays active (e.g. P512+Gluk → P1024 — Config::romSet is
        // already "128Kpg") leaves the destination arch's slot at its
        // default, so a cold boot reloads the wrong ROM: Gluk works
        // while running (romSet carries over across the switch) but
        // reverts to the 128 menu after a restart. Sync the active
        // arch's slot to the running romSet so it survives reboot
        // (mirrors the pref=="Last" gating of the romset block above;
        // when a pref is pinned, cold boot loads from that pref instead).
        if (Config::arch == A_PENT && Config::pref_romSetPent == R_LAST) Config::romSetPent = Config::romSet;
        else if (Config::arch == A_P512 && Config::pref_romSetP512 == R_LAST) Config::romSetP512 = Config::romSet;
        else if (Config::arch == A_P1024 && Config::pref_romSetP1M == R_LAST) Config::romSetP1M = Config::romSet;
        else if (Config::arch == A_128K && Config::pref_romSet_128 == R_LAST) Config::romSet128 = Config::romSet;
        else if (Config::arch == A_48K && Config::pref_romSet_48 == R_LAST) Config::romSet48 = Config::romSet;
        else if (Config::arch == A_PROFI && Config::pref_romSetProfi == R_LAST) Config::romSetProfi = Config::romSet;
        else if (Config::arch == A_SCORP && Config::pref_romSetScorp == R_LAST) Config::romSetScorp = Config::romSet;
        else if (Config::arch == A_TSCONF && Config::pref_romSetTsconf == R_LAST) Config::romSetTsconf = Config::romSet;
        else if (Config::arch == A_ATM && Config::pref_romSetAtm == R_LAST) Config::romSetAtm = Config::romSet;
        else if (Config::arch == A_SAM) Config::romSetSam = Config::romSet;
        else if (Config::arch == A_ENT) Config::romSetEp = Config::romSet;
        else if (Config::arch == A_LYNX) Config::romSetLynx = Config::romSet;
        // Mutual exclusivity
        bool isByte = (romset == R_48K_BY || romset == R_128K_BY);
        // The +3 is a romset of the 128K arch (like +2), so its exclusions key on the
        // romset the same way Byte's do.
        const bool isP3 = isPlus3Romset(romset);
        if (Config::mb02 && (arch == A_PENT || arch == A_P512 || arch == A_P1024 ||
            arch == A_PROFI || arch == A_SCORP || arch == A_TSCONF || arch == A_ATM || arch == A_SAM || arch == A_ENT || arch == A_LYNX || isP3 || isByte)) {
            Config::mb02 = 0;
            MB02::init();
            Debug::log("[MACH switch] MB-02+ disabled: not available on %s (its SRAM took the top %d pages of the strip)",
                       archToStr(arch), MB02_NUM_PAGES);
            OSD::osdCenteredMsg("MB-02+ disabled", LEVEL_WARN, 2000);
        }
        // MGT Plus D: a 48K / 128K / +2 bus only (PlusD::machineOk). Its drives are the
        // SAM pair, so a switch to the SAM keeps the disks in.
        if (Config::plusd && !PlusD::machineOk(arch, romset)) {
            Config::plusd = 0;
            Debug::log("[MACH switch] Plus D disabled: not available on %s", archToStr(arch));
            OSD::osdCenteredMsg("Plus D disabled", LEVEL_WARN, 2000);
            if (arch != A_SAM) { SamFdc::eject(0); SamFdc::eject(1); }
        }
        PlusD::init();
        PlusD::powerOn();   // a machine switch is a power cycle: a resident G+DOS is gone
        // Opus Discovery: a 48K / 128K / grey +2 bus only (Opus::machineOk).
        if (Config::opus && !Opus::machineOk(arch, romset)) {
            Config::opus = 0;
            Debug::log("[MACH switch] Opus Discovery disabled: not available on %s", archToStr(arch));
            OSD::osdCenteredMsg("Opus Discovery disabled", LEVEL_WARN, 2000);
            if (arch != A_SAM && !Config::plusd) { SamFdc::eject(0); SamFdc::eject(1); }
        }
        Opus::init();
        Opus::powerOn();    // the same power cycle for the Opus's 2K RAM
        // ZX Interface 1: the same bus; the cartridges stay in.
        if (Config::if1 && !If1::machineOk(arch, romset)) {
            Config::if1 = 0;
            Debug::log("[MACH switch] Interface 1 disabled: not available on %s", archToStr(arch));
            OSD::osdCenteredMsg("ZX Interface 1 disabled", LEVEL_WARN, 2000);
        }
        If1::init();
        // Multiface 128: the same bus.
        if (Config::multiface && !Multiface::machineOk(arch, romset)) {
            Config::multiface = 0;
            Debug::log("[MACH switch] Multiface 128 disabled: not available on %s", archToStr(arch));
            OSD::osdCenteredMsg("Multiface 128 disabled", LEVEL_WARN, 2000);
        }
        Multiface::init();
        Multiface::powerOn();
        // Byte has no SCLD; on Profi/Karabas port #FF belongs to the FDC SYS
        // register / native RTC AS latch / SAA select (see CPU::reset backstop).
        if (Config::timex_video && (isByte || arch == A_PROFI || arch == A_TSCONF || arch == A_ATM || arch == A_SAM || arch == A_ENT || arch == A_LYNX || isP3)) {
            Config::timex_video = false;
            VIDEO::timex_port_ff = 0;
            VIDEO::timex_mode = 0;
            VIDEO::timexHiresForceOff();
            OSD::osdCenteredMsg("Timex disabled", LEVEL_WARN, 2000);
        }
        // TS-Conf's only VGM player (Wild Commander's VGMPLAY.WMF) drives OPL3, AY
        // and SAA — OPLL and SN76489 there are ~7.5 KB of heap for nothing. Same
        // three-place rule as above (menu note, toast here, ESPectrum backstop
        // ahead of the subsystem requests for boots that never see the menu).
        if (arch == A_TSCONF && (Config::ym2413 || Config::sn76489)) {
            Config::ym2413  = 0;
            Config::sn76489 = 0;
            OSD::osdCenteredMsg("YM2413 / SN76489 disabled", LEVEL_WARN, 2000);
        }
        // The TC2048's ULA is the SCLD — Timex video is the machine, not a card, and
        // the SAA1099 cannot share the #FF family with it. Same three-place
        // treatment as every other machine rule (menu note, toast here, CPU::reset
        // backstop for boots that never pass through the menu).
        if (arch == A_48K && isTimexRomset(romset)) {
            if (Config::SAA1099) {
                Config::SAA1099 = false;
                OSD::osdCenteredMsg("SAA1099 disabled", LEVEL_WARN, 1500);
            }
            if (!Config::timex_video) {
                Config::timex_video = true;
                OSD::osdCenteredMsg("Timex SCLD enabled", LEVEL_WARN, 1500);
            }
            // esxDOS stays: the TC2068 runs Hugo Pinto's build of the 0.9.0 ROM
            // (DivMMC::romSync), and a paged-in divMMC sits over the SCLD map.
        }
        // TR-DOS is mandatory on Pentagon / Profi / Scorpion / TS-Conf (Beta-128 on board)
        if ((arch == A_PENT || arch == A_P512 || arch == A_P1024 || arch == A_PROFI || arch == A_SCORP || arch == A_TSCONF || arch == A_ATM) && !Config::betadisk) {
            Config::betadisk = true;
            OSD::osdCenteredMsg("Betadisk enabled", LEVEL_WARN, 1500);
        }
        // SAM Coupe: no Beta (its own disk controller comes in phase 2), and the SAA1099
        // is on the board.
        // Enterprise: no Beta either (EXDOS, its own disk card, is a later phase).
        if ((arch == A_ENT || arch == A_ELM || arch == A_LYNX) && Config::betadisk) { Config::betadisk = false; OSD::osdCenteredMsg("Betadisk disabled", LEVEL_WARN, 1500); }
        if (arch == A_SAM) {
            if (Config::betadisk) { Config::betadisk = false; OSD::osdCenteredMsg("Betadisk disabled", LEVEL_WARN, 1500); }
            Config::SAA1099 = true;
        }
        // The +3 has no Beta Disk interface — it has the uPD765 instead, and the two
        // collide on port #1F/#FF as well as on the 0x3D00 ROM trap (which would fire
        // inside the +3's own four ROMs).
        if (isP3 && Config::betadisk) {
            Config::betadisk = false;
            if (ESPectrum::trdos) {
                ESPectrum::trdos = false;
                MemESP::recoverPage0();
            }
            OSD::osdCenteredMsg("Betadisk disabled", LEVEL_WARN, 1500);
        }
        // DivMMC / Z-Controller automap on ROM addresses that belong to the +3's own
        // four ROMs, so their RAM would page over the ROM the machine is executing.
        // The +3e's IDE interface belongs to the machine (its ROM drives it), and its
        // #xxEF ports are ZiFi's, so entering the +3e claims the scheme and drops the
        // NIC; leaving it hands the scheme back. See resolveConstraints for the twin.
        {
            // Entering the +3e gives it its interface, so a freshly picked machine finds
            // its hard disk — but an explicit Off is the user's choice and is not undone
            // (the menu's own edge does the same, see resolveConstraints).
            const bool isP3e    = isPlus3eRomset(romset);
            const bool wasP3e   = Config::isPlus3e();
            // The +3 (divIDE) is the same deal one interface over (IDE::DIVIDE), and the
            // two are handled together because a switch from one to the other must HAND
            // the scheme over rather than turn it off and on again: each "off" branch
            // stands down when the incoming romset is the other one, so such a switch
            // shows one toast, not two 1.5 s ones back to back.
            const bool isP3div  = isPlus3DivRomset(romset);
            const bool wasP3div = Config::isPlus3Div();
            if (isP3e && !wasP3e && Config::ide_scheme != IDE::PLUS3E) {
                Config::ide_scheme = IDE::PLUS3E;
                IDE::init();
                OSD::osdCenteredMsg("IDEDOS enabled", LEVEL_WARN, 1500);
            } else if (!isP3e && !isP3div && Config::ide_scheme == IDE::PLUS3E) {
                Config::ide_scheme = IDE::OFF;
                IDE::init();   // closes the images and frees the buffers
                OSD::osdCenteredMsg("IDE disabled", LEVEL_WARN, 1500);
            }
            if (isP3div && !wasP3div && Config::ide_scheme != IDE::DIVIDE) {
                Config::ide_scheme = IDE::DIVIDE;
                IDE::init();
                OSD::osdCenteredMsg("DivIDE enabled", LEVEL_WARN, 1500);
            } else if (!isP3div && !isP3e && Config::ide_scheme == IDE::DIVIDE) {
                Config::ide_scheme = IDE::OFF;
                IDE::init();
                OSD::osdCenteredMsg("IDE disabled", LEVEL_WARN, 1500);
            }
            // SAM Coupe: a foreign scheme becomes the Atom Lite, and the Atom Lite
            // does not leave the SAM. An explicit Off stays Off.
            {
                const bool isSam = (arch == A_SAM), wasSam = (Config::arch == A_SAM);
                if (isSam && !wasSam && Config::ide_scheme != IDE::OFF && Config::ide_scheme != IDE::ATOMLITE) {
                    Config::ide_scheme = IDE::ATOMLITE;
                    IDE::init();
                    OSD::osdCenteredMsg("IDE: Atom Lite", LEVEL_WARN, 1500);
                } else if (!isSam && Config::ide_scheme == IDE::ATOMLITE) {
                    Config::ide_scheme = IDE::OFF;
                    IDE::init();
                    OSD::osdCenteredMsg("IDE disabled", LEVEL_WARN, 1500);
                }
            }
            // Profi: its IDE decode exists on Profi hardware only. Twin of the menu's rule
            // and edge in resolveConstraints, for the switches that never pass the menu.
            {
                const bool isProfi = (arch == A_PROFI || arch == A_KARABAS);
                const bool wasProfi = (Config::arch == A_PROFI);
                if (isProfi && !wasProfi && Config::ide_scheme != IDE::PROFI &&
                    (Config::ide_scheme != IDE::OFF || Config::ide_raw[0] || Config::ide_raw[1] ||
                     !Config::ide_image[0].empty() || !Config::ide_image[1].empty())) {
                    Config::ide_scheme = IDE::PROFI;
                    IDE::init();
                    OSD::osdCenteredMsg("IDE: PROFI", LEVEL_WARN, 1500);
                } else if (!isProfi && Config::ide_scheme == IDE::PROFI) {
                    Config::ide_scheme = IDE::OFF;
                    IDE::init();
                    OSD::osdCenteredMsg("IDE disabled", LEVEL_WARN, 1500);
                }
            }
            if (isP3e && Config::ide_scheme == IDE::PLUS3E && Config::zifi_enabled) {
                Config::zifi_enabled = 0;
                ZiFi::deinit();
                OSD::osdCenteredMsg("ZiFi NIC disabled", LEVEL_WARN, 2000);
            }
        }
        if (isP3 && (Config::esxdos || Config::zcontroller)) {
            Config::esxdos = 0;
            Config::zcontroller = false;
            DivMMC::init();   // teardown path frees buffers
            OSD::osdCenteredMsg("DivMMC disabled", LEVEL_WARN, 1500);
        }
        // Byte 48K has no Beta Disk interface — force it off on entry.
        if (romset == R_48K_BY && Config::betadisk) {
            Config::betadisk = false;
            if (ESPectrum::trdos) {
                ESPectrum::trdos = false;
                MemESP::recoverPage0();
            }
            OSD::osdCenteredMsg("Betadisk disabled", LEVEL_WARN, 1500);
        }
        // (Gigascreen used to be turned off and persisted Off here for Profi and
        // TS-Conf. It is not a machine property: those machines render the standard
        // ZX screen through the ordinary beam renderer, where it works. Only the
        // whole-line MODES are incompatible, and VIDEO::gigascreenModeGate()
        // suspends it for exactly as long as one of them is live.)
        // Switching into Profi: turn the ZiFi NIC off and free its
        // ~12 KB of heap rings — Profi forces ~80 KB of SRAM pages
        // and OOMs at VIDEO::Init otherwise. Persist Off so the boot
        // into Profi has the room (boot also skips ZiFi on Profi).
        // Butter-less boards only: with butter PSRAM the Profi pages are not SRAM.
        if (Config::arch == A_PROFI && Config::zifi_enabled && !butter_psram_size()) {
            Config::zifi_enabled = 0;
            ZiFi::enabled = 0;
            if (!ZiFiAT::connected) {
#if ZIFI_NET_CLIENT
                ZiFiSock::end();
#endif
                ZiFi::deinit(); }
            OSD::osdCenteredMsg("ZiFi NIC disabled", LEVEL_WARN, 1500);
        }
        // Switching into Profi: turn DivMMC off and free its
        // sector/IDE buffers — same mutual exclusion as MB-02+
        // (Profi forces ~80 KB of SRAM pages and OOMs otherwise).
        // ATM: its memory manager can put RAM or ROM in any window and its BIOS
        // runs from all four at reset — DivMMC's automap would page over it.
        // Quorum / Navigator / Hobbit: isNoEsxdosRomset (ArchRom.h).
        if ((Config::arch == A_PROFI || Config::arch == A_TSCONF || Config::arch == A_ATM || Config::arch == A_SAM || Config::arch == A_ENT || Config::arch == A_LYNX ||
             isNoEsxdosRomset(Config::romSet)) && Config::esxdos) {
            Config::esxdos = 0;
            DivMMC::init();   // teardown path frees buffers
            OSD::osdCenteredMsg("DivMMC disabled", LEVEL_WARN, 1500);
        }
        // Switching into Next: NextZXOS boots from the REAL SD card, so the
        // divMMC interface must be DivSD (raw card access, esxdos==3). The
        // .mmc-image mode would point the OS at esxdos.mmc instead of the
        // card and DivIDE has no SD at all. Persisted by the save below;
        // the arch boundary hard-reset re-inits DivMMC in the new mode.
        // Entry only: a romset change inside the machine keeps what the user
        // picked in Devices > esxDOS (owner, 2026-11-02).
        if ((Config::arch == A_NEXT || Config::isElm()) && prevArch != Config::arch &&
            Config::esxdos != 3) {
            Config::esxdos = 3;
            OSD::osdCenteredMsg("DivSD (raw SD) enabled", LEVEL_WARN, 1500);
        }
        // NOTE: GM.DLS MIDI is NOT auto-disabled on Profi entry anymore.
        // On tight butter-less boards the featureBudgetGate popup offers
        // MIDI as a manual free candidate instead (user decides).
        // Karabas-Pro romsets (everything but the stock "Profi"
        // Original) boot from SD through the real board's
        // Z-Controller (ROMain "Loading boot from SD" = FATALL
        // via ZC) — auto-enable it on entry so SD boot works
        // out of the box. esxDOS/MB-02+ are already forced off
        // above; skipped silently if the budget gate declines.
        // ZX Evolution BaseConf too: its SD card is the same Z-Controller (#77/#57,
        // EvoBase), which ERS and Dune II load through.
        if (((arch == A_PROFI && romset != R_PROFI) || arch == A_TSCONF ||
             (arch == A_SCORP && isScorpEvoRomset(romset)) ||
             (arch == A_ATM && isEvoBaseRomset(romset))) &&
            !Config::zcontroller && FileUtils::fsMount &&
            OSD::featureBudgetGate(Subsystems::FEAT_ZCONTROLLER)) {
            Config::zcontroller = true;
            DivMMC::zc_init();
            OSD::osdCenteredMsg("Z-Controller enabled", LEVEL_INFO, 1500);
        }
        // ...and the file that boot needs: FATALL (karabas_boot.$c) in the card
        // root. Same as at boot (ESPectrum::setup) — a switch into Karabas from
        // a running machine does not always go through setup() again.
        if (arch == A_PROFI && romset != R_PROFI)
            FileUtils::ensureKarabasBoot();
        resetTurbo();
        Config::save();
        // Profi on SPI-PSRAM boards (no butter PSRAM) needs its
        // hires colour/working pages 56/58/61/60/40 backed by
        // SRAM (see assign_ram()) — ~80 KB total.  That backing
        // is decided once in setup() from the boot arch, and
        // ESPectrum::reset() does NOT re-assign or free it.  So
        // ANY switch that crosses the Profi boundary must reboot
        // so setup() re-lays out memory:
        //  - entering Profi: 56/58/61/60/40 still in SPI PSRAM
        //    (direct()==null) → DS80 colour memory invalid →
        //    screen never switches.
        //  - leaving Profi: the 80 KB of forced-SRAM page buffers
        //    would stay allocated and unused on the new machine.
        // ram[56].memType()==POINTER iff the Profi forced-SRAM
        // layout is currently in effect, so reboot whenever that
        // disagrees with the desired arch.  Config is already
        // saved above, so setup() re-backs pages for the new arch.
        // Next boundary: the RAM layout differs both ways — entering Next
        // needs setup()'s buildNextRam carve-out, leaving it needs the legacy
        // extended-page strip that a Next boot never allocated. Config is
        // already saved above, so setup() lays out memory for the new arch.
        if ((Config::arch == A_NEXT) != (prevArch == A_NEXT)) {
            OSD::esp_settings_reboot();
            return true;
        }
        bool profiSramLayout =
            (MemESP::ram[56].memType() == mem_type_t::POINTER);
        if (butter_psram_size() == 0
            && (arch == A_PROFI) != profiSramLayout) {
            OSD::esp_settings_reboot();
            return true;
        }
        // TS-Conf boundary: the page-strip length itself changes (Config
        // saved above, setup() re-derives MEM_PG_CNT via wantedPages —
        // keep this comparison identical to the requestMachine guard).
        if (Config::wantedPages(arch, romset) != MEM_PG_CNT) {
            OSD::esp_settings_reboot();
            return true;
        }
        // A menu machine switch is a NEW MACHINE, so give it the RAM a power-on
        // would: the reset below is the reset BUTTON, which deliberately keeps
        // guest RAM (real hardware does), and that is wrong here. A firmware that
        // keeps state in RAM across resets then reads the PREVIOUS machine's —
        // the GMX/ProfROM Shadow monitor keeps its settings in page #78 and its
        // thunks at 0xE3xx, and v5 and v6 put their variables at different
        // addresses, so a live v5<->v6 switch started wrong while F12 was always
        // fine (F12 reboots, and setup() fills RAM). Before requestMachine so the
        // ROM binding and the machine start see the same clean state.
        ESPectrum::powerOnRamFill(arch, romset);
        If2::onMachineSwitch(arch, romset);   // an IF2 cartridge only fits the stock 48K
        Config::requestMachine(arch, romset);
    }

    Debug::led_blink();
    ESPectrum::logMachineState("switch");   // the state the switch starts from (reset logs the result)
    ESPectrum::reset();
    return true;
}

void powerCycle() {
    const ArchIdx   arch   = (ArchIdx)Config::arch;
    const RomsetIdx romset = (RomsetIdx)Config::romSet;
    Debug::log("[powerCycle] arch=%s romSet=%d", archToStr(arch), (int)romset);
    // A power cycle never resumes a snapshot (the old F12 cleared it before rebooting).
    Config::ram_file = NO_RAM_FILE;
    Config::last_ram_file = NO_RAM_FILE;
    Config::save();
    // eLeMeNt ZX: a power-up loads the FRAM, and its boot-class picks (AA-SRAM strip,
    // esxDOS, DMA window, UART) land in Config here, before the layout test below.
    if (arch == A_ELM) Elm::powerUpPrep();
    // The page backing is decided once in setup(); if it does not match the running
    // machine any more, only setup() can fix it. Same tests as commit() above.
    // The restart is OSD::esp_settings_reboot(): the warm one (chip not reset) unless
    // the video / overclock keys changed — the log line names which test fired.
    const char* why =
        (arch == A_ELM && Elm::rebootWanted())             ? "eLeMeNt boot-time item (AA-SRAM / divSD / DMA / UART)" :
        (arch == A_NEXT) != MemESP::nextRamReady            ? "Next RAM layout" :
        (butter_psram_size() == 0 &&
         (arch == A_PROFI) != (MemESP::ram[56].memType() == mem_type_t::POINTER)) ? "Profi SRAM layout" :
        Config::wantedPages(arch, romset) != MEM_PG_CNT     ? "page strip length" : nullptr;
    if (why) {
        Debug::log("[powerCycle] %s differs from setup() (pages %u -> %u): settings restart",
                   why, (unsigned)MEM_PG_CNT, (unsigned)Config::wantedPages(arch, romset));
        OSD::esp_settings_reboot();   // never returns
    }
    ESPectrum::powerOnRamFill(arch, romset);
    Config::requestMachine(arch, romset);   // re-binds the ROM pages from scratch
    // Next: the guest's own NR 0x02 hard-reset sequence — NextReg::reset(true)
    // re-arms the TBBLUE bootrom + config window, ESPectrum::reset() plugs it
    // (its cfgBoot path).
    if (arch == A_NEXT) NextReg::reset(true);
    // esxDOS cold: divMMC RAM is not battery-backed (the Next keeps its own divMMC
    // state through the hard-reset path above, as on the board).
    if (arch != A_NEXT) DivMMC::init();
    if (arch == A_ENT) Ep::coldStart();     // EP's plain reset is a warm EXOS start
    Debug::led_blink();
    if (arch == A_PROFI) ESPectrum::reset(0);   // Service ROM, as setup() boots it
    else                 ESPectrum::reset();
}

} // namespace MachineSwitch
