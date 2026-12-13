# pico-speccy on MURR: the plan (video-v2 phase 7)

Branch `murr` of pico-speccy (from main 469d2228, 2026-12-14). The SDK is MURR
(drewpo28/murr, tag `v0.2.0` and later), the same one pico-amiga runs on. The plan of
the video side is MURR's `docs/migrations/video-v2.md`. The survey of the other drivers
is MURR's `docs/migrations/pico-amiga-drivers.md`, which covers pico-speccy too.

## The owner's decisions (2026-12-14)

- **All of MURR, as pico-amiga does.** The platform (clocks, PSRAM, console, boot guard,
  watchdog), the linker script, and the drivers (SD, audio, input, video) are MURR's.
  The project keeps only what MURR's survey leaves it:
  - PIO SPI PSRAM (M1 without butter PSRAM);
  - the 595 audio, the beeper;
  - ZiFi;
  - the emulated RTCs, which are fed from `frank/rtc.h` where a chip answers.
- **What pico-speccy has and MURR lacks goes into MURR first**: 630 MHz, the CRT
  grille (`pal_odd`) and the HDMI clock drive. Nothing is dropped from the menu.
- **Branch `murr`**; main and its releases are not touched until the owner's users
  have checked it on their boards.

Earlier (2026-12-10), standing:
- the network (CYW43, lwIP, SNTP, the `_W` / `_WS` modules) goes into MURR;
- PIO SPI PSRAM stays in the project;
- MURR takes pico-speccy's overlay and code-placement schemes as they are (a
  requirement).

## What there is to move

- **Video:** `src/drivers/{hdmi,vga-nextgen,tv,tv-software,st7789,graphics}`, about 13.7k
  lines. Their callers outside the drivers:
  - `src/speccy/video/Video.cpp`: 103 calls; its renderers write the framebuffer;
  - `src/app/ESPectrum.cpp`: 17;
  - the UI: `UiTree` 25, `OSDMain` 17, `UiGfx`, `UiStage`, `UiActions`;
  - `main.cpp`: 15;
  - Element, Profi, and the audio / NES pad / Wi-Fi code that touch the HDMI side.
- **Builds:**
  - per board: MURM, MURM2, PICO_PC, PICO_DV, ZERO2 (+ PIO-USB), PICO_PC2 (Olimex
    RP2350pc);
  - the W / WS twins of MURM, MURM2, PICO_PC, PICO_DV;
  - UNIVERSAL / UNIVERSAL_W: one image for five boards, the board picked at boot;
  - the displays: VGA_HDMI (the probe), HSTX (RAW / TMDS), TFT (ST7789, ILI9341),
    TV, SOFTTV;
  - 4 MB and 16 MB flash.
- **Platform:**
  - `rp2350-memmap.ld` + `cmake/memory-layout.cmake`: `RAM_128K` for the Z80 pages, the
    code overlay windows, `.zxovl`, `.psramroms`, the region-list `_sbrk`;
  - clocks up to 630 MHz and 2.00 V;
  - the butter PSRAM, SPI PSRAM, crash / stack guards, the UART console;
  - Config in NVS.
- **Drivers:** `sdcard` (SPI / PIO / SDIO), `audio` (I2S, PWM, ES8311, PCM5122,
  `sound/pwm_audio`), `ps2`, `ps2kbd`, `nespad`, `usbhost` (TinyUSB 0.21 vendored,
  hid_app, xinput, MSC), the network (`src/net`: CYW43 with its vendored bus driver,
  lwIP, TLS).

## The steps

Each step ends with the project building and a check. A step that changes MURR is
checked against pico-amiga too: its images link, its heap holds, its `smoke.sh` passes.

### 7.1 MURR: what the video lacks
- **HDMI clock drive.** `frank_video_set_clock_drive(soft)`: the clock pair at 8 mA with a
  slow slew, or 12 mA with a fast one (`Config::hdmi_clock_drive`, `HDMI_SOFT_CLK`), on
  HSTX and PIO, live.
- **630 MHz in the catalogue.**
  - PIO HDMI: the 25.2 MHz rows at divider 2.5 (LUT and `hdmi_pio`).
  - VGA PIO: 25 / 30.
  - HSTX: the 31.5 MHz twins (clk_hstx 157.5, the line x1.25, the same line rate and
    count).
  - VGA HSTX: clk_hstx 157.5 / 135 at 540.
  - The big modes and 75 / 90 Hz are refused at 630.
  - Butter PSRAM at /5.
  - `video_modes_test` covers every row at 630.
- **The CRT grille** (`line.pal_odd`, `crt_filter` 1..6's grille half):
  - LUT: the pair entries with the odd column's colour;
  - VGA: a second pair table, phase A / B;
  - HSTX: the line builder alternating two palettes.
  - As done: `pal_odd` is the odd columns' palette (pitch 2, levels 4..6); with
    `FRANK_LINE_GRILLE4` three palettes for columns 1, 2, 3 of each four (pitch 4,
    levels 1..3). Only PAL8 / PAL4 lines; the LUT on x2 / x4; not on VGA PWM, TV or
    TFT. Colours are RGB444 (pico-speccy's 888 taps lose precision; its DC balancing
    is the LUT's pair encoder). A build flag, `FRANK_VIDEO_GRILLE=1`.
  - The colour half stays the project's, in the palette.
- **Check:** MURR's host tests; examples/video builds the new calls; pico-amiga
  unchanged.

### 7.2 MURR: the linker as the survey asks
1. The pico-sdk `.incl` tree instead of the flat `memmap_frank.ld`; the firmware's own
   fragments beside MURR's.
2. Code overlays as an SDK facility (`frank/overlay.h`, `frank_code_overlay()` in CMake):
   - pico-speccy's `CodeOverlay`, generalised;
   - the fixed-VMA windows under the stack;
   - the region-list `_sbrk`;
   - `.zxovl`.
3. Placement knobs:
   - an object or a function in RAM;
   - libgcc's helpers in RAM;
   - code in PSRAM (`.psramroms`);
   - a RAM region of the firmware's own (`RAM_128K`);
   - the LUT's 64 KB window first.
4. A core 1 stack of 2 KB is legal; the main stack 8 KB.
5. **Check:** pico-amiga moves its two fragments onto the new hooks and links with the
   same heap; MURR's CI matrix.

### 7.3 MURR: the network
- CYW43439 with pico-speccy's vendored bus driver (the CPU FIFO copy that stopped the
  radio DMA starving HDMI, hw-confirmed DVp2w).
- The gSPI divider for the real clk_sys.
- lwIP in poll mode on a firmware arena, DNS, SNTP, `WifiNet` / `WifiSock`.
- `_W` / `_WS` as a modifier of a board: the pins move, the radio's PIO block next to
  the video's.
- **Check:** an example joins Wi-Fi and gets the time (the owner's DVp2w, or a user).

### 7.4 MURR: the boards
- pico-speccy's pin maps (`cmake/board-pins.cmake`) against MURR's yamls: M1, M2, PC, DV,
  Z0 (and its PIO-USB), OL for PICO_PC2.
- The universal image: MURR's runtime board (`FRANK_RUNTIME_BOARD`) carrying the five.
- Every difference is either a yaml fix or a note why the project's map was wrong.

### 7.5 pico-speccy: the skeleton on `frank_firmware()`
- CMake on MURR's: the options stay; the board flags map to `FRANK_BOARD`; the memory
  layout to 7.2's hooks.
- The platform is MURR's: clocks, PSRAM, the console (`~C~`, the frank-dev MCP), crash,
  boot guard, watchdog.
- The project's drivers still in, so that the emulator boots before anything else moves.
- **Check:**
  - the host bench's screens are unchanged;
  - DV and M2 images build;
  - `nm -S` per-symbol `.data` against main;
  - the heap on a 48K session within 1 KB of main.

### 7.6 pico-speccy: the drivers
Each driver is one commit, its check on the host and in the build:
- SD / FatFs, with the USB stick as volume 1:;
- audio: I2S, PWM and HDMI from MURR; the 595 and the beeper stay;
- input: PS/2, NES pad, USB HID. MURR's `hid_app` must first be diffed against the
  project's pad layouts and mouse handling;
- the RTC fed from `frank/rtc.h`.

### 7.7 pico-speccy: the video
- `graphics_*` becomes MURR's line callback over the framebuffer.
- The window is the paper / border geometry and its position.
- The border is `window.border`; `lpal` is `line.pal`.
- DS80 / GMX 640 are `w 640 xscale 1`; scanlines are `flags`.
- The CRT grille is `pal_odd`; the 75 / 90 Hz and 540 / 630 rows are from the catalogue.
- `graphics_big_mode_fit` becomes `fit_frame`; the 16:9 modes use `set_aspect_16_9`;
  `hdmi_snap` becomes `set_colour_snap`.
- VGA colour / PWM phase move to MURR's calls; the VGA_HDMI probe becomes `auto`.
- TV, SOFTTV and TFT become MURR's backends.
- Gigascreen, the OSD, text mode and Hide border stay the project's, drawn into its
  framebuffer.
- The NVS `VM_*` byte maps to `FRANK_MODE_*`, as pico-amiga's `video_modes.c` does.
- **Check:** `tools/vga_timing_test`'s verdicts against the catalogue; host screens; every
  display build links; RAM-resident line path (`bl` targets in 0x2xxxxxxx).

### 7.8 pico-speccy: cleanup and release
- The old drivers and `rp2350-memmap.ld` go.
- `build_all.sh` / `check-release.sh` / the release scripts on the new tree.
- The notes are updated: `video-hdmi-vga.md`, `memory-sram-flash.md`, `boards.md`.
- The board check is the owner's users': DVp2w first, then each board.

## Risks

- **SRAM.** pico-speccy lives at the heap edge (a 48K session, overlays loaded per
  machine). MURR's platform costs SRAM: the console, the crash screen, the default 32 KB
  stack. Each step measures against main; a loss is fixed in MURR (a knob), not
  accepted.
- **The overlay scheme** is the largest piece of MURR work; pico-speccy cannot link
  without it.
- **The line path.** pico-speccy's renderers write whole lines for HDMI PIO with
  per-line palettes (DS80, TS-Conf). The LUT backend must keep its timing at 252 MHz on
  the heaviest machine. Measure `late` / `stalled` before declaring 7.7 done.
- **Nothing is checked on hardware here.** Every step is NOT hw-tested until the
  owner's users report.

## Status

| Step | State |
|---|---|
| 7.1 | code done in MURR `video-v2` 0a6b18d (2026-12-14), NOT hw-tested: 630 MHz rows, `frank_video_set_clock_drive`, the grille as `pal_odd` + `FRANK_LINE_GRILLE4` behind `FRANK_VIDEO_GRILLE=1` (pico-speccy must set it; its palettes per column are the firmware's, RGB444) |
| 7.2 – 7.8 | not started |
