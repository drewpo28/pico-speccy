# One firmware for all boards — inventory and the universal image (2026-12-11/12, NOT hw-tested)

Question: can the per-board image matrix (14 targets x 4/16 MB x display/PIOUSB/HSTX
variants) collapse into a few images that pick the board at runtime? This file is the
inventory: what is compile-time per board today, and what the merge costs in SRAM/flash.
Step 1 (`g_board`) and the universal image v1 are implemented, see the "done" sections.

## How it was measured

- MinSizeRel builds of HEAD 712a87f in `build-all/inv-<name>`, SDK 2.3.1,
  **xPack arm-none-eabi-gcc 14.2.1** (same GCC as the project's 14_2_Rel1, different
  packaging: expect byte-level, not KB-level, differences from the owner's builds).
- "Static SRAM" = `end` − 0x20020000 (= everything resident below the heap base:
  `.hdmi_lut`, `.data` incl. RAM code, `.zxovl`, `.bss`). `.ram_128k` (128 KB) and the
  overlay windows are the same in every build and not counted.
- "Union" = what an image containing several configs would need: per input section
  (object + section name, from the .map) the max over the builds, summed. It is a LOWER
  bound: a function that is `#if`-ed differently in each build would hold both branches.
- 16 MB builds were not measured: they need `src/speccy/roms/gmbank/gm_bank.bin`
  (not in git).

## Static SRAM per build

| build | image | static SRAM | vs DVp2 |
|---|---|---:|---:|
| DV   | DVp2 VGA-HDMI (PIO)      | 170 228 | — |
| PCP  | PCp2 VGA-HDMI (PIO)      | 169 876 | −352 |
| M1   | m1p2 VGA-HDMI            | 170 168 | −60 |
| Z2   | z0p2 VGA-HDMI            | 169 868 | −360 |
| PCH  | PCp2 HSTX                | 164 904 | −5 324 |
| M2H  | m2p2 HSTX                | 164 888 | −5 340 |
| DVW  | DVp2w (WiFi/BT)          | 179 156 | +8 928 |
| PCHW | PCp2w HSTX (WiFi/BT)     | 173 840 | +3 612 (= PCH +8 936) |
| Z2U  | z0p2 PIOUSB              | 188 544 | +18 316 |
| M1TV | m1p2 TV-SOFT             | 157 220 | −13 008 |
| M1TFT| m1p2 ILI9341             | 145 876 | −24 352 |

**Pins alone cost nothing**: the four PIO VGA_HDMI boards differ by ≤ 360 B
(psram_spi/spi objects on boards with SPI PSRAM).

## What a merged image would add (union over DVp2, static SRAM)

| merged | extra | where |
|---|---:|---|
| PIO HDMI + HSTX | +7 203 | `hdmi` object; **4 096 of it is `hdmi_palette_b` in SCRATCH_Y**, which is empty on PIO builds → ~3.1 KB of main SRAM |
| + WiFi/BT stack | +8 939 | mostly .bss: cyw43_ctrl 2 456, btstack_memory 1 196, hci_transport_cyw43 1 058, BtHost 747, btcold_sm 533, dns 330, etharp 241 |
| all VGA_HDMI boards + HSTX + WiFi | **+16 667** | the two rows above |
| + SOFTTV | +12 804 | `tv-software` 12 279 |
| + TFT | +1 307 | `st7789` 766 + SPI-PSRAM bits |
| + PIO-USB | +19 015 | pio_usb 13 626, pio_usb_host 3 404 |

The PIO HDMI path's own resident set (what an HSTX boot would not need) is ~8.0 KB:
.bss `conv_color` 2 304, `hdmi_scanline_buf` 640, `hdmi_enc_lut`/`hdmi_bal_a`/`_b`
1 536, `hdmi_lpal_line` 864 + other `.time_critical` line code. HSTX-only: palette 4 096
(SCRATCH_Y), `hdmi_big_line` 704, `hdmi_lpal_row_x` 460, `hdmi_di_fill` 428, ...

How to make the union cost ~0 instead of ~17 KB (all existing patterns in this tree):
- the two HDMI back-ends' RAM code in ONE overlay window (`.dispovl`, like `.tsovl`), loaded
  at boot for the chosen output: costs max(PIO, HSTX) ≈ today;
- their .bss buffers (and the WiFi/BT .bss) moved to the heap and allocated only when that
  path is live (`tryMalloc`), so a board without a radio gets the ~9 KB back;
- PIO-USB, SOFTTV and TFT stay separate images (19 / 12.8 KB for few users).
  (2026-12-17: PIO-USB is in UVp2 16 MB, a 9 KB window that is heap on every board
  but a ZERO2 - docs/notes/ui.md, "PIO-USB (z0p2 J2)".)

Budget context: the tight cases are TS-Conf + NeoGS and Next (memory-sram-flash.md:
"COMPLETE 19 464 → 37 248" free). +17 KB of static SRAM would undo that work, so the
overlay/heap step is a prerequisite, not an optimisation.

## Flash (4 MB images)

| | flash used | free |
|---|---:|---:|
| DVp2 / PCp2 PIO / m1p2 / z0p2 | 4 145 200 | 49 KB |
| PCp2 / m2p2 HSTX | 4 137 008 | 57 KB |
| DVp2w / PCp2w (4 MB W, PSRAMROMS_ABSENT) | ~3 830 000 | ~360 KB |

Union extra (symbol level, over DVp2): HSTX +9.7 KB, TV+TFT +19.9 KB, **WiFi/BT +441 KB**,
everything +476 KB. So:
- a 4 MB image **with** WiFi cannot keep the PSRAM ROM set (GMX/ATM/TS/SAM/NeoGS) —
  exactly why the 4 MB W image is PSRAMROMS_ABSENT today;
- a 4 MB image **without** WiFi but with both HDMI back-ends fits (≈ +10 KB of 49 KB);
- a 16 MB image has room for everything.
Realistic matrix: 4 MB (all boards, no radio) + 4 MB W (Pico 2 W) + 16 MB (all boards,
radio optional). Plus TFT / SOFTTV / PIOUSB if they are kept.

## Compile-time board knowledge in the source

- **45 pin macros** from `cmake/board-pins.cmake` (+ ~25 other board defines: I2S_*_PIO,
  PCM5122_*, CODEC_*, SDCARD_SPI_BUS, SDCARD_PIO, PSRAM_SPINLOCK/ASYNC, USE_NESPAD,
  LOAD_WAV_PIO, AMP_*, KBD_ALT_*).
- Uses of the pin macros: **203** in ordinary code, **104** preprocessor lines
  (`#ifdef X_PIN`, `#if LOAD_WAV_PIO == MIDI_TX_PIN`, PSRAM_SPINLOCK 26, PSRAM_ASYNC 16).
  Top files: PinSerialData_595.c 31, pwm_audio.cpp 28, ps2.c 26, sdcard.c 22, main.cpp 20,
  OSDMain.cpp 14, st7789.c 13, MemESP.cpp 9 (LED).
- **In RAM-resident code only 4 functions**: `send_to_595` (CLK/DATA/LATCH_595),
  `pcm_call_inner` (PWM_PIN0/1), `pwm_audio_write` (I2S_*_PIO), `flash_block` (LED).
  `gpio_put(CONST)` becomes a load of a precomputed mask from a RAM struct: a few
  cycles; `send_to_595` (16-bit bit-bang per sample) should take the masks in registers.
  No pin is used inside the HDMI line ISR; PIO/HSTX pin bases are already set at runtime.
- Board-name conditionals (`#if MURM|MURM2|ZERO2|PICO_DV|PICO_PC|PICO_PC2`): **44 lines**.
  Feature ones that would become runtime checks: PICOSPECCY_WIFI 87, HDMI_HSTX/VGA_HSTX 99
  (VGA_HDMI 106 stays: it is the display family), TFT/TV/SOFTTV 27, ZERO2_PIO_USB 15,
  PCM5122/CODEC 7. Heaviest files: UiTree.cpp 37, Video.cpp 31, video_mode_table.h 26,
  main.cpp 22, OSDMain.cpp 20, hdmi.c 17, UiStage.cpp 16, vga.c 16, ESPectrum.cpp 16.
- SDK level is already runtime-ready: an RP2350B build (`PICO_RP2350A 0`) runs on an A
  chip with the package checked at runtime (`ChipPackage.h`, the Pico 2 W image does it
  today); `CYW43_PIN_WL_DYNAMIC` has a path in `cyw43_bus_pio_spi_speccy.c`; butter PSRAM
  CS1 is autodetected (`butter_psram_autodetect`).
- PICO_PC2's HDMI lane order (clock at base+2) is a compile-time table in `hdmi_word.h`;
  HSTX takes the map in registers, so it becomes a per-board table.

## Board identification (proposal)

1. Board block stamped into the image at release (one build → N UF2 that differ in one
   flash sector); also writable from the menu / by a 4 KB "board" UF2.
2. Else the choice saved in that sector by an earlier boot.
3. Else autodetect, passive first: chip package (A: MURM1/MURM2/PICO_PC/PICO_DV;
   B: ZERO2/PICO_PC2/Pico Plus 2 W/*_WS) → CYW43 probe (36–39, then 23/24/25/29) →
   butter PSRAM CS1 (GP0/8/47) → SD CMD0 on the remaining candidate pin sets, which are
   disjoint (MISO/SCK/MOSI/CS): MURM1 4/2/3/5, MURM2 4/6/7/5, PICO_PC 4/6/7/22,
   PICO_DV 19/5/18/22, ZERO2 40/30/31/43, PICO_PC2 24/10/11/9. Never drive a pin that is
   an output on a still-possible candidate. Result saved to the sector.

## Step 1 done: `g_board` (2026-12-12, NOT hw-tested)

`src/drivers/board/BoardDesc.h` / `BoardDesc.c`: `board_desc_t g_board` (53 bytes, every
pin the drivers use, 255 = none), filled from the same `-D`s as before, so each image is
the same board it was. 234 uses of 45 pin macros in 20 files now read `g_board.*`.

- **Placement**: `__scratch_x("board_desc")`, not `.data` (RAM hot paths read it; `.data`
  growth shifts `.bss`). SCRATCH_X +56 B (of the 236 / 396 B that were free).
- **Fallbacks kept**: the code that read a define sometimes supplied its own default:
  `midi_tx` 4 (Midi.cpp, used on PICO_PC2), `kbd_clock`/`kbd_data` 0/1 (ps2.h).
  Everything else undefined → 255.
- **Left compile-time on purpose** (step 2): `#if`/`#ifdef` on a pin macro (104 lines);
  `i2s_config`'s static initializer (a `g_board` initializer would become a C++ dynamic
  init and move the struct from `.data` to `.bss`); `_PIN_XSTR(MIDI_TX_PIN / LOAD_WAV_PIO)`
  in UiStage/UiTree labels; the HDMI lane-offset table (hdmi_word.h); ZiFi pair tables and
  board-name `#if`s.
- **RAM hot paths** (all stay in SRAM, 0 new `bl`/veneer calls from RAM into flash, objdump
  scan of DVp2): `send_to_595` +16 B (pins read once before the 16-bit loop; `gpio_put` is
  the GPIO-coprocessor `mcrr`, a register operand either way), `au_alarm_isr` +108 B
  (333 → 371 instructions: `pwm_set_gpio_level` now derives slice/channel at runtime),
  `lws_timer_callback` +28, `Midi::send` +24 / `busy` +28 (UART instance from the pin),
  `flash_block` +8.
- **Layout**, all 21 configs (4 MB: DVp2, DVp2w, PCp2 PIO/HSTX, PCp2w, m1p2, m1p2w, m2p2,
  m2p2w, z0p2, z0p2 PIOUSB, m1p2/m2p2 TFT + SOFTTV; 16 MB: PC2p2, DVp2, m1/m2/DV/PC p2ws):
  `.data` +184…+216 B, heap base the same (heap −184…−216 B). `.bss` shifts UP only:
  0–37 symbols / 0–328 B (M1WS: 4 / 1 308 B) move from group 0-3 into 4-7, none the other
  way (the direction memory-sram-flash.md warns about is down). Hot candidates among the
  movers: Next renderer statics `nx_mapOf/nx_segOf/...` on m2p2w/PCp2w/*ws,
  `mem_desc_t::pages/plugged_in/acc_bank` on m2p2/PCp2 HSTX.
- **Verified**: every config builds and links; `g_board` bytes in each ELF equal the
  `-D` values of that build (27–39 checked fields per board, 0 mismatches, script in the
  session); host build links and runs 8 s headless. Owed on hw: a boot per board family,
  HDMI audio `HDMIAU dur/gap`, AY-595 (TS/TSFM via 595 boards), MIDI out, PS/2, SD.

## Steps 2-4 done: the universal image v1 (2026-12-12; hw-confirmed on m1p2, m2p2, DVp2 2026-12-12, PCp2/z0p2 NOT hw-tested)

`-DUNIVERSAL=ON` (cmake/options.cmake; `build_all.sh UNIVERSAL`, not part of "all" yet)
builds `UVp2-speccy-VGA-HDMI-{4,16}MB-<ver>.uf2 (tag "uni" until 2026-12-12)`: ONE image for **MURM1, MURM2, PICO_PC,
PICO_DV and ZERO2**, PIO HDMI/VGA on all five. Out of v1, still their own images: PICO_PC2
(HSTX-mandatory lane order), the W/WS radio boards, TFT/SOFTTV, z0p2 PIOUSB, and the HSTX
back-end (m2p2/PCp2 keep their HSTX images; on the universal image they run PIO HDMI, as
they did before HSTX). The `.dispovl` step of the plan was not needed for this set: no
HSTX and no radio means no union cost (see the numbers below).

How it is built:
- **Per-board images are unchanged in behaviour.** Every site that differs per board asks
  `BOARD_IS(ZERO2)` / `g_board.flags` / `SD_PIO_ON`, which is a compile-time constant in a
  per-board image (`BOARD_ID_BUILD`, BoardDesc.h), so the dead branch folds away and the
  code is what the old `#if` gave. The universal image has `BOARD_UNIVERSAL=1` and reads
  `g_board.id`.
- **Pin macros**: in the universal image every board define is a `g_board` read
  (`src/drivers/board/BoardUniversal.h`, force-included into every C/C++ file: CMake drops
  a `-D` value with parentheses). A missed use still gets the runtime value; a pin macro in
  an `#if` expression fails to compile, which is how the remaining ones were found.
- **Board table**: `s_boards[]` in BoardDesc.c, one row per board, the plain-carrier
  values of cmake/board-pins.cmake. `tools/board_table_check.py <uni.elf> <per-board
  elfs...>` compares each row with the per-board image's `g_board`, field by field.
- **Runtime sites** (universal only, constant in per-board images):
  - SD: hardware SPI0/SPI1 or the PIO SPI driver (PICO_DV) by `BOARD_F_SD_PIO`/`_SD_SPI1`
    (sdcard.c `SD_HAS_SPI/SD_HAS_PIO/SD_PIO_ON`);
  - MURM1's PIO SPI PSRAM: compiled in, `init_psram()` returns 0 where `psram_cs` is 255;
  - HDMI: ZERO2 = pio0 at gpio_base 16, BGR, no pair inversion, clock at base+6; the
    others pio2; PICO_PC's R/G pair swap (`hdmi_pins` is filled by `hdmi_lut_clear()`);
    VGA/HDMI autodetect rule of ZERO2/PICO_DV (vga.c, ESPectrum.cpp);
  - NES pad off on PICO_DV; PCM5122 probe and the PS/2 ALT pair on ZERO2 only; the ZERO2
    ADC DDC/CEC grounding; LED absent on ZERO2 (`board_led_put`, `BOARD_LED_OK()`);
  - ZiFi pair tables and the UART-console note per board (BoardPins.cpp);
  - WAV-in shares MIDI's pin (M1/M2/DV) — the menu note and the init_sound rule;
  - `i2s_config` pins assigned in `init_sound()` (its static initializer ran before main);
  - config dirs: the BOARD's own tag (`m2p2`, `DVp2`, ...), so the universal image and the
    per-board image share settings and profiles (FileUtils.h → `board_cfg_*()`).
- TinyUSB CDC buffers stay at MURM1's 2 KB (tusb_config.h's else arm).

Board choice (`src/drivers/board/BoardSelect.cpp`, first thing in `main()`):
1. a menu choice from the previous session (Hardware > Board; parked in uninitialised
   SRAM across the reboot, written to the board block on the next cold boot, where a flash
   write is safe: boot clock, boot2 timing, no video, core1 not started);
2. the **board block**, a whole 4 KB flash sector of the image (`.flashdata`, magic
   "PSBB"+"lock"), when it was stamped or picked in the menu: trusted, no probing;
   `tools/board_stamp.py image.uf2 MURM2 -o m2.uf2` stamps a UF2/BIN (`--show`, `auto`);
3. **autodetect** on every cold boot otherwise: SD CMD0 on each board's SD pins, the
   saved board first; a hit different from the block is written back;
4. the last autodetected board when no card answers; 5. MURM2, not saved.
A warm restart never probes or writes: it takes the block (or MURM2).

Probe safety: all candidate SD pins of all boards are parked as inputs with pull-ups
first (no card is left selected by a floating CS: the RP2350's reset pad state is a
pull-DOWN), then one set at a time is driven open-drain (low, or released to the pull-up)
at ~50 kHz, so a pin that is something else on the real carrier (PS/2, PCM5122 I2C, HDMI
lanes) is never fought. A card answers only to clocks on its own SCK while its own CS is
low; no two sets share both. ZERO2's set (GPIO 30-43) is probed on an RP2350B only.
Without an SD card and without a stamp the image boots as MURM2 (the picture may be on
the wrong pins): stamp the UF2 for such a board.

Numbers (4 MB, xPack GCC 14.2.1, MinSizeRel):
- static SRAM 171 328 B vs DVp2 170 444 (+884: SPI *and* PIO SD code, `hdmi_pins`,
  NES/PCM statics, PSRAM SPI state, config path buffers 256, `vl_board`/`s_note`); the
  board block write buffers are on the stack. SCRATCH_X 1 888 (+20). 16 MB: 171 324.
- flash 4 161 584 B, 32 KB free (DVp2: 49 KB); 4 KB of it is the board block sector.
- No new C++ constructor reads `g_board` except `ps2kbd` (pin re-set by `init_gpio` in
  main) and `i2s_config` (re-set in `init_sound`): checked by scanning `.init_array`.

Per-board images after this change, all 21 configs vs step 1: every symbol the same size
except `g_board` +2 (id, flags), normalized disassembly identical, `__bss_start__` and
`end` unmoved. `board_table_check.py` vs m1p2/m2p2/PCp2/DVp2/z0p2: 55/55 fields equal.

Owed on hardware, per board, with an unstamped image and an SD card: boot log line
`main: board <X> (autodetected)`, picture on HDMI and VGA, SD speed (PIO HS modes on DV),
PS/2, NES pad, audio (PWM/I2S/595), PSRAM (MURM1 SPI chip, butter), WAV-in, the
Hardware > Board menu (pick, reboot, "Autodetect"), and a stamped image without SD.

## Step 5: HSTX HDMI + VGA in the universal image (2026-12-12)

MURM2 and PICO_PC now run HDMI on the HSTX TMDS command expander in the universal image,
as their own images do by default; the other boards keep PIO HDMI. HDMI on HSTX:
**hw-confirmed 2026-12-12 on m2p2** (owner, debug/uni-hstx-1.1.5). VGA on HSTX (step 5b
below): NOT hw-tested (the owner has no m2p2/PCp2 VGA setup).

- **hdmi.c is compiled twice**: `hdmi.c` = the PIO copy, `hdmi_hx.c` = `#define HDMI_HSTX 2`
  + `#include "hdmi.c"`. `hdmi_uni.h` (included first by hdmi.c) suffixes every external
  name of a copy with `_P` / `_X`; `hdmi_uni.c` defines the plain names as wrappers that
  call the copy loaded (`hdmi_backend`), plus the 9 variables code outside hdmi.c reads
  (`hdmi_current_line`, `hdmi_irq_*`, `hdmi_au_skip_*`, `hdmi_vsync_line`), which must
  live outside the window. A new external name in hdmi.c = a line in hdmi_uni.h and a
  wrapper (a missing one is a duplicate-definition link error).
- **One address range per RAM part** (cmake/memory-layout.cmake, `UNIVERSAL`; ld
  `OVERLAY ... NOCROSSREFS`): `.hdmi_lut_p/_x` at ORIGIN(RAM), `.dispovl_p/_x` (time_critical
  + .data, loaded from flash) and `.dispbss_p/_x` (zeroed) between .data and the AY slot,
  `.sxovl_p/_x` (line ISR + pointers) in SCRATCH_X after `.scratch_x`. crt0 touches none
  of them; `hdmi_lut_clear()` (main, before VIDEO::Init's first palette write) loads the
  copy, and every cold wrapper loads it if nothing has yet. The HSTX copy's palette pages
  (`conv_color_b`, 4 KB) are in SCRATCH_Y as on m2p2/PCp2, loaded by crt0 (SCRATCH_Y was
  empty in the universal image).
- **Hot path**: the only call into hdmi.c from RAM code outside it is
  `hdmi_audio_write_sample` (pwm_audio's alarm ISR); its wrapper is RAM (`b.w` to the copy).
- **Outside hdmi.c**: `HDMI_HSTX_RT` (BoardDesc.h) = the live back-end, constant in a
  per-board image, `hdmi_backend_get()` in the universal one. Runtime there: the big-mode
  clock table (`Config::bigModeClockOk/bigModePrefClock`), `graphics_big_mode` /
  `graphics_630_mode`, 720x576 16:9, the HDMI snap row, the menu's divider label. The
  video mode table carries BOTH back-ends' blocks (video_modes.h numbers them: HSTX
  36..43, PIO 800x600 44..47, 60 Hz pair 48..49, 630 twins 50..58; host-checked index by
  index). Palette-slot layouts outside hdmi.c (TS256 pool, Profi pairs, ElmHgfx PAL_K,
  snapTransform) keep the PIO layout: it is valid on HSTX too, only a few slots smaller.

Numbers (4 MB): static SRAM end +188 B over v1 (both copies' windows are max(PIO, HSTX):
lut 9472/7168, code+data 3812/3848, bss 6000/3828, SCRATCH_X ISR 1832/1652); SCRATCH_Y
4096 (the HSTX pages). Flash: 8 KB free (v1: 32 KB): the HSTX copy, hdmi_hstx.c and the
union mode table.

Per-board images checked against the pre-change build (DVp2, m2p2 HSTX / ILI9341 /
SOFTTV, 4 MB): `end`, `__bss_start__`, `__flash_binary_end` unmoved; the only differences
are GCC's CSWTCH numbering and the out-of-line `Config::bigModeClockOk*` symbol name.
Host build OK. No new RAM->flash call from the display windows (veneer scan vs m2p2 HSTX
and DVp2).

Owed on hardware: m2p2/PCp2 HDMI picture + audio on the universal image, the HSTX-only
modes (720x576 16:9, 1024x768 @378, 630 MHz), PIO HDMI unchanged on DVp2/m1p2/z0p2.

## Suggested order

1. `BoardDesc g_board` in SRAM filled from today's `-D`s, macros → `g_board.x`; per-board
   images byte-for-byte equivalent in behaviour; measure `HDMIAU dur/gap` and the
   send_to_595 loop.
2. `.dispovl` for PIO-HDMI/HSTX RAM code, back-end buffers and WiFi/BT .bss to the heap.
3. Merge the four PIO VGA_HDMI boards (cheapest: pins only), then the HSTX pair, then W/WS.
4. Board block + release script; autodetect last.

### Step 5b: VGA on HSTX (2026-12-12, NOT hw-tested)

The same two boards also drive VGA through HSTX (`VGA_HSTX_RT` in BoardDesc.h =
`BOARD_IS(MURM2) || BOARD_IS(PICO_PC)`); the rest keep PIO VGA. vga_hstx.c is compiled with
`VGA_HSTX=1` in the universal image; vga.c asks the runtime `VGA_HX` (pwm_k, flags,
big-mode narrowing, template pixel clock, wide-template fallback, init: HSTX start vs PIO
program, DMA sink). The mode table's HSTX VGA timings for [1]..[7] are the macros
`VGA_HX_STD_1..7` (video_mode_table.h); per-board VGA_HSTX images use them in the table,
the universal one keeps the PIO values there and `vga_hx_patch()` (graphics.c, `vm_fill`)
copies the 9 vga_* fields from the flash copy `vga_hx_std[]` when VGA_HSTX_RT. The
[17]..[24] and 630-twin VGA blocks are compiled in for `VGA_HSTX || BOARD_UNIVERSAL`
(only VGA on HSTX reads them). Config (`vga_pwm` default, big VGA modes, baseVideoMode),
Video.cpp (`VGA_HSTX_TWINS`, grid snap, useFast backstop), UiTree/UiStage (fast/big rows,
divider K%d, 90/75 gate) ask VGA_HSTX_RT.

Numbers: SRAM `end` +4 B over step 5, flash end unchanged (0x103fe030, ~8 KB free).
dma_handler_VGA / vga_lpal_row call only RAM. Per-board images (DVp2, m2p2 HSTX
(= VGA_HSTX) / ILI9341 / SOFTTV) are code-identical to the pre-step-5 build (normalized
disassembly: only the `Config::bigModeClockOk*` rename). Host build OK.

The "Board" menu row moved from Devices (kHardware) to Options (kOptions), first row.
Hardware Info (Alt+F1) "Firmware" line: `<board tag> UVp2 / HDMI|VGA (PIO|HSTX) [v...]`,
e.g. `m2p2 UVp2 / HDMI (HSTX)` (hw-ok m2p2 2026-12-12); `?` when no board is detected.

## Step 6: UVp2w, the universal image for the stock W module (2026-12-12, NOT hw-tested)

Image tag rename the same day: the universal image is `UVp2-speccy-*` (was `uni-speccy`),
the W one `UVp2w-speccy-*` (`build_all.sh UNIVERSAL_W`, `-DUNIVERSAL_W=ON`, which sets
UNIVERSAL + PICOSPECCY_WIFI). Owner's choice (2026-12-12): W stays a separate universal
image instead of squeezing the radio (+441 KB) into the 4 MB UVp2, which has ~8 KB left.

- **Boards**: MURM1, MURM2, PICO_PC, PICO_DV with a Raspberry Pi Pico 2 W (4 MB image) or a
  Pimoroni Pico Plus 2 W (16 MB image), i.e. the stock W layout, radio on GP23/24/25/29.
  ZERO2 takes no module and is not in the table (menu row hidden). The Waveshare
  RP2350B-Plus-W (`*_WS`) joined the same day, see "Step 6b".
- **What differs from UVp2** (`BOARD_UNIVERSAL_W`): board rows with `led` and `clk_ay2`
  = none (`W_LED`/`W_AY2` in BoardDesc.c, = W_LED_PIN / W_AY_CLK2), `PICO_DEFAULT_LED_PIN=255`
  (the LED is the radio's WL_GPIO0, as on *p2w), config dir tags `m1p2w/m2p2w/PCp2w/DVp2w`
  (settings shared with the per-board W images), MURM2's ZiFi list without {22,23}
  (GP23 = WL_REG_ON, as MURM2_W). Board header `picospeccy_rp2350_w`; the 4 MB image is
  PSRAMROMS_ABSENT like the per-board 4 MB *p2w (no GMX/ATM/TS-Conf/SAM/NeoGS/player).
- Autodetect is unchanged: no SD candidate pin of the four carriers is a radio pin.

Numbers (4 MB): flash end 0x103b3000 (~300 KB free), SRAM `end` 0x2004c0d8 = UVp2 + 8.9 KB
(the WiFi/BT .bss).
Per-board 4 MB *p2w (same day): `end` 0x2004a7c8 (m2p2w HSTX) .. 0x2004bc9c (DVp2w), so
UVp2w is +1.1 KB over the largest; flash +36 KB over m1p2w. `board_table_check.py`: all
four rows equal the m1p2w/m2p2w/PCp2w/DVp2w images' g_board (55 fields). The 16 MB UVp2w
builds too (end 0x2004c0d4). UVp2 4 MB after the rename: unchanged (end 0x20049e00).

### Step 6b: the Waveshare module in UVp2w (2026-12-12; module detection hw-confirmed on m2p2ws and DVp2ws 2026-12-12, owner)

UVp2w also runs on the Waveshare RP2350B-Plus-W (radio GPIO36-39, LED GPIO23, header
GP26/27/28 = GPIO40/41/42), in both the 4 and the 16 MB image (the module is 16 MB; a 4 MB
image runs on it too).

- **Which module** (BoardSelect.cpp, before the board): bit-banged gSPI read of the
  CYW43439 test register F0:0x14 (0xFEEDBEAD, the SDK's `read_reg_u32_swap` framing),
  stock pins GP23/24/25/29 first, then GPIO36-39 (RP2350B only). The result is kept in
  the board block's `rsvd[0]` (outside `bb_check`, so the block format is unchanged);
  it is never probed again until the block goes (new UF2, menu "Autodetect"). Nothing
  answering = stock layout, not saved. Cost: ~70 ms on the first boot of a stock W,
  ~+400 ms on a Waveshare (the stock pins time out first).
- **Rows**: `s_boards_ws[]` (BoardDesc.c), the *p2ws pins; `board_table_row()` and
  `board_tag()` (dirs `m1p2ws/...`) follow `board_set_module()`. Per-board images now
  carry `BOARD_F_WS` in `g_board.flags` on the WS targets (for the table check).
- **Radio pins**: `CYW43_PIN_WL_DYNAMIC=1`; WifiNet::init hands GPIO36-39 to
  `cyw43_set_pins_wl()` on a Waveshare module. The PIO blocks already follow the pins
  at runtime (WifiNet radio base, I2S in pwm_audio/audio.c, nespad_begin), so
  I2S_PIO/NESPAD_PIO of the per-board WS images are not needed.
- **ZiFi**: MURM1/MURM2 get the *_WS pair lists on the Waveshare module.
- **Checks**: `board_table_check.py` on the UVp2w 16 MB ELF: all 8 rows (m1p2w, m2p2w,
  PCp2w, DVp2w 4 MB; m1p2ws, m2p2ws, PCp2ws, DVp2ws 16 MB) equal, 55 fields each (the tool
  now reads `s_boards_ws` too). SRAM `end` +28 B over step 6 (0x2004c0f4), flash +4 KB.
  `cyw43_get_pin_wl` (flash) is called only from flash code (WifiNet, cyw43 init/irq).
- **Override + diagnostics**: Options > Board has "Module: autodetect / Pico 2 W / Waveshare"
  (`board_choose_module`, parked across the reboot like `board_choose`); Hardware Info
  shows "W module" (which, and how: default / saved / radio probe / menu) and "Radio
  probe W/WS" (raw lo/hi reply words and the number of reads).
- **LED** (added the same day, hw-confirmed on WS 2026-12-12, owner): UVp2w is built with PICO_DEFAULT_LED_PIN=23,
  which only compiles the LED code in; every use goes through `board_led_put()` /
  `BOARD_LED_OK()` on `g_board.led`: GPIO23 on the Waveshare rows, none on the stock-W
  rows (GP23 = WL_REG_ON there), whose LED stays the radio's WL_GPIO0. The boot blink in
  main.cpp now uses `board_led_put` too. SRAM `end` +84 B.

## Step 8: PICO_PC2 (Olimex RP2350pc) in UVp2 (2026-12-12, NOT hw-tested)

UVp2 (not UVp2w: the board takes no W module) also runs on the RP2350pc. Row in
`s_boards` (BoardDesc.c) = the PC2p2 image's g_board, fallbacks included (kbd_data 1,
midi_tx 4). Runtime sites, constant in every per-board image (`BOARD_MAY(PICO_PC2)` /
`BOARD_IS(PICO_PC2)` fold to the old `#ifdef PICO_PC2`):
- HDMI: HSTX copy (hdmi_uni.c: `VGA_HSTX_RT || BOARD_IS(PICO_PC2)`), the lane map of
  hdmi.h / hdmi_word.h (data base+0, clock base+2, lanes 0/6/4, no pair inversion);
  VGA_HSTX_RT stays MURM2/PICO_PC. SELECT_VGA forced false (ESPectrum resolveVideoOutput,
  vga.c graphics_init), testPins skipped (main.cpp).
- Audio: audio.c picks the I2S program at runtime (`I2S_LRCK_LOW_RT`, `I2S_64FS_RT`:
  the LRCK-below-BCLK 64-BCLK program and clkdiv 63); pwm_audio.cpp's ES8311 power-up,
  volume and pcm_cleanup rule; BoardUniversal.h gives CODEC_I2C_SDA/SCL 32/33 and
  PICO_PC2_I2S_64FS (es8311_init.c).
- No WAV input there (load_wav 255): the Tape row is greyed, `inInit` refuses pin >= 48.
- ZiFi pairs {0,1} {38,39}, the console note, Options > Board row "Olimex RP2350pc",
  `tools/board_stamp.py ... PICO_PC2`.
- Autodetect: SD set 24/10/11/9 (CS 9, SCK 10: shared with no other set), RP2350B only,
  probed last. GPIO 9/10/11 are audio on MURM2 and display pins on MURM1/PICO_DV: driven
  open-drain at ~50 kHz before video init, as the other sets are.

Owed on hardware (RP2350pc): boot log `main: board PICO_PC2 (autodetected)`, HDMI
picture + audio, ES8311 (Audio > Driver = I2S) and PWM on the jack, USB keyboard, SD,
butter PSRAM on GP8; on the other boards: autodetect still picks the right board.

## Step 7 (analysis, 2026-12-12): TFT / SOFTTV in UVp2 with autodetect

Owner's direction: ship only UVp2 4 / 16 MB (plus UVp2w); the TFT (ILI9341, ST7789) and
SOFTTV images of MURM1/MURM2 would fold into UVp2. Room on 4 MB: drop the Scorpion
ProfROM set there (`scorpion_prof_rom`, ~225 KB; GMX keeps ProfROM 4.01), which covers
the TFT + TV code (~20 KB, see "Flash" above) with margin. `build_all.sh UNI` builds
both universal targets in every flash type (not part of "all").

Can the display be told apart at boot? (Analysis from the pin maps and drivers, NOT
measured on hardware.)

1. **TFT vs VGA/HDMI: likely yes, passively.** The TFT sits on the display header pins
   (MURM2: CS 12, RST 14, LED 15, DC 16, DATA 18, CLK 19; MURM1 the same at 6..13).
   VGA vs HDMI is already a pull-up/pull-down signature on two pins (`testPins(vga_base,
   +1)` -> `linkVGA01`, pwm_audio.cpp). A TFT module should have its own: RST usually
   has an external pull-up (reads 1 under the pull-down), the backlight LED pin drives
   a transistor base (reads 0 under the pull-up), the other inputs are high-Z and
   follow the pull. VGA is a resistor ladder on all 8 pins, HDMI its pairs. To be
   confirmed by measurement.
2. **ILI9341 vs ST7789: maybe, by experiment.** No MISO is wired (write-only SPI), so the
   ID cannot be read the usual way. ST7789's SDA is bidirectional: send RDDID (0x04),
   turn DATA into an input, clock a dummy bit + 24 bits; an ST7789 should answer
   `85 85 52`. Usual ILI9341 SPI modules read through a separate SDO (not connected),
   so silence on DATA itself points to ILI9341. In the driver the two differ only in
   the colour order (RGB/BGR) and MADCTL, so a wrong guess is cheap to override in the
   menu.
3. **SOFTTV vs VGA: no.** SOFTTV puts composite out through the same VGA resistor ladder
   on the same pins (`TV_BASE_PIN = VGA_BASE_PIN`); the board is identical, only the
   cable differs. A TV and a monitor both terminate in 75 ohm, and an empty connector
   tells nothing. SOFTTV stays a menu choice saved in the config (plus a boot hotkey
   for the case with no picture to reach the menu).

Proposed first step: a diagnostic image that prints the pull-up / pull-down reading of
all 8 header pins and the DATA-line RDDID reply, run on MURM1/MURM2 with ILI9341,
ST7789, SOFTTV, VGA, HDMI and nothing plugged; decide the detection rules from that
table before restructuring the video side (the display family becomes a boot-time
choice, like the HDMI PIO/HSTX split of step 5).
