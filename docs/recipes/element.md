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

The 46-entry sweep and its results: `docs/notes/other-machines.md`, "Demos + Games sweep".

## The FRAM decides the devices

`[ELM] boot settings from FRAM: e_002=.. e_010=..` in the log is what the machine really
runs with (SAA, Timex, GS, TSFM), not `storage.nvs`. To change it for a run, copy
`pico-speccy/roms/element/` into the private root (mkroot.sh links the folder: replace the
link with a copy first, the original is the owner's card) and patch `fram.bin`.

## Meters

- `PICOSPECCY_ELMLOG=1` every eLeMeNt port write; `PICOSPECCY_ELM_CHECK=1` byte runs
  against the per-byte engine (`[ELMCHK]`); `PICOSPECCY_ELMPAL=1` slot counts.
- HAM: `PICOSPECCY_HAMLOG=1`, `PICOSPECCY_HAMDUMP=<dir>`, `PICOSPECCY_HAM_K=<n>`,
  `tools/ham_quant_model.py`.
- A/B switches: `PICOSPECCY_ELM_NOLOW=1`, `PICOSPECCY_ELM_NOCOW=1`.
- On the board the per-second lines are `[NEG3]` (averages) and `[NEG2]` (late frames
  and the worst one): see `board-profiling.md`.
