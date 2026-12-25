# Camputers Lynx

- `storage.nvs`: `arch=Lynx`, `romSet=Lynx48` (`Lynx96`, `Lynx128`), `romSetLynx=` the same,
  `pref_arch=Last`, `hdmi_vmode=3` (576p: the picture has 252 lines, 240-row modes cut it).
- A copy of the owner's old 1.1.0 `storage.nvs` with these lines changed booted Lynx to a black
  screen under the boot hint (2026-12-22, also on the unchanged code; cause not looked for). A file
  holding only these five lines works.
- Prompt after ~150 frames. Typing: `PICOSPECCY_KEYS="$(tools/bench/lynx_keys.py 200 'PRINT 2+3\n')"`.
  Leave time after a syntax error on the 48K / 96K: the first keys that follow are lost.
- `PICOSPECCY_WAV` with `BEEP 100,1000,63` checks the DAC (raw unsigned 8-bit stereo, 31250 Hz).
- `.tap`: `PICOSPECCY_LYNX_TAPE="200:/t/a.tap"` = F5 on the tape at frame 200 (after the prompt
  scan starts), several with `;`. A title screen is up by frame ~1100 with fast load;
  `flashload=false` for real time; `lxTapeSnd=true` with it puts the tape into `PICOSPECCY_WAV`.
- `.tzx`: the same variable. `[LYNXTZX] ... Lynx tape` in the log = decoded, `played as pulses` = type `LOAD` by hand.
- `[LYNXTAPE] motor N at part a/b, byte x/y` in the log tells where a load stopped.
- `SAVE "X"` writes `/pico-speccy/tapes/LYNX0001.tap` under the root 100 frames after the motor stops.
- Joystick: `PICOSPECCY_PAD="1100:A:20,1550:Right:120"`, `lxJoy=1` in `storage.nvs` for the right socket.
  Centipede: `lxJoy=1`, A starts. Mazeman: `Y`, then space. Oh Mummy: `C`, `O`, `J`, `1`, `1`, `P`.
- At most ~5 emulators in parallel, more and the shots do not come in time.
- `.ldf`: `PICOSPECCY_LYNX_TAPE="100:/t/a.ldf"`, `romSet=Lynx128` or `Lynx96`. Drive 1: `lxd1.file=/t/b.ldf`
  in `storage.nvs`; write protect `lxd0.wp=true`. `PICOSPECCY_LYNXFDC=1` logs the FDC commands.
  The directory is up by frame ~900: type after that; on the 96K send a few `\n` first.
- DOS: `EXT DIR "B:"`, `EXT LOAD "X"`, `EXT SAVE "B:X"`, `EXT CHECK`, `EXT FORMAT "B:"` (asks, wants
  `Y` and Return; 800K takes ~4000 frames, 200K ~600). Drives are letters.
