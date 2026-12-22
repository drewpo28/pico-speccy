# Camputers Lynx 48K / 96K / 128K (A_LYNX): plan and status

References, read and not copied: MiSTer `Lynx48_MiSTer` RTL (GPLv3; the paging, ports
and CAS blanking follow it), MAME `camplynx*.cpp` (ROM set, key matrix), Jynx (GPLv3),
zx84 (MIT; the 40 us /INT one-shot, from the original schematic), the schematics and
manuals of github.com/ukscone/Camputers-Lynx. ROMs: MAME names, 48K = Set1; packed by
`tools/rom_pack.py` (`pack_lynx`) into `src/speccy/roms/lynx/`. On every image since 2026-12-22
(`LYNX_ROM 1`; the 96K / 128K as overlays, 46 KB; ProfROM left the 4 MB images for it).

Hardware summary: header of `src/speccy/machines/Lynx/Lynx.h`.

## Phase 0: boot to BASIC (2026-12-21, host-tested, NOT hw-tested)

- Machine > Camputers Lynx > 48K / 96K / 128K; code in `src/speccy/machines/Lynx/`.
- All three reach the `>` prompt, take typed BASIC and answer; 128K in 512 px (pair
  mode). 576p shows all 252 lines; the 240-row modes lose 6 at the top and 6 at the bottom.
- Keyboard matrix, 6-bit DAC (`BEEP` audible on 48K and 128K; pitch not checked against a
  real machine), `.pss` save and load in a fresh process on all three.
- Short magenta / green dashes left over text while the 48K / 96K prints are CAS blanking
  (port 80 d2/d3 blank the plane of the bank the CPU owns), drawn per character. MiSTer
  has a switch for it, default on; ours too since 2026-12-22: Machine > Lynx > Options > CAS
  dashes (`lxCasBlank`, default on; off = render48 ignores the port 80 d2/d3 gates).
  Host: print loop 1100-1460 coloured px a frame on, 0 off. Test image
  `debug/UVp2w-lynx4-1.1.7`, NOT hw-tested. Checked 2026-12-22: the same program printing
  gives ~4400 coloured pixels a frame on both the 48K and the 96K, none with the blanking taken out.
- 128K BASIC goes back to the top of the screen when it is full, it does not scroll
  (48K scrolls). The same in a video of a 128K (youtu.be/57-yPcxUgf8, same ROM, 15-Dec-83).
- 128K speed against that video: `FORI=1TO50STEP.3456`, `PRINT I,I*I`: 2.03 s a page of 24 lines and
  12.2 s in all, on both. The video is a real board (Lynx Main Board Mark 2 Issue A
  replica) captured through RGBtoHDMI (1280x1024 out, its OSD in the corner), so the
  timing is real-machine evidence; its geometry is not (uncentred generic profile).
- Aspect: 6 MHz pixels on a PAL CRT are ~1.23 wide per line height (312 px in 52 us vs
  384 square); 248 of 288 lines. Ours: square pixels in 320x240 (text ~19% narrower,
  picture fills the height), ~1.07 in 576p. Not changed: a photo of a real 128K on a
  Samsung LCD (owner, 2026-12-22) shows text as tall and narrow as ours or narrower,
  the picture in the left half of the panel (the monitor's own scaling). A Sony PVM photo
  of a 48K ("I'm adopting a (Camputers) Lynx", owner 2026-12-22) measures 1.24: the theory.
  Option Machine > Lynx > Options > CRT aspect (`lxCrt`, default off): the line 5:4 in half
  pixels, 256 -> 320 fb bytes (Lynx::render48w / render128w); the 48K / 96K then use the
  128K's pair mode (samPairSync), the pairs of 48K pixels a b c d = aa ab bc cc dd.
  Host 576p: 48K text 380 -> 475 px, 128K 195 -> 240 px. Test image
  `debug/UVp2w-lynx5-1.1.7`. hw (owner): 128K + CRT aspect gave IDL -4800 in BASIC with a
  per-pixel bit loop; now a nibble spread (kSpread) + one pair-table load a byte, the same
  picture, `debug/UVp2w-lynx7-1.1.7`: hw-ok (owner, 2026-12-22, "работает"; UVp2w).
- Board build (UVp2w 16 MB): RAM +736 B against the baseline (.data 208, .bss 528), 4 MB images +1 byte;
  UVp2 / UVp2w link in 4 and 16 MB. Test image `debug/UVp2w-lynx0-1.1.7`, NOT hw-tested.
- Menu switch Lynx 128K -> 48K and Pentagon -> Lynx 128K; 48K, Pentagon, Enterprise still boot.

Assumed, no reference or capture: no CPU wait states on any model; 40 us /INT also on
48K / 96K; the tape-in condition (MiSTer and zx84 differ).

## Phase 1: tapes (2026-12-22, host-tested, NOT hw-tested)

Code: `src/speccy/machines/Lynx/LynxTape.cpp`; the deck is the EPTE one (`Tape_EPTE.cpp`, third kind).

- `.tap` = `"NAME"`, then A / B / M data, as the ROM writes it: 555 zero bytes, A5, the bytes.
  Told from a Spectrum `.tap` by content; a nameless one only while the machine is a Lynx.
  Another machine shows "Lynx tape: select a Camputers Lynx".
- F5 resets, types `LOAD "name"` or `MLOAD "name"`, and `RUN` when the B part has no autostart.
  With the motor on (a `LOAD` is waiting) the tape is put in without a reset. A second part that
  the program asks for with the motor off is reset like any other: turn tape autostart off for it.
- The motor (port 80 d1, 128K d3) starts and stops the deck; the ROM stops it between name and data.
- Fast load (`flashload`): the ROM's bit and byte readers are told by their code, others run in
  real time. Pulse widths follow the guest's threshold at 629C.
- `.tzx` (`LynxTzx.cpp`, 2026-12-22, host-tested, NOT hw-tested): on a Lynx, ROM-format recordings are
  decoded into `/tmp/lynxtzx.tmp` = a `.tap`, so they get the typed LOAD, fast load and any `TAPE` speed.
  Blocks 10-15, 18 (plain RLE), 20 and loops; block 19, jumps, or data that is not ROM format =
  the pulses are played (real time, LOAD and `TAPE n` typed by hand).
  Checked: two RetroConvert files (Bach on 48K / 96K / 128K, Battlebrick on 48K, one block 15 at 316 T,
  recorded at TAPE 5), own files with blocks 12, 14, 15. Blocks 10, 11, 13, 18 and loops NOT tested.
- The motor on a tape played as pulses: `Tape::motorOff` / `motorOn` keep the place inside a block
  (Play alone starts the block again).
- `SAVE` goes to `/pico-speccy/tapes/LYNXnnnn.tap`. A 1 is 2 zeros long on the 48K / 96K and 3 on
  the 128K; taking 3 for a gap lost every 128K SAVE. All three models write the same file.
- Joystick ports 7A (left socket) / 7B (right): pad 1 goes to one, pad 2 to the other; Joystick >
  Preferences > Lynx socket (`lxJoy`, default 7A) picks pad 1's. One pad must not feed both: Oh Mummy
  and Twinkle XOR the ports. Host-tested with pad 1: Centipede (7B only, dead on 7A), Mazeman (7A only,
  dead on 7B), Oh Mummy (on 7A; first O-Options, J). Pengo reads 7B by its code. Pad 2 NOT tested.
- Checked: SAVE and reload on 48K and 128K, one real-time load, a tape put under a waiting
  `LOAD`, two-part Treasure Island and Reversi, a Spectrum `.tap` still opens as before.

TOSEC 2012-04-23: all 116 tapes on the 48K, the ones marked for the 96K / 128K there too.
Nearly all load and start. What does not, is not ours:

- Power Blaster: data checksum does not match, the ROM says "Bad Tape". 3D City [b],
  User-Defined Characters [b], Assembler [b2]: broken dumps.
- NOT YET IMPLEMENTED on the 48K: titles for the 96K / 128K.
- COPYS, CODE, BLOCK, Compass: code blocks, back to the prompt or monitor is right.
- Open: Programme Chopin (96K-128K) "Number out of range in line 810": it does `RESERVE 61440`,
  HIMEM is 57336 on both models. Not known whether a real machine needs HIMEM raised first; the
  plain version works.

## Phase 2: disks and CP/M (2026-12-22, host-tested, NOT hw-tested)

Code: `LynxFdc.cpp` (FD1793, two drives), the launch in `LynxTape.cpp` (`launchDisk`).

- FDC read 50-53, write 54-57; port 58: d0-1 drive, d2 side, d3 motor off, d4 DOS ROM off.
  The ROM is at E000. The 48K has no interface.
- `.ldf` = raw 512-byte sectors, 10 a track: 204800 = 40x1, 819200 = 80x2. A CP/M disk starts
  `00 00 18`, a DOS one `01`.
- F5 mounts drive 0, resets and types `XROM`, then `EXT BOOT` (CP/M) or `EXT DIR`. A 48K, or a 96K
  with a CP/M disk, is switched to the 128K. F5 in the browser = the drive picker; F9 = a new
  200K disk, already formatted. Devices > Lynx drives: two slots, write protect, keep zip changes.
- The head of a 40-track image stops at track 41: FORMAT tells the two drives apart by stepping
  in 50 and counting the steps back.
- `.pss` keeps the controller (record `PSLF`) and the mounted images.
- Checked: `EXT DIR` on 200K and 800K disks, Lynx Revival Group MENU, SAVE / LOAD / LIST on the 128K,
  SAVE to `B:`, FORMAT 200K (96K, 128K) and 800K (128K), "Disk write-locked", CP/M 2.2 with DIR,
  STAT and PIP to B:, a new F9 disk under SAVE, DIR and CHECK.
- SAVE, NEW, LOAD, LIST from a disk on the 96K: OK (2026-12-22).
- Also checked: the drive picker, a `.ldf` started from a zip.
- Board build (UVp2w): RAM +184 B against phase 1 (.data 8, .bss 176), 16 MB text +5.6 KB; the 4 MB
  image links. Test image `debug/UVp2w-lynx2-1.1.7`, NOT hw-tested.
