# Recipes: how to launch software for a check

How to get a demo or a game running, on the host bench or on the board, without working
it out again. One file per kind of launch; add a section when a new title needed
something that is not here (the keys, a setting, a file it wants next to it).

| File | What |
|---|---|
| `README.md` | the bench in general: build, card root, config, keys, screenshots, logs |
| `esxdos.md` | anything started through esxDOS (dot commands, `LOAD *`, TRD via `.vdisk`) |
| `element.md` | eLeMeNt ZX: tapes, BAS + COD pairs, titles with their settings |
| `lynx.md` | Camputers Lynx: config, typing, sound check |
| `disks-snapshots.md` | Beta-disk images at boot, SPG, raw card images, the F8 box |
| `board-profiling.md` | the board: UART log lines, OpenOCD without a halt, PC profile |

Scripts: `tools/bench/` (`mkroot.sh`, `mktap.py`, `run.sh`, `sheet.py`, `lynx_keys.py`), `tools/ocd_pcsample.py`.

## The bench in five steps

```sh
ninja -C build-all/host                              # always: a stale binary shows old bugs
tools/bench/mkroot.sh /tmp/r                         # private card root (symlinks + own config)
$EDITOR /tmp/r/.config/pico-speccy/*-host/host/storage.nvs   # machine, tape, disk
tools/bench/run.sh /tmp/r /tmp/out 110 250           # 110 s, a frame every 250
tools/bench/sheet.py /tmp/out 4                      # /tmp/out/sheet.png (needs Pillow)
```

- **Card root.** The owner's card as a folder is `~/pico-speccy`. Never run on it: a run
  rewrites `storage.nvs` and the folder may be on another machine. `mkroot.sh` links the
  files and copies `.config`. Put temporary tapes into the private root, not the card.
- **Config path follows PORT_VERSION**: `<root>/.config/pico-speccy/<ver>-host/host/storage.nvs`
  (1.1.6-host on 2026-12-18). A file one level up or in an older version folder is ignored
  and the machine boots 48K; the log's `[setup] arch=` line says what booted. Check it
  before trusting a screenshot.
- **Machine**: `arch=` / `romSet=` (Element / Element, TSconf / TS-Conf, Pentagon / 128Kp ...).
  Take them from a saved NVS of that machine rather than typing a guess.
- **Tape**: `tape_file=/X.TAP`, then type `LOAD ""` (the default keys of `run.sh`).
- **Keys**: `PICOSPECCY_KEYS="frame:Key[:frames],..."`, SDL scancode names (`Return`,
  `Left Ctrl`, `Left Shift`, `Space`, `F8`), held 6 frames by default. `LOAD ""` on a 48
  keyboard is `J`, `Left Ctrl`+`P` twice, `Return`. Pad: `PICOSPECCY_PAD`.
- **Screenshots**: `PICOSPECCY_SHOTS=prefix:N` every N-th presented frame (only multiples
  of N), `PICOSPECCY_SHOTS_FROM` / `_TO` bound it (every frame of a window: `f:1` with
  FROM / TO); `PICOSPECCY_SHOT=file.bmp:N` one frame. A frame is 1.2 MB: 5000 of them
  filled the /tmp quota once, delete runs.
- **A reboot replays the keys**: a setting that reboots (or F12) restarts the process and
  `PICOSPECCY_KEYS` starts over from frame 0, so a menu script toggles its row back. Stop the run at
  `esp_warm_reset` in the log, check `storage.nvs`, then boot again with the next keys.
- **Speed**: ~5000 frames in 100 s headless. Six runs in parallel are fine.
- **Logs** go to stdout (`run.sh`: `<outdir>/log.txt`). Locators, before reading code:
  `PICOSPECCY_PCLOG=from:count` (PC / SP per frame), `PICOSPECCY_PEEK=addr:len,...`,
  `PICOSPECCY_MEMDUMP=file.bin:N`, `PICOSPECCY_DISKLOG=1`, `PICOSPECCY_WAV=file`.
  The whole list is in `host/README.md`.
- **What the bench cannot show**: timing against the real beam (a draw that reads live
  memory, late palette pushes), core1 starvation, SD stalls, anything about IDL / FPS.
  HGFX frames are not deterministic run to run: do not diff screenshots, look at them.
