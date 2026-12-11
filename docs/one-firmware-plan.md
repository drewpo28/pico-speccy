# One firmware for all boards — inventory (2026-12-11, NOT hw-tested)

Question: can the per-board image matrix (14 targets x 4/16 MB x display/PIOUSB/HSTX
variants) collapse into a few images that pick the board at runtime? This file is the
inventory: what is compile-time per board today, and what the merge costs in SRAM/flash.
Nothing here is implemented.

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

## Suggested order

1. `BoardDesc g_board` in SRAM filled from today's `-D`s, macros → `g_board.x`; per-board
   images byte-for-byte equivalent in behaviour; measure `HDMIAU dur/gap` and the
   send_to_595 loop.
2. `.dispovl` for PIO-HDMI/HSTX RAM code, back-end buffers and WiFi/BT .bss to the heap.
3. Merge the four PIO VGA_HDMI boards (cheapest: pins only), then the HSTX pair, then W/WS.
4. Board block + release script; autodetect last.
