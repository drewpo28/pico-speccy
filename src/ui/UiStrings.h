// pico-speccy — every user-visible string of the new fullscreen menu.
//
// Deliberately NOT in messages.h. Its macros were pre-rendered *rows* carrying
// layout markup (\t, trailing ">", "[X]" markers, {HK_*} tokens expanded by
// expandHotkeys, \x01 dim prefixes) and several were concatenated across #if
// variants, so they could not be reused as bare labels — keeping them apart is
// what let the classic menu's texts be deleted in one step once the cascade went.
// What is left of messages.h is dialog/error/status text (osdCenteredMsg,
// msgDialog, showTextDialog) plus the titles the file browsers take as arguments;
// bare menu labels belong here.
//
// English only (the Spanish strings and Config::lang are gone).

#pragma once


// ── top level ──────────────────────────────────────────────────────────────────
#define TXT_HELP            "Help"
#define TXT_MACHINE         "Machine"
#define TXT_BROWSER         "Browser"
#define TXT_SNAPSHOTS       "Snapshots"
#define TXT_SNAP_FROMFILE   "Load from file"
#define TXT_SNAP_SLOTS      "Quick slots"
#define TXT_RZX_STOP        "Stop RZX playback"
#define TXT_RZX_LOOP        "RZX loop"
#define TXT_HW              "Devices"
#define TXT_VIDEO           "Video"
#define TXT_AUDIO           "Audio"
#define TXT_JOYSTICK        "Joystick"
#define TXT_OPTIONS         "Options"
#define TXT_INTERFACE       "Interface"
#define TXT_NETWORK         "Network"
#define TXT_DEBUG           "Debug"
#define TXT_RESET           "Reset"
#define TXT_GAME            "Pico-Scwong"
#define TXT_PLAYER          "Pico-Zx-Player"
#define TXT_VOLUME          "Volume"

// ── Help ───────────────────────────────────────────────────────────────────────
#define TXT_HELP_KEYS       "Hot keys"
#define TXT_HELP_REMAP      "Remap hot keys"
#define TXT_HELP_ZXKBD      "ZX keyboard"
#define TXT_HELP_ABOUT      "About"

// Authored here because the classic hotkeyDialog has no explanatory text at all —
// only a "F6:Defaults F8:Clear" footer and rules enforced silently in code.
#define TXT_HELP_REMAP_BODY \
    "Hot keys remapping\n" \
    "\n" \
    "Options > Other > Hot keys remapping lets you\n" \
    "rebind most emulator shortcuts.\n" \
    "\n" \
    "In the list:\n" \
    "  Enter    assign a new key to this action\n" \
    "  F6       restore all default bindings\n" \
    "  F8       clear the selected binding\n" \
    "  Esc      leave and keep the changes\n" \
    "\n" \
    "While assigning:\n" \
    "  press the key combination to bind, or\n" \
    "  Esc to cancel.\n" \
    "\n" \
    "Notes:\n" \
    "  - Greyed out rows are fixed and cannot be\n" \
    "    rebound (F1 always opens this menu).\n" \
    "  - Alt and Ctrl may be combined with a key.\n" \
    "  - A combination already used by another\n" \
    "    action is rejected; clear that one first.\n" \
    "  - Cleared actions stay available from the\n" \
    "    menu, they just have no shortcut.\n"

// ── Video ──────────────────────────────────────────────────────────────────────
#define TXT_VID_PICTURE     "Picture"
#define TXT_VID_G_RENDER    "Rendering"
#define TXT_VID_G_MODES     "Extended modes"
#define TXT_VID_EFFECTS     "Display effects"
#define TXT_VID_PALETTE     "Palette"
#define TXT_VID_SCANLINES   "Scanlines"
#define TXT_VID_CRT         "CRT filter"
#define TXT_VID_REMASTER    "Remaster"
#define TXT_VID_DECLASH     "Clash fix"
#define TXT_VID_DEDITHER    "De-dither"
#define TXT_VID_TVSOFT      "TV soft"
#define TXT_VID_VSYNC       "V-Sync"
#define TXT_VID_HDMI        "HDMI"
#define TXT_VID_CLKDRV      "Clock drive"
#define TXT_VID_SNAP        "Capture card compatibility"
#define TXT_VID_VGA         "VGA"
#define TXT_VID_VGA_DITHER  "Colour depth"
#define TXT_VID_VGA_PWM     "Colour"
#define TXT_VID_VGA_PHASE   "PWM phase"

// ── Audio ──────────────────────────────────────────────────────────────────────
#define TXT_AUD_G_OUTPUT    "Output"
#define TXT_AUD_G_AY        "AY / FM"
#define TXT_AUD_G_CARDS     "Sound cards"
#define TXT_AUD_G_DAC       "DAC / MIDI"
#define TXT_AUD_DRIVER      "Audio driver"
#define TXT_AUD_AY          "AY-3-8912"
#define TXT_AUD_AY_STEREO   "AY stereo mode"
#define TXT_AUD_TURBOSOUND  "TurboSound"
#define TXT_AUD_TSFM        "TurboSound FM"
#define TXT_AUD_VGM         "VGM chips"
#define TXT_VGM_ALL         "All"
#define TXT_AUD_OPL3        "YMF262 (OPL3)"
#define TXT_AUD_MOONSOUND   "MoonSound (OPL4)"
#define TXT_AUD_PIMUSICA    "PI-CARD MUSICA"
#define TXT_AUD_OPLL        "YM2413 (OPLL)"
#define TXT_AUD_CMS         "2x SAA1099 (CMS)"
#define TXT_AUD_SN          "2x SN76489"
#define TXT_SN_CLOCK        "Clock"
#define TXT_AUD_COVOX       "Covox port"
#define TXT_AUD_SOUNDRIVE   "SounDrive"
#define TXT_AUD_SAA         "SAA1099"
#define TXT_AUD_BOOST       "Volume boost"
#define TXT_VID_DMA         "DMA"
#define TXT_VID_MODE        "Mode"
#define TXT_VID_BORDER_SIZE "Border size"
#define TXT_VID_BORDER      "Render border"
#define TXT_VID_SCREEN_TOP  "Screen position"
#define TXT_MACH_DS80_EDGES "DS80 edges"
#define TXT_VID_RENDER      "Render type"
#define TXT_VID_GIGASCREEN  "Gigascreen"
#define TXT_VID_FRAMESKIP   "Frame skip"
#define TXT_VID_ULAPLUS     "ULA+"
#define TXT_VID_TIMEX       "Timex Gfx mode"
#define TXT_VID_16COL       "16col (Pentagon)"
// TFT builds only (ST7789 / ILI9341): the panel's MADCTL orientation + inversion.
#define TXT_VID_TFT         "TFT panel"
#define TXT_TFT_INVERT      "Inversion"
#define TXT_TFT_BGR         "RGB / BGR order"
#define TXT_TFT_FLIPX       "Flip X"
#define TXT_TFT_FLIPY       "Flip Y"
#define TXT_TFT_BRIGHT      "Brightness"
#define TXT_TFT_DEFAULTS    "Restore defaults"

#define TXT_AUD_MIDI        "MIDI"
#define TXT_MIDI_BANK       "Bank set"
#define TXT_MIDI_CONVERT    "[+] Convert a .dls..."
#define TXT_MIDI_DLS_PICK   "Select .dls soundbank"
#define TXT_AUD_GS          "General Sound"
#define TXT_GS_CLOCK        "Clock"
#define TXT_GS_RAM          "RAM"

// ── Overclock ──────────────────────────────────────────────────────────────────
#define TXT_OC_CPU          "CPU frequency"
#define TXT_OC_VREG         "Core voltage"
#define TXT_OC_FLASH        "Flash frequency"
#define TXT_OC_PSRAM        "PSRAM frequency"
#define TXT_OC_SD_HS        "SD card high speed (CMD6)"
#define TXT_OC_WARN         " Overclocking can stop the board from booting "

// ── Storage / Tape ─────────────────────────────────────────────────────────────
#define TXT_TAPE            "Tape"
#define TXT_TAPE_PICK       "Select tape"
#define TXT_TAPE_SELECT     "Select file"
#define TXT_TAPE_PLAYSTOP   "Play / Stop"
#define TXT_TAPE_BROWSER    "Tape browser"
#define TXT_TAPE_PLAYER     "Player mode"
#define TXT_TAPE_REALIN     "Real sound input"
#define TXT_TAPE_BT         "Bluetooth (phone)"
#define TXT_TAPE_FASTLOAD   "Fast tape load"
#define TXT_TAPE_RG         "R.G. ROM timings"
#define TXT_TAPE_AUTOSTART  "Auto-start"
#define TXT_TAPE_WEAR       "Tape wear (for fun)"

// ── Joystick / Additional preferences ──────────────────────────────────────────
#define TXT_JOY_CURSOR_AS   "Keyboard joystick"
#define TXT_JOY_KJ_ARROWS   "Arrows + Ctrl"
#define TXT_JOY_KJ_NUMPAD   "Numpad"
#define TXT_JOY_TO_CURSOR   "NES Joy to cursor"
#define TXT_JOY_KJ_TAB      "TAB as fire"
#define TXT_JOY_RIGHT_ENTER "R.Enter as Space"
#define TXT_JOY_WASD        "WASD + K/L"
#define TXT_JOY_SECOND      "Second joystick"
#define TXT_JOY_KPORT       "Kempston port"
#define TXT_JOY_LYNX        "Lynx socket"

// ── Reset ──────────────────────────────────────────────────────────────────────
#define TXT_RESET_SOFT      "Soft reset (warm)"
#define TXT_RESET_HARD      "Hard reset (cold)"
#if HOST_BUILD   // host: watchdog_reboot restarts the process (= a power cycle)
#define TXT_RESET_RPI       "Restart emulator"
#else
#define TXT_RESET_RPI       "Hard RP2350 reset"
#endif
#define TXT_RESET_MOS       "MurmulatorOS"
#define TXT_RESET_FACTORY   "Reset to defaults"


// ── Additional hardware ────────────────────────────────────────────────────────
#define TXT_IFACE_MODE      "Interface"
#define TXT_BETA            "Betadisk"
#define TXT_BETA_DRIVES     "Drives A-D"
#define TXT_BETA_FASTMODE   "Fast mode"
#define TXT_BETA_SNDLED     "Sound and LED"
#define TXT_BETA_ROM        "TR-DOS ROM"
#define TXT_BETA_AUTOBOOT   "Auto-boot"
#define TXT_SNAPSHOT        "Snapshot"
#define TXT_P3_DRIVES      "+3DOS"
#define TXT_BETA_DRIVES_P3 "Drives A-B"
#define TXT_SAM_DRIVES     "SAM drives"
#define TXT_EP_DRIVES      "Enterprise drives"
#define TXT_LYNX_DRIVES    "Lynx drives"
#define TXT_P3_FASTDISK    "Fast disk"
#define TXT_P3_SPEEDLOCK   "Speedlock protection"
#define TXT_MB02            "MB-02+"
#define TXT_MB02_DRIVES     "Drives 1-4"
#define TXT_MB02_SNDLED     "Sound and LED"
#define TXT_PLUSD           "Plus D"
#define TXT_PLUSD_DRIVES    "Drives 1-2"
#define TXT_OPUS            "Opus Discovery"
#define TXT_IF1             "ZX Interface 1"
#define TXT_IF2             "ZX Interface 2"
#define TXT_HW_G_DISK       "Disk interfaces"
#define TXT_HW_G_CARD       "SD / HDD"
#define TXT_HW_G_CART       "Cartridge / Interface"
#define TXT_HW_G_OTHER      "Other"
#define TXT_MDV_DRIVES      "Microdrives 1-8"
#define TXT_MDV_CREATE      "New cartridge"
#define TXT_MF128           "Multiface 128"
#define TXT_ESX_INTERFACE   "Interface"
#define TXT_HW_ESX_IMAGES   "Disks hd0 / hd1"
#define TXT_HW_ESX_ROM      "ROM version"
#define TXT_ZC_CARD         "SD card / image"
#define TXT_HW_ESXDOS       "esxDOS"
#define TXT_HW_ZC           "Z-Controller"
#define TXT_HW_IDE          "IDE / HDD"
#define TXT_IDE_IMAGES      "Images hd0 / hd1"
#define TXT_IDE_CREATE      "Create image"
#define TXT_IDE_LED         "SD / HDD / CD icon"
// Enter on an IDE slot: its source, an image or the card's own sectors (the DivSD idea,
// one level up). Picking the card lands on read-only; Write needs an explicit F6.
#define TXT_IDE_SRC_TITLE   "Disk source"
#define TXT_IDE_SRC_IMAGE   "Image file..."
#define TXT_IDE_SRC_WHOLE   "SD card: whole card"
#define TXT_IDE_SRC_WINDOW  "SD card: manual window..."
#define TXT_IDE_RAW_WARN_T  "Raw SD write"
#define TXT_IDE_RAW_WARN    "The guest will write straight to\n" \
                            "the SD card, past the file system.\n" \
                            "A wrong window or a bad write can\n" \
                            "damage the card and lose its files.\n" \
                            "Enable writes?"
// esxDOS's card window and the Z-Controller's share sectors of the one SD card.
#define TXT_CARD_SHARED_T   "One card, two guests"
#define TXT_CARD_SHARED     "esxDOS and the Z-Controller would\n" \
                            "see the same sectors of the card.\n" \
                            "Reading is fine; two guests writing\n" \
                            "one volume corrupt it.\n" \
                            "Use this window anyway?"
#define TXT_HW_LED          "LED indicators"
#define TXT_HW_LEGEND       "LED legend"
// Indicators on their own panel beside the F8 stats box instead of bare glyphs
// over the border — readable in modes whose border is thin or absent (DS80,
// GMX 640x200, TS-Conf).
#define TXT_HW_LEDSTYLE     "Icons"
#define TXT_HW_LEDPANEL     "Solid background"
// The board's own LED (GPIO 25), blinking on real SD traffic — internal /tmp
// files (swap, .idx) are deliberately not indicated. Not an on-screen indicator.
#define TXT_HW_SDLED        "Board LED on SD access"
#define TXT_HW_RTC          "CMOS + NVRAM"
#define TXT_HW_MOUSE        "Mouse"
#define TXT_HW_MOUSE_SENS   "Sensitivity"
#define TXT_HW_MOUSE_SWAP   "Swap buttons"
#define TXT_HW_OVERCLOCK    "Overclock"

// ── Joystick ───────────────────────────────────────────────────────────────────
#define TXT_JOY_TYPE        "Joystick type"
#define TXT_JOY_MAPPING     "Keyboard mapping"
#define TXT_JOY_PREFS       "Preferences"
#define TXT_JOY_PROFILE     "Profile"
#define TXT_JOY_SETUP       "Setup mode"
#define TXT_JOYPROF_UNSAVED "(unsaved)"
#define TXT_JOYPROF_NAME    "Joystick profile name"
#define TXT_JOYPROF_DUP     " Name already in use "
#define TXT_JOYPROF_FULL    " No free slot: 16 profiles at most "
#define TXT_JOYPROF_SAVED   " Profile saved "
#define TXT_JOYPROF_NOMEM   " Not enough memory "
#define TXT_JOYPROF_SAVE_ERR " Cannot write joystick.cfg "

// ── Machine ────────────────────────────────────────────────────────────────────
// Machine rows carry their ROM set in the right pane, so a machine and its ROM are
// chosen in one gesture instead of the classic two-level walk.
// Machine-menu FAMILY rows. The specific machine is the selected option inside
// the row, so the subheader reads "Machine: <family> (<option>)".
#define TXT_MACH_SPECTRUM   "Spectrum"
#define TXT_MACH_TIMEX      "Timex"
#define TXT_MACH_TIMEX_CART "Cartridge (DOCK)"
#define TXT_IF2_PICK        "Select IF2 cartridge (16K .rom)"
#define TXT_DCK_INSERT      "Insert cartridge"
#define TXT_DCK_EJECT       "Eject cartridge"
#define TXT_DCK_PICK        "Select cartridge"
#define TXT_DCK_NONE        "No cartridge in the slot"
#define TXT_DCK_EJECTED     "Cartridge ejected"
#define TXT_DCK_NOT_ROM     "A .dck is a cartridge: Machine > Cartridge (DOCK)"
#define TXT_MACH_PENTAGON   "Pentagon"
// ...and the ARCH names, still used by Options > Preferred machine/rom.
#define TXT_MACH_48K        "Spectrum 48K"
#define TXT_MACH_128K       "Spectrum 128K"
#define TXT_MACH_PENT       "Pentagon 128K"
#define TXT_MACH_P512       "Pentagon 512K"
#define TXT_MACH_P1024      "Pentagon 1024K"
#define TXT_MACH_BYTE       "Byte"
#define TXT_MACH_PROFI      "Profi"
#define TXT_MACH_KARABAS    "Karabas"
#define TXT_MACH_SCORP      "Scorpion"
#define TXT_MACH_ALF        "ALF TV GAME"
#define TXT_MACH_NEXT       "Spectrum Next"
#define TXT_MACH_NEXT_BOARD "Board"
#define TXT_ROM_NEXT        "NextZXOS"
#define TXT_MACH_MURM       "Murmuzavr mode"
#define TXT_MACH_MURM_SIZE  "Extra RAM"
#define TXT_MACH_TSCONF      "ZX Evolution"
#define TXT_MACH_ATM         "ATM-Turbo"
#define TXT_MACH_EP          "Enterprise"
#define TXT_MACH_LYNX        "Camputers Lynx"
#define TXT_MACH_ELM         "eLeMeNt ZX"
// The board's own SetUp firmware (reset held 1.5 s there): block 7 of the ROM Area,
// put there by FlashSetUp_V2.tap exactly as on the hardware (docs/element-setup-plan.md).
// Entered from Alt+F11 "Reset to..." (OSDMain); the Machine-menu row was removed 2026-11-03.
#define TXT_ELM_NO_SETUP     "SetUp not flashed: run FlashSetUp_V2.tap"
#define TXT_MACH_SAM         "SAM Coup\x87"   // \x87 = e-acute in the UI font (UiFont.h)
#define TXT_MACH_OPTS        "Options"
#define TXT_MACH_LYNX_CAS   "CAS dashes (48K/96K)"
#define TXT_MACH_LYNX_CRT   "CRT aspect"
#define TXT_MACH_LYNX_TAPESND "Tape sound"
#define TXT_MACH_EVO_OPTS    "BaseConf options"
#define TXT_MACH_EVO_RASTER  "Raster"
#define TXT_MACH_TSCONF_CLK  "CPU cap"
#define TXT_MACH_TSCONF_VDAC2 "VDAC2 (FT812)"
#define TXT_MACH_TSCONF_VDAC2_SMOOTH "  VDAC2 smooth"
#define TXT_MACH_TSCONF_VDAC2_ADAPT "  VDAC2 adaptive palette"
// The ZX-Evo BIOS images differ ONLY in the 128 service ROM at ROM page 2
// (tslabs/zx-evo pentevo/rom/bin) — the TS-BIOS itself and its TR-DOS are the same
// bytes in both, so the label names the service ROM, not the BIOS.
#define TXT_ROM_ATM1         "ATM-Turbo 1 (BIOS 1.04rs)"
#define TXT_ROM_ATM1_S       "Turbo 1"
#define TXT_ROM_ATM2V106     "ATM-Turbo 2 (BIOS 1.06.02)"
#define TXT_ROM_ATM2V106_S   "Turbo 2"
#define TXT_ROM_ATM2         "ATM-Turbo 2+ (BIOS 1.07.13)"
#define TXT_ROM_ATM2_S       "Turbo 2+"
#define TXT_ROM_ATM2X        "ATM-Turbo 2+ (xBIOS 1.37)"
#define TXT_ROM_ATM2X_S      "Turbo 2+ xBIOS"
#define TXT_ROM_ATM3V107     "ATM-Turbo 3 (BIOS 1.07.13EC)"
#define TXT_ROM_ATM3V107_S   "Turbo 3"
#define TXT_ROM_ATM3         "ATM-Turbo 3 (xBIOS 1.37)"
#define TXT_ROM_ATM3_S       "Turbo 3 xBIOS"
#define TXT_ROM_EVO_BASE     "BaseConf"
#define TXT_ROM_EVO_BASE_S   "BaseConf"
#define TXT_ROM_TSBIOS       "TSConf: TS-BIOS"
#define TXT_ROM_TSBIOS_S     "TSConf"
#define TXT_ROM_TSBIOS_GLUK  "TSConf: TS-BIOS + Mr Gluk"
#define TXT_ROM_TSBIOS_GLUK_S "TSConf Gluk"
#define TXT_MACH_COBMECT    "COBMECT. mode"

// ROM set labels, shared by the machine rows and the Preferred rom rows.
#define TXT_ROM_48K         "48K"
#define TXT_ROM_48K_ES      "48K Spanish"
#define TXT_ROM_48K_ES_S    "48K ESP"
#define TXT_ROM_128K        "128K"
#define TXT_ROM_128K_ES     "128K Spanish"
#define TXT_ROM_128K_ES_S   "128K ESP"
#define TXT_ROM_PLUS2       "+2"
#define TXT_ROM_PLUS2_ES    "+2 Spanish"
#define TXT_ROM_PLUS2_ES_S  "+2 ESP"
#define TXT_ROM_ZX81P       "ZX81+"
#define TXT_ROM_P3          "+3"
#define TXT_ROM_P3E         "+3 IDEDOS"
#define TXT_ROM_P3E_S       "+3 IDEDOS"
#define TXT_ROM_P3DIV       "+3 DivIDE"
#define TXT_ROM_P3DIV_S     "+3 DivIDE"
#define TXT_ROM_PENT        "128K"
#define TXT_ROM_PENT_S      "128K"
#define TXT_ROM_PENT_GLUK   "128K + Mr Gluk"
#define TXT_ROM_PENT_GLUK_S "128K+Gluk"     // left-column short form (Option::slabel)
#define TXT_ROM_P512        "512K"
#define TXT_ROM_P512_GLUK   "512K + Mr Gluk"
#define TXT_ROM_P512_GLUK_S "512K+Gluk"
#define TXT_ROM_P1024       "1024K"
#define TXT_ROM_P1024_GLUK  "1024K + Mr Gluk"
#define TXT_ROM_P1024_GLUK_S "1024K+Gluk"
#define TXT_ROM_PENT_ORIG   "Original"
#define TXT_ROM_BYTE_48     "48K"
#define TXT_ROM_BYTE_128    "128K"
#define TXT_ROM_BYTE_GLUK   "128K + Mr Gluk"
#define TXT_ROM_BYTE_GLUK_S "128K+Gluk"  // left-column short form (Option::slabel)
#define TXT_ROM_TC2048      "TC2048"
#define TXT_ROM_TC2068      "TC2068"
// Didaktik Gama 89 — its own Machine row for the same reason Timex has one: a
// different manufacturer's machine, not a ZX romset (ArchRom.h isDidaktikRomset).
#define TXT_MACH_DIDAKTIK    "Didaktik"
#define TXT_ROM_DG89         "48K (Gama 89)"
#define TXT_ROM_DG89_S       "Gama 89"
// Leningrad-1 / Leningrad-2 (ZS Research) — Soviet 48K clones with their own timing,
// their own Machine row like Didaktik (ArchRom.h isLeningradRomset).
#define TXT_MACH_LENINGRAD   "Leningrad"
#define TXT_ROM_LEN1         "Leningrad-1 (48K)"
#define TXT_ROM_LEN1_S       "Leningrad-1"
#define TXT_ROM_LEN2         "Leningrad-2 (48K)"
#define TXT_ROM_LEN2_S       "Leningrad-2"
#define TXT_MACH_QUORUM      "Quorum"
#define TXT_ROM_QU64         "Quorum 64 (TR-DOS)"
#define TXT_ROM_QU64_S       "Quorum 64 dos"
#define TXT_ROM_QU64O        "Quorum 64 (CP/M)"
#define TXT_ROM_QU64O_S      "Quorum 64"
#define TXT_ROM_QU128        "Quorum 128"
#define TXT_ROM_QU128_S      "Quorum 128"
#define TXT_ROM_QU128P       "Quorum 128+ (AY)"
#define TXT_ROM_QU128P_S     "Quorum 128+"
#define TXT_ROM_QU256        "Quorum 256 (AY)"
#define TXT_ROM_QU256_S      "Quorum 256"
#define TXT_ROM_NAV256       "Navigator 256 (AY)"
#define TXT_ROM_NAV256_S     "Navigator 256"
#define TXT_ROM_QU1024       "Quorum 1024 (AY)"
#define TXT_ROM_QU1024_S     "Quorum 1024"
#define TXT_MACH_HOBBIT      "Hobbit"
#define TXT_ROM_HBMAIN       "Hobbit (LOGO)"
#define TXT_ROM_HBMAIN_S     "LOGO"
#define TXT_ROM_HBBASIC      "Hobbit (TR-DOS 5.03)"
#define TXT_ROM_HBBASIC_S    "TR-DOS"
#define TXT_ROM_HBFORTH      "Hobbit (FORTH)"
#define TXT_ROM_HBFORTH_S    "FORTH"
#define TXT_ROM_CUSTOM      "Custom"
// Two DIFFERENT flash images (Devices > Replace ROM slots "48K" and "128K"),
// so they cannot share one row. Pentagon reuses the 128K image and keeps the
// plain "Custom" label.
#define TXT_ROM_CUSTOM_48   "Custom 48K"
#define TXT_ROM_CUSTOM_128  "Custom 128K"
#define TXT_ROM_LAST        "Last used"
#define TXT_ROM_PROFI_ORIG  "Original"
// Karabas machine row — the real board's four ROMSET slots.
#define TXT_ROM_KAR_MAIN    "Main"
#define TXT_ROM_KAR_PQ      "PQDOS"
#define TXT_ROM_KAR_FT      "Flash Tool"
#define TXT_ROM_KAR_FDI     "FDImage"
// Scorpion PCB revisions (ZXMAK2's Yellow/Green): same v2.94 ROM, different
// frame timing (312 vs 316 lines).
#define TXT_ROM_SCORP        "ZS-256 Turbo (Yellow)"
#define TXT_ROM_SCORP_S      "ZS-256T"        // left-column short form (Option::slabel)
#define TXT_ROM_SCORP_GR     "ZS-256 Turbo+ (Green)"
#define TXT_ROM_SCORP_GR_S   "ZS-256T+"
// One image, ProfRom GMX v5.44 — so no version in the label; it must also read the
// same as kRomsetUiName[R_SCORP_GMX] (ArchRom.h), which the info pages use.
#define TXT_ROM_SCORP_GMX    "ZS-256 Turbo+ & GMX"
#define TXT_ROM_SCORP_GMX_S  "GMX"
#define TXT_ROM_SCORP_1024   "ZS-1024 Turbo+"
#define TXT_ROM_SCORP_1024_S "ZS-1024T+"
#define TXT_ROM_SCORP_PROF   "ZS-1024 + ProfROM"
#define TXT_ROM_SCORP_PROF_S "ProfROM"
#define TXT_ROM_SCORP_EVO    "ScorpEvo"
#define TXT_ROM_SCORP_EVO_S  "ScorpEvo"
#define TXT_ROM_ALF         "ALF cartridge"
// Nemo KAY (St. Petersburg). Romsets of the Scorpion arch; the labels must read the
// same as kRomsetUiName[R_KAY*] (ArchRom.h), which the info pages use.
#define TXT_MACH_KAY         "Kay"
#define TXT_ROM_KAY256       "KAY256 Turbo"
#define TXT_ROM_KAY256_S     "256T"
#define TXT_ROM_KAY1024      "KAY1024"
#define TXT_ROM_KAY1024_S    "1024"
#define TXT_ROM_KAY2010      "KAY1024 v2010/v2018"
#define TXT_ROM_KAY2010_S    "1024 v2010"
#define TXT_ROM_PHOENIX      "ZXM-Phoenix"
#define TXT_ROM_PHOENIX_2MB  "ZXM-Phoenix 2MB"
#define TXT_ROM_PHOENIX_S    "2MB"

// ── Options ────────────────────────────────────────────────────────────────────
#define TXT_OPT_PREF_MACHINE "Preferred machine"
#define TXT_OPT_PREF_ROM     "Preferred rom"
// Inside the Interface menu the "menu" qualifier is redundant: the corners row
// sits right under Theme and its values (Rounded/Square) say the rest, and the
// VGA palette row is indented under Theme, which supplies the context.
#define TXT_OPT_THEME        "Theme"
#define TXT_OPT_VGA_MENU_PAL "VGA colors"
#define TXT_OPT_UI_CORNERS   "Corners"
// One vocabulary for the feature: the code says profile (Config::profileSave/
// Load, CONFIG_DIR_PROFILES, the profile_name= line) and so do all three of
// its dialogs below, so the row says it too. It was "My settings", which both
// repeated the breadcrumb ("Settings > Options > My settings") and undersold
// a slot that also carries the mounted tape/disks/IDE images and the paths.
#define TXT_OPT_PROFILES     "Config profiles"
#define TXT_OPT_UI_SOUND     "Menu sound"
#define TXT_OPT_KBD_REP      "Key repeat delay"
#define TXT_OPT_REPLACE_ROM  "Replace ZX rom"
#define TXT_OPT_UPDATE_FW    "Update firmware"
#define TXT_ROM_PICK         "Select ROM file"
#define TXT_DLG_BOOTSEL      "Reboot into USB firmware update mode?"
#define TXT_ROM_SLOT_48      "Custom 48K"
#define TXT_ROM_SLOT_128     "Custom 128K"
#define TXT_ROM_SLOT_PENT    "Custom Pentagon"
#define TXT_ROM_SLOT_ALF     "Custom ALF"
#define TXT_ROM_SLOT_ALFCART "ALF cartridge"
#define TXT_ROM_SLOT_TRDOS   "TR-DOS"
#define TXT_ROM_SLOT_PENT0   "Pentagon bank #0"
#define TXT_ROM_SLOT_PENT1   "Pentagon bank #1"
#define TXT_OTHER_ALU        "ALU timing"
#define TXT_OTHER_ISSUE2     "48K Issue 2"
#define TXT_OTHER_HOTKEYS    "Remap hot keys"

// ── Debug ──────────────────────────────────────────────────────────────────────
#define TXT_DBG_DIALOG      "Debugger"
#define TXT_DBG_POKE        "Input poke"
#define TXT_DBG_LOG         "Debug log"
// Off = pretend the board has no PSRAM (testing the SRAM-only paths). Row shown only
// where a chip was actually found.
#define TXT_DBG_PSRAM       "PSRAM"
// No = hide the paper area and render the border colour through it instead
// (per-T-state, like top/bottom border) — shows border effects "under" the paper.
#define TXT_DBG_PAPER       "Render paper"
#define TXT_DBG_TEMPOFF     "Chip temp offset"
// TX-only 115200 log on the board's DBG_UART_TX_PIN (reboot-class; Debug::uart*).
#define TXT_DBG_UART        "UART console"
// The firmware's own two folders on the card, opened in the F5 browser for
// housekeeping (rename / delete / new folder). /.config is invisible to the normal
// browser, which skips dot-entries, so this is the only way in.
#define TXT_DBG_FOLDERS     "Config folders"
#define TXT_DBG_CRASH       "Crash test"
#define TXT_DBG_PANIC       "Panic test"
#define TXT_DLG_CRASH       "Crash now? The board reboots"
#define TXT_DBG_FOLDERS_BAR "Open folder"
#define TXT_DBG_FOLDERS_CFG "Settings, saved configs, logs"
#define TXT_DBG_FOLDERS_USR "Screenshots and snapshots"

// ── Hardware info ──────────────────────────────────────────────────────────────
// Alt+F1 live page (no menu row of its own — hotkey only, Esc closes).
#define TXT_INFO_SYSTEM     "Hardware Info"
#if HOST_BUILD   // the PC build has no chip and no board: the PC and its devices
#define TXT_INFO_CHIP       "PC info"
#define TXT_INFO_BOARD      "PC devices"
#else
#define TXT_INFO_CHIP       "Chip info"
#define TXT_INFO_BOARD      "Board info"
#endif
#define TXT_INFO_MEMORY     "Memory info"
#define TXT_INFO_EMU        "Emulator info"
#define TXT_INFO_HID        "HID devices"
#define TXT_INFO_SPEED      "Speed test"

// ── dialogs ────────────────────────────────────────────────────────────────────
#define TXT_DLG_REBOOT       "Reboot the board?"
#define TXT_DLG_FACTORY      "Reset all settings and reboot?"
#define TXT_DLG_SLOT_OVER    "Slot is not empty. Overwrite?"
#define TXT_DLG_PROF_DIRTY   "Unapplied changes are NOT saved. Save the applied settings?"
#define TXT_DLG_PROF_LOAD    "Load this profile and reboot?"
#define TXT_DLG_MOS          "Remove MurmulatorOS and reboot?"
#define TXT_DLG_APPLY_REBOOT "Some changes need a reboot. Apply and reboot now?"
#define TXT_MSG_CFG_SAVED    " Settings saved "
#define TXT_MSG_CFG_SAVE_ERR " Cannot save the profile "
#define TXT_MSG_PROF_LOAD_ERR " Cannot load the profile "
#define TXT_MSG_SLOT_EMPTY   " Slot is empty "
#define TXT_PROF_NAME        "Profile name"
#define TXT_SLOT_NAME        "Snapshot name"
#define TXT_SLOT_NONAME      "(no name)"
#define TXT_MSG_SNAP_ERR     " Cannot load the snapshot "
#define TXT_MSG_SNAP_SAVE_ERR " Cannot save the snapshot "
#define TXT_MSG_LOADING      " Loading... "
#define TXT_MSG_SAVING_SNAP  " Saving... "
#define TXT_MSG_SAVING       " Saving settings... "
#define TXT_MSG_ZIP_ERR      " Cannot extract the archive "
#define TXT_SNAP_PICK        "Select snapshot"
#define TXT_SLOT_PICK        "Select disk image"

// ── Network ────────────────────────────────────────────────────────────────────
#define TXT_NET_WIFI        "WiFi"
#define TXT_NET_SYNC        "Sync time (SNTP)"
#define TXT_NET_SYNC_AUTO   "Sync at boot"
#define TXT_BLUETOOTH       "Bluetooth"
#define TXT_BT_AUDIO        "Audio out"
#define TXT_BT_INPUT        "Input"
#define TXT_BT_TAPE         "Tape in"
#define TXT_NET_TZ          "Time zone"
#define TXT_NET_NIC_SUB     "ZiFi NIC"
#define TXT_NET_TRANSPORT   "Transport"
#define TXT_NET_URL_PROMPT  "URL  (https://host/path)"
#define TXT_NET_PINS_BACK   "Freed pins: peripheral returns after reboot"
#define TXT_NET_BAUD        "Baud rate"
#define TXT_NET_FTP         "FTP server"
#define TXT_NET_HTTP        "HTTP test (curl)"
#define TXT_MSG_WIFI_FIRST  "Enable WiFi first"
#define TXT_MSG_NO_NETS     "No networks found"
#define TXT_NET_PICK_TITLE  "Select network"

// ── About ──────────────────────────────────────────────────────────────────────
// "\x02<letter>" switches the ink (see UiDialog.cpp textPageRun): W white,
// M muted, G green, Y yellow, S sky, R red. Letters avoid hex digits on purpose.
#define TXT_HELP_ABOUT_BODY \
    "ZX Spectrum family emulator for RP2350\n" \
    "boards (Murmulator, Pico PC, Pico DV).\n" \
    "\n" \
    "\x02G(C) 2025-2026 Drew\n" \
    "New UI, features and ongoing\n" \
    "development since November 2025.\n" \
    "\n" \
    "Based on \x02WPico-Spec\x02T by \x02SMike V73\x02T -\n" \
    "the original port to the Raspberry\n" \
    "Pico / Pico 2 (Murmulator) platform.\n" \
    "\n" \
    "Pico-Spec builds on \x02WESPectrum\x02T:\n" \
    "(C) 2023-24 \x02YVictor Iborra \"Eremus\"\n" \
    "    2023    \x02YDavid Crespo \"dcrespo3d\"\n" \
    "Based on ZX-ESPectrum-Wiimote\n" \
    "(C) 2020-23 \x02YDavid Crespo\x02T, inspired by\n" \
    "projects from \x02YPete Todd\x02T, \x02YRampa & Queru\x02T.\n" \
    "\n" \
    "\x02WComponents:\n" \
    " \x02MZ80 core     \x02GJ.L. Sanchez\n" \
    " \x02MVGA/HDMI     \x02SMurmulator community\n" \
    " \x02MAY-3-8912    \x02YA. Sashnov\n" \
    " \x02MPS/2 driver  \x02GFabrizio di Vittorio\n" \
    " \x02MUSB host     \x02STinyUSB, Rumbledethumps\n" \
    "\n" \
    "Thanks to the authors of \x02WUnrealSpeccy\n" \
    "\x02Tand \x02WZXMAK2\x02T emulators, the collaborators,\n" \
    "testers and Patreons of the \x02WESPectrum\n" \
    "\x02Tproject, and to the \x02WMurmulator\x02T community.\n"

// ── misc ───────────────────────────────────────────────────────────────────────
#define TXT_TODO_TITLE      "Not implemented yet"
#define TXT_TODO_BODY       "This branch of the menu is not\nwired up yet."

