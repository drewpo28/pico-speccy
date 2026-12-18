# Disks, snapshots, raw cards

- **Beta-disk image at boot** (Pentagon, Scorpion, Sprinter ZX mode ...): in `storage.nvs`
  `drive0.file=/X.trd` (or `.scl`) and `drive0.wp=true`; no browser needed.
- **Sprinter ZX mode keys**: `110:Escape:4` (boot screen to the 128 menu), `200:Return:4`
  = TR-DOS, then `R` + `Return` = RUN boot. The CMOS file `cmos_Sprinter.nvr` in the root
  persists between runs: delete it when the SETUP keys land elsewhere.
- **Raw card** (`--sd card.img`): only the raw windows (DivSD / ZC / IDE, `ide_raw0=2`,
  `ide_rwin0=<start>/<len>`); config and images stay on `--root`. Use both.
- **TS-Conf SPG** (board): F5 browser, `/!4TEST/SPG/Demos/*.spg`. 256-colour checks:
  kolbasa, fishbone, RobFgift, 3BM_2014_invitro; the log says
  `[TSV] ts256 remap: N palette banks x M slots`.
- **F8 stats on the bench**: Shift+F8: `PICOSPECCY_KEYS="150:Left Shift:20,155:F8:6"`.
- **SD read paths can corrupt a card** when they are wrong: host model and a spare card
  before the owner's.
