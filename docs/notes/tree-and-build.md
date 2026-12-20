# Build files, build dirs and source tree

Moved out of CLAUDE.md 2026-12-20; CLAUDE.md keeps a short summary and the include/basename rules.

## Build dirs (2026-10-14)

Every side build dir lives in `build-all/` (build_all.* writes `build-all/<TARGET>[-<DISPLAY>]` and `build-all/logs`; ad-hoc twins go there too, e.g. `build-all/perf`); only the VS Code `build/` stays at the root. Older notes that name `build-X/` mean `build-all/X/`.

## Build files (split 2026-09-30)

`CMakeLists.txt` is the skeleton (SDK, target,
link libs, PORT_VERSION — release scripts grep it there); the rest is `cmake/*.cmake`,
each `include()`d at its old position: `options` (boards, displays, features), `trace` (every XXX_TRACE / debug option), `board`
(board pick, PICO_BOARD, BOARD_TAG), `source-flags` (per-file -O), `wifi`,
`memory-layout` (linker script, overlay windows + their AUTO sizes, GM.DLS floor),
`debug-defines`, `board-pins` (per-board GPIO defines), `display` (incl.
HDMI_HSTX), `build-name`. "CMakeLists" in the notes usually means one of these.
`GMX_IN_FLASH` / `PROFROM_IN_FLASH` / `PLUS3DIV_IN_FLASH` are GONE (2026-09-30):
every ROM set is always in flash; notes that call them an escape hatch are history.

## Removed scope (history)

- RP2040, ZERO, MURM*_P1 and the Spanish UI were removed 2026-07-25.
- The classic cascade menu and `NEW_UI` are gone (2026-07-31); the nm:: UI in `src/ui/` is the only menu.
- The GM.DLS flash bank and its floor are gone (2026-11-27).

## Source tree layout

```raw
src/
  main.cpp
  app/        firmware core, not emulation: ESPectrum (main loop), Config, MachineSwitch,
              Subsystem, CodeOverlay, Buffer, FlashRoms, Debug, messages.h
    input/    input layers: KbdHid + NesPadSrc (physical) → InputRules → InputLogic (ui.md)
  drivers/    everything that talks to RP2350 hardware
    <lib>/    CMake libraries (audio, hdmi, vga-nextgen, tv, tv-software, st7789, graphics,
              psram, sdcard, ps2, ps2kbd, nespad) — linked,
              not globbed: PICO_DRIVER_LIBS in CMakeLists.txt excludes them from the glob
    board/    BoardPins, ChipPackage, boards/*.h, and the config headers the SDK looks up
              by bare name (tusb_config.h, lwipopts.h, FreeRTOSConfig.h, mbedTLS config)
    usbhost/  TinyUSB host glue: hid_app, xinput_host, HCD router/wrappers, UsbMsc
    sound/    pwm_audio (PWM/I2S/HDMI output mixing), PinSerialData_595
    input/    keyboard (fabgl VK layer), codepages, mouse.h
    framebuffer/ the bitluni framebuffer classes (VGA/Graphics/I2S) behind VIDEO::vga, OSD font
  speccy/     the emulator
    z80/      Z80_JLS core, CPU (Z80Ops bus accessors + frame loop)
    core/     MemESP, Ports, Snapshot, RomOverlay, ArchRom.h, roms.h, loaders.h
    video/    Video (ULA/whole-line renderers), VidPrecalc
    machines/ one module per machine — Plus3/, Profi/, TsConf/, Next/, Enterprise/, Element/, Hobbit, ...
    devices/  disk/ (wd1793, Upd765, DskImage, td0, MB02), storage/ (IDE, DivMMC, RTC,
              Nvram24), sound/ (AY, SAA, SN, OPN/OPL/OPLL, MIDI), gs/ (GS/NeoGS), tape/,
              zifi/ (guest NIC), Z80DMA
    roms/     ROM images + rom_pack.py output
  net/        host-side networking: ZiFiAT/ZiFiSock facades, WifiNet/WifiSock (lwIP),
              TLS, FTP/FTPD, SSH/SFTP, HTTP, catalog
  fs/         FileUtils, FileInfo, ZipExtract, SortedFiles
  ui/         nm:: menu + OSDMain/OSDFile, LEDIndicators, CaptureBMP
  player/     Pico-Zx-Player
external/     vendored third-party code: tinyusb, fatfs, picomp3lib, miniz, minimp3,
              libxmp, redcode (GS / player Z80, with its Z80_compat.h), embeded-midi-synth
```

## Includes and object names

**Includes are spelled from `src/`** (`#include "speccy/core/Ports.h"`) or from
`external/` (`"miniz/miniz.h"`); a header in the SAME directory as its includer is
spelled bare. Driver libraries keep their own bare includes (they build without `-Isrc`).
Linker and overlay rules match objects by BASENAME (`*Z80_JLS.cpp.o*`, `*GS.cpp.o*`,
`*tsconf_roms.c.o*`), so .c/.cpp names must stay unique across the whole tree.
The trailing `*` is load-bearing: on a Windows host CMake names objects `X.c.obj`.
