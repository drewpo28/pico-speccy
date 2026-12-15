# Snapshots that carry their machine: one `.pss` file — plan

**Status (2026-10-04): phase 1 implemented; hw 2026-10-04, owner: "работает" (not itemised)** — `src/speccy/core/Pss.{h,cpp}`,
the CFG plumbing in `Config` (`saveKeysTo`, `snapKeyClass`, `snapMergeForReboot`), the
slot primitives in `src/ui/OSDMain.cpp`. See "Phase 1 as built" at the end for where
the code differs from the plan below.

A snapshot today is `.sna` + a four-line `.esp` sidecar (arch, romset, slot name,
and `1FFD=` for the +3 only — `persistSaveNamed`, src/ui/OSDMain.cpp). Everything
else the guest ran on (GS/NeoGS and its RAM, TSFM, AY, Timex, disks, Murmuzavr, ...)
is not recorded, and SNA cannot hold large parts of the machine state at all.

Goal: **a snapshot is ONE `.pss` file (pico-speccy snapshot) holding the whole
machine state plus every setting needed to restart it, on every machine; it can be
exported to `.sna` / `.z80` / `.szx` wherever those formats can express the machine.**

## Owner decisions

1. (2026-09-29) **Mounted media ARE part of a snapshot**: TR-DOS/+3/MB-02 disks,
   tape, IDE/HDD images, DCK / ALF cartridges — as in config profiles.
2. (2026-10-01, supersedes `.sna`+`.pss` and `.szx`+`.pss`) **One file, our own
   format `.pss`.** Settings and state are inside it.
3. (2026-10-01) **Export `.pss` → `.sna` / `.z80` / `.szx` where possible** (table below).
4. (2026-09-29) **A NeoGS image the target cannot hold** (4 MB card where only 2 MB
   is allowed): the card state is dropped and the card is **reset**
   (`GS::ngsReset()`, the F11 path); the rest loads.
5. (2026-10-01) **Joystick settings are leaving `storage.nvs`**: they will live in
   their own file(s) like `wifi.cfg`, with profiles (a mapping per game). A snapshot
   must not bake today's `joystick`/`joydef00..13` keys in as ordinary settings —
   see "Joystick" below.

## Facts on main the design rests on

- `Config::save(path, name)` (src/app/Config.cpp) writes a full NvsWriter dump to any
  file; `ram=` is the next-boot snapshot baton; `Config::requestMachine` reboots on a
  memory re-layout and resumes through `ram_file`.
- **Still-open bug, fix first:** `writeMemPage()` (src/speccy/core/Snapshot.cpp:289)
  does `page & 0x07` — P512/P1024 SNA saves write pages 0-7 again in place of 8+.
- SNA has no room for: Scorpion/KAY pages 8+ / `#1FFD` / GMX latches, Profi
  `#DFFD` + DS80, ATM-Turbo memory manager (LoadSnapshot already refuses an ATM
  force and runs a 128K SNA on Pentagon), Timex SCLD / `#F4`, TS-Conf, Murmuzavr,
  GS/NeoGS, AY registers, IFF1 / HALT / WZ / frame T-state; the 48K SNA pushes PC
  onto the guest stack.
- `powerOnDramFill(p, page)` (src/app/ESPectrum.cpp) is deterministic per page —
  the basis of the sparse page encoding.

## The `.pss` container

Block structure borrowed from SZX (Spectaculator ZX-State 1.5; layouts verified
against libspectrum `szx.c` and, for GS, the spec pages the owner supplied): every
block is `id[4]` + `size u32 LE` + data, and **unknown ids are skipped**, so the
format extends without breaking old files. Where SZX already defines a block we
use its **exact byte layout under the same id** — that is what makes `.pss` → `.szx`
a byte copy later, and it gives the `.sna`/`.z80` exporters one well-known source.

```
"PSS1"  ver_major u8  ver_minor u8  arch u8  romset u8   (8-byte header)
blocks...
```

`arch` / `romset` in the header are only a quick filter for the browser and the
converters; the on-disk strings in `CFG ` are authoritative (enum values may be
renumbered, the spellings may not).

### Blocks

| id | origin | contents |
|---|---|---|
| `CFG ` | ours | text, NvsWriter `key=value` lines: `pss_ver`, `slot_name`, `creator`, then the full `Config::save()` dump (see "Settings") |
| `JOY ` | ours | text: the joystick profile (see "Joystick") |
| `Z80R` | SZX | AF BC DE HL, AF' BC' DE' HL', IX IY SP PC, I R IFF1 IFF2 IM, `tstates u32`, remaining-INT byte, flags (1 EI last, 2 HALTED, 4 F set), MEMPTR |
| `SPCR` | SZX | border, 7FFD, 1FFD (+3 / Scorpion / P1024 EFF7 per libspectrum), last FE, 4 reserved |
| `RAMP` | SZX | `flags u16` (1 = zlib), `page u8`, 16 KB — pages 0..255 |
| `AY\0\0` | SZX | flags (1 Fuller, 2 128-AY on 48K), selected reg, 16 regs — AY chip 0 |
| `SCLD` | SZX | HSR, DEC (Timex) |
| `DOCK` | SZX | 8 KB DOCK/EX-ROM pages (TC2068) |
| `B128` | SZX | Beta-128: flags, drives, system reg, track, sector, data, status |
| `COVX` | SZX | Covox DAC + 3 reserved |
| `PLTT` | SZX | ULA+: flags, current reg, 64 entries, FF reg |
| `DMMC`/`DMRP`, `DIDE`/`DIRP` | SZX | DivMMC / DivIDE control + RAM pages |
| `GS\0\0` + `GSRP` | SZX | classic GS (below) |
| `PSRP` | ours | RAM page with a 16-bit index (Murmuzavr pages > 255) |
| `PSPF` | ours | uniform page `{page u16, byte}` |
| `PSAY` | ours | second AY, TurboSound latch, `ts_fm_enabled`, TSFM select |
| `PSPT` | ours | port latches SZX has no field for: DFFD (Profi), EFF7/AFF7, GMX (#00, 7AFD/7CFD/7EFD, DFFDgmx, magic shift), romInUse / romLatch / trdos / page0ram / pagingLock, Scorpion/KAY 1FFD high bits |
| `PSPR` | ours | Profi DS80 palette + colour SRAM |
| `PSAT` | ours | ATM-Turbo memory manager (page registers, `#77`/`#FDFD` state, CP/M/xBIOS mode) |
| `PSTS` | ours | TS-Conf: register file incl. `*_d`, CRAM, SFILE, INT latches + timestamps, DMA_ACT end, FMAddr, VDOS, ZX-Evo AVR cfg |
| `PSGX` | ours | what `GS` lacks for classic GS (host interface, INT phase, boot flags, real RAM size, full WZ) |
| `PSNG` + `PSNP` | ours | NeoGS card + its pages `{page u16, flags, data}` |

### Pages

- Machines with ≤ 1 MB (everything up to Pentagon 1024 / Scorpion / KAY 1024):
  EVERY page is written, so an export never meets a missing page.
- TS-Conf 4 MB, GMX 2 MB, Murmuzavr, NeoGS: **sparse** — a page equal to
  `powerOnDramFill(page)` is omitted (the loader refills it), a uniform page is one
  `PSPF`, the rest are `RAMP`/`PSRP`.
- Pages are written uncompressed (a zlib deflater does not fit — miniz's compressor
  is ~300 KB); the reader accepts zlib pages through the vendored miniz inflate, so a
  future `.szx` import costs nothing extra.

### Classic GS (`ZXSTGS` since 1.2 + `ZXSTGSRAMPAGE`)

- `GS\0\0`: `chModel` (0 GS128, 1 GS512), `chUpperPage` (32 KB page at #8000, 0 =
  ROM), `chGsChanVol[4]` (6-bit), `chGsChanOut[4]`, `chFlags` (1 EI last, 2 HALTED,
  64 custom ROM follows, 128 that ROM is zlib), GS-Z80 `AF BC DE HL AF' BC' DE' HL'
  IX IY SP PC` (words), `I R IFF1 IFF2 IM`, `dwCyclesStart`, `chHoldIntReqCycles`,
  `chBitReg` (MEMPTR high), `chRomData[]` only with flag 64. We never embed the ROM.
- `GSRP`: `wFlags` (1 zlib), `chPageNo` (0-3 GS128, 0-14 GS512), 32 KB.
- Mapping: `GS::reg_page` → `chUpperPage`; our `s_gs_ram` offset of page p (≥ 1) is
  `(p-1)*0x8000`, so `chPageNo = p-1` — the fixed #4000-#7FFF work RAM (upper half of
  page 1) lands in `GSRP 0`. **Verify against a Spectaculator-written file.** Our
  1/2 MB classic GS writes `chModel` = 1 and keeps writing `GSRP` past 14 (≤ 62).
- NeoGS has no SZX model: `PSNG`/`PSNP` only.

## Settings (`CFG `)

Saved in full, applied by class. On load only the **machine** keys are applied:
arch/romset(s), Murmuzavr, GS mode/RAM/clock, AY48/TurboSound/TSFM/SAA/Covox/VGM
chips, Timex/ULA+, Beta + TR-DOS BIOS, esxDOS, IDE scheme + images, MB-02,
CMOS+NVRAM/SMUC, mouse, turbo, mounted media. Never applied: video mode, cpu_mhz,
UI/theme/hotkeys, network, audio driver, volume — **and the joystick keys**, which
go through `JOY ` instead. Implementation: an `F_MACHINE` flag on the `SET_*` table
in UiStage and the existing stage/commit path (AC_LIVE / AC_SUBSYS / AC_REBOOT).

## Joystick (`JOY `) — designed for the coming profile store

Today the mapping is `joystick`, `joydef00..13`, `joy2cursor`, `secondJoy`,
`CursorAsJoy` in `storage.nvs`. It is moving to its own file(s), with one profile
per game. So:

- `JOY ` carries **the profile name AND a full copy of its content**, in the same
  text format the profile file will use (until that exists: today's keys).
- On load: a profile of that name exists in the store → use it (the user's later
  edits to "their" mapping for that game win); it does not → apply the embedded copy
  **for the session only**, never written into the store silently, with an offer to
  save it as a profile. So a `.pss` copied to another card still plays with the
  right buttons.
- The `CFG ` loader must ignore joystick keys from day one, so a `.pss` written now
  stays correct after the move. Nothing about the profile store itself is decided
  here.

## Load order

1. Read header + `CFG `, select the machine keys.
2. Anything reboot-class differs (`wantedPages`, TS-Conf overlay window, GS RAM, the
   Profi boundary) → write them into `storage.nvs` with `ram=<file>.pss`, reboot;
   `LoadSnapshot` learns `.pss`, so the baton resumes the whole thing.
3. Otherwise apply live/subsys keys through the commit path; then `JOY `.
4. State blocks: `SPCR`/`PSPT`/`PSAT` → pages (`RAMP`/`PSRP`/`PSPF`, omitted = power-on
   pattern) → `PSTS` / `GS`+`GSRP`+`PSGX` / `PSNG`+`PSNP` → `AY`/`PSAY`/`COVX`/`PLTT`/
   `B128`/`SCLD`/`DOCK` → `Z80R` last.
5. NeoGS card that does not fit → skip `PSNG`/`PSNP`, `GS::ngsReset()`, notify.

## Save consistency

- At the frame boundary (EndFrame); TS-Conf DMA has already moved its data, only the
  DMA_ACT window remains and `PSTS` records it.
- Drain the core1 line-render queue; take the GS pump lock.
- SPI PSRAM (MURM1) pages through the accessor, not a pointer.
- 4-8 KB SRAM bounce via `Buffer::palloc`; progress via `progressDialog`.
- Worst case TS-Conf 4 MB + NeoGS 2 MB ≈ 6 MB raw, Murmuzavr up to 32 MB — the
  sparse encoding keeps a real title to hundreds of KB; SD throughput to be measured.

## Export: `.pss` → `.sna` / `.z80` / `.szx`

One reader, three writers. **The export is best-effort and says what it dropped**
(GS/NeoGS, TSFM, mounted media, settings never go into these formats) — a list in
the result dialog, not silence.

| machine | `.sna` | `.z80` (v3) | `.szx` (1.5) | notes |
|---|---|---|---|---|
| 48K, 48K variants, Byte, Didaktik | 48K SNA | mch 0 | id 1 | SNA: PC pushed onto the stack (format rule) |
| 128K, +2, Pentagon 128 | 128K SNA | mch 4 / 12 (+2) / 9 (Pentagon) | id 2 / 3 / 7 | |
| +3 | no (no 1FFD field) | mch 7 + header[86] 1FFD | id 5 | |
| +3e, +3div | no | mch 7 (IDE lost) | id 6 (+3e; +3div's divIDE as `DIDE`) | |
| Pentagon 512 / 1024 | our extended SNA (32/64 pages, after the `writeMemPage` fix) | no | id 13 / 14, all pages | best target for these |
| Scorpion 256 (Yellow/Green), KAY256 | no (pages 8-15) | mch 10 + 1FFD | id 10 | |
| Scorpion 1024 / GMX / ProfROM, KAY 1024 | no | no (more than 256 KB) | no (SZX Scorpion = 256 KB) | |
| TC2048 / TC2068 | 48K SNA (SCLD lost) | mch 14 / 15, bytes 35/36 SCLD | id 8 / 9 + `SCLD` (+ `DOCK`) | |
| Profi, Karabas, ATM-Turbo, TS-Conf, ALF, Murmuzavr | **no** | **no** | **no** | no format expresses them |

- **`.szx` keeps the most**: the SZX-identical blocks are copied byte for byte
  (`Z80R` with HALT / EI-last / MEMPTR / T-state, `SPCR`, `RAMP`, `AY`, `SCLD`, `DOCK`,
  `B128`, `COVX`, `PLTT`, `DMMC`/`DIDE`, and classic GS as `GS`+`GSRP`), plus a
  `CRTR` block; our own blocks are dropped (NeoGS, TSFM's 2nd AY, settings). Pages
  are written uncompressed (flag 0), which every SZX reader accepts.

### Where conversion lives (owner, 2026-10-01, corrected 2026-10-03)

Conversion works on SAVED snapshots only — there is no "export the running machine"
row (save to a slot first, then convert it). Two entries, one code path:

- **Quick slots** (Snapshots → Quick slots, the K_PICK list): an `F5 Convert` verb
  on the slot under the cursor — "Convert to sna/z80/szx". Empty slot → toast, no
  action. A legacy `.sna`+`.esp` slot: `.sna` is offered as a plain copy (the file
  already is one); `.z80`/`.szx` need the slot re-saved as `.pss` first (toast says
  so). The footer line that names Enter's verb gains `F5 Convert`.
- **F5 browser** on any `.pss` file: the same verb, for snapshots outside the slot
  directory.
- **Flow** (both entries): format picker listing ONLY the formats the table
  allows for that snapshot's machine (`.szx` first — it keeps the most; a machine
  with none gets a toast " No export format for <machine> " and stops) → **folder
  picker = the Web Archives one** (`rfd_choose_folder`, OSDFile.cpp — today a
  `static` helper; it becomes `OSD::chooseFolder(start)` so the Snapshots code can
  reach it, Web Archives keeps calling it) → file name = the slot name (or the
  `.pss` base name) sanitised to 8.3-safe ASCII, `inlineTextEdit` to change it,
  overwrite asks → result dialog with what was dropped.
- **Remembered folder**: its own key, `Config::snap_export_dir` (storage.nvs
  `snap_exp`, default `SPEC_DIR_ROOT "/snapshots"`), updated after a successful
  export — NOT `net_dl_dir`: downloads and exports are different habits, and sharing
  one key would make each move the other. A stale path (stick gone) falls back to
  `/`, exactly as `rfd_start_dir` already does.
- Nothing here needs the emulator running: conversion reads a `.pss` from the card and
  writes another file; the machine is untouched (the menu is open, so it is paused).
  Peak RAM = one 16 KB page buffer + the `.z80` RLE output buffer (Buffer::palloc,
  PSRAM-first), freed on exit.
- Host tool `tools/pss_export.py` (same tables) doubles as the format's test oracle.
- A `.z80` writer does not exist yet (only the loader) — it is new code, v3 header,
  uncompressed or `ED ED` RLE pages. The `.szx` writer is mostly a filter over the
  `.pss` block stream (new header + `CRTR`, then copy the SZX ids).

## Compatibility

- Old slots (`.sna` + `.esp`) keep loading; `.sna`/`.z80`/`.p`/`.spg` load as now.
- Slots write `.pss` only; the slot list reads the name from `CFG `.

## Phases

1. Fix `writeMemPage`; `.pss` reader/writer with `CFG`/`JOY`/`Z80R`/`SPCR`/`RAMP`/`AY`/
   `SCLD`/`PLTT`/`COVX`/`B128` + `PSPT`/`PSAY`; reboot baton; slots switched to
   `.pss`; F2/browser load `.pss`. Covers 48K/128K/+2/+3/+3e/+3div, Pentagons, Byte,
   Timex, Didaktik.
2. Convert `.pss` → `.sna` / `.z80` / `.szx`: `F5 Convert` on Quick slots and on a
   `.pss` in the F5 browser, format picker + Web-Archives folder chooser
   (`OSD::chooseFolder`, `Config::snap_export_dir`); `tools/pss_export.py`.
3. Scorpion family (256/1024/GMX/ProfROM/KAY), Profi (`PSPR`), ATM (`PSAT`),
   Murmuzavr (`PSRP`), `DOCK`, DivMMC.
4. TS-Conf (`PSTS`).
5. GS / NeoGS (`PSGS` + `PSGP`/`PSGF` — our blocks, see "Phase 5 as built").
6. `JOY ` against the profile store: store wins, a missing named profile is offered for
   saving (see "Phase 6").
7. Optional: tape position, WD1793 / uPD765 registers; `.szx` IMPORT (zlib pages via miniz).
   FM chip state stays out of snapshots (existing policy). **Dropped (owner, 2026-10-04:
   not worth it)** — the snapshot work ends with phase 6 + the F1 info.

## Test plan

- Host: container round-trip, sparse page encoder vs a plain reference, unknown-block
  skip, truncated file; `pss_export.py` output (`.sna`/`.z80`/`.szx`) re-read by
  libspectrum (`snapshot.c` built on host) for the standard machines.
- Hardware: slot save/load per machine family incl. a cross-config load that must
  reboot; TS-Conf mid-game; NPL/ZP4 playing on NeoGS; a 4 MB-card slot loaded on
  TS-Conf (reset path); export of a 128K, a +3 and a Pentagon 1024 slot (`.szx`) opened in Fuse;
  save time at the 6 MB worst case.

## Phase 1 as built (2026-10-04)

- **Machines**: `Pss::supported()` = arch 48K / 128K / Pentagon / P512 / P1024 with
  `MEM_PG_CNT <= 64` (no Murmuzavr). Covers Byte, Didaktik, TC2048/2068, +2/+3/+3e/+3div.
  Everything else keeps writing `persistN.sna` + `.esp` exactly as before; a slot holds
  one kind or the other (each writer deletes the other kind). Loading a `.pss` for a
  machine phase 1 does not cover is refused with a message.
- **Slot file**: `/pico-speccy/snapshots/persistN.pss`, written to `.tmp` and renamed.
- **NAME block** (deviation): the slot name is NOT a CFG line but a fixed 64-byte `NAME`
  block, always first, so the slot list reads it from the head of the file and a rename
  overwrites it in place.
- **Blocks written**: NAME, CFG, JOY, Z80R, SPCR, PSPT, AY, PSAY (TurboSound only),
  SCLD (Timex / Timex video), PLTT (ULA+ on), COVX (Covox on), RAMP (every page:
  3 on 48K, 8 / 32 / 64), PSCH (P512/P1024 hidden cache pages). **B128 is not
  written yet** (WD1793 registers are phase 7); the Beta "TR-DOS paged" state is in PSPT.
- **PSPT v1**: ver, bankLatch u32, videoLatch, romLatch, pagingLock, romInUse,
  page0ram, newSRAM, notMore128, trdos, 1FFD, EFF7, AFF7, timex FF, HSR, multiplicator.
- **Settings apply by class** (`Config::snapKeyClass`), no menu staging:
  1 machine (arch, romSet + the 48/128/Pentagon family romsets) → `requestMachine`
  live, as the SNA path; 2 boot-only hardware (AY48, SAA, ayConfig, TurboSound/TSFM,
  Covox, Soundrive, Issue2, Timex video, ULA+, Beta + TR-DOS BIOS, 16col, esxDOS +
  images, MB-02 + disks, Z-Controller, Byte COBMECT, ALU timing, CMOS, IDE scheme +
  images + CHS, DCK/ALF carts) → if ANY differs, `snapMergeForReboot` writes
  storage.nvs (live state from `save()`, those lines merged, `ram=<file>.pss`) and the
  board reboots; `setup()` loads the file again with `Pss::bootResume` set, which
  never reboots a second time; 3 media mounted live (Beta drives A-D, +3 drives,
  tape) — eject + mount when the path differs, a missing file leaves the drive empty.
  Not applied in phase 1: turbo, Murmuzavr, GS (phase 5).
- **JOY**: one `JoyProfiles` line; name `*` = the live pad was not a saved profile.
  A named profile present in `joystick.cfg` wins over the embedded copy; otherwise
  the copy becomes the live pad (`joy_profile` = "").
- `writeMemPage()` no longer masks the page with `& 7`.
- **Hw 2026-10-04, owner: "работает"** — not itemised, so the list below is what a
  full pass still has to cover: slot save/load on 48K, 128K, +3 (special paging), Pentagon 1024
  (EFF7, hidden RAM, a page above 31), TC2068 (SCLD); a load that has to reboot
  (e.g. AY48 differs); Beta disk swap on load; F5 open of a `.pss`; an old `.sna` slot
  still loading; rename / delete of a `.pss` slot.

## Phase 2 as built (2026-10-04, NOT hw-tested)

- `src/speccy/core/PssExport.cpp` (`Pss::exportFormats`, `Pss::exportTo`, `Pss::copyFile`),
  block I/O shared with Pss.cpp through `PssIo.h`. One pass over the source collects the
  small blocks and the file offset of every page; pages are streamed through 1 KB.
- **Formats per machine** as in the table above, phase-1 machines only: 48K family and
  Timex `.szx/.z80/.sna`; 128K/+2/Pentagon 128 all three; +3/+3e/+3div `.szx/.z80`;
  P512/P1024 `.szx/.sna`.
- **.szx** 1.4: CRTR, Z80R and RAMP copied, SPCR rebuilt (7FFD with the Pentagon
  page bits, 1FFD = +3 #1FFD or P1024 #EFF7), AY (flag 128AY for an AY on a 48K) only
  when the machine has one, SCLD, PLTT, COVX.
- **.z80** v3 with the 55-byte header, uncompressed pages; machine 0 / 14 / 15 / 4 / 12 /
  7 / 9; byte 86 = #1FFD; the T-state counter in libspectrum's quarter-frame encoding.
- **.sna**: 48K with PC pushed onto the stack inside the image; 128K; and the extended
  Pentagon SNA. The extended form is now DEFINED (and `FileSNA` save/load follow it):
  the third 16 KB block is bank (#7FFD & 7) like a 128K SNA, the page bits above 7 go
  into the stored #7FFD — D6 = +8, D7 = +16, on a 1024 D5 = +32 (lock off). The old
  writer stored the raw bankLatch (garbage port byte for pages > 7) and the loader read
  as many pages as the RUNNING machine has, not as the file holds.
- **UI**: `F5 Convert` on Quick slots (`persist_key` 5; the footer names it) and on a
  `.pss` in the F5 browser. Flow `nm::convertSnapshot`: format list (`.szx` first) →
  `OSD::chooseFolder` (the Web Archives picker, now public; a no-network build returns
  the start folder) → name (ASCII, max 32) → overwrite question → result box listing
  what was not carried. A legacy `.sna` slot offers `.sna (copy)` only.
  `Config::snap_export_dir` (storage.nvs `snap_exp`, default `/pico-speccy/snapshots`).
- **Host test**: `tools/pss_export_test.cpp` (recipe in its header; FatFs stand-in in
  `tools/pss_host/`) converts 12 synthetic machines and checks sizes, headers, the pushed
  PC and the extended-SNA page bits; `tools/pss_export.py --check` is the independent
  second implementation and compares byte for byte (29 conversions). Mutations of the
  page bits, the pushed-PC byte order, the 48K .z80 block ids and the SNA page skip each
  fail it. Not checked against libspectrum/Fuse yet.
- **Hw check owed**: F5 Convert on a 48K, a 128K, a +3 and a Pentagon 1024 slot, each
  format; the result opened in Fuse/another emulator AND loaded back here (F5); the
  folder picker incl. USB; overwrite; F5 on a `.pss` in the browser; an old `.sna` slot.

## Asking before applying settings (owner, 2026-10-04, NOT hw-tested)

- A load of a `.pss` whose class-2 keys (boot-only hardware) or class-4 keys (applied
  only on request — today `audio_driver`, i.e. HDMI audio) differ from the live config
  asks first: `OSD::msgDialog("Snapshot settings differ", "Apply <keys>?")`, Yes by
  default (msgDialog gained a `defYes` parameter).
  Yes = merge them into storage.nvs and reboot as before; No = drop those lines and
  load the state on the current settings (the machine — arch/romset — and the media
  still follow the snapshot); Esc = do not load.
- Never asked on the boot resume (`Pss::bootResume`): the answer was given before the
  reboot. `Config::snapDiffKeys` lists the differing keys (it runs `save()` first, like
  the merge).
- Extending the on-request group is one entry in `kSnapAskKeys` (Config.cpp). A live
  key there (volume, say) would also need applying without a reboot — the merge only
  reboots, it does not apply live values.

- **Rev. same day (owner): class 4 is every BOARD setting, not just the audio driver**
  — overclock (`cpu_mhz`, `vreq_voltage`, flash / PSRAM / TFT clocks), video output
  (`video_driver`, `hdmi_vmode`, `vga_vmode`, V-Sync, HDMI clock drive, VGA PWM and its
  phase), audio output (`audio_driver`, boost, volume), `psram_enabled`, the TFT panel.
  This replaces the plan's "never applied: video mode, cpu_mhz, audio driver, volume"
  rule: they are applied when the user answers Yes. Live ones among them are applied by
  the same reboot. The question lists the menu's names (`Config::snapKeyLabel`), one per
  line, up to six. UI, network, theme and the joystick keys are still never applied.
- **The question is the fullscreen UI's box** (owner): `OSD::msgDialog` now draws
  through `nm::uiAskAnywhere` (Yes/No/Esc, saves and restores what it covers, works with
  or without a menu session around it) whenever `nm::available()`; the classic chrome is
  only the fallback for a layout that does not fit. Every `msgDialog` caller changed look
  with it (factory reset, SD config offer, network host key / delete / forget, DLS install).

## Phase 3, part 1: the Scorpion family (2026-10-04; hw 2026-10-04, owner: "работает", not itemised)

- `Pss::supported()` covers `A_SCORP`: ZS-256 Yellow/Green, ZS-1024, ProfROM, GMX,
  ScorpEvo, KAY-256/1024/2010, Phoenix. Slots on these machines now write `.pss`.
- Pages: `Scorpion::ramPages()` = 16 (ZS-256, KAY-256), 64 (ZS-1024, ProfROM, ScorpEvo,
  KAY-1024/2010), 128 (GMX, Phoenix), capped by `MEM_PG_CNT`.
- **Sparse pages** (machines over 64 pages, i.e. GMX and Phoenix): a page that still holds
  the DRAM power-on pattern (`ESPectrum::DramPattern`, the generator `powerOnRamFill` now
  uses) is not written; the loader refills it. New block `PSPG` = {total u16, sparse u8};
  a file without it (phase 1) must carry every page, as before. Only POINTER pages are
  tested (others are always written).
- New block `PSSC` (`Scorpion::snapSave/snapLoad`, in the machine module): KAY 7FFD D7,
  the GMX register file (#00, #78FD, #7EFD, scroll, plane, magic shift, #DFFD), SMUC SYS/FDD.
  `Scorpion::snapRemap()` rebuilds #C000 and, on GMX, the #8000 window, the 7 MHz clock
  and the 640x200 mode, then `Ports::scorpionRomUpdate()` derives the ROM bank.
- A machine `requestMachine` cannot provide on this board (GMX without QSPI PSRAM falls
  back to another romset) refuses the load with a message instead of loading the state
  into the wrong machine.
- Export: ZS-256 Yellow/Green to `.szx` (machine 10, SPCR 1FFD) and `.z80` (mode 10,
  byte 86 = #1FFD, Yellow 69888 / Green 70784 T-states per frame). Not KAY-256 (its #1FFD
  means something else) and nothing over 256 KB. Host test + oracle cover both boards.
- **Hw check owed**: slot save/load on ZS-256 (TR-DOS from the 128 menu, the service
  monitor), ZS-1024 with a page above 15 at #C000, ProfROM (plane), GMX (640x200 screen,
  7 MHz, #8000 window, a page above 63), KAY-1024, Phoenix; save time and file size on
  GMX; `.szx`/`.z80` of a ZS-256 slot in another emulator.

## Phase 3, part 2: Profi / Karabas (2026-10-04; hw 2026-10-04, owner: "работает" after the palette fix)

- `A_PROFI` (Karabas folds into it) is covered: 64 pages (1 MB; the DS80 colour memory is
  RAM pages 56/58, so it travels with them — no separate colour-SRAM block needed).
- Block `PSPR` (`Profi::snapSave/snapLoad/snapRemap`): #DFFD, #008B/#018B/#028B, the DS80
  palette (16 x RGB888) and its BX0/GX0 latches, the VV51 mouse control/INT enable.
  Remap: ROM bank from (DOS, ROM14), `Profi::writeDFFD` (windows 1-3, NOROM, SCO/SCR,
  DS80 requested for the next vblank exactly as a guest write does), clock from #028B.
- The generic `grmem` line skips Profi (DS80 shows pages 4/6), and the border now goes
  through `VIDEO::updateBorderBrd()` for every machine (DS80 / Timex hi-res encodings).
- No export (no format expresses Profi). PQ-DOS keyboard queue and serial mouse
  position are not saved.
- **Hw check owed**: Profi ROMain / PQ-DOS / CP/M slot save/load, a DS80 screen with a
  non-default palette (CP/M desktop, a DS80 game), the 7/14 MHz clock, Karabas romsets.
- **Fix (owner: "палитра DS80 не всегда восстанавливается")**: with the menu open over
  DS80, `profi_palette_live` holds the MENU's 16 colours and the guest's sit in
  `profi_palette_ui_saved` until `restoreUiDS80Palette()` copies them back. So a slot
  SAVED from the menu stored the menu's palette, and one LOADED from the menu had its
  palette overwritten by the old guest copy on the way out. `VIDEO::getGuestPalette16` /
  `setGuestPalette16` read and write whichever copy is the guest's; `profiPaletteReset`
  (a reset taken from the menu over DS80) goes through the setter too. Not from the menu
  (F2, Alt+F3/F4, boot resume) it worked, hence "не всегда".

## Phase 3, part 3: ATM-Turbo 1 / 2 / 2+ / 3 and ZX-Evo BaseConf (2026-10-04; hw 2026-10-04, owner: "работает", not itemised)

- `A_ATM` covered: pages = `MEM_PG_CNT` (1 MB on ATM 1/2/2+, 4 MB = 256 pages on ATM3 and
  the Evo, sparse over 64). `MAX_PAGES` is 256; the page list is computed (`pageCount` /
  `pageAt`) and the loaded set is a 32-byte bitmap — static arrays for it cost 1.3 KB of
  RAM on every board and were dropped.
- Block `PSAT` (`Atm::snapSave/snapLoad/snapRemap`): #7FFD, ATM1 #FE/#FB/#FDFD, the #77
  address and data, the eight page registers, ATM3/Evo #BF, shadow-port / test-boot / Beta
  flags, palette RAM (+ EXT_PAL high bytes) and whether the guest has programmed it, the
  clock; on the Evo `EvoBase::snapSave` adds #EFF7, NMI / NMI-clear / trdemu state, the FDD
  mask, the FDC SYS latch, the savelij #2F..#8F latches, the NEMO #10 triggers and the
  font-write enable. Block `PSEF` = the Evo's 2 KB font RAM.
- Remap: DOS signal = Beta | /CPM, `Atm::remap()` (the manager's single writer of the
  windows), `VIDEO::atmVideoModeChanged()` (EGA / hires / text through the pair driver at
  the next vblank), the palette re-flushed at the next EndFrame when the guest had set it.
- No export (no format expresses the ATM manager).
- **Hw check owed**: ATM2+ BIOS menu, TR-DOS and CP/M (text mode, palette), an EGA game
  (Golden Axe), ATM1 CP/M, ATM3 with a page above 63 (NedoOS), Evo ERS / EvoProfROM /
  Dune II (14 MHz, NMI-free state), save time and size at 4 MB.

## Phase 3, part 4: Murmuzavr, DivMMC (2026-10-04; hw 2026-10-04, owner: "работает", not itemised)

- **Murmuzavr**: `Pss::supported()` is now every phase-1/3 arch with no RAM-size
  condition. A Pentagon with `MEM_PG_CNT > 64` writes all its pages sparse; pages >= 256
  go into `PSRP` {flags u16, page u16, 16 KB}. `MAX_PAGES` = 2048 (32 MB), the loaded set
  is a 256-byte bitmap on the stack.
- **Sparse encoding generalised**: `pageKind()` reads each page through the new
  `mem_desc_t::read_chunk()` (SRAM, butter, SPI PSRAM or SD swap alike) and classifies it:
  power-on pattern -> omitted, one repeated byte -> `PSPF` {page u16, byte}, anything else
  -> written. The loader writes back through `mem_desc_t::write_chunk()`. The pattern
  generator moved to `src/app/DramPattern.h` (no dependencies; ESPectrum, Pss, the
  converter and its host test share it).
- `MEM_PG_CNT` is a class-2 key (asked + reboot), "Murmuzavr RAM", but only for a Pentagon
  snapshot — dropped from the applied lines of every other machine. Answering No keeps the
  current size: a #C000 page past the strip falls back to bank & 7, #AFF7 is cleared.
- **DivMMC** (esxDOS DivMMC / DivIDE): SZX `DMMC` (dwFlags 2 = paged in, chCurrentPage =
  #E3 control, 16 pages) + 16 `DMRP` {wFlags, page, 8 KB}. `DivMMC::snapBank` brings a bank
  in (swap mode) and marks it dirty on load; `snapRestore` sets CONMEM / MAPRAM / bank /
  automap and `applyMapping()` — last of the memory map, since it owns page 0 while mapped.
- Converter: PSPF and omitted pages are rebuilt (fill / pattern); pages past the target and
  PSRP report "Murmuzavr RAM"; `.szx` carries DMMC + DMRP verbatim, `.z80` / `.sna` report
  "DivMMC". Host test 38 conversions incl. a sparse Murmuzavr Pentagon and a DivMMC 128K;
  the oracle implements the pattern independently.
- **Not done**: DOCK RAM chunks (none of the known cartridges has one; the cartridge itself
  comes back through the `dckcart` key), Z-Controller / IDE register state.
- **Hw check owed**: Pentagon with Murmuzavr 4/8/32 MB (save time on an SD-swap board),
  a load answered No with a smaller MZ; esxDOS: a slot saved inside the esxDOS browser /
  NMI menu (automapped) and in BASIC, on DivMMC and DivIDE.

## Phase 4: TS-Conf (2026-10-04; hw 2026-10-04, owner: "работает", not itemised)

- `A_TSCONF` joins `archSupported`; its 256 pages (4 MB) go sparse like every machine over
  1 MB. `romSetTsconf` is an arch key, `tsconf_vdac2` a class-2 key (VDAC2 is reboot-class),
  `tsconf_clk_cap` a board key (asked).
- Blocks: `PSTS` = `TsConf::snapSave` (67 bytes, ver 1): the whole register file incl. the
  `*_d` shadows, GYOffs write line, DMA registers, then the VDOS signal, drive_sel, the
  FMAddr byte latch, the FRAME ack / LINE / DMA latches, DMA_ACT + flat, the next LINE
  start and the DMA end T (in the saved session's scaled units) and the multiplicator.
  `PSTC` = CRAM (512 B), `PSTF` = SFILE (512 B), both raw little-endian words.
- `TsConf::snapLoad` parses and rebuilds in one call (no static stash — RAM stays at the
  baseline): multiplicator set directly (no guest-clock banner, keeps a hotkey override),
  `setBanks` (window 0 incl. VDOS page #FF), `frameIntRecalc` then the saved ack, the
  latches and timestamps, a cold DRAM cache, `memcycRecalc`, the write gate, `refreshGrmem`,
  `sfileGen++`, `tsCramChanged`. The video mode follows at the next EndFrame from VConfig
  (`tsVideoApplyPending` always folds the live register into vmSeen).
- No export: SZX / .z80 / .sna have no TS-Conf machine; the converter refuses it.
- **Not saved**: the ZX-Evo AVR's PS/2 log and config registers (the CMOS
  itself is its own file); NeoGS (phase 5).
- **Hw check owed**: a slot saved in TS-BIOS Setup (TEXT), in TR-DOS, in a 256c/16c title
  with the TSU (Bruce Lee, TMNT), a raster-split title (Ninja Gaiden — FRAME latch), during
  a DMA-heavy scene, at 14 MHz and with the Alt+F2 override; Wild Commander with a VDOS
  mount; load from another machine (the machine switch reboots into the 4 MB strip and
  resumes through `ram=`).

## Phase 4b: VDAC2 / FT812 (2026-10-15, NOT hw-tested)

With the board fitted (`Ft812::enabled`) a TS-Conf snapshot carries the chip, after PSTF:
- `PSFS` = `Ft812::snapStateSave` (ver 1, ~830 B): the SPI transaction in flight, the
  coprocessor (FIFO pointers, fault/halt/wait-swap, the forward matrix, colours, font
  table, the MEMWRITE/INFLATE stream position, a budget-deferred flag), the pending swap,
  REG_FRAMES, the media-FIFO pointers + a "PLAYVIDEO was running" flag, the INT line, and
  the 32 bitmap handles (engine state a display list leaves behind).
- `PSFA` = one raw area, `u8 id` + bytes: registers (0x600), the 0x309000 block (0x200),
  RAM_CMD (4 KB), RAM_DL (8 KB, the list being built), the shown list (8 KB), and the
  tinfl state (~11 KB) only while an INFLATE runs — it is a POD and its dictionary is
  RAM_G itself (non-wrapping output), so the stream resumes exactly.
- `PSFG` = one non-zero 4 KB RAM_G page, `u16 index` + bytes (zero pages left out).
- Load: `Ft812::snapLoadBegin()` before pass 2 parks the renderer (no take, a frame in
  flight waited out, 300 ms bound), stops a video, clears RAM_G and power-resets the chip
  — so a file WITHOUT these blocks (older, or saved with the board off) comes back with a
  blank chip, not the previous session's. The areas and pages are read in place, the
  state is applied after `TsConf::snapLoad`, `snapLoadEnd()` bumps every RAM_G page
  generation (the mip cache and palette cache go stale) and asks for a re-render of the
  shown list. INT edges are not replayed (`intLast` is restored without the hook; the
  TS-Conf LINE latch is PSTS's).
- **Not resumed**: CMD_PLAYVIDEO — its command is consumed on load (FTVIEW sees the
  stream end). The ROM fonts and metrics are rebuilt at init, not saved.
- Host test: `tools/ft812_test.cpp` ".pss: a snapshot taken mid-INFLATE resumes the
  stream" (capture half-way, restore, feed the rest; handles; a blank begin+end).
  Mutations checked: tinfl state zeroed / not restored, handles not restored.
- **Review fixes (2026-10-15; hw 2026-10-16, owner: "работает" on `debug/DVp2-pss-ft`, not itemised):** (1) `SNAP_DLSHOWN` saved
  `dlShadow[shadowRender]`, but while the OSD holds core1 (`VIDEO::ftHold`) a swap
  accepted on the last frame sits untaken in the OTHER buffer — the slot came back one
  list behind, for good on a static screen. It now saves the newest accepted list.
  (2) `DivMMC::snapCardLoad` restored `zc_config` but not `zc_ft_cs`, the latch
  `zc_write_config` detects the FT812 CS edges against: a slot saved mid-transaction
  left the chip's CS and the ZC latch disagreeing, the next edge was swallowed and the
  following transaction ran on from the old one's phase (garbage into the command FIFO).
  `zc_ft_cs` follows `zc_config` bit 2 now, `zc_ft_rd` (the byte an OUT dummy / IN read
  picks up) is appended to PSSD (read only when present), and `Ft812::snapSyncCs` makes
  the chip agree with the ZC latch after PSSD is applied. Host test: the untaken list.
- **Hw check owed**: ZUMA (a level, the menu) and R-Type saved and loaded in a slot;
  a slot saved during ZUMA's INFLATE-heavy loading; an FTVIEW AVI (must stop cleanly);
  a pre-change TS-Conf slot with VDAC2 on (blank chip, no hang); slot size.

## Phase 5: General Sound / NeoGS (2026-10-04; hw 2026-10-04, owner: "работают", not itemised)

- **Not the SZX GS layout** (planned above): its page mapping was never checked against a
  Spectaculator file and NeoGS has no SZX model anyway, so both cards use our blocks and the
  `.szx` export keeps leaving GS out.
- `PSGS` = `GS::snapSave`: ver, mode (1 GS / 2 NeoGS), card RAM size; the GS-Z80 (all
  pairs, XY, MEMPTR, R/I/R7/IM, request/resume, IFF1/2, Q, INT/HALT lines, `data`); the host
  interface (command/data/status latches, page, 8 volumes + 8 DAC latches, reply bit, host
  D7 mask, INT pending + timer phase, boot flags incl. the NeoGS boot hold); NeoGS registers
  (GSCFG0, MPAG/MPAGEX, PG2 latch, INTENA/INTREQ, TIM_FRQ, SCTRL, LED, WIN0-3, DMA module /
  CST / address / prefetch, INT divider phase, pending NMI / C_GRST) and the decoder's SCI
  registers; then the unread bytes of the three host FIFOs (host->card, command, card->host).
  The fixed part is built in a stack buffer and written in one call — a W::u8 per field
  inlined an f_write each and cost ~9 KB of flash.
- Card RAM in card-physical numbering, 16 KB chunks: `PSGP` {off u32, 16 KB} or `PSGF`
  {off u32, byte} for a uniform chunk. Classic: s_gs_ram offsets (on SPI PSRAM the work RAM
  buffer stands in for 0x8000, everything else through `psram_read_range`); NeoGS: the
  64 KB low part, then s_gs_ram. The card's RAM is not cleared at boot, so an untouched
  NeoGS 4 MB may write whatever the PSRAM held.
- The card is frozen under the run lock (`gs_begin_reset`) for the whole save and load —
  core1 never runs on half a state. Load: `snapLoadBegin` (lock + the reset body, now
  `gs_reset_state`, shared with `GS::reset`), PSGS / pages per block, `snapLoadEnd`
  (INT divider, DAC mask, clock, memory map, ZX-DMA gate, SD + MP3 decoder reset, unlock).
  A card of another kind, or one smaller than the file's, is reset instead (owner's rule
  4); so is a card the file has no state for.
- `gs_enabled`, `gs_ram_size`, `gs_clock`, `ngs_clock` are class-2 keys (asked + reboot).
- **Not saved**: the MP3 stream inside the decoder, NgsSd's SPI state machine (a snapshot
  taken in the middle of a card SD read resumes with the card SD reset), the output rings.
- **Flash**: HEAD was 1.5 KB below the GM.DLS hard floor. Owner's call: the Scorpion ProfROM
  image (`scorpion_prof_rom.c`, ~230 KB) moved into `.psramroms` beside GMX / TS-BIOS / ATM /
  ScorpEvo. On a board that traded that overlay for a big GM.DLS bank, ProfROM and ScorpEvo
  fall back to the stock ZS-1024 (requestMachine, resolveConstraints, the Scorpion and
  preferred-ROM radios). Headroom now ~212 KB.
- **Hw check owed**: classic GS mid-module (a MOD player), NeoGS in NPL (MOD and MP3),
  ZP4, TheLink; load into a machine with GS off / classic vs NeoGS / smaller NeoGS RAM (card
  reset, rest loads); a save while a player uploads (FIFO bytes); ProfROM still in the
  Scorpion menu and booting.

## Phase 6: joystick profile offer (2026-10-04, NOT hw-tested)

- `JOY ` on load, as before: a profile of that name in `joystick.cfg` wins; otherwise the
  embedded copy is applied for the session.
- New: when the snapshot's profile is NAMED and `joystick.cfg` does not have it, the load
  ends with "Save joystick profile "<name>"?" (default Yes). Yes writes it into the first
  empty slot of the 16, makes it the live profile (`joy_profile`) and saves storage.nvs; no
  free slot -> a "No free joystick profile slot" message. A snapshot saved with an unsaved
  map ("*") never asks.
- Not asked on the boot resume (a load that came back through `ram=` after a hardware
  reboot) — the profile then plays for that session only.
- **Hw check owed**: a snapshot whose profile was renamed or deleted in Joystick > Profile,
  and one copied from another card; all 16 slots used.

## Snapshot info on F1 in the F5 browser (owner, 2026-10-04; hw 2026-10-04, owner: "работает")

`FileInfo::viewInfo` -> `.pss`: `Pss::describe(path, info, lines)` (Pss.cpp, one read of
the file, nothing applied). Lines: Name; Machine (the Machine menu's own family + romset
names via `nm::machineMenuNameFor`, else the CFG spellings; "(not loadable on this
firmware)" for an unsupported arch); PC / SP / IM / IFF; RAM pages (stored / uniform for a
sparse file); Sound (AY, TurboSound, Covox, GS/NeoGS + RAM); Also (ULA+, Timex, DivMMC,
Pentagon cache); Joystick (profile name or "unsaved map", type); mounted media by file
name (A:-D:, +3 A:/B:, Tape, IDE 0/1, esxDOS, DOCK, ALF); then the settings a load would
ask about ("Differs from now:" + the menu's names), or "Settings: same as now".

`.szx`: `viewSZX` (FileInfo.cpp) — format version, machine (chMachineId + the
alternate-timings flag), creator (CRTR), PC / SP, RAM page count and whether compressed,
and the peripheral blocks present by name (unknown ids shown raw), wrapped to the page.

## F1 in the F5 browser, more formats (owner, 2026-10-04; hw 2026-10-04, owner: "работает", not itemised)

- `.sna`: machine by size, PC (48K: off the stack), interrupts, page count, #7FFD in words,
  TR-DOS paged. `.z80`: version + the full hardware-mode table (incl. the "modified
  hardware" flag), pages / compression, #7FFD, #1FFD, Timex DEC, AY / Fuller, Issue 2,
  joystick, R with bit 7. `.rzx` (`Rzx::describe`): version, creator, frames + time, the
  embedded snapshot's format and machine (`FileInfo::snapshotMachine` on its first bytes;
  a compressed one inflates them — ~43 KB working memory for the moment, PSRAM first).
  `.spg`: version, author / creator strings, build date, start / SP / page3, clock, INT,
  blocks / size / pages / max page, compression, pager / resident.
- Text files open in the Config-folders viewer: by extension, or (for an extension no
  info page knows) when the first 512 bytes look like text. The viewer detects UTF-8 /
  CP866 / CP1251 from the high bytes and shows Cyrillic through the UI font's CP1251 range;
  CP866 box drawing becomes ASCII lines. The encoding is shown on the path bar.

## Quick-slot name suggestion: the last thing STARTED (owner, 2026-10-04; hw 2026-10-04, owner: "работает", not itemised)

The suggestion used to be fixed-order: the inserted tape, else the disk in A:. A tape left
in the drive named every later snapshot. Now `src/app/LastRun.{h,cpp}` keeps the name of
the last thing the user started, and `getDefaultSnapshotName()` (OSDMain.cpp) asks it
first, the old tape/disk order only when nothing was started this session. The slot's own
name still wins when the slot has one.

- Recorded at: `LoadSnapshot` success (a `.pss` names itself with its NAME block; quick-slot
  files under `DISK_PSNA_DIR` and the nested RZX snapshot are skipped), the end of
  `Tape::LoadTape`, `rvmWD1793InsertDisk` (Beta and MB-02), `Plus3Fdc::mount`,
  `DiskSlots::slotMount` for esxDOS / IDE images, `Alf::Cart::mount`, `Timex::mountDck`.
- Launch helpers' temp files (`/tmp/...`, `.zip_extract.*`, `_run.*`, `_play.*`, `_rzx.*`)
  name nothing by themselves: `ZipExtract::extract` registers the zip entry and the web
  launcher the remote file name through `LastRun::alias()`, and the next temp path takes it.
- Muted (a nesting counter) for the boot-time remounts of remembered media (setup until the
  `ram=` resume) and for the tape re-mount inside `ESPectrum::reset()` (F11 is not a start).
- Cost: +64 B static RAM (two strings + the counter), flash code only.
- **Hw check owed**: tape inserted, then a TRD launched from F5 -> the disk's name; a zip
  and a Web-catalog launch -> the inner / remote name; a `.pss` slot load then F4 -> the
  slot's name; F11 with a remembered tape does not change the suggestion.

## ALF (2026-10-07; hw 2026-10-07, owner: "работает", not itemised)

ALF was simply never scheduled in a phase; the slots kept writing `.sna` + `.esp` for it.
Now `archSupported` includes `A_ALF`, so every arch saves `.pss`.
- `PSAL` (ver 1): the last ROM-bank select byte (bank 0-63 | 0x80 = cart) and
  `Alf::newBit` (#FE D3 read back on the floating bus). The select byte is not latched
  anywhere, so `Alf::snapSelector()` takes the cart bit from whether the live bank points
  at the cart window. A cart bank past the image and a system bank 2+ both read the
  open-bus page, so the ambiguity there is invisible.
- The cart's hidden SRAM (#1D/#1F, `ram[MEM_PG_CNT + romLatch]`) is saved as the two
  `PSCH` pages, the same blocks Pentagon 512/1024 use for the cache.
- Load: PSPT sets romInUse / newSRAM / romLatch, then `Alf::snapRestore` rebinds the bank:
  the system ROM, or the cart bank faulted from SD. The cart path is `alfcart`, a
  reboot-class key, so a different cart reboots into the right one first. If the user
  answers "No", the state runs with the current cart (no cart = open bus, as on hardware).
- Export: none (`machOf` has no ALF), as the table says.

## Storage state (2026-10-13, NOT hw-tested)

Before this a `.pss` restored the disks only as file names (CFG) plus the WD1793 registers
(PSBD v1). Now every storage interface saves where it was, and a load says what does not
match. All records are packed by the device module itself (`src/app/SnapPack.h`, LE), so
Pss.cpp only frames them.

- **Save flushes first** (`flushMedia`): WD1793 dirty tracks (UDI/FDI/MB-02) + `f_sync`,
  the +3 DSK, the IDE images, the DivMMC card — the image on the card is what the RAM in
  the snapshot expects.
- **PSBD v2** (16 bytes): v1 + status high byte, command, `motor_frames`, flags (in-flight,
  INTRQ, HLD). **v1 lost the status high byte** (the `Set*` flags: index, track 0, WP,
  head), so a v1 file now gets defaults. A command in flight is finished on load: Type I
  lands on its target track, Type II/III ends as Lost Data with INTRQ, i.e. the guest
  retries — the same thing a real drive does after an interrupted transfer.
- **PSUP** (`updSnapSave`, 42 bytes, Upd765.cpp): registers, phase, result bytes, head
  positions; a pending seek is completed, an EXE phase ends as an overrun result.
  `tools/upd765_test.cpp` `testSnapshot` covers mid-seek / mid-read / a damaged record.
- **PSTP** (`Tape::snapSave`, <= 192 bytes): file type + size + block count must match the
  mounted tape, else "position lost (file changed)". Stopped tape = block number; playing
  = the whole pulse state machine (phase, bit, TZX loops/calls, PZX tables) + file offset
  and the elapsed T-states, re-based on `CPU::global_tstates` after load. CSW and GDB
  blocks are not resumable mid-block: they restart the block. Applied LAST, after the CPU.
- **PSID** (`IDE::snapSave`): the ATA/ATAPI register file and the sector/packet buffer when
  a transfer is in progress. Refused unless the same scheme has the same drives of the
  same size.
- **PSSD** (`DivMMC::snapCardSave`): the SD SPI machine (command frame, R1/token/CRC/busy
  slots, CMD18 continuation, sector buffer) for DivMMC/esxDOS and the Z-Controller, plus
  the divIDE taskfile. Refused for another mode or image size.
- **PSNS** (`NgsSd::snapSave`, written by `GS::snapSave` beside PSGS): the NeoGS card's SD
  interface; `service()` completes a pending core0 mailbox request first, so none is ever
  saved. Applied inside `GS::snapLoadEnd` after `NgsSd::reset()`.
- **PSMD**: key, path, size, FAT date/time of every mounted image (drives A-D, MB-02, +3,
  tape, IDE, esxDOS HDFs, DOCK and ALF carts). After the load the report lists
  "not found" / "not mounted" / "changed since" — a box, or boot notices on a resume.
- **Write-protect** of every drive is a live CFG key now (`drive*.wp`, `mb02d*.wp`,
  `p3d*.wp`), applied before the mount.
- Not covered: WAV/MP3 tapes (only reported as not mounted — LoadRemembered does not
  re-open them), MB-02's own state beyond its WD1793, SMUC/CMOS chips (their files on the
  card are the battery), DOCK RAM chunks.
- **Hw check owed**: a TRD loading through TR-DOS saved mid-load and resumed; a TAP/TZX
  saved mid-block (Fast load off) resumes and loads; the +3 loader mid-read; an IDE copy in
  progress (Profi CP/M, +3e); esxDOS mid-file; NeoGS NPL MP3 mid-track; a renamed image
  -> the report box.

## Spectrum Next (2026-10-21; hw 2026-10-21, owner: "работает", not itemised)

`A_NEXT` joins `archSupported`; quick slots on the Next write `.pss` (the two "Snapshots
not supported on Next yet" gates in OSDMain are gone; an old `.sna` slot is still refused
there, its loader does not cross the Next layout). Test ELF `debug/DVp2-next-pss-1.0.10`.

- **Boundary**: the Next's memory (the 8K page carve-out and the ROM region) is laid out
  once in `setup()`, and `requestMachine` does not cross it. `Pss::load` therefore reboots
  into the snapshot's machine (Config::arch/romSet + `ram=`) when exactly one of "the file
  is a Next" / "this session is a Next" holds, after `snapMergeForReboot` (which already
  carries `arch` when other keys differ). On the resume a remaining mismatch fails instead
  of looping. Entering needs butter PSRAM >= 2 MB.
- **Pages**: the Next's own 8K numbering — `PSXP` {u16 page, 8 KB} / `PSXF` {u16 page, u8}
  for a page of one byte; 0-223 RAM (banks 0-111), 224-238 the ROM region: the
  personality's ROMs (TBBLUE.FW streams them there, so they cannot be reloaded from SD),
  the MMC ROM, the 32 KB Alt-ROM NextZXOS patches itself through, the MF ROM and MF RAM.
  Every page is written (all 239 must load). Read through `nextPgPtr` (the hot-page pool
  frame when promoted), written home after `nextHotFlush`; both directions go through a
  512 B SRAM bounce (butter PSRAM vs the SD driver's DMA). Generic `RAMP` is not used.
- **Records** (each module packs its own, flash code): `PSNX` = `NextReg::snapSave` (reg[256],
  select, 7FFD/DFFD/1FFD/123B + L2 offset, I/O-trap cause, port FF + INT disable, machine
  type/timing/lock, hi-res seen, pending reset, mmu[8], ROM/video latches, paging lock,
  Alt-ROM rd/wr, bootrom/config mode + RAMPAGE, which ROM images are in, the clock, divMMC
  NMI button/hold + `$0000` trap armed); `PSNM` = NextMf flags; `PSNV` = NEXTVID latches
  (palette index/NR 0x43/0x44 half, clip windows + indices, sprite upload positions,
  copper index/PC/mode); `PSNA` {u8 id, bytes} = palettes (core0's 9-bit copy incl. the
  priority bit), sprite attributes, 16 KB patterns, 2 KB copper; `PSNI` = NextInt (device
  states, request/status, NR 0xC0/0xC4, line IRQ, pulse, CTC x4) with every 28 MHz time
  relative to the frame; `PSNP` = NextPorts (DACs, TurboSound select + pans, the THIRD
  AY's registers, ULA+ mode/index, #EFF7, UART latches); `PSDM` = Z80DMA (written for the
  Next only). AY 0/1, Z80, SPCR/PSPT, DivMMC (`DMMC`/`DMRP`), storage and media are the
  generic blocks.
- **Load order**: `NEXTVID::snapLoadBegin` (core1 drained, logs applied) + `nextHotFlush`
  before the blocks; then `NextReg::snapLoad` (clock first, ROM select, MMU, +3 overlay,
  config window, Layer 2, raster via `nextRasterApply`, contention), NEXTVID state +
  `snapLoadEnd` (rawPal/LUTs/priority flags, sprite render copy re-resolved, geometry),
  NextPorts (PSG mode, stereo layout, DAC publish), Z80DMA; after the divMMC window
  `NextMf::snapLoad` (MF overlay wins) + Layer 2 + fast-path gates; after the CPU block
  `NextInt::snapLoad` and `NEXTVID::snapLineSync` (both need the final CPU::tstates). The
  PSAY restore keeps `selected_chip` = 2 (the third AY) now.
- **Not saved**: the I2C RTC bus phase (time comes from the RTC), keyboard/extended-key
  state, the Z80's pending NMI (a pending MF NMI is re-raised), Gigascreen history, the
  640 pair-frame / Timex hi-res driver choice (EndFrame polls re-derive them), the rows of
  the current frame above the restored line (one frame shows the reset picture there).
- No export (no format expresses the Next).
- **Hw check still owed** (the verdict above is not itemised): NextZXOS menu / Browser saved and loaded; a game in Layer 2 + sprites
  + tilemap (TX-1696, Atic Atac Remake — copper NMI sound, DMA); NXModPlayer (CTC + DACs);
  28 MHz and 60 Hz; a 48K/128K/Pentagon personality (ROM region + raster); load of a Next
  slot from another machine and of a Pentagon slot from the Next (both reboot); slot size
  and save time.

## Differing settings applied live, not through a reboot (owner, 2026-12-15, hw-confirmed 2026-12-15 by the owner on UVp2w 16 MB)

- Owner: "instead of a reboot, the power-cycle way, as the menu switches do, except overclock"; the
  video mode stays asked as before (Yes = the reboot, full one when `hwKeysChanged`).
- `Pss::load` (after the question, before the Next boundary and `requestMachine`): when the
  machine does not cross the Next boundary, `Config::snapDiffKeys` lists the class 2/4 keys that
  differ, and `nm::Stage::applySnapKeys` (UiStage.cpp) stages them and runs the menu's own
  `Stage::commit` — the same live hooks, subsystem reconcile, budget gates, constraints, one Z80
  reset and one `Config::save()` as the menu's Apply. Before `requestMachine` on purpose: commit
  saves Config, so a layout reboot inside the machine switch comes back with the values.
- Only keys with a live route in the menu are mapped (`kSnapLive`): AY48, SAA1099, ayConfig,
  TurboSound, TSFM, Covox, Soundrive, Issue2, Timex video, ULA+, 16col, Beta 128, TR-DOS ROM,
  MB-02+ on/off, Plus D, Opus (+ROM), Z-Controller, Byte COBMECT, ALU timing, CMOS (rtc), IDE
  scheme, GS / NeoGS clock, V-Sync, audio boost, volume, HDMI clock drive, VGA PWM phase, TS-Conf
  clock cap. Any OTHER differing key (esxDOS + ROM + images, GS on / RAM, MB-02 disks, IDE / ZC
  images and raw windows, cartridges, Murmuzavr, VDAC2, audio driver, PSRAM, video mode / driver
  / VGA colour, overclock, TFT) → nothing applied live, the old merge + `esp_settings_reboot`.
- A live apply that does not take (`needsReboot` / `blocked` / `failed` / `constrained` — e.g. a
  TC2048-only constraint evaluated against the old machine, a refused SRAM budget) falls back to
  the merge + reboot too, with `ram=` written even when the merge finds nothing left to write.
- The open menu's staged edits win: `applySnapKeys` refuses when `Stage::anyDirty()`.
- `applySnapKeys` clears the dirty bits after its commit: a load from the menu's Quick slots
  otherwise asked a second time on the menu exit ("Apply N changed settings?", owner 2026-12-15).
  Host shot: one question, the menu closes into the snapshot. `debug/UVp2w-psslive2-1.1.6.elf`.
- Host bench (2026-12-15): Pentagon slot saved with ZC + SAA off, loaded with both on → `[PSS] ...
  2 setting(s) applied live`, no restart, storage.nvs follows; with GS mode also different → the
  old path (`settings differ, rebooting into them`, warm restart). Flash +344 B, no .data/.bss
  change. Test image `debug/UVp2w-psslive-1.1.6.elf` (16 MB).
