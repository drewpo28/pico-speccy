# The board: what is slow, without flashing anything

The owner flashes; never flash. UART captures are in `logs/` (newest file), OpenOCD
listens on telnet 127.0.0.1:50002 while the debugger is attached. Reads do not stop the
CPU; never `halt`.

## 1. Which firmware is it

The log's `build:` line, then match the ELF (the VS Code build is `build/bin/MinSizeRel/`,
test builds `debug/`): a neighbour build resolves RAM right and high flash wrong.

```
> mdw 0x10140000 2                      (telnet)      objdump -s --start-address=0x10140000 --stop-address=0x10140008 X.elf
```

The board ran a commit whose ELF is gone: `git worktree add <dir> <hash>`, copy
`src/speccy/roms/gmbank/gm_bank.bin` (not in git), configure with the BOOL / STRING
entries of `build/CMakeCache.txt`, build, match again.

## 2. The per-second lines (eLeMeNt, Profi; `NEG3_ANY` for the rest)

- `[NEG3] 60f avg: ... loop N + post M | short K/60`: averages of the window.
- `[NEG2] 60f: neg=N worst: idle= el= cpu= ef= ... post=`: late frames in the window and
  the worst one. `post` ~20 ms right after an `[ELM] ... ->` or a file line = an SD write.

Per run, not per window: split the log at the mode / reset lines and print windows, mean
`loop`, `neg` per window (an awk one-liner over `pair mode on|reset|build:|NEG3|NEG2`).
WOWDEMO on 2026-12-18: 0.9-1.3 late frames a window on one build, 2.7-5.9 on its
neighbour, the same averages. Compare runs before calling a commit a regression,
and compare the worst frames' fields between a good and a bad run, not only `neg`: there the
difference was `ef` 0.9 against 2.3 ms (the pair frame's copy-on-write on its full-copy
fallback), which the PC profile did not show and two statics over OpenOCD did.

## 3. PC profile of both cores

```sh
tools/ocd_pcsample.py sample 0 30000 /tmp/c0.pkl      # 12 s
tools/ocd_pcsample.py sample 1 30000 /tmp/c1.pkl
tools/ocd_pcsample.py report X.elf /tmp/c0.pkl /tmp/c1.pkl > /tmp/now.txt
tools/ocd_pcsample.py diff /tmp/before.txt /tmp/now.txt
```

Core0's idle is `ESPectrum::loop` plus the polls it calls (`NgsSd::service`,
`timer_time_us_64`, `VIDEO::screenTopRows`, `Hgfx::pairPushPoll`, `hdmi_beam_row`);
core1's is `Hgfx::core1Pump` / `render_core`. Save a profile of a good run: the next bad
one is then a `diff`.

## 4. Statics

`arm-none-eabi-nm -S -C X.elf | grep name`, then `mdw` / `mdb` the address; several in a
row from a script at ~2 kHz catches a per-frame value. One telnet line returns only the
last command's output: one command per line.
