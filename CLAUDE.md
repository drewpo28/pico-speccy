# pico-speccy Project Memory

ZX Spectrum (and relatives) emulator for the RP2350. This file holds only what most
tasks need. Everything learned per machine, device or subsystem lives in
`docs/notes/*.md` (index at the end): **read the file for the area you touch before
changing it**, and record new findings there, not here.

**Scope:** RP2350 only. Firmware names are `<board>-speccy-...`; config lives in
`/.config/pico-speccy`. The nm:: UI in `src/ui/` is the only menu.

## Build and source tree

- Side build dirs live in `build-all/` (`<TARGET>[-<DISPLAY>]`, logs in `build-all/logs`);
  only the VS Code `build/` is at the root. Notes that say `build-X/` mean `build-all/X/`.
- `CMakeLists.txt` is the skeleton; the rest is `cmake/*.cmake`. Every ROM set is always in flash.
- `src/app` firmware core, `src/drivers` hardware, `src/speccy` emulator
  (`machines/<machine>`, `devices/`, `core/`, `video/`, `z80/`), `src/net`, `src/fs`,
  `src/ui` (nm:: menu), `src/player`; vendored code in `external/`.
  Full map and the cmake file list: `docs/notes/tree-and-build.md`.
- Includes are spelled from `src/` or `external/`; a header in the same dir is spelled bare;
  driver libraries keep their own bare includes.
- .c/.cpp basenames must stay unique across the tree: linker and overlay rules match
  `*Name.cpp.o*` (the trailing `*` covers `.obj` on Windows).

## Rules most tasks need

Each rule cost at least one hardware round; the story is in the notes file named.

- **Machine-specific code goes in `src/speccy/machines/<machine>`**, never as another
  `if (isXxx)` inside a RAM-resident shared function (`Ports::input/output`,
  `check_trdos`, `CPU::loop`, `EndFrame`, `MainScreen`): a cold flash call, a template
  compiled twice, or an overlay window (`memory-sram-flash.md`).
- **`pico_malloc` PANICS on NULL.** On any path that can run at the heap edge use
  `tryMalloc` / `tryCalloc` / `Buffer::palloc` (`src/app/TryAlloc.h`); an `if (!p)` after
  plain `malloc`/`calloc` is dead code.
- **Measure RAM before and after** any change on a hot path: `nm -S` per-symbol `.data`
  diff, not the section total. GCC moves code between RAM and flash on its own: inlining
  into RAM functions, lambdas cloned into `.text`, struct returns and copy loops turned
  into flash `memcpy`. Every `bl` from an ISR or a RAM hot loop must target 0x2xxxxxxx.
- **The HDMI line ISR (and anything it calls) must be RAM-resident**; `HDMIAU`
  `dur`/`gap` is the regression meter (`video-hdmi-vga.md`).
- **core0 has an 8 KB stack, core1 2 KB.** No big arrays on the stack in the
  frameEnd / UI / renderer paths; a lone `<signal handler called>` frame = stack overflow.
- **Overlay windows** (`.tsovl`, `.nxovl`, `.elmovl`, `.gsovl`, `.ngsovl`, `.dmaovl`, `.ftovl`)
  share VMAs and have AUTO size terms in `cmake/memory-layout.cmake`: raise the term of
  the object whose code grew; resolve overlay addresses against section symbols, never
  addr2line.
  `.zxovl` is the odd one (no size term, sits between `.data` and `.bss`, handed to the FB
  on a Next boot): read `memory-sram-flash.md` before touching it or resizing `.data`.
- **Flash ceiling:** 4 MB images may fill the flash; what does not fit goes behind
  `#if FLASH_16MB` (C define, 1/0), or into `.psramroms` (`PSRAMROM_CODE_OBJECTS`) if it
  needs butter PSRAM anyway (`memory-sram-flash.md`).
- **Read the reference before guessing** (RTL, VHDL, the vendor's Reference, ROM
  disassembly, a memory dump) and **build the diagnostic before the second fix**: a
  counter, a per-frame invariant, a one-shot log. Traces that flood the UART lie.
- **Test builds:** board test ELFs go to `debug/<tag>-<what>-<ver>.elf` (+ .uf2), built in
  `build-all/<BOARD>…`, never the shared `build/`; check the `build:` stamp and the link
  name before handing one out. Test builds are UVp2w (the universal W image, runs on
  any board), built in `build-all/UVp2w`.
- **Host bench:** `build-all/host/pico-speccy` runs the emulator headless with screenshots
  and typed keys (`host/README.md`); try a bug there first.
- **Status words:** every finding is marked `hw-confirmed <date>` (and on what) or
  `NOT hw-tested`; keep that discipline in the notes.

## Notes index (`docs/notes/`)

| File | What |
|---|---|
| `next.md` | ZX Spectrum Next: machine, TBBLUE chain, VHDL checks, perf, per-title fixes |
| `tsconf.md` | TS-Conf / ZX-Evo: machine, video, DMA, DRAM model, INT, palettes, VDOS, WC |
| `tsconf-vdac2.md` | VDAC2 (FT812/EVE) model, renderer, MJPEG player |
| `atm-evo.md` | ATM-Turbo 1/2+/3, ZX Evolution BaseConf |
| `scorpion.md` | Scorpion ZS-256/1024, GMX, ProfROM, SMUC, KAY, Phoenix |
| `pentagon.md` | Pentagon 1024SL turbo, 16col, Murmuzavr RAM, screen position |
| `plus3.md` | +3 / +3e / +3 divIDE, uPD765, .dsk, IDEDOS, mouse |
| `timex.md` | Timex SCLD, TC2048, TC2068 |
| `other-machines.md` | Didaktik, Leningrad, Byte ROM test, Quorum, IF2, SAM Coupe, Enterprise, PK Hobbit, eLeMeNt, MGT Plus D, Opus Discovery, ZX Interface 1 / Microdrive, Multiface 128 |
| `spec256.md` | Spec256 `.256` games (256 colours, eight plane CPUs): executor, format, self-check |
| `neogs-gs.md` | General Sound / NeoGS, host interface, ZX-DMA, mixer |
| `sound.md` | AY/TSFM, OPL3/OPLL/SN/CMS (VGM), SAA1099, MoonSound, PI-CARD MUSICA |
| `video-hdmi-vga.md` | HDMI PIO/HSTX, VGA, TMDS, audio islands, Gigascreen, borders, 630 MHz |
| `memory-sram-flash.md` | SRAM/heap budget, overlays, flash/GM.DLS, PSRAM, reset/VREG, chip temp |
| `z80-core.md` | Z80 core speed-ups, Z80 DMA |
| `storage-tape.md` | SD/DivSD/ZC paths, IDE, FDI, tapes, CSW, tape wear, RZX, web launch |
| `network.md` | ZiFi NIC, AT emulator, FTP, USB stick, archive downloader |
| `boards.md` | GPIO maps, W/WS modules, UART console, RTC |
| `ui.md` | nm:: UI behaviour, notify, LEDs, input/keyboard, profiles, debugger, game |
| `tools-tests.md` | tools/, test files, host simulations |
| `tree-and-build.md` | build dirs, cmake/*.cmake files, full source tree, removed scope |

**How to launch a demo or a game for a check** (bench root, esxDOS launcher tapes, per-title settings, board
profiling through OpenOCD) is in `docs/recipes/`: read it before starting anything, add what a new title needed.

Plans for work in progress stay in `docs/*-plan.md`. `docs/cores-and-video-modes.md` is the
map of what runs on which core (host video modes, per-machine render path, GS, SD, audio).
