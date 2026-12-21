# Spec256 (`.256`): games recoloured in 256 colours

Module `src/speccy/machines/Spec256/`, 16 MB images only (`FLASH_16MB`). Reference: the MiSTer
core github.com/albconde/SPEC256_MISTER (GPL v3; `rtl/cpu/spec256_cpu.vhd`, `rtl/spec256_core.vhd`,
`rtl/video/video_spec256.vhd`, `tools/README.md` = the file format). Game files:
github.com/mvvproject/Spec256-Games; `tools/make256.py --in <that> --out DIR` builds 33 of the 38
`.256` files from it. Neither the games nor the `.256` files go into the repo or the catalog.

## Stage 1 (2026-12-19; runs on UVp2w, hw-confirmed 2026-12-20)

- **Model.** The ordinary Z80 (master) runs the game; eight plane Z80s run the same instructions
  on a coloured memory, one colour bit each. PC, SP, I, R and the flags except Carry are the
  master's; A, Carry, BC, DE, HL, IX, IY and the shadows are the planes' own. Data addresses are the
  master's. `Spec256Cpu.cpp` is one executor on `uint64_t` registers (byte i = plane i, SWAR add).
- **Step.** `CPU::loopSpec256` (flash, beside `loopRzx`): `before()` captures the master's registers
  and the opcode bytes, `Z80::execute()` to the instruction boundary, `after()` runs the planes from
  the capture. Port input, LD A,I/R = the master's result. An accepted interrupt = IFF1 fell without
  a DI: its pushed PC is copied into the planes. The shared Z80 core is untouched.
- **Mono arithmetic** (RUL1 flag 1, the DOS games): A := the master's A after arithmetic, not after
  AND / XOR / OR with a register (`writesAcc` = the RTL's list).
- **Video**: the whole-line path of Pentagon 16col / eLeMeNt ZX (`col16Arm`, `col16DrawTick`), so no
  ULA contention while a game runs, as in the MiSTer core. Refused with
  borderless, overlays, the OSD stats row: the game then shows in its ZX colours.
- **Timex modes and ULA+ are dropped while a game runs** (`dropModes`, frame end, before `VIDEO::EndFrame` acts on
  them; hw-confirmed by the owner 2026-12-20, spec256j). Mad Mix 2 writes 02 to port FF in play: with Timex video on (the default)
  the picture was garbage (mode 2 takes the attributes from 6000-77FF). The other 32 games, 1500 frames each, touch neither. Checked too with a stub in front of
  Jetpac that sets mode 2, mode 6 (both garbage before) or ULA+ (no harm seen there: it came on before the slots were dealt). A read of port FF still returns the byte written, not the floating bus.
- **Gigascreen is suspended while a game runs** (`gigascreenModeIncompatible`, hw-confirmed by the owner 2026-12-20, spec256j):
  its blends live in slots 17..136, among the game's. Before that Gigascreen On meant ZX colours, and with Auto
  switching TV soft (any Remaster filter) on and off broke the palette: the filter suspends Gigascreen, its
  end resumed it and wrote the blends over the game's slots. Bench: `PICOSPECCY_FXAT=500:4,900:0`.
- **Palette**: slots are dealt as colours first appear (222, `ElmHgfx.cpp palSlot`'s set), nearest
  after that. Of 33 games only Cybernoid II ran out (colours mixed with attributes).
- **Memory**: planes 384 KB (48K) / 1 MB (128K) + 48 KB background, butter PSRAM. A `.256` with
  #7FFD bit 5 set starts on A_48K, else A_128K with ROM 1 (the format knows only the 48K ROM).
- **No DMA, breakpoints or NMI** in the loop.

**Self-check** (host): `PICOSPECCY_S256CHECK=1` loads the planes as plain copies of the RAM: every
plane must equal the master after every instruction, all memory every 250 frames. `=fuzz` reseeds
random code and registers every other frame. Run one after any change to the executor:
33 games x 750 frames and 2 x 12 M random instructions (48K, 128K): 0 bad. Control: a wrong RRC gives
2770 bad in fuzz and NONE in Jetpac, which never executes it - a game alone is not the test.
Opening a file on the bench: `ram=/X.256` in `storage.nvs`.

**Read windows (RUL1, hw-confirmed by the owner 2026-12-20, `debug/UVp2w-spec256c-1.1.7.elf`).** A sprite mirrored
through a 256-byte table (Exolon `#6400`) looks the table up with a pixel byte as the address, so in those pages every
plane must read at the address in its OWN registers (`rdRuled`; first rule that hits wins, master's address if any
plane points into the ROM). Without it the mirrored sprite lost its colour: Exolon's hero walking left (owner on hw),
black men in Renegade, black palm in Treasure Island Dizzy, missing furniture in Scooby-Doo, a black clump in Bubbler -
all five right now. Ten of the 33 games carry windows; only they pay for the test on every read. Under
`PICOSPECCY_S256CHECK` a window over 4000-FFFF is always on, so the fuzz covers each pointer pair: 0 bad.

**Backgrounds by scene (BGX1, hw-confirmed by the owner 2026-12-20).** Up to four pictures and eight rules; a rule = two probes of RAM
(1-4 bytes, mask, = / != / < / >=) and a picture, 4 = none, 255 = keep. `bgSelect()` looks once a frame, when the frame
ends, as the RTL does at VBLANK; a change repaints the screen. Blank pictures take no memory. Five games have rules: Army
Moves, Game Over 1 and 2, Phantis, That Sinking Feeling; in most "the other scene" is a blank picture, i.e. no
background in the menu. The host logs every switch (`[S256] background 0 -> 1`). Build: `debug/UVp2w-spec256e-1.1.7.elf`.
Seen on the host: Game Over 1 / 2 (key 3) and Army Moves go menu -> game with the picture back, That Sinking Feeling
takes its zone's picture; Phantis only with its probe byte set in a copy of the file.
**ROM font (GRX1, same build, hw-confirmed).** Planes reading 3D00-3FFF get the file's coloured words while the 48K ROM is paged in
(`g_font`, `rd()`); seven games carry one. Off under `PICOSPECCY_S256CHECK`, where planes must equal the master. Without it Jetpac's
menu was white and Bruce Lee's score line was not there at all.

**Knight Lore and Underwurlde** (host-run 2026-12-20, not on hw): `make256.py` skips both with the mvvproject files, `build_games.py
KNLORE UNDERW` (sources in its `roms/`) builds them. `KNLORE.SNA` there is another snapshot (SHA-256 `1d1eb9bd...`): set
its ten `CPL` (2F) bytes in D7B3-D7FC to 00 first, or every sprite stands in a green box. `UNDERW.B00` is missing there:
64000 zero bytes serve, that scene then has no background. Opened as SNA + GFX (below) neither needs any of this.

## Four inputs (hw-confirmed by the owner 2026-12-20 on spec256g: .ezx, SNA + GFX, Karabas .256)

`load()` takes these and `.ezx` (end of the section) and turns them into one model (planes of the banks, `g_rom`, `bgs` + probes + rules, `ReadRules`):

- **MiSTer `.256`**: above. `loadMister`.
- **Karabas Go `.256`** (karabas-go-tools `spec256/README.md`): RAM and planes of banks 5/2/0, the registers at 442368, then an extension
  with the magic `K256` at 442396. Same extension of the name, so the magic decides; a file of exactly 442396 bytes is the old one without
  extension. Before this its 128K files passed the MiSTer size check and gave a black screen. `loadKarabas`.
- **`NAME.SNA` with `NAME.GFX` beside it** (+ `.GF0`-`.GF7`, `.GFA`, `.GFB`, `.CFG`, `.PAL`, `.B00`-`.B15`), as the original packs have them:
  `LoadSnapshot` asks `hasColours()` for each `.SNA`. `loadSet` does what `spec256.py` does, with its tables of single games (the scene
  routines of the 12 DOS games, read windows, code fixes), all keyed by the NAME: a renamed SNA loses them. Beyond the converter: `ROM0.GFX` is taken as the
  `.GFB` when there is none (Jetpac, Sabre Wulf). A 4 MB image opens such an SNA as a plain one.

The last two are drawn by the rules of ZX-Poly (`renderCellsPoly`, from the core's `vga_spec256.vhd`): colour 0 / 0xFF = PAPER / INK with
`Paper00InkFF`, INK = PAPER hides, mixing with the Spectrum's own pixel, backgrounds never mixed. The 12 DOS games use `renderCells`' DOS branch.
A ROM plane word of 0 = the ROM byte (`g_romHoles`; not so in GRX1). `(IX+d)` always reads at the master's address there.
A mirrored-bits table the converter found is read at each plane's own address only where the word is uncoloured and all stay in the page.

Check (host): `PICOSPECCY_S256HASH=1` logs hashes of what was loaded (`[S256H]`); 33 sets opened directly against the same sets put through
`spec256.py`: RAM, planes, ROM colours, backgrounds, registers, drawing settings and read windows are the same in all. The two standard palettes
(6-bit values expanded in two ways) differ by up to 3 of 255, so compare frames with a tolerance, not byte for byte.
Frame phase is not repeatable either: one file run twice gives different frames 200-1000 (Silk Worm), only equal frames say something.
DRAW check: 0 bad, but Silk Worm: 1 (MiSTer file) to 4 (SNA + GFX) lines of 144000, a single line at a time, cause not looked into; the repaint
of 1 line in 16 a frame heals it.
A ZIP opens one member, so a set must be unpacked; a `.256` or an `.ezx` is one file.

**`.ezx`, the states of EmuZWin** (hw-confirmed 2026-12-20: Dizzy 2, Head over Heels, Gun Runner; layout in karabas-go-tools `spec256/EZX.md`): `readEzx` unpacks the whole
state into PSRAM (blocks of 512 KB, UCL NRV2E; up to 1.5 MB, freed after the load), then `Set::open()` finds in its chunks what it would find as
files (`GFXM` = .GFn/.GFA/.GFB, `GFXB` = .Bnn, `GFXP`, `GFXC`), so `loadSet` is the same for both. Unlike the converter: the PC goes straight into the
register (it pushes it on the game's stack for a 48K SNA), the AY registers are taken, names are matched without spaces (`Head Over Heels.ezx`
gets its read windows; the converter misses them). A 48K state may hold bank 7 at C000 (Cybernoid II, Gun Runner). Not taken: `GFXR`
(colours of the registers). Checked on 11 states: RAM and registers as computed from the file, planes and settings as from `spec256.py`;
`nrv2e` under ASan/UBSan with 3000 damaged inputs.

F1 in the file browser (`Spec256::describe`, hw-confirmed 2026-12-20): format, registers, drawing, backgrounds and rules, ROM font, read windows;
for a `.SNA` with a `.GFX` the same lines after its own.

**Snapshots (`.pss`, hw-confirmed by the owner 2026-12-20, `debug/UVp2w-spec256k-1.1.7.elf`).** Before this a save was silently a plain ZX one. Now `Spec256::snapSave / snapLoad /
snapLoadEnd` add the colours to the file: `PS2S` (drawing settings, scene rules, read windows, the planes' 22 registers, palette),
`PS2P` (planes of a bank, 128 KB), `PS2B` (a background), `PS2R` (ROM colours). Self-contained on purpose: a game opened from a ZIP or the
catalog runs from `/tmp`, so its own file cannot be relied on. The file grows by 0.4 MB (48K) / 1 MB (128K) plus 48 KB a background. Palette slots are not
kept, they are dealt again. Damaged colours, no memory or a 4 MB image: the game loads in ZX colours and the message says why. Conversion to
`.sna` / `.z80` / `.szx` names "Spec256 colours" among what is dropped. `g_romFrom` is 4000 when a game has no ROM colours.
Check: `PICOSPECCY_S256HASH=1`, the lines `[S256H] saved:` and `loaded:` must be equal. Done for nine games (MiSTer, Karabas 48K / 128K, SNA + GFX,
`.ezx`), loaded in the same run and after a restart with the game's file deleted; the self-check stays at 0 bad after a load; a file with
one bank of planes missing falls back to ZX colours. Cost: `.data` 0, `.bss` +8 B on 16 MB images.

**Not done:** RUL1 master opcodes (Sabre Wulf, for "Colours: Original" only), ZX-Poly modes, RUL1 flags 2-5. The log line
`[S256] not done` says which of these a game asks for.

**Speed** (UVp2w on the board, owner 2026-12-19): the first version ran at 30 FPS, IDL -12 ms. PC profile of core0:
`renderLine` 27 % + `plainSlot` 3 % (a fifth of it waiting for the planes in PSRAM, a quarter for the background),
`MemESP::readbyte` 19 % (seven opcode bytes fetched one call each), `before` 8 %, `after` + helpers ~11 %.
Round 2 (`debug/UVp2w-spec256b-1.1.7.elf`, 50 FPS with a positive IDL, hw-confirmed by the owner 2026-12-20): the opcode is one 8-byte copy off
the page; only cells that were written are painted (`g_dirty`, marked by the executor's `wr`); both files -O2.
0-18 % of the cells change in the 33 games. Round 3, for 378 MHz (hw-confirmed by the owner 2026-12-20: faster, most games run at normal speed at 378 MHz;
no FPS / IDL figures taken; `debug/UVp2w-spec256d-1.1.7.elf`): the hot code (`S256_HOT`, 11.5 KB: frame loop, executor, cell painter) runs from an
SRAM heap block taken by `load()` and freed by `stop()`, so other machines pay 32 B (0 on 4 MB images). It is a plain copy of the flash
section `.s256hot`: no relative branch may leave it (`-mlong-calls`) and no `.word` jump table may point into it
(`-fno-jump-tables`; one did, and would have sent the frame loop back to flash for good). `tools/check_s256hot.sh
<build dir>` checks both. The log says where it landed: `[S256] hot code ... at 2xxxxxxx`.
One-off slowdown (owner 2026-12-21, DVp2w 504 MHz, build Dec 21 11:37): four games ran slower than usual in one
session after a cold boot; a settings reboot cured it, and it did NOT come back with 1.60 V or 1.65 V, nor with the BT
DS4 pad connected. The log had nothing to tell the sessions apart (hot code in SRAM, ~120 KB heap, Gigascreen off).
If it returns: take F8 IDL and a `[PERF]` line BEFORE rebooting.
Closed here by the owner: more speed is not worth the resources. The lever left: the screen bank's planes in SRAM
(55 KB; the 48K heap has ~120 KB free).

**Repaints**: the framebuffer keeps the cells that did not change. `repaintAll()` after a frame the line path was
not armed for, after 200 ms without a frame (menu), on a new framebuffer row; a screen-bank flip repaints the
line; FLASH marks its cells; 1 line in 16 is repainted every frame anyway. `PICOSPECCY_S256DRAW=1` (host) paints
every line whole as well and compares, with the 1-in-16 off: 33 games x 750 frames, 5 lines of 4.75 M differ,
none of them twice running (a line drawn between the master's store and its mark; the next frame has it).
**F5 / F2 / catalog** open `.256` (16 MB images; a 4 MB one says so); ZIP members too, not tried.

**Cost for the other machines** (UVp2w objects, 2026-12-19): RAM code +4 B on 16 MB images (`CPU` -16, `Video` +20),
0 on 4 MB, where the module is compiled out. `loopRzx`'s frame tail moved to `CPU::flashFrameTail`, shared
with `loopSpec256`. Bench check against a HEAD build: `dandare.rzx` (SPIN) and `dnawarrior.rzx`
(Spectaculator), 90 s each, no desync, same rooms and scores; a plain SNA runs. NOT hw-tested.
