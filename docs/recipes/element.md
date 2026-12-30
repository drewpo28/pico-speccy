# eLeMeNt ZX

Bench config: `arch=Element`, `romSet=Element`, `esxdos=3`, `esxdos_ver=1`; the machine
boots esxDOS, then 48 BASIC. Needs `pico-speccy/roms/element/{flash.bin,fram.bin}` in the
root (the card has them). The owner's software: `~/pico-speccy/E/<DIR>` (a copy of
`!SD/!4TEST/eLeMeNtZx/Demos` and `Games`), tapes in the card's root.

## Ways to start

- **A .TAP**: `tape_file=/X.TAP` + `LOAD ""` (`run.sh` default keys). HGFXHAM8.TAP,
  HAMCOLOR.TAP, HGFXCUBE.TAP, HRXCIMGS.TAP ...
- **A +3DOS `.BAS` + `.COD` / `.APP` in a folder** (most demos and games): the esxDOS
  launcher of `esxdos.md`, `'{GO TO}"/E/<DIR>":{LOAD}*"<NAME>.BAS"'`. The program finds
  its data files in the current directory, so the `GO TO` matters.
- **Without esxDOS**: convert the pair to a tape (strip the 128-byte PLUS3DOS header,
  autostart / length from header bytes 0x10..0x15, CODE address from 0x12, replace
  `EF 2A 22 name 22` with `EF 22 22`). Only for programs that load nothing else.

## Titles

| Title | Start | Needs | What to look at |
|---|---|---|---|
| WOWDEMO (`E/WOW`) | launcher, `WOWDEMO.BAS` | music: SAA on AND the Timex port off (FRAM byte #10 = 00, byte 2 bit 4 set; with Timex on port #FF never reaches the SAA and the run is silent); starts ~18 s into the demo; `PICOSPECCY_WAV` records it; asks for 28 MHz itself | HRXC video, a picture every 2 frames from frame ~1200; pictures in right colours, no single-frame flashes (count A-B-A over `f:1` shots) |
| PF2026 (`E/PF2026`) | launcher | - | did not start on the bench 2026-12-18; board only |
| HGFXHAM8.TAP | tape | - | HAM8 slide show, one palette change per slide (`PICOSPECCY_HAMLOG=1`) |
| NETHER (`NETHER.BAS`) | launcher | - | HGFX mode 4 game; board: no late frame in play |
| AWORLD | launcher | FRAM byte 0 = 08, byte #38 bit 0, `elm_aasram=true`; restore the FRAM after | access-code screen |
| LIMSHOWM | launcher | NeoGS on | pictures change, GS found |
| TETRIS, HOLYTOW2, MAGMAGIC, SLAMTRIS, HE2025 | launcher | - | reach the menu / play |
| SCION (`Games/SCION`) | launcher, `SCION.BAS`, a link to the folder in the root | - | title at frame ~1600; `Return` / `Space` from 2500 start a game: playfield scrolls, ship + enemies + HUD are sprites |
| PF2027 (`Demos/PF2027`) | launcher, `PF2027.BAS`; a link to the folder in the root | 128 free URAM pages: FRAM byte 0 = 05 (or AA-SRAM) in a PRIVATE copy of `roms/element`, else "Out of Memory"; core stamp >= 26/12/03 | from frame ~1200 a HAM8 picture grows from the top (sky, then the logo), ~1.4 pixels a frame; six sprite digits at the bottom centre count down from 103680 |
| WOLF2026 (`Games/WOLF2026`) | launcher, `WOLF.BAS`; a link to the folder in the root (`GO TO "/!4TEST/..."` answers Invalid PATH) | owner's FRAM as is; ~45 emulated FPS headless, so the title is at frame ~2500, menu ~3000: `Return` at 3000 / 3300 / 3600 = New Game, episode, difficulty | test screen, menu, the level (3D view moves on Q / O); sprites (digits, weapon) are not drawn yet; frame numbers drift between runs |

The 46-entry sweep and its results: `docs/notes/other-machines.md`, "Demos + Games sweep".

## The FRAM decides the devices

`[ELM] boot settings from FRAM: e_002=.. e_010=..` in the log is what the machine really
runs with (SAA, Timex, GS, TSFM), not `storage.nvs`. To change it for a run, copy
`pico-speccy/roms/element/` into the private root (mkroot.sh links the folder: replace the
link with a copy first, the original is the owner's card) and patch `fram.bin`. The link is
`<root>/pico-speccy/roms`, one level ABOVE `element`: a patch written through it lands in the owner's
`fram.bin` (it happened 2026-12-30). Check with `ls -la` that `roms/element` is a real directory before writing.

## Meters

- `PICOSPECCY_FDDUMP=<file>` the Z80's 64K at the first zero-length 24-bit FastDMA; `PICOSPECCY_ELM_STRIDECHK=1` checks the strided FastDMA path against the per-byte one (`[STRIDECHK]`); `PICOSPECCY_SPRDUMP=<frame>`
  the sprite registers and table; `PICOSPECCY_SPRLOG=<n>` the first n writes into the sprite table window with PC (`[SPRW]`). `PICOSPECCY_SPRDUMP` also prints the per-line
  table counters (frames with versions, events, overflows) and the window reads / rebuilds.
  `PICOSPECCY_ELM_DISPMODE=<3-9>`: any HGFX program shown through another display mode (DISPLAY_MODE h20 without
  the program setting it). `PICOSPECCY_HAMLOG=1`: every HAM palette pass, and `picture stands ... passes skipped`.
  Beam-synchronised sprite test from BASIC: POKE a loop `HALT / LD (sdt+4),y1 / wait g_zxi_01E >= line / LD (sdt+4),y2 / JR`
  (ports #7C3B select, #7D3B data) and `RANDOMIZE USR` it.
- eINT: `PICOSPECCY_SPRDUMP=<frame>` also prints `[EINT]` (table, line T, raised / taken per source and slot),
  `PICOSPECCY_EINTLOG=1` the register page writes. Test = a code tape (BASIC `CLEAR 39999: LOAD ""CODE: RANDOMIZE USR 40000`):
  `g_zxi_050 = 01`, `g_zxi_051 = <page>`, table + definitions by LDIR, `IM 2` handlers on #FF / #FD / #FB / #F9 that set the border.
- F11 from a program: `<frame>:F11` in `PICOSPECCY_KEYS`, then the LOAD keys again 900 frames later (the launcher tape rewinds).
  Two host instances on one root at a time crash (the folder card): wait for the first.
- `PICOSPECCY_ELMLOG=1` every eLeMeNt port write (it also shifts the timing: WOLF2026's title lost its sides only with it); `PICOSPECCY_ELM_CHECK=1` byte runs
  against the per-byte engine (`[ELMCHK]`); `PICOSPECCY_ELMPAL=1` slot counts.
- HAM: `PICOSPECCY_HAMLOG=1`, `PICOSPECCY_HAMDUMP=<dir>`, `PICOSPECCY_HAM_K=<n>`,
  `tools/ham_quant_model.py`.
- A/B switches: `PICOSPECCY_ELM_NOLOW=1`, `PICOSPECCY_ELM_NOCOW=1`.
- On the board the per-second lines are `[NEG3]` (averages) and `[NEG2]` (late frames
  and the worst one): see `board-profiling.md`.
