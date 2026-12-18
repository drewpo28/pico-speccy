# Launch through esxDOS (any machine with DivMMC)

The owner starts software from the esxDOS browser, so test the same way. NMI keys do not
work headless: a launcher tape types the commands instead.

1. Card root with `SYS/` and `BIN/` (the owner's card has them; `mkroot.sh` links them).
2. `storage.nvs`: `esxdos=3` (on), **`esxdos_ver=1`** when the card's `SYS` is 0.8.9
   (append the line if missing). With the wrong version the boot screen says
   `Loading ESXDOS.SYS... [ERROR]` and a dot command answers `C Nonsense in BASIC, 10:1`.
   0.9.0 `SYS` / `BIN`: `~/Downloads/zx/esxdos090.zip`.
3. A launcher tape, autostart at line 10, `tape_file=/L.TAP`:

```sh
# a program on the card: cd, then LOAD *            (GO TO "dir" is esxDOS BASIC's cd)
tools/bench/mktap.py /tmp/r/L.TAP '{GO TO}"/E/WOW":{LOAD}*"WOWDEMO.BAS"'
# a TR-DOS image                                    (.vdisk needs the unit)
tools/bench/mktap.py /tmp/r/L.TAP '.vdisk 0 X.TRD' '{RANDOMIZE}{USR}{#15619}:{REM}:{RUN}"boot"'
```

4. `tools/bench/run.sh /tmp/r /tmp/out`: `LOAD ""` is typed at frame 900; a fresh root
   boots esxDOS later than frame 500.

Notes:
- A typed `.cd /X` inside a tape line answered "Invalid FILENAME": use `GO TO "dir"`.
- With esxDOS on and no tape inserted `LOAD ""` opens the NMI browser.
- Lines before the launch work too, e.g. `{OUT}31803,16:{OUT}32059,2` (an eLeMeNt register).
- esxDOS is off by design on Profi, Quorum, Navigator and Hobbit ROM sets.
