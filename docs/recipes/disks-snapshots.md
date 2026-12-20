# Disks, snapshots, raw cards

- **Beta-disk image at boot** (Pentagon, Scorpion, Sprinter ZX mode ...): in `storage.nvs`
  `drive0.file=/X.trd` (or `.scl`) and `drive0.wp=true`; no browser needed.
- **Pentagon 128 + SCL / TRD from the 128 menu** (bench, 2026-12-18): `arch=Pentagon`,
  `romSet=128Kp`, `esxdos=0` (with esxDOS on the machine lands in 48 BASIC), the image copied
  into the private root (the owner's images are in `/home/drew/!SD`, games in `Soft/Games`).
  Keys: `130:Down,160:Down,190:Down,220:Down,250:Return` = the TR-DOS entry (a `Down` before
  frame ~120 is lost and the menu picks 48 BASIC), then `420:R,440:Return` = RUN: with
  `trdosAutoBoot=true` a disk without `boot` gets the injected MAXBOOT list, `700:Return`
  starts its first file. The config folder must be `<PORT_VERSION>-host`: copy the newest
  one when the card only has an older version.
- **The Addams Family** (`ADAMS_FA.SCL`, Ocean 128K): after the keys above
  `4300:Space,4650:Return:10` (Enter skips the story to the control menu), `4800:1:10`
  (keyboard), `5000:Return:10` (start). In play from frame ~4850; `P` right, `O` left,
  `Space` jump. Clash fix check: frames 4880-5400, the skeleton and Gomez over the green gate.
- **Action Force 2** (`AF2_DMAX.SCL`, Dr.Max 128 version): `1200:Space` leaves the intro,
  `1900:C` opens the controls, `2050:2` = Sinclair, `2250:0:10` (fire) starts. In play from
  frame ~2450. Clash fix check: frames 2440-2700, the hero and the crosshair on the wall.
- **Clash fix on / off pairs**: `PICOSPECCY_DECLASH=1` / `=0` on two copies of the root (two
  runs on one root fight over `storage.nvs`), the same keys, `PICOSPECCY_SHOTS_FROM` / `_TO`
  with a step of 10-20, then compare the same frame numbers side by side.
- **Clash fix tape set** (48K, `arch=48K`, `romSet=48K`, `esxdos=0`, `tape_file=/T.TAP` or
  `/T.TZX`; `flashload` + `tape_autostart` in the owner's config load in ~300 frames;
  `LOAD ""` = `200:J,220:Left Ctrl,220:P,240:Left Ctrl,240:P,260:Return`). Images in
  `/home/drew/!SD/Soft/Games`. Manic Miner (`Manic Miner (1983)(Bug-Byte).tap`): `600:Return`,
  `P` right, `O` left, `Space` jump. Treasure Island Dizzy (`Dizzy2-TreasureIslandDizzy.tzx`):
  `600:Return`, `X` right, `Z` left, `Space` jump; the palm trunk is 2 s to the right.
  `720:Z:36` stands Dizzy over the left trunk and the plant (masked sprite over scenery).
  Chuckie Egg (`Chuckie Egg.tzx`): `1000:S:20` (not before the scroller runs, ~frame 770),
  `1150:1:20` (one player); in play from ~1250 (the run pressed `0`, `2`, `9`, `M`; which
  key does what was not checked: the hens on the ladders were the test).
  Two launches are not frame-exact: compare by eye, not by pixel diff.
- **Sprinter ZX mode keys**: `110:Escape:4` (boot screen to the 128 menu), `200:Return:4`
  = TR-DOS, then `R` + `Return` = RUN boot. The CMOS file `cmos_Sprinter.nvr` in the root
  persists between runs: delete it when the SETUP keys land elsewhere.
- **Raw card** (`--sd card.img`): only the raw windows (DivSD / ZC / IDE, `ide_raw0=2`,
  `ide_rwin0=<start>/<len>`); config and images stay on `--root`. Use both.
- **TS-Conf SPG** (board): F5 browser, `/!4TEST/SPG/Demos/*.spg`. 256-colour checks:
  kolbasa, fishbone, RobFgift, 3BM_2014_invitro; the log says
  `[TSV] ts256 remap: N palette banks x M slots`.
- **Multiface 128** (bench): `multiface=1`, `esxdos=0`, `mb02=0`; button `250:Left Alt:20,255:F10:6`, then
  `S`, a name, `Return`, `T` / `O` / `D`. Tape: `Return` again, the result is `/saved.tap` (delete it between
  runs). Opus (`opus=1`, `samd0.file`) needs ~25 s for a 48K game; the Plus D a `RUN` first (loads +SYS).
  Reload: `LOAD *"m";1;"mm"` / `LOAD d1"mm"`.
- **ZX Interface 1** (bench): `if1=1`, `mdv0.file=/X.mdr`, every other disk interface 0. 48K: `RUN` + Return
  starts the cartridge, as the FIRST command after a reset only (else "Program finished"); `CAT 1`. 128K: pick 128 BASIC first. Give the root its own copy of the cartridge and a
  private `DSK_Path`: New cartridge writes there, and through the root's links that is the owner's folder.
- **F8 stats on the bench**: Shift+F8: `PICOSPECCY_KEYS="150:Left Shift:20,155:F8:6"`.
- **SD read paths can corrupt a card** when they are wrong: host model and a spare card
  before the owner's.
- **Spec256 `.256` games** (bench): a 48K config with `gigascreen_enabled=false`, `gigascreen_onoff=0`,
  `ram=/X.256`; build the files with `make256.py` (`docs/notes/spec256.md`). In play: Jetpac
  `150:1:8,200:3:8,260:5:10`; Atic Atac, Cybernoid I / II, Dizzy, Exolon, Renegade, Lode Runner, Sabre
  Wulf get there from `60:1,100:0,140:Return,180:S,220:Space,260:1,300:0,340:Return` (frame ~400); Exolon then walks left on `6`.
