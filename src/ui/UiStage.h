// pico-speccy — staged settings overlay for the new fullscreen menu.
//
// The menu never writes Config while it is open. Every value edit lands in this
// overlay; on exit one ordered commit persists once, applies the live hooks in
// dependency order, and asks at most one "Apply and reboot?" question.
//
// Why an overlay and not a shadow copy of Config:
//  * Config holds ~34 std::strings, so a copy allocates on the heap at exactly the
//    moment Subsystems::budgetCheck later measures getLargestAllocatable();
//  * Config::save() is not a pure serializer — it recomputes ram_file_origin,
//    overwrites mb02DiskFile[] from the live FDD and persists non-Config globals
//    (ESPectrum::aud_volume, MEM_PG_CNT, video_driver, Debug::log_enabled), so a
//    whole-struct diff would silently revert them;
//  * reads are read-through (staged -> live), so the menu always shows the truth and a
//    hotkey pressed before the menu opened is picked up for free.
//
// The store is static BSS: zero heap, because a heap allocation here would perturb the
// very free-memory measurement the commit later depends on.

#pragma once


#include <stdint.h>
#include <string>
#include <vector>

#include "speccy/core/ArchRom.h"     // ArchIdx/RomsetIdx + NM_ARCH_TABLE/NM_ROMSET_TABLE
#include "app/Subsystem.h"   // Subsystems::FeatureId used in the table below
using namespace Subsystems;

namespace nm {

// How a setting reaches the hardware.
enum ApplyClass : uint8_t {
    AC_PURE = 0,    // persist only
    AC_LIVE,        // persist + call the hook (emulation is paused, so it is atomic)
    AC_SUBSYS,      // needs a Subsystems allocation — wired with the audio/video branches
    AC_MACHINE,     // needs requestMachine()/reset() — wired with the Machine branch
    AC_REBOOT,      // read once at boot; one prompt at the end of the commit
    AC_NEXTBOOT,    // read once at boot but harmless to defer silently (no prompt)
};

enum SettingFlags : uint16_t {
    F_PREVIEW = 1u << 0,   // hook is idempotent + allocation-free: apply it live so the
                           //   user sees the change (palette, scanlines, dither)
    F_PALETTE = 1u << 1,   // hook rewrites the hardware palette, which clobbers the UI
                           //   colour block -> re-install it afterwards
    F_SUBSYS  = 1u << 2,   // changing this changes what a Subsystems:: allocation should
                           //   be; the commit reconciles every subsystem from Config
                           //   afterwards rather than requesting per setting (Covox and
                           //   SounDrive share one buffer, so per-setting would fight)
    F_VMODE   = 1u << 3,   // risky reboot-class change: write the vmode_pending rollback
                           //   record before persisting, so a mode that produces a black
                           //   screen is auto-reverted by ESPectrum::loop's confirm
    F_BOOTONLY = 1u << 4,  // the destination is live state the RUNNING machine depends on,
                           //   so it must not carry the new value before the reboot: the
                           //   commit writes it only for the duration of Config::save()
                           //   and restores it immediately. Currently UNUSED, and the
                           //   reason is worth keeping: MEM_PG_CNT was the case that forced
                           //   the flag (MemESP indexes ROM as ram[MEM_PG_CNT + romLatch],
                           //   so a bumped live count sends every ROM read past the end of
                           //   the page strip if the user declines the reboot), and the
                           //   flag turned out NOT to be enough — MachineSwitch::commit()
                           //   runs its own Config::save() AFTER this commit's, which
                           //   re-serialised the restored old value over the fresh pick
                           //   (hw 2026-07-29: "MZ does not turn on the first time" when
                           //   enabling it also meant switching to Pentagon). The fix is a
                           //   persisted shadow field that save() reads instead of the live
                           //   variable (Config::mem_pg_cnt) — prefer that shape for the
                           //   next boot-only setting rather than this window.
    F_GATED   = 1u << 5,   // reboot-class, but its boot allocation can still fail: ask
                           //   Subsystems::budgetCheck(feat) before persisting an enable
                           //   and revert if refused. General Sound needs 38 KB of SRAM on
                           //   SPI-PSRAM boards and allocates it in setup(), where a
                           //   shortfall is a panic rather than a message. Measuring
                           //   today's fragmented heap is conservative — the right
                           //   direction for something that cannot fail gracefully.
    F_ZXRESET = 1u << 6,   // the Z80 has to restart for this to take hold (a ROM or a
                           //   port decoder changed). At most ONE ESPectrum::reset() runs
                           //   per commit, after everything is persisted and applied.
    F_MODAL   = 1u << 7,   // the F_PREVIEW hook may draw modal boxes (uiBusy/uiConfirm —
                           //   the transport's reboot question). The nav restores the
                           //   whole chrome after such an edit, like runModal does.
};

// ── the machine as one staged value ────────────────────────────────────────────
// A machine is an (arch, romset) pair — ArchIdx/RomsetIdx from ArchRom.h — and the
// store holds int32_t. Rather than smuggle two values through it, the pair is encoded
// as (archIdx << 8) | romsetIdx, so SET_MACHINE is an ordinary staged value and gets
// the 3-way merge and the "A -> B -> A is a no-op" behaviour for free.
//
// The option tables in UiTree spell the arch out in every entry via NM_MACH(), which is
// what keeps a ROM from ending up under the wrong machine.

// The composite stored in SET_MACHINE. -1 means "the running pair is not in our tables",
// which is a legitimate state (a snapshot can request any romset) and simply shows no
// marked radio anywhere.
#define NM_MACH(a, r) (int32_t)(((int32_t)(a) << 8) | (int32_t)(r))
// eLeMeNt ZX: the machine PERSONALITY (e_zxi_000: 48 / 128 / +2A / Pentagon ... / Gama 80)
// rides in bits 16-23 of the composite; every decoder masks the arch with 0xFF.
#define NM_MACH_P(a, r, p) (NM_MACH(a, r) | ((int32_t)(p) << 16))

const char* archName(int32_t composite);     // nullptr if composite < 0
const char* romsetName(int32_t composite);

// One stable id per staged setting. APPEND ONLY — never renumber, never reuse: the id
// is the only link between a menu row and the value it edits.
//
// The X-macro is the single source of truth for both the enum and the descriptor table,
// so the two cannot drift apart.
//
//     X(id, class, flags, getter, setter, hook, feat)
// `feat` is the Subsystems::FeatureId guarding the enable (-1 = ungated).
#define NM_SETTINGS_TABLE(X)                                                              \
    /*   id                class      flags                  getter          setter          hook            feat        */ \
    /* ── Options > Other ─────────────────────────────────────────────────────── */      \
    X(SET_ALU_TIMING,      AC_LIVE,   0,                     get_aluTiming,  put_aluTiming,  hook_aluTiming, -1)          \
    X(SET_ISSUE2,          AC_PURE,   0,                     get_issue2,     put_issue2,     nullptr,        -1)          \
    /* ── Additional hardware ─────────────────────────────────────────────────── */      \
    X(SET_LED_IND,         AC_LIVE,   0,                     get_ledInd,     put_ledInd,     hook_ledInd,    -1)          \
    X(SET_SD_LED,          AC_LIVE,   0,                     get_sdLed,      put_sdLed,      hook_sdLed,     -1)          \
    X(SET_RTC,             AC_PURE,   0,                     get_rtc,        put_rtc,        nullptr,        -1)          \
    /* ── Additional hardware > Overclock: every one is read once at boot ─────── */      \
    X(SET_CPU_MHZ,         AC_REBOOT, 0,                     get_cpuMhz,     put_cpuMhz,     nullptr,        -1)          \
    X(SET_VREG,            AC_REBOOT, 0,                     get_vreg,       put_vreg,       nullptr,        -1)          \
    X(SET_FLASH_FREQ,      AC_REBOOT, 0,                     get_flashFreq,  put_flashFreq,  nullptr,        -1)          \
    X(SET_PSRAM_FREQ,      AC_REBOOT, 0,                     get_psramFreq,  put_psramFreq,  nullptr,        -1)          \
    /* ── Video ───────────────────────────────────────────────────────────────── */      \
    X(SET_PALETTE,         AC_LIVE,   F_PREVIEW | F_PALETTE, get_palette,    put_palette,    hook_palette,   -1)          \
    X(SET_SCANLINES,       AC_LIVE,   F_PREVIEW,             get_scanlines,  put_scanlines,  hook_scanlines, -1)          \
    X(SET_VSYNC,           AC_LIVE,   0,                     get_vsync,      put_vsync,      hook_vsync,        -1)          \
    X(SET_FRAMESKIP,       AC_PURE,   0,                     get_frameSkip,  put_frameSkip,  nullptr,        -1)          \
    /* Z80 DMA is REBOOT-CLASS: its engine's code lives in fixed-VMA overlay windows    */ \
    /* (.dmarovl + .dmaovl) which the HEAP owns on a session booted with DMA off, and   */ \
    /* the heap only grows up — a live claim cannot be counted on (hw 2026-10-17:       */ \
    /* "cannot claim the Z80 DMA window: heap grew into it"). Same call as General      */ \
    /* Sound and esxDOS; `dmaWin` in setup() decides it, its heap part follows Config   */ \
    /* through DmaSubsys::request().                                                    */ \
    X(SET_DMA,             AC_REBOOT, 0,                     get_dma,        put_dma,        nullptr,        FEAT_DMA)    \
    X(SET_RENDER,          AC_LIVE,   0,                     get_render,     put_render,     hook_render,    -1)          \
    /* ULA+ and Timex cost 0 SRAM (flash tables only), so their gate always allows; it   */ \
    /* is kept for uniformity. 16col really does allocate a ~0.5 KB decode LUT.          */ \
    X(SET_ULAPLUS,         AC_LIVE,   0,                     get_ulaplus,    put_ulaplus,    hook_ulaplus,   FEAT_ULAPLUS)\
    X(SET_TIMEX,           AC_LIVE,   0,                     get_timex,      put_timex,      hook_timex,     FEAT_TIMEX)  \
    X(SET_16COL,           AC_LIVE,   0,                     get_16col,      put_16col,      hook_16col,     FEAT_16COL)  \
    X(SET_GIGASCREEN,      AC_SUBSYS, F_SUBSYS,              get_gigascreen, put_gigascreen, nullptr,        FEAT_GIGASCREEN) \
    X(SET_VIDEO_MODE,      AC_REBOOT, F_VMODE,               get_vmode,      put_vmode,      nullptr,        -1)          \
    /* ── Audio ───────────────────────────────────────────────────────────────── */      \
    /* HDMI audio (driver 4) is FEAT_HDMI_AUDIO in the budget table, but deliberately  */ \
    /* ungated here: this is reboot-class, so the ~37 KB queue is allocated on a fresh  */ \
    /* defragmented heap at boot. Measuring today's fragmented heap would refuse it for */ \
    /* no reason. The boot path reports the failure if it really does not fit.          */ \
    X(SET_AUDIO_DRIVER,    AC_REBOOT, 0,                     get_audioDrv,   put_audioDrv,   nullptr,        -1)          \
    X(SET_AY48,            AC_LIVE,   0,                     get_ay48,       put_ay48,       hook_ay48,      -1)          \
    X(SET_AY_STEREO,       AC_PURE,   0,                     get_ayCfg,      put_ayCfg,      nullptr,        -1)          \
    X(SET_TURBOSOUND,      AC_SUBSYS, F_SUBSYS,              get_turbo,      put_turbo,      nullptr,        -1)          \
    X(SET_TSFM,            AC_SUBSYS, F_SUBSYS,              get_tsfm,       put_tsfm,       nullptr,        -1)          \
    X(SET_OPL3,            AC_SUBSYS, F_SUBSYS,              get_opl3,       put_opl3,       nullptr,        -1)          \
    X(SET_YM2413,          AC_SUBSYS, F_SUBSYS,              get_ym2413,     put_ym2413,     nullptr,        -1)          \
    X(SET_VGM_ALL,         AC_SUBSYS, F_SUBSYS,              get_vgmAll,     put_vgmAll,     nullptr,        -1)          \
    X(SET_CMS,             AC_SUBSYS, F_SUBSYS,              get_cms,        put_cms,        nullptr,        -1)          \
    X(SET_SN76489,         AC_SUBSYS, F_SUBSYS,              get_sn76489,    put_sn76489,    nullptr,        -1)          \
    X(SET_SN_CLOCK,        AC_LIVE,   0,                     get_snClock,    put_snClock,    hook_snClock,   -1)          \
    X(SET_COVOX,           AC_SUBSYS, F_SUBSYS,              get_covox,      put_covox,      nullptr,        FEAT_COVOX)  \
    X(SET_SOUNDRIVE,       AC_SUBSYS, F_SUBSYS,              get_soundrive,  put_soundrive,  nullptr,        FEAT_COVOX)  \
    X(SET_SAA1099,         AC_SUBSYS, F_SUBSYS,              get_saa,        put_saa,        nullptr,        FEAT_SAA)    \
    X(SET_AUDIO_BOOST,     AC_PURE,   0,                     get_boost,      put_boost,      nullptr,        -1)          \
    /* General Sound: the 2 MB sample RAM lives in PSRAM, but the work RAM + DAC rings   */ \
    /* are SRAM and are claimed in setup(), so the enable is gated (F_GATED). The clock  */ \
    /* only feeds pump()/step() timing constants — no allocation, applies live.          */ \
    X(SET_GS_MODE,         AC_REBOOT, F_GATED,               get_gsMode,     put_gsMode,     nullptr,        FEAT_GENERAL_SOUND) \
    X(SET_GS_CLOCK,        AC_LIVE,   0,                     get_gsClock,    put_gsClock,    hook_gsClock,   -1)          \
    /* NeoGS clock: normally the firmware's own CKSEL pick (Auto), overridable because  */ \
    /* 24 MHz costs more core1 than a 378 MHz build has. Same live timing-only path.    */ \
    X(SET_NGS_CLOCK,       AC_LIVE,   0,                     get_ngsClock,   put_ngsClock,   hook_gsClock,   -1)          \
    /* NeoGS total RAM (512K/2M/4M): sizes the PSRAM reservation at the chip top,      */ \
    /* decided once in setup() — reboot-class like the mode itself.                    */ \
    X(SET_GS_RAM,          AC_REBOOT, 0,                     get_gsRam,      put_gsRam,      nullptr,        -1)          \
    /* ── Storage > Tape ──────────────────────────────────────────────────────── */      \
    X(SET_TAPE_PLAYER,     AC_LIVE,   0,                     get_tapePlayer, put_tapePlayer, hook_tapePlayer,-1)          \
    X(SET_FLASHLOAD,       AC_PURE,   0,                     get_flashload,  put_flashload,  nullptr,        -1)          \
    X(SET_TAPE_RG,         AC_PURE,   0,                     get_tapeRG,     put_tapeRG,     nullptr,        -1)          \
    X(SET_TAPE_ASTART,     AC_PURE,   0,                     get_tapeAuto,   put_tapeAuto,   nullptr,        -1)          \
    /* ── Storage > Betadisk / MB-02+ ─────────────────────────────────────────── */      \
    X(SET_BETADISK,        AC_LIVE,   0,                     get_betadisk,   put_betadisk,   hook_betadisk,  -1)          \
    X(SET_TRDOS_FAST,      AC_LIVE,   0,                     get_trdosFast,  put_trdosFast,  hook_trdosFast, -1)          \
    X(SET_TRDOS_LED,       AC_PURE,   0,                     get_trdosLed,   put_trdosLed,   nullptr,        -1)          \
    X(SET_TRDOS_ROM,       AC_LIVE,   0,                     get_trdosRom,   put_trdosRom,   hook_trdosRom,  -1)          \
    X(SET_TRDOS_AUTOBOOT,  AC_PURE,   0,                     get_trdosBoot,  put_trdosBoot,  nullptr,        -1)          \
    X(SET_MB02_LED,        AC_PURE,   0,                     get_mb02Led,    put_mb02Led,    nullptr,        -1)          \
    /* ── Storage > +3 disk ───────────────────────────────────────────────────── */      \
    X(SET_P3_FASTDISK,     AC_LIVE,   0,                     get_p3Fast,     put_p3Fast,     hook_p3Fast,    -1)          \
    X(SET_P3_SPEEDLOCK,    AC_LIVE,   0,                     get_p3Slock,    put_p3Slock,    hook_p3Slock,   -1)          \
    /* ── Joystick > Additional preferences ───────────────────────────────────── */      \
    X(SET_CURSOR_JOY,      AC_LIVE,   0,                     get_cursorJoy,  put_cursorJoy,  hook_cursorJoy, -1)          \
    X(SET_JOY2CURSOR,      AC_PURE,   0,                     get_joy2cursor, put_joy2cursor, nullptr,        -1)          \
    X(SET_RIGHT_SPACE,     AC_PURE,   0,                     get_rightSpace, put_rightSpace, nullptr,        -1)          \
    X(SET_WASD,            AC_PURE,   0,                     get_wasd,       put_wasd,       nullptr,        -1)          \
    X(SET_KJ_ARROWS,       AC_PURE,   0,                     get_kjArrows,   put_kjArrows,   nullptr,        -1)          \
    X(SET_KJ_NUMPAD,       AC_PURE,   0,                     get_kjNumpad,   put_kjNumpad,   nullptr,        -1)          \
    X(SET_SECOND_JOY,      AC_PURE,   0,                     get_secondJoy,  put_secondJoy,  nullptr,        -1)          \
    X(SET_KEMPSTON_PORT,   AC_PURE,   0,                     get_kempPort,   put_kempPort,   nullptr,        -1)          \
    X(SET_LYNX_JOY,        AC_PURE,   0,                     get_lxJoy,      put_lxJoy,      nullptr,        -1)          \
    X(SET_LYNX_CASBLANK,   AC_PURE,   0,                     get_lxCasBlank, put_lxCasBlank, nullptr,        -1)          \
    X(SET_LYNX_TAPESND,    AC_PURE,   0,                     get_lxTapeSnd,  put_lxTapeSnd,  nullptr,        -1)          \
    X(SET_LYNX_CRT,        AC_PURE,   0,                     get_lxCrt,      put_lxCrt,      nullptr,        -1)          \
    /* ── Machine ─────────────────────────────────────────────────────────────── */      \
    /* SET_MACHINE is applied LAST in the commit, through MachineSwitch::commit — the   */ \
    /* same cascade the classic menu runs. Its put() only records the choice; nothing   */ \
    /* reaches Config until that call.                                                  */ \
    X(SET_MACHINE,         AC_MACHINE, 0,                    get_machine,    put_machine,    nullptr,        -1)          \
    X(SET_MEM_PG_CNT,      AC_REBOOT, 0,                     get_memPgCnt,   put_memPgCnt,   nullptr,        -1)          \
    X(SET_BYTE_COBMECT,    AC_LIVE,   0,                     get_cobmect,    put_cobmect,    hook_cobmect,   -1)          \
    /* ── Options > Preferred machine / rom ───────────────────────────────────── */      \
    X(SET_PREF_ARCH,       AC_PURE,   0,                     get_prefArch,   put_prefArch,   nullptr,        -1)          \
    X(SET_PREF_ROM_48,     AC_PURE,   0,                     get_pref48,     put_pref48,     nullptr,        -1)          \
    X(SET_PREF_ROM_128,    AC_PURE,   0,                     get_pref128,    put_pref128,    nullptr,        -1)          \
    X(SET_PREF_ROM_PENT,   AC_PURE,   0,                     get_prefPent,   put_prefPent,   nullptr,        -1)          \
    X(SET_PREF_ROM_P512,   AC_PURE,   0,                     get_prefP512,   put_prefP512,   nullptr,        -1)          \
    X(SET_PREF_ROM_P1024,  AC_PURE,   0,                     get_prefP1M,    put_prefP1M,    nullptr,        -1)          \
    /* ── Devices > storage interfaces ────────────────────────────────────────── */      \
    /* esxDOS, MB-02+ and the Z-Controller each rewire page 0 or the port decoder, so   */ \
    /* all three need the Z80 restarted (F_ZXRESET). They may all be on at once since    */ \
    /* 2026-11-03 (the ZC has its own card, MB-02+ and divMMC arbitrate page 0).         */ \
    /* esxDOS is REBOOT-class, not live-subsystem: bringing DivMMC up mid-session   */ \
    /* left the machine resetting in a loop on the startup screen (hw 2026-07-26 —   */ \
    /* the ESXDOS ROM + automap want the page-0/NMI wiring laid out at boot, and     */ \
    /* DivMMC keeps its bank cache and swap file across toggles, so a fresh enable   */ \
    /* sees a half-warm state). A boot is what the user had to do by hand anyway;    */ \
    /* F_GATED still measures the SRAM budget before persisting an enable, and the   */ \
    /* mounted image paths persist with it, so the reboot comes up ready.            */ \
    X(SET_ESXDOS,          AC_REBOOT, F_GATED,                get_esxdos,     put_esxdos,     nullptr,        FEAT_DIVMMC) \
    /* IDE/HDD scheme (OFF/NEMO/PROFI). Live like the classic handler: IDE::init()  */ \
    /* re-reads Config and the ~3.4 KB buffers are the subsystem's, so no reboot    */ \
    /* is needed; F_GATED keeps the SRAM budget check before an enable.             */ \
    X(SET_IDE_SCHEME,      AC_LIVE,   F_GATED,                get_ideScheme,  put_ideScheme,  hook_ideScheme, FEAT_IDE)   \
    X(SET_MB02,            AC_SUBSYS, F_SUBSYS | F_ZXRESET,   get_mb02,       put_mb02,       nullptr,        -1)          \
    /* The Z-Controller has no Subsystems binding (its ~0.5 KB sector buffer belongs to   */ \
    /* DivMMC), so it is a plain live hook — gated, because that buffer still has to fit. */ \
    X(SET_ZCONTROLLER,     AC_LIVE,   F_GATED | F_ZXRESET,    get_zc,         put_zc,         hook_zc,        FEAT_ZCONTROLLER)          \
    /* ── Joystick / Debug ────────────────────────────────────────────────────── */      \
    /* Picking a type also re-loads that type's key map, so it needs its own hook.       */ \
    X(SET_JOY_TYPE,        AC_LIVE,   0,                     get_joyType,    put_joyType,    hook_joyType,   -1)          \
    /* TAB as Fire 1 swaps two virtual keys either way round — the hook does both.       */ \
    X(SET_TAB_FIRE,        AC_LIVE,   0,                     get_tabFire,    put_tabFire,    hook_tabFire,   -1)          \
    /* Debug::log_enabled is not in Config, but Config::save() persists it.              */ \
    X(SET_DEBUG_LOG,       AC_PURE,   0,                     get_dbgLog,     put_dbgLog,     nullptr,        -1)          \
    /* ── appended (APPEND ONLY — see the rule above) ─────────────────────────── */      \
    /* Master volume: live preview so the user hears it while adjusting.                 */ \
    X(SET_VOLUME,          AC_LIVE,   F_PREVIEW,             get_volume,     put_volume,     hook_volume,    -1)          \
    /* Time zone and ZiFi baud live in wifi.cfg, not NVS — their hooks persist there.    */ \
    /* All three link settings are F_PREVIEW: they gate ACTIONS in the same menu (the    */ \
    /* WiFi connect flow runs on the transport/baud, Sync-SNTP reads the time zone), so  */ \
    /* a value that only lands on exit would make those actions run on the OLD link.     */ \
    X(SET_WIFI_TZ,         AC_LIVE,   F_PREVIEW,             get_wifiTz,     put_wifiTz,     hook_wifiTz,    -1)          \
    X(SET_ZIFI_BAUD,       AC_LIVE,   F_PREVIEW | F_MODAL,   get_zifiBaud,   put_zifiBaud,   hook_zifiBaud,  -1)          \
    /* Boot SNTP on/off (wifi.cfg, like tz). NOT F_PREVIEW: it changes nothing that is   */ \
    /* live — it is read once, ~4 s into the next run — so there is no reason to write   */ \
    /* wifi.cfg on every keypress of an edit the user may still discard.                 */ \
    X(SET_SNTP_AUTO,       AC_LIVE,   0,                     get_sntpAuto,   put_sntpAuto,   hook_sntpAuto,  -1)          \
    /* MIDI mode swaps the whole engine (UART bitbang / GM.DLS wavetable) in the hook.    */ \
    /* GM.DLS (mode 4) is budget-gated by a special case in commit() — F_GATED would fire */ \
    /* on the cheap modes 1-2 too, which the classic dialog never gated.                  */ \
    X(SET_MIDI_MODE,       AC_LIVE,   0,                     get_midiMode,   put_midiMode,   hook_midiMode,  FEAT_MIDI)   \
    /* ESP transport (Off / USB / GPIO pair): value encoding lives with              */ \
    /* zifi_transportOpts (UiActions.cpp). F_PREVIEW like baud/tz (see above).       */ \
    /* Applies live in every direction; only a CONFLICTING pair asks for the reboot  */ \
    /* (yield-at-boot), and the hook persists itself before taking it.               */ \
    X(SET_ZIFI_TRANSPORT,  AC_LIVE,   F_PREVIEW | F_MODAL,   get_zifiTransport, put_zifiTransport, hook_zifiTransport, -1)  \
    /* NIC on/off: instant like the rest of the link settings. Its ~12 KB enable is  */ \
    /* gated INSIDE the hook (classic featureBudgetGate dialog) — a refusal makes    */ \
    /* the hook return false and Stage::set() undoes the edit.                       */ \
    X(SET_ZIFI_NIC,        AC_LIVE,   F_PREVIEW | F_MODAL,   get_zifiNic,    put_zifiNic,    hook_zifiNic,   FEAT_ZIFI)   \
    /* PSRAM off = the runtime twin of the CMake set(PSRAM OFF) kill-switch, for testing */ \
    /* the SRAM-only paths. Strictly boot-class: page placement, the Buffer pools, GS's  */ \
    /* sample RAM and the Profi layout are all decided in setup() from the PSRAM size,   */ \
    /* so it can only be honoured from a fresh boot — hence the reboot prompt.           */ \
    X(SET_PSRAM_ON,        AC_REBOOT, 0,                     get_psramOn,    put_psramOn,    nullptr,        -1)          \
    /* ── Video > TFT panel (rows exist on TFT builds only) ───────────────────── */      \
    /* TFT_INVERSION / TFT_FLAGS are read once, while st7789_init() builds its command  */ \
    /* list, so all four are reboot-class; the accessors are no-ops off a TFT build.     */ \
    X(SET_TFT_INVERT,      AC_REBOOT, 0,                     get_tftInv,     put_tftInv,     nullptr,        -1)          \
    X(SET_TFT_BGR,         AC_REBOOT, 0,                     get_tftBgr,     put_tftBgr,     nullptr,        -1)          \
    X(SET_TFT_FLIP_X,      AC_REBOOT, 0,                     get_tftFlipX,   put_tftFlipX,   nullptr,        -1)          \
    X(SET_TFT_FLIP_Y,      AC_REBOOT, 0,                     get_tftFlipY,   put_tftFlipY,   nullptr,        -1)          \
    /* ── Video > CRT filter ──────────────────────────────────────────────────── */      \
    /* Entirely palette-level — gamma + phosphor tint + black lift on the colour side,  */ \
    /* plus an aperture grille that dims the second output pixel each palette index     */ \
    /* already owns. Costs zero scanout cycles and zero palette slots, so it is safe to */ \
    /* preview live. F_PALETTE because the hook rewrites 0..239.                        */ \
    X(SET_CRT_FILTER,      AC_LIVE,   F_PREVIEW | F_PALETTE, get_crtFilter,  put_crtFilter,  hook_crtFilter, -1)          \
    /* Per-chip calibration for the RP2350 temp sensor (uncalibrated silicon; one     */ \
    /* z0p2 unit reads ~55 C low with a verified-good reference). Pure config: the    */ \
    /* readout paths add it at display time.                                          */ \
    X(SET_TEMP_OFFSET,     AC_PURE,   0,                     get_tempOffset, put_tempOffset, nullptr,        -1)          \
    /* Options > My settings: which config profile this session came from. Read-only  */ \
    /* from the menu — the pick list uses it to open on the current row and to mark   */ \
    /* it, while the value itself moves only when a profile is saved or loaded (both  */ \
    /* of which Stage::invalidate afterwards). put_ exists because every setting has  */ \
    /* one; nothing ever stages this id, so it never runs.                            */ \
    X(SET_PROFILE_SLOT,    AC_PURE,   0,                     get_profileSlot, put_profileSlot, nullptr,       -1)          \
    /* Snapshots > Quick slots: the slot the Alt+F3/Alt+F4 quick save and load act  */ \
    /* on. Same contract as SET_PROFILE_SLOT — the pick list reads it to open on    */ \
    /* that row and mark it, and it moves only inside a save or a load.             */ \
    X(SET_PERSIST_SLOT,    AC_PURE,   0,                     get_persistSlot, put_persistSlot, nullptr,       -1)          \
    /* Debug > Paper: No = don't render the paper area; the border state machine    */ \
    /* paints straight through it (per-T-state, like top/bottom border), exposing   */ \
    /* what the border "under" the paper carries — a border-timing debugging aid.   */ \
    X(SET_PAPER,           AC_LIVE,   0,                     get_paper,      put_paper,      hook_paper,     -1)          \
    /* ── Options > menu look ─────────────────────────────────────────────────── */      \
    /* VGA menu palette: solid on-grid twin vs the dithered full-depth scheme. The     */ \
    /* drawing code reads the value directly; F_PALETTE re-installs the UI palette     */ \
    /* block, which is the whole apply.                                                */ \
    X(SET_UI_VGA_PAL,      AC_LIVE,   F_PREVIEW | F_PALETTE, get_uiVgaPal,   put_uiVgaPal,   hook_uiLook,    -1)          \
    /* Rounded vs square corners. The value is read by roundRect/roundRectBorder at    */ \
    /* draw time; F_MODAL makes the nav restore the whole chrome, i.e. redraw the      */ \
    /* window with the new corners — that redraw IS the apply.                         */ \
    X(SET_UI_CORNERS,      AC_LIVE,   F_PREVIEW | F_MODAL,   get_uiCorners,  put_uiCorners,  hook_uiLook,    -1)          \
    /* Theme (0 = Slate, 1 = ZX Spectrum): picks which colour table the UI palette     */ \
    /* block is filled from. The framebuffer stores palette indices, so the F_PALETTE  */ \
    /* re-install recolours the whole open menu on the spot — no repaint needed.       */ \
    X(SET_UI_THEME,        AC_LIVE,   F_PREVIEW | F_PALETTE, get_uiTheme,    put_uiTheme,    hook_uiLook,    -1)          \
    /* Scorpion preferred-ROM slot (Options > Preferred rom). Appended last per the   */ \
    /* APPEND ONLY rule above.                                                        */ \
    X(SET_PREF_ROM_SCORP,  AC_PURE,   0,                     get_prefScorp,  put_prefScorp,  nullptr,        -1)          \
    /* Tape > Real sound input (LOAD_WAV_PIO): the classic cascade's "Real sound-in"  */ \
    /* row, lost with it on 2026-07-31. Always in the enum (stable id); the row is    */ \
    /* only built on boards that define the pin.                                      */ \
    X(SET_TAPE_REALIN,     AC_LIVE,   0,                     get_tapeRealIn, put_tapeRealIn, hook_tapeRealIn,-1)         \
    X(SET_HDMI_CLKDRV,     AC_LIVE,   F_PREVIEW,             get_hdmiClkDrv, put_hdmiClkDrv, hook_hdmiClkDrv,-1)         \
    /* Debug > UART console (Config::dbg_uart). Reboot-class: the peripherals the   */ \
    /* console displaces (KBD pair, NESPAD, WAV input) yield at boot only.          */ \
    X(SET_DBG_UART,        AC_REBOOT, 0,                     get_dbgUart,    put_dbgUart,    nullptr,        -1)         \
    /* Interface > Menu sound (0 Off / 1 Low / 2 Normal / 3 Loud): the attenuation   */ \
    /* OSD::click applies to its own click. Read straight from Config at click time, */ \
    /* so hook_uiLook (a no-op) is all it needs; F_PREVIEW makes the very next click */ \
    /* — the one the nav plays for this keypress — come out at the new level.        */ \
    X(SET_UI_CLICK_VOL,    AC_LIVE,   F_PREVIEW,             get_uiClickVol, put_uiClickVol, hook_uiLook,    -1)          \
    X(SET_MOUSE_SENS,      AC_PURE,   0,                     get_mouseSens,  put_mouseSens,  nullptr,        -1)          \
    /* Video > Capture-safe colours (HDMI single-symbol palette snap). Appended last  */ \
    /* per the APPEND ONLY rule; the hook re-runs the whole palette pipeline.         */ \
    X(SET_HDMI_SNAP,       AC_LIVE,   F_PREVIEW | F_PALETTE, get_hdmiSnap,   put_hdmiSnap,   hook_hdmiSnap,  -1)          \
    /* TS-Conf CPU clock cap (Config::tsconf_clk_cap): live, re-applies ZCLK.       */ \
    X(SET_TSCONF_CLK,      AC_LIVE,   0,                     get_tsconfClk,  put_tsconfClk,  hook_tsconfClk, -1)          \
    /* Video > VGA > Guest palette (Config::vga_dither). Same shape as SET_HDMI_SNAP  */ \
    /* one row above: the hook re-runs the whole palette pipeline so the TS-Conf CRAM */ \
    /* slots are re-emitted through (or around) the Bayer dither.                     */ \
    X(SET_VGA_DITHER,      AC_LIVE,   F_PREVIEW | F_PALETTE, get_vgaDither,  put_vgaDither,  hook_vgaDither, -1) \
    /* Storage > Tape > Tape wear (Config::tape_wear, 0 off .. 3 heavy). AC_PURE:     */ \
    /* Tape.cpp reads the level live on every pulse and re-arms its own schedule when */ \
    /* it moves, so there is nothing to apply. Appended last per the APPEND ONLY rule.*/ \
    X(SET_TAPE_WEAR,       AC_PURE,   0,                     get_tapeWear,   put_tapeWear,   nullptr,        -1) \
    /* Video > VGA > Colour (Config::vga_pwm). AC_REBOOT, and it has to be: the     */ \
    /* flag decides how many bytes a palette entry and a line-buffer pixel are, and */ \
    /* both are allocated once at boot. Appended last per the APPEND ONLY rule.     */ \
    X(SET_VGA_PWM,         AC_REBOOT, 0,                     get_vgaPwm,     put_vgaPwm,     nullptr,        -1) \
    /* Video > Render border (Config::render_border). AC_PURE: VIDEO::blRecalc re-decides */ \
    /* at every EndFrame from Config, so writing it IS the apply — after the menu     */ \
    /* closes, which is also the only time the effect can be seen. Appended last.     */ \
    X(SET_BORDER,          AC_PURE,   0,                     get_border, put_border, nullptr,        -1) \
    /* Video > VGA > PWM phase (Config::vga_pwm_phase, 0..3). AC_LIVE + F_PREVIEW:   */ \
    /* the hook rotates the phase bytes of every packed palette entry — a repack of */ \
    /* the recorded colours, no allocation, reversible per keypress. Appended last.  */ \
    X(SET_VGA_PWM_PHASE,   AC_LIVE,   F_PREVIEW,             get_vgaPwmPhase, put_vgaPwmPhase, hook_vgaPwmPhase, -1) \
    /* LED indicators on a solid panel beside the F8 box: read live by LED::draw,  \
       which moves the carve (VIDEO::setLedBar) and asks for the repaint itself. */ \
    X(SET_LED_PANEL,       AC_PURE,   0,                     get_ledPanel,   put_ledPanel,   nullptr,        -1)    \
    /* TS-Conf VDAC2 (FT812) board: its 1 MB RAM_G is placed at boot.               */ \
    X(SET_TSCONF_VDAC2,    AC_REBOOT, 0,                     get_tsconfVdac2, put_tsconfVdac2, nullptr,      -1)          \
    /* VDAC2 renderer filter (Fast = nearest, Smooth = 2x2 box at 2:1 cells): live, re-renders. */ \
    X(SET_TSCONF_VDAC2_SMOOTH, AC_LIVE, F_PREVIEW,           get_tsconfVdac2Smooth, put_tsconfVdac2Smooth, hook_tsconfVdac2Smooth, -1) \
    /* VDAC2 palette: fixed RGB cube or per-frame adaptive (median cut). Live: re-programs the slots. */ \
    X(SET_TSCONF_VDAC2_ADAPT, AC_LIVE, F_PREVIEW | F_PALETTE, get_tsconfVdac2Adapt, put_tsconfVdac2Adapt, hook_tsconfVdac2Adapt, -1)    \
    /* Joystick > Profile: the row of the live joystick profile. Same contract as     */ \
    /* SET_PROFILE_SLOT (read only from the menu, moved by the list's own verbs).     */ \
    X(SET_JOY_PROFILE,     AC_PURE,   0,                     get_joyProfile, put_joyProfile, nullptr,        -1)          \
    /* Snapshots > RZX loop (Config::rzx_loop). AC_PURE: Rzx::nextFrame reads it at   */ \
    /* the end of the file, so an edit reaches the recording already playing.         */ \
    X(SET_RZX_LOOP,        AC_PURE,   0,                     get_rzxLoop,    put_rzxLoop,    nullptr,        -1)          \
    /* ZX Evolution BaseConf raster (Config::evo_raster: Pentagon/60 Hz/48K/128K).   */ \
    /* Live: restarts the machine, which re-derives frame, audio and video timing.   */ \
    X(SET_EVO_RASTER,      AC_LIVE,   0,                     get_evoRaster,  put_evoRaster,  hook_evoRaster, -1) \
    /* Spectrum Next CPU clock cap (Config::next_clk_cap): live, re-applies the  */ \
    /* nextreg 0x07 speed — the SET_TSCONF_CLK twin. Appended last (APPEND ONLY). */ \
    X(SET_NEXT_CLK,        AC_LIVE,   0,                     get_nextClk,    put_nextClk,    hook_nextClk,   -1) \
    /* Pico-Zx-Player loop count / fade time (no menu row: the player page cycles */ \
    /* them itself; kept for the APPEND ONLY ids). AC_PURE: read when a track    */ \
    /* opens, so an edit applies from the next track played.                      */ \
    X(SET_PL_LOOPS,       AC_PURE,   0,                     get_plLoops,    put_plLoops,   nullptr,        -1)          \
    X(SET_PL_FADE,        AC_PURE,   0,                     get_plFade,     put_plFade,    nullptr,        -1)          \
    /* Devices > Mouse > Swap buttons. AC_PURE: mouse_apply() reads it per report. */ \
    X(SET_MOUSE_SWAP,     AC_PURE,   0,                     get_mouseSwap,  put_mouseSwap, nullptr,        -1) \
    /* Video > Screen position (Config::screen_top: 48/60/64 rows of top border in   */ \
    /* the 288-row window, Pentagon raster only). Live: VIDEO::screenTopApply moves  */ \
    /* the border/paper window between frames. Appended last per the APPEND ONLY rule.*/ \
    X(SET_SCREEN_TOP,     AC_LIVE,   0,                     get_screenTop,  put_screenTop, hook_screenTop, -1) \
    X(SET_DS80_EDGES,     AC_LIVE,   0,                     get_ds80Edges,  put_ds80Edges, hook_ds80Edges, -1) \
    /* Audio > ZXM-MoonSound (OPL4), 16 MB firmware only. Reboot-class: its 1 MB  */ \
    /* SRAM is claimed once in setup(). Appended last per the APPEND ONLY rule.    */ \
    X(SET_MOONSOUND,      AC_REBOOT, 0,                     get_moonsound,  put_moonsound, nullptr,        -1) \
    /* Audio > PI-CARD MUSICA: reboot-class (ring + lock claimed in setup()).  */ \
    X(SET_PIMUSICA,       AC_REBOOT, 0,                     get_pimusica,   put_pimusica,  nullptr,        -1) \
    /* Interface > Key repeat delay (Config::kbd_rep_delay, 0..3 = 250..1000 ms).  */ \
    /* repeat_handler reads it on each key press, so nothing to push.             */ \
    X(SET_KBD_REP_DELAY,  AC_LIVE,   0,                     get_kbdRepDelay, put_kbdRepDelay, hook_uiLook,  -1) \
    /* Devices > esxDOS > ROM (Config::esxdos_ver, 0 = 0.9.0, 1 = 0.8.9). Reboot-class */ \
    /* like esxDOS itself: DivMMC::init picks and assembles the ROM at boot.          */ \
    X(SET_ESXDOS_VER,     AC_REBOOT, 0,                     get_esxdosVer,  put_esxdosVer, nullptr,        -1) \
    /* Interface > HDD / CD icon (Config::ide_led): read live each frame by           */ \
    /* LED::drawCornerIcons, nothing to apply. Appended last per the APPEND ONLY rule. */ \
    X(SET_IDE_LED,        AC_PURE,   0,                     get_ideLed,     put_ideLed,    nullptr,        -1) \
    /* Interface > LED indicators > Icons (Config::led_style): read live by LED::draw. */ \
    X(SET_LED_STYLE,      AC_PURE,   0,                     get_ledStyle,   put_ledStyle,  nullptr,        -1) \
    /* Video > TFT panel > Brightness (TFT_BRIGHTNESS, 0..10): backlight PWM, live    */ \
    /* and previewed while the row is edited. Appended last per the APPEND ONLY rule. */ \
    X(SET_TFT_BRIGHT,     AC_LIVE,   F_PREVIEW,             get_tftBright,  put_tftBright, hook_tftBright, -1) \
    /* Additional hardware > Overclock > SD high speed (Config::sdHighSpeed): CMD6,    */ \
    /* live via sdcard_set_high_speed. Appended last per the APPEND ONLY rule.        */ \
    X(SET_SD_HS,          AC_LIVE,   0,                     get_sdHs,       put_sdHs,      hook_sdHs,      -1) \
    /* Machine > Spectrum Next options > Board (Config::next_board: KS1/KS2/KS3).    */ \
    /* Reboot-class: KS3's extra 2 MB is carved in setup(). APPEND ONLY.             */ \
    X(SET_NEXT_BOARD,     AC_REBOOT, 0,                     get_nextBoard,  put_nextBoard, nullptr,        -1) \
    /* Additional hardware > Plus D (Config::plusd): the MGT Plus D's ROM + 8K RAM over */ \
    /* page 0. Live (8K, no Subsystems binding), the Z80 restarted in G+DOS (F_ZXRESET). */ \
    /* APPEND ONLY.                                                                    */ \
    X(SET_PLUSD,          AC_LIVE,   F_ZXRESET,             get_plusd,      put_plusd,     hook_plusd,     -1) \
    /* Additional hardware > Opus Discovery (Config::opus): ROM + 2K RAM + memory-mapped */ \
    /* WD1770/6821 over page 0, 48K / 128K / grey +2. Same shape as the Plus D.        */ \
    /* APPEND ONLY.                                                                    */ \
    X(SET_OPUS,           AC_LIVE,   F_ZXRESET,             get_opus,       put_opus,      hook_opus,      -1) \
    /* Additional hardware > Opus Discovery > ROM (Config::opus_rom: 2.22 / QuickDOS    */ \
    /* 2.31). Live: Opus::init swaps the ROM and clears the 6116 (other table layout), */ \
    /* then the Z80 restarts (F_ZXRESET). APPEND ONLY.                                  */ \
    X(SET_OPUS_ROM,       AC_LIVE,   F_ZXRESET,             get_opusRom,    put_opusRom,   hook_opusRom,   -1) \
    /* Video > Remaster (Config::host_remaster: Off / Scale2x / Remaster on the host's */ \
    /* present(), 3 = Tones in the emulator on both, src/speccy/video/Remaster.h).    */ \
    /* APPEND ONLY.                                                                    */ \
    X(SET_REMASTER,       AC_LIVE,   F_PREVIEW,             get_remaster,   put_remaster,  hook_remaster,  -1) \
    /* Video > Clash fix (Config::declash): sprites keep their own colour over       */ \
    /* background cells (src/speccy/video/Declash.h). APPEND ONLY.                    */ \
    X(SET_DECLASH,        AC_LIVE,   F_PREVIEW,             get_declash,    put_declash,   hook_declash,   -1) \
    /* Video > De-dither and TV soft (Config::fx_dedither / fx_soft): checkerboards   */ \
    /* become the mean colour; a pixel is mixed with its left neighbour               */ \
    /* (src/speccy/video/Remaster.h). APPEND ONLY.                                    */ \
    X(SET_DEDITHER,       AC_LIVE,   F_PREVIEW,             get_dedither,   put_dedither,  hook_dedither,  -1) \
    X(SET_TVSOFT,         AC_LIVE,   F_PREVIEW,             get_tvsoft,     put_tvsoft,    hook_tvsoft,    -1) \
    /* Devices > Multiface 128 (Config::multiface): ROM + 8K RAM over page 0 on the    */ \
    /* NMI hot key. Live, the Z80 restarts (F_ZXRESET). APPEND ONLY.                   */ \
    X(SET_MULTIFACE,      AC_LIVE,   F_ZXRESET,             get_multiface,  put_multiface, hook_multiface, -1) \
    /* Devices > ZX Interface 1 (Config::if1): ROM + Microdrives. Live, the Z80 restarts. */ \
    X(SET_IF1,            AC_LIVE,   F_ZXRESET,             get_if1,        put_if1,       hook_if1,       -1)

#define NM_X_ENUM(id, cls, flags, g, p, h, f) id,
enum SettingId : uint16_t {
    SET_NONE = 0,
    NM_SETTINGS_TABLE(NM_X_ENUM)
    SET_COUNT
};
#undef NM_X_ENUM

namespace Stage {

bool    begin();                    // called when the menu opens; false = no memory for the store
int32_t get(uint16_t id);           // staged value if touched, else the live value
void    set(uint16_t id, int32_t v);
bool    isDirty(uint16_t id);
bool    anyDirty();
bool    rebootPending();            // a dirty reboot-class setting is staged
uint8_t dirtyCount();
void    invalidate(uint16_t id);    // an action moved this behind our back
void    discard();                  // drop every staged edit, undoing live previews

// Why a setting could not be applied, for the one summary the menu shows on exit.
struct CommitReport {
    uint8_t changed;        // settings actually written
    bool    saved;          // Config::save() was called
    bool    needsReboot;    // a reboot-class value was persisted
    uint8_t failed;         // hooks that reported failure
    uint8_t blocked;        // enables the SRAM budget refused (value reverted)
    int8_t  blockedFeat;    // first refused Subsystems::FeatureId, or -1
    uint8_t constrained;    // edits a mutual-exclusion rule had to undo or force
    bool    machineSwitched;// MachineSwitch::commit ran: the Z80 has already restarted
    bool    machineDeclined;// entering Profi was refused by the budget gate (it said so)
    const char* note;       // one message for the user, or nullptr
};

// The single exit point of the menu: resolve, persist once, apply, report.
void commit(CommitReport& out);

// A .pss load's settings, applied the way the menu's Apply does it instead of through
// a reboot. `keys` are the storage.nvs keys that differ (Config::snapDiffKeys), `lines`
// the snapshot's "key=value" dump. False = nothing touched: a key has no live route
// (boot-class, video, overclock), or the open menu has edits staged. True = staged and
// committed; `rep` says whether it all took (needsReboot / blocked / failed / constrained).
bool applySnapKeys(const std::vector<std::string>& keys,
                   const std::vector<std::string>& lines, CommitReport& rep);

// Config vs the live subsystems with nothing staged and no prompts: the eLeMeNt ZX
// applies its SetUp registers (TSFM, SAA, Gigascreen) at a reset through this.
void reconcileQuiet();

// The message of a mutual exclusion set() just applied (the other setting of a pair
// switched off), or nullptr; cleared by the call.
const char* takeNote();

// True when editing `id` may draw modal boxes over the menu (F_PREVIEW | F_MODAL) —
// the nav then restores the whole chrome, exactly like runModal after an action.
bool editDrawsModal(uint16_t id);

} // namespace Stage
} // namespace nm

