<!-- Moved verbatim from CLAUDE.md on 2026-11-02; sections in their original order. -->

## Gigascreen is suspended by the MODE, not forbidden by the machine (2026-09-09; standard-mode half hw-confirmed 2026-09-10)

`VIDEO::disableGigascreenForProfi()` is GONE. Gigascreen used to be turned off and
**persisted Off** for the whole machine — Profi/Karabas by `Config::arch`, TS-Conf
since Phase 1 — in five places (`VIDEO::Init`, `MachineSwitch`, `FileSPG::load`,
`tsVideoApplyPending`, the menu's `resolveConstraints`) plus an Alt+PgUp refusal.
But those machines draw the standard ZX screen with the ordinary beam renderer,
where Gigascreen is as valid as on a Pentagon; only the **whole-line modes** are
incompatible, and switching into such a machine also destroyed the user's setting
for good.

- **The predicate is `VIDEO::gigascreenModeIncompatible()`** = `profi_ds80_active
  || gmx_ext_live || ts_render_live`, i.e. Profi/Karabas DS80, Scorpion GMX
  640x200 and every TS-Conf non-ZX mode (TEXT/16c/256c/NOGFX **and** the TSU over
  ZX). GMX was never covered by the old machine rule at all — same hazard, one
  latent bug closed with it.
- **`VIDEO::gigascreenModeGate()` runs from `EndFrame`, immediately after the
  three deferred mode switches settle** (DS80 activate/deactivate, `gmxApplyPending`,
  `tsVideoApplyPending`) — one call for all three, and it is the vblank context the
  prev-FB alloc/free and the palette rewrite need. Edge-triggered on
  `gigascreen_mode_block`: suspend drops the live flags and hands the prev-FB back
  through `GsSubsys` (38-52 KB the whole-line mode itself may want); resume
  re-allocates, `InitPrevBuffer()`s and sets `gigascreen_lut_rebuild_deferred`,
  which the SAME EndFrame drains a few hundred lines below — slots 17..136 belonged
  to the mode just left (ts256 pool / DS80-GMX pair table).
- **Config is never rewritten by the gate.** `Config::gigascreen_onoff` stays the
  user's pick and `Config::gigascreen_enabled` keeps meaning "armed and paid for"
  (the boot pre-allocation and the memory budget read it). The one predicate the
  palette/blend code uses is **`VIDEO::gigascreenArmed()`** = enabled && !blocked —
  `applyPalette`, `ulaPlusDisable`, `applyCrtFilter`, `changeMode`, the deferred LUT
  rebuild and the Auto-mode re-arm all moved onto it. A failed re-allocation is not
  latched: `onoff` survives, so the next return to a standard mode tries again.
- **`ensurePrevFB` had `if (Config::arch == A_PROFI) return true;`** — success
  WITHOUT allocating, so `GsSubsys::apply()` built the row-pointer array over a NULL
  base and the renderer SIGBUS-stormed. That is what "Gigascreen is incompatible
  with Profi" actually was; it is deleted.
- Two knock-on rules: `want_gs()` (UiStage) now includes `!gigascreen_mode_block`,
  or a menu commit taken during a suspension would bring the prev-FB back up under
  a whole-line mode; and `featureEnabled(FEAT_GIGASCREEN)` answers
  `gigascreenArmed()`, so the commit path cannot "yield" a suspended Gigascreen
  that would free nothing and write the user's setting Off. **`autoDisabledMask
  (FEAT_PROFI)` lost `FEAT_GIGASCREEN`**: the Profi switch no longer frees that
  prev-FB, and crediting bytes nobody frees would let a butter-less board take the
  switch and then find no heap at `VIDEO::Init`. It is an ordinary manual candidate
  in the free-list now.
- **What arms Auto is a video-PAGE FLIP and nothing else** — `VIDEO::gigascreenAutoFlip()`
  (Video.h), called from every machine's paging port when the DISPLAYED page changes:
  `#7FFD` D3 on 48K/128K/Pentagon/+3/Scorpion, `TsConf::write7ffd`'s SCR bit and the
  `TSW_VPAGE` register on TS-Conf. So a gigascreen program that redraws ONE screen
  (the 48K technique) can never arm Auto on ANY machine — that is the first thing to
  rule out before suspecting the emulator, and the `[GS] auto:` line below prints
  exactly that (`flips=0`). The five copies of the two-line trigger became one named
  function precisely because a machine with its own paging handler kept losing it.
- **`[GS] auto:` diagnostic** (Video.cpp EndFrame, no build flag — it prints on a
  state CHANGE, plus once a second for ~30 s while Auto is picked and NOT engaging):
  `flips` (page flips since the last line) / `live` (VIDEO::gigascreen_enabled) /
  `cfg` (Config::gigascreen_enabled — armed and paid for) / `blk` (a whole-line mode
  owns the fb) / `prevFB` (the buffer exists) / `cd` (countdown), and on TS-Conf also
  `7ffd=` (writes that reached `write7ffd`), `lock=` (writes the 48-lock bit 5
  swallowed) and `vpage`. Those three separate "the guest never writes #7FFD" from
  "it writes but never changes D3" from "paging is locked" — the whole question a
  report of "Auto does nothing" asks.
- **The Off/On/Auto radio is a MODE and the subsystem binding is a BOOLEAN**
  (`reconcileSubsystems`, fixed 2026-09-10, NOT hw-tested): both On and Auto read as
  "wanted" and the loop skips any binding that is already on, so an On<->Auto edit —
  or picking On while the prev-FB was already allocated — never reached
  `pre_gs`/`post_gs` and the live mirrors kept the PREVIOUS mode (On did nothing
  until a reboot; Auto after On kept blending continuously). A small explicit block
  at the end of reconcile settles `VIDEO::gigascreen_enabled` from
  `Config::gigascreen_onoff`.
- **`ensurePrevFB`'s `getLargestAllocatable()` probe is a HEAP question** and the
  allocation is `PREFER_PSRAM`, so on a butter board it must not veto the
  single-block placement: TS-Conf's thin heap sent a perfectly placeable 38 KB
  buffer down the chunked path, which also disables the prev-FB DMA window
  (`pwRefreshGate` declines a chunked buffer). Butter boards skip the probe now.
- **Auto mode had no trigger on TS-Conf** (reported 2026-09-09, fixed, NOT hw-tested).
  The countdown that arms Auto (`VIDEO::gigascreen_auto_countdown = 3`) is bumped
  from each machine's own `#7FFD` videoLatch flip — and `Ports::output`
  early-delegates `#7FFD` to `TsConf::write7ffd`, so TS-Conf reached none of those
  three sites and Auto could never engage (plain "On" always worked). The bump now
  sits in `write7ffd` (the SCR bit, on a real CHANGE of the page) and in the
  `TSW_VPAGE` register write — the native way a TS program flips screens. Same trap
  shape as the LED-indicator one: a machine that takes its own port handler silently
  loses every side effect the generic one carried.
- **hw 2026-09-10, owner: Auto works on TS-Conf, Profi AND GMX** — i.e. Gigascreen
  really is available in the standard ZX mode of all three machines, which is the
  half this rework existed for. What that run does NOT cover: the SUSPEND edge
  itself (into and out of DS80 / GMX 640x200 / a TS non-ZX mode, and the prev-FB
  coming back afterwards) and the picture inside those modes — the old
  1-px-stripe hazard.
- Hardware Info says `On (off in this mode)` while suspended, and the log carries
  `VIDEO: Gigascreen suspended for this video mode` / `resumed (standard video
  mode)`. **What to check on hardware**: Profi DS80 in and out (the old SIGBUS
  path), a TS-Conf title that flips 16c/256c per screen (Digger's intro is the
  known stripe case), GMX 640x200, and Gigascreen actually working in Profi and
  TS-Conf ZX mode — nothing in that combination has ever run.

## HDMI on HSTX (GPIO 12-19 boards): raw serializer (hw-confirmed PCp2 2026-09-17) and the command expander (2026-09-22, NOT hw-tested)

The RP2350's HSTX exists only on GPIO 12-19, so only PICO_PC, MURM2 and MURM2_WS can
use it (`HDMI_BASE_PIN == 12`). `HDMI_HSTX` (CMake cache, `AUTO/OFF/RAW/TMDS`, `ON` =
RAW) picks the back-end; AUTO = **TMDS on PICO_PC, RAW on MURM2** (owner's call: B on
PCp2 only until it is on hardware). Names: `-HSTX` / `+HSTX` for TMDS, `-HSTX-RAW` /
`+HSTXRAW` for raw. Everything is in `src/drivers/hdmi/`: `hdmi_word.h` (word packers +
the board lane map, `HDMI_EXPANDER = HDMI_HSTX >= 2`), `hdmi_hstx.{h,c}` (clk_hstx,
`bit[]` lane map, pads, CSR, the expander registers), `hdmi_tmds_line.h` (the line as
a command list). Full analysis and progress log: `docs/hstx-m2p2-plan.md`.

- **RAW (HDMI_HSTX=1)**: the serializer replaces the 10-instruction TMDS PIO program
  and nothing else — same ISR, same PIO address converter, same 4 DMA channels, our
  own TMDS symbols in 32-bit words (`ch0 | ch1<<10 | ch2<<20`) instead of 64-bit
  differential ones. Halves the video DMA (201 -> 100 MB/s), frees an SM + 10
  instructions, gives an integer video clock at 252/378/504 (`clk_hstx` 126 MHz =
  sys/2,3,4 — the divider field is TWO BITS, 1..4, no fraction; that constraint is
  also what the VGA half had to be re-timed around, see the VGA-on-HSTX section
  below — the old claim here that it made VGA impossible was wrong). Palette pool
  unchanged (184). `CLKPHASE = 5`, not 0, or the clock pair is inverted against the
  PIO path. ACR pixel clock must be ARITHMETIC over clk_sys, never the live register:
  `hdmi_audio_hw_init` runs on core0 before core1 programs the serializer (hw: audio
  16% slow, "a wave").
- **TMDS / the command expander (HDMI_HSTX=2)**: `EXPAND_EN` + `EXPAND_TMDS`
  (XRGB8888, lane 0/1/2 = bits 7..0/15..8/23..16, NBITS 7 — quakegeneric's
  XRGB8888 at pixel repetition 1). A line is `RAW_REPEAT|n` + word for control
  periods, `RAW|36` + guards + 32 TERC4 chars for the island, `TMDS|active` + one
  colour word per output pixel. **The ISR keeps its control flow** and renders
  indices into a scratch line; `hdmi_tl_active()` builds the list and
  `hdmi_idx_to_px()` converts (page A even positions, page B odd, one ldrd/strd per
  index). The island is written INTO the buffer being rendered — no shared slot, no
  guard spin, no skip — **one island per rendered pair** (the buffer plays twice),
  selection walks blanking PAIRS (ACR, AVI, Vendor, Audio IF, then ACR every 2nd
  pair; 48 kHz needs 0.76 packets/pair). Palette pages = the two halves of
  `conv_color_b` (SCRATCH_Y, plain colours: no encoder, no LEVEL_CLAMP, no balanced
  pair, CRT taps plain), line buffers = `conv_color` (2 x 784 words, so `.hdmi_lut`
  needs no linker change). DMA = TWO channels: data streams a line into the FIFO and
  chains to ctrl; ctrl copies `{count, addr}` into `al3_transfer_count` +
  `al3_read_addr_trig` (8-byte write ring) and raises the line IRQ. **No PIO at all**
  on this build — `BoardPins::auxPio()`'s "HDMI owns pio2" is untrue there (harmless
  on PCp2, fix before a W board takes TMDS). Payoff wired through: **ts256 pool 184 ->
  240** (only the UI block stays out), `init_profi_pair_lookup` keeps 250 pairs with
  HDMI audio on, `hdmi_snap` hidden and forced off (hardware disparity makes the
  capture-card split impossible by construction). Measured PICO_PC: -4 KB flash,
  +1.9 KB SRAM vs raw. `pix_rep` is deliberately NOT used: our two output pixels must
  be able to differ (CRT grille, DS80/GMX/Timex pairs).
- **The IRQ cadence used to run ~one line EARLY through vertical blanking** (a
  42-word blanking line's DMA completed ~50 px in; the FIFO is 8 deep) and re-sync
  on the first active line — `hdmiGapMax` ~62 us once per frame was that. Since
  2026-09-22 blanking lines are paced word per pixel (see the audio bullet below),
  so a gap that size is a real late ISR again.
- **Tests**: `tools/hdmi_hstx_test.c` (pin-level PIO vs HSTX equivalence, run with
  `-DHDMI_HSTX=0/1/2`) and `tools/hdmi_tmds_line_test.c` (every line type pixel by
  pixel through a playback model, 16101 checks). Re-run both after touching the
  packers or the builders. ISR rule as ever: every `bl` in `dma_handler_HDMI` and
  `hdmi_di_fill` must target 0x2xxxxxxx — checked in the ELF on 2026-09-22.
- **The island plays TWICE, and an audio packet must not (hw 2026-09-22: "clicks, no
  music").** Every rendered line buffer is transmitted on two consecutive lines (the
  even-line ISR re-points the ctrl channel at the same descriptor), and in this build
  the island is part of the buffer — so every Audio Sample packet went out twice: eight
  samples per pop at a declared 48 kHz, i.e. a stream at double rate, which the sink
  answers by overrunning and muting. The PIO/RAW path never had it: its two plays read
  two palette SETS. Fix (`hdmi_isl_second_play`): after rendering the new buffer the
  ISR replaces the audio island of the buffer PLAYING NOW with the Null packet, so its
  second play is silent — guarded by the data channel's `read_addr` (must be past the
  island inside that buffer; otherwise the words are left alone and `dup` is counted
  with one packet of credit burned, the PIO path's late-ISR rule). InfoFrames and ACR
  are left to repeat: harmless, and the ACR density stays the PIO path's one per four
  lines. **Round 2 (same evening, "sound, but it cuts out" — ~250 ms mutes about once
  a second with a fade-in after each, read off the recording's RMS): the nulling
  cannot work on a BLANKING line.** Such a line is ~43 words, the data DMA finishes
  it within microseconds and the ctrl channel loads the same buffer's second play
  at once — by the time the ISR runs, the second play's island is already entering
  the FIFO (that IS the early cadence noted above). The guard refused, so the ~8
  blanking-pair audio packets per frame still went out twice = +8% samples = the
  sink overrunning once a second. So `hdmi_di_fill` puts audio on ACTIVE pairs only
  (240 slots against 200 packets/frame at 480p, 288 against 240 at 576p) and the cap
  banks the WHOLE blanking accrual. **Round 3 (the recording after that): WORSE —
  ~300 ms mute of every 550 ms.** A 45-line silence (1.4 ms) every frame is a gap the
  sink's audio FIFO does not ride out; real sources spread packets through vblank.
  So audio is back on every blanking pair and the fix moved to where the cause was:
  `hdmi_tl_blank` emits the control words as ONE RAW block, a word per pixel, so a
  blanking line's DMA trails the raster by 8 words exactly like an active line's,
  the second play's island is read ~30 us after the ISR on every line type, and the
  nulling works everywhere. Costs ~3 KB of DMA per blanking line, `HDMI_TL_MAX_WORDS`
  784 -> 896 (+900 B of `conv_color`), and removes the "early cadence" — `gap` 62 us
  once a frame should be gone (hw: `gap 33`, confirmed). **Round 4 — the METER named
  it where three rounds of reasoning had not.** Speed Test > Video path gained an
  `Audio` line (`hdmi_audio_meter`: packets popped per second, queue min..max, und/
  skip/dup, credit/cap in samples) and read `10936 pkt/s` against 12000, `q 125..128`,
  `cr 3/10`: the credit CAP was 10 samples. `hdmi_au_cap`/`hdmi_au_pos` were Q24 in a
  uint32, i.e. 255 samples at most, and banking a whole 82-pair blanking (this is
  the 644-line 48.83 Hz mode, not 60 Hz's 45 lines) asks for ~264 — the cast wrapped,
  9% of the audio never left, the producer queue sat full and the sink muted ~250 ms
  every ~600 ms. Both are uint64_t now (two extra ISR instructions); the
  `hdmi_audio_hw_init` log prints `cap=` in SAMPLES since. tmds5's extra badness was
  the same overflow on top of its 5 ms gap. Test ELF `debug/PCp2-hstx-tmds8-1.0.6.elf`
  — expect 12000 pkt/s, q ~64, cr well under cap. **Lesson, again: put the meter on
  the screen before the second fix, not after the fourth.**
  **Round 5 (tmds9, ACR on every 4th blanking pair instead of every 2nd) changed
  NOTHING** — the capture-card recording has the identical ~300 ms on / ~320 ms off
  cadence (2.5 cycles/s), so delivery smoothness is not it. **Round 6 (tmds10, NOT
  hw-tested): the LEVEL CLAMP was OFF on the expander path.** `hdmi_tmds_level888`
  compiled to the identity under `HDMI_EXPANDER` and the DS80 pair writer stored
  `palette16_rgb888` raw — the pages went into the hardware encoder as 0x00/0xFF,
  i.e. the ±8-swing / run-8 symbol patterns the clamp exists to keep off this
  board's marginal receivers, for every black or white run on a ZX screen. RAW
  shares pads, clock, island words and ISR cadence with TMDS and differs ONLY in
  its video symbols (clamped + pair-balanced), which is the bisect: bit errors in
  the video stream also hit the islands, the BCH fails, the sink mutes and re-locks
  (the card) or conceals (the TV's "distorted") while every source counter stays
  clean. **hw-REFUTED the same day, and the measurement is the useful part**: the
  capture was decoded frame by frame at FULL resolution and carries **zero isolated
  wrong pixels in 531 frames** (impulse test: a pixel differing from both horizontal
  neighbours by >50), with no dropped, black or disturbed frame anywhere. A link
  making enough bit errors to fail an island's BCH would show them in the video
  first, so the whole "link level" family is out — for this board, at this clock,
  with this cable. The clamp is KEPT (it costs nothing and makes the expander's
  levels match what RAW/PIO have always emitted) but it fixed nothing, and its
  rationale above does not apply here.
- **Round 7 (tmds11) — hw-confirmed 2026-09-23, owner: "звук отлично работает": one
  island per LINE, as the PIO path has always had.** With rounds 1-6 exhausted, the remaining evidence is all structural, and it
  is strong. The source is perfect (Speed Test: 12000 pkt/s = 48000 samples/s exactly,
  q 64..71 of 128, und/skip/dup 0, cr 1/266), the link is perfect (above), the video
  is perfect, the owner re-confirmed RAW plays cleanly on the SAME capture card, and
  the mute is the sink's own soft mute: a 130 ms exponential fade-out, ~200 ms of
  digital silence, an 80 ms fade-in, repeating every ~0.68 s. Every static comparison
  against the PIO path came out identical — island geometry (8 px preamble, 2 guard,
  32 chars, 2 trail at the head of the hsync pulse), the preamble/guard/sync words,
  `di_ch0_data`'s per-character sync bake, `h_trail`, the video preamble (8) and guard
  (2), the packet encoder, the ACR/InfoFrame content. **The ONE thing that differed
  was how many audio slots a line pair has.** A rendered buffer plays on two lines, so
  this build had ONE island per PAIR and substituted the Null packet for the second
  play; the PIO path keeps TWO palette sets and calls `hdmi_di_load` TWICE per ISR,
  i.e. one island per LINE. That put slot occupancy at 83% here against PIO's 41%, so
  every ACR / InfoFrame island displaced a whole pair's worth of samples and took
  several pairs to pay back — and this sink is *documented* to mute on gaps that
  small (round 3 measured 1.4 ms as fatal, and `hdmi_di_load`'s own comment records
  that strict sinks stay silent when the ACR stream is too sparse). So
  `hdmi_isl_second_play` now REFILLS the island with the packet that line is due
  instead of nulling it, and the scheduling switched to PIO's per-LINE `vbl`
  (ACR every 4th blanking LINE, ~2000/s). Two rules the refill has to respect:
  **order** — it runs BEFORE the newly rendered buffer's own island is filled, since
  its line transmits sooner, and popping the queue the other way round would transmit
  two 4-sample groups swapped (the PIO path loads `b ^ 1` before `b` for exactly this
  reason) — and **the baked sync**: `hdmi_di_fill` takes `vs` from the caller now,
  because the island's ch0 sync bits must match the control words of the buffer it
  sits in, not the line number used to pick the packet. The late-ISR guard is
  unchanged (DMA `read_addr` past the island, else the previous packet repeats and an
  audio repeat burns its credit). Cost: a second `hdmi_pack_blob` per ISR, which the
  PIO path has always paid — **ISR max 19 -> 22 us** against the 31.8 us line period,
  i.e. ~10 us of margin left; that is the number to watch before adding anything else
  to this ISR. After the fix the meter reads 12000 pkt/s, **q 64..66** (tighter than
  the 64..71 of the one-slot build — with twice the slots the credit controller no
  longer has to bank through the ACR/InfoFrame span), und/skip/dup 0, cr 5/266,
  gap 33 us. **Still owed on this back-end**: 378/504 MHz, colours, scanlines (the
  refill is deliberately SKIPPED when the second play is the static grey line, which
  leaves the pre-existing scanlines+audio under-delivery exactly as the PIO path has
  it), CRT grille, dither, DS80/GMX/Timex, menu/F8/FDD lamp, a TS-Conf 256c title
  (pool 240) and the Speed Test row against RAW and PIO.

  **The method is the lesson, not the fix.** Six rounds were spent proposing a cause
  and building it (doubled packets, active-only audio, blank-line pacing, a uint32
  overflow, ACR density, the level clamp); three of them were refuted by the very next
  recording. What ended it was measuring instead: the packet meter said the source was
  exact, a full-resolution impulse scan of the capture said the link was exact, the
  envelope's 130 ms exponential fade said the SINK was muting, and the owner's re-test
  said RAW was clean on the same card. With all four pinned, the remaining work was
  not to guess a cause at all but to enumerate every way this back-end differs from the
  proven one and remove the last difference. **When a bisect between two paths is
  available, spend the round on narrowing it, not on a theory.**
- **The island refill has a ONE-LINE deadline where the rest of the ISR has two, and
  that is what killed audio in the @75/@90 modes (2026-09-23, NOT hw-tested).** The
  fast modes keep h_total 800 at a 37.8 MHz pixel clock, so their line is **21.16 us**
  against 31.75; the ISR runs once per line PAIR and everything it renders is not read
  until the line after next, so its own budget is 42.3 us and it fits. The exception is
  `hdmi_isl_second_play`: the buffer it refills is being transmitted RIGHT NOW and its
  second play starts at the next line boundary, so that call's window is ONE line —
  and it sat at the very END of the ISR body, ~15-20 us in. Comfortable at 31.75 us,
  past the edge at 21.16: refused every pair, which burns a packet of credit and drops
  the build back to ONE island per pair — exactly the 83%-occupancy state round 7 was
  written to leave, and exactly what mutes this sink. The picture is untouched because
  a late line is still a valid line. Two changes: the call moved to the TOP of the ISR
  (into the audio block, where the PIO path does its own `hdmi_di_load(b ^ 1, ...)`),
  preceded by a bounded spin on the DMA read pointer until the island at the head of
  the list has been consumed (~1.2 us; `HDMI_AU_DI_GUARD_US` bounds it, and a timeout
  falls through to the refusal that was there before) — **hoisting it WITHOUT the spin
  was tried earlier the same day and measured `skip@ buf0 word 7`, i.e. still inside
  the island**; and the guard's threshold, which was `HDMI_TL_DI_PX + 8` = 52 **pixels
  used as words** when the island is `HDMI_TL_DI_WORDS` = **39 words** (2 + 1 + 36 —
  the preamble is a RAW_REPEAT command plus its word). On an ACTIVE line word 52 is
  ten pixels into video, i.e. the old bound waited ~4 us longer than the rule it was
  supposed to express. Both numbers are pinned as named constants now, and the `ra`
  the refusal records (`skip@ word` on the Speed Test page) is what makes the units
  bug visible at all. **Rule: in this ISR, ask what the DEADLINE of a piece of work
  is before deciding where it goes — "after the render" is only safe for work the DMA
  will not reach for two lines.** Test ELFs `debug/{m2p2,PCp2}-fastaudio-1.0.6.elf`;
  the Speed Test page carries a `blank`/`active` ISR split and `skip@ buf/word` in
  these builds. **Hw 2026-09-23, a fast mode at 378: 12000 pkt/s, q 65..66,
  und/skip/dup ALL ZERO, cr 2/57** — i.e. the refill now hits its window on every
  pair, where before the fix it was refused on every one. What that capture does
  NOT establish is that the sink is happy: round 7 spent four rounds proving those
  same counters can be perfect while the TV soft-mutes, so the ear is still owed,
  and so are the standard 50/60 Hz modes beside it.
- **Fast audio follow-up (2026-09-23): owner confirms NO audio at 640x480 @90
  with 12000 pkt/s, q 65..66, und/skip/dup 0, ISR blank/active/gap all 26 us.**
  The early-refill change therefore did not resolve the audible failure. A separate
  definite metadata bug was found: AVI used VIC 1 for every 640-wide mode, including
  75/90 Hz. `hdmi_build_avi_if_blob` now uses the actual pixel clock and geometry;
  VIC 1 is retained only for 640x480, 800 pixels/line, 525 lines at 25.2 MHz.
  Other modes use VIC 0 (including 640x480 @50). Both board builds pass; candidates
  are `debug/{m2p2,PCp2}-fastaudio-vic-1.0.6.{uf2,elf}`. **Hardware result pending:
  fixing the VIC is not yet evidence that it caused the missing audio.**
- **VIC candidate hardware report (2026-09-23): sound now plays at 640x480;
  @60 is good, @75/@90 are consistently slower and lower-pitched, on any sound
  source according to the owner.** The remaining fault is not established as GS
  starvation or an ACR error. Diagnostic builds
  `debug/{m2p2,PCp2}-fastaudio-clock-1.0.6.{uf2,elf}` retain the VIC change and
  add PCM callbacks/sec, configured serializer pixel Hz, and the N/CTS values
  used to build ACR to Speed Test. Rates use measured elapsed time. Expected:
  PCM ~31250, pixel 37800000, N/CTS 6144/37800 in fast modes; pixel 25200000,
  N/CTS 6144/25200 at @60. Pixel cfg is SDK clock configuration, NOT a physical
  measurement. The menu pauses guest emulation, so this does not measure guest
  speed or diagnose in-game sample holds. Both board builds pass; hardware data
  for these new rows is pending.
- **Fast-audio narrowing (2026-09-24): owner reports normal FPS/IDL while only
  music slows.** At @90 the clock diagnostic screenshot reads PCM 31249 Hz,
  pixel cfg 37800000, N/CTS 6144/37800, 11999 packet pops/s, q 64..66,
  und/skip/dup 0; ISR blank 30 us, active 27 us. These are menu measurements,
  not a capture of HDMI packets or the receiver's recovered clock. They do not
  justify changing N/CTS, nor prove that every popped packet is transmitted once.
  Next controlled comparison uses HDMI_HSTX=RAW with the VIC fix and clock
  diagnostics retained: same serializer clock and packet encoder, two palette
  island sets instead of in-place TMDS second-play refill. Separate build dirs
  `build-{MURM2,PICO_PC}-rawaudio`; project options, target and optimization flags
  compared against the TMDS dirs, only HDMI_HSTX differs. Both builds passed;
  RAW packing test: 143578 checks, 0 failures. Artifacts:
  `debug/{m2p2,PCp2}-fastaudio-raw-1.0.6.{uf2,elf}`. Owner clarified the sink is a
  capture card: USB capture and host monitoring are also in the audio path.
  **Hardware RAW comparison confirmed 2026-09-24: owner reports music plays
  without slowdown on the same MS2130 capture setup.** RAW is the verified
  workaround. This narrows the fault to differences in the TMDS-expander path
  (including its ISR load); it does NOT yet establish second-play corruption as
  the cause. Shared N/CTS, AVI VIC fix, sample resampler and the capture card can
  sustain the requested fast mode with RAW. Do not retune N/CTS to compensate.
- **Zero-extra-RAM TMDS fast-audio candidate (2026-09-24; hardware pending):**
  fast modes may pop audio only on the first play of each two-line pair. The
  second play still gets ACR/InfoFrames at their original per-line positions,
  otherwise Null, so no queued audio packet is duplicated. At 47.25 kHz there
  are 23625 first-play slots/s for 12000 audio packets/s; even reserving six
  first-play slots/frame for control, every fast mode has >1.9x capacity.
  Standard modes keep the two audio opportunities per pair: they need them for
  the proven MS2130 behavior. `hdmi_di_fill` now takes `allow_audio`; only the
  fast second-play call passes false. No new buffers or SRAM; linked `SCRATCH_X`
  fell 16 B to 3968 B. Both board builds and existing HDMI host tests pass.
  `debug/{m2p2,PCp2}-fastaudio-firstplay-1.0.6.{uf2,elf}` needs MS2130 listening
  at @75/@90 and check that @60 stays good. Expected pkt/s remains 12000 and
  und/skip/dup 0 if the first-play slot schedule is sufficient. This is a
  **HW verdict 2026-09-24: @75/@90 still sound bad, @50/@60 good.** The
  first-play-only experiment is rejected and the code was reverted; the UF2s
  remain in debug only as comparison artifacts.
- **In-game TMDS diagnostic (2026-09-24; hardware pending):** The previous
  Speed Test captured its second with the guest PAUSED in the menu, so its
  31249 PCM ticks/s and 11999 packet pops/s did not establish those rates under
  game load. `HDMI_LIVE_AUDIO_DIAG` (off in ordinary builds) snapshots one second
  inside `ESPectrum::loop` and leaves the last full game window on Speed Test:
  PCM/s, pkt/s, PCM sample holds, queue und/skip/dup and depth. A separate
  `late` counter samples the DMA read pointer AFTER `hdmi_di_fill` writes the
  in-flight island; the old `skip` guard checked only BEFORE the write, so it
  could miss a write that crossed the next line boundary. The diagnostic uses
  roughly 64 B RAM, and the linked `SCRATCH_X` is 4016/4096 B. It does not alter
  the packet schedule. Run music for at least two seconds before opening Speed
  Test, then read the `Game` lines; ordinary menu rows remain separate. A valid
  result will distinguish core0 timer starvation, queue starvation and late
  island writes from a capture/encoder problem. Compare TMDS @90 with RAW @90
  on the same MS2130. All fast modes use clk_hstx 189 MHz, which exceeds the
  RP2350 datasheet's 150 MHz limit; RAW working at 189 does not prove that the
  HSTX TMDS encoder meets timing there. Test images:
  `debug/{m2p2,PCp2}-fastaudio-live-1.0.6.{uf2,elf}`. Both board builds passed;
  the new hot ISR and `hdmi_di_fill` have only RAM BL targets. Linked RAM grew
  about 64 B for the diagnostic, with no new line or audio buffer. This is a
  diagnostic build and does not claim to correct the fast-mode music slowdown.
- **Fast-mode audio fallback (2026-09-24):** The initial report that AY also
  slowed on TMDS @75/@90 was corrected: on PCp2 `-live`, AY is good at @90 but
  classic GS remains slow. The 10:42 Speed
  Test screenshot shows 12,000 pkt/s, q 65..66, no und/skip/dup and correct
  37.8 MHz pixel/6144:37800 ACR, but was taken before the `-live` diagnostic
  UF2 was built at 10:49 and contains no `Game PCM` rows. It cannot establish
  in-game producer cadence or a clean receiver packet stream. The tested RAW
  firmware plays at fast rates on the same MS2130 and its linked `.bss` is about
  2.5 KB smaller than TMDS. AUTO briefly selected RAW as an audio fallback,
  then was restored to TMDS after the owner clarified AY works and wants the
  classic-GS slow tempo fixed in TMDS itself. RAW remains an explicit reference
  build. The fallback trial added no SRAM.
  AUTO/RAW builds with `HDMI_LIVE_AUDIO_DIAG=OFF` passed for both boards, and
  the existing host tests passed (16,101 and 143,578 checks). Candidate UF2s:
  `debug/{m2p2,PCp2}-fastaudio-auto-raw-1.0.6.uf2`. The prior hardware-tested
  `*-fastaudio-raw-1.0.6.uf2` artifacts remain available for comparison.
- **New TMDS hardware result (2026-09-24 11:06, PCp2 `-live`):** The owner
  reports AY at 640x480 @90 now plays perfectly on the same MS2130, while
  classic GS is still slow. The screenshot
  identifies `HDMI HSTX (TMDS encoder)` (not RAW), Game PCM 31250 Hz, packet
  pop 11999/s, hold 16/s, q 64..66 and und/skip/dup/late all zero; Pixel cfg
  37800000 Hz and ACR 6144/37800. These show that the HDMI PCM path can
  sustain AY; they do not measure GS-Z80 throughput. It does not yet establish
  WHY this image plays AY well:
  `-live` adds a post-fill DMA read-pointer diagnostic and changes code layout/
  timing by 464 B text and 64 B bss compared with the prior `-clock` TMDS image.
  Other modes and a controlled no-diagnostic TMDS rebuild still need listening
  tests. The RAW AUTO fallback was later removed in favor of the TMDS GS
  idle-assist experiment below.
  Controlled PCp2 TMDS/no-diagnostic image:
  `debug/PCp2-fastaudio-tmds-nodiag-1.0.6.uf2`. It built successfully with
  `HDMI_HSTX=TMDS`, `HDMI_LIVE_AUDIO_DIAG=OFF`, SCRATCH_X 3984/4096 B.
  `objcopy -O binary` comparison with the older `-clock` image shows only
  13 differing bytes, all from `__DATE__`/`__TIME__` build stamps; executable
  code and functional data are byte-identical. A listening A/B against `-live`
  can therefore isolate the diagnostic build/timing effect from code changes.
- **GS-specific fast-mode slowdown, corrected report (2026-09-24):** On PCp2
  `-live` with HDMI TMDS encoder, classical GS at 14 MHz is slow with RP2350
  at 378 MHz and 640x480 @90; AY plays normally. The same GS plays normally
  when RP2350 is raised to 504 MHz, and 720x576 @50 is normal. HOWEVER,
  Config::load() and VIDEO::Init map a fast-mode selection to its standard
  25.2 MHz twin whenever cpu_mhz != 378, so the 504 MHz observation is at
  640x480 @60 rather than @90; it is not a same-video-rate clock comparison.
  The healthy
  Game PCM 31250 Hz / 11999 pkt/s / no und/skip/dup/late measurements above
  were taken during AY playback and do not measure GS-Z80 progress. A core1
  capacity deficit is the leading inference: the GS-Z80 pump and the HDMI
  render ISR share that core, with ~42.3 us per rendered line pair @90 and
  an observed max ISR of 30 us. This aligns with the `GS::pump` source comment
  about 378 MHz + HDMI audio limiting core1 throughput; max ISR alone is not
  an average-duty measurement. Compare RAW at the SAME 14/378/@90 setup before
  treating the AUTO RAW fallback as a verified GS fix. Do not ask for the old
  TMDS `-clock` vs `-live` A/B to diagnose GS; its code comparison only speaks
  to the HDMI transport/AY branch of the investigation.
- **TMDS GS core0 idle-assist candidate (2026-09-24; hardware pending):** The
  same classic GS 14 MHz / RP2350 378 MHz / 640x480 @90 setup plays at normal
  tempo with `HDMI_HSTX=RAW` but slowly with TMDS, confirming the difference
  is in backend CPU cost/scheduling, not the GS program or HDMI PCM clock.
  `GS::pump()` already uses an atomic cross-core ownership lock and runs on
  core0 in SOFTTV. With `HDMI_TMDS_GS_IDLE_ASSIST=ON` (off by default), the
  no-VSync frame idle in ESPectrum::loop helps pump classic GS on core0 only
  while HDMI TMDS fast mode is active. It stops calling pump 400 us before the
  frame's existing wait deadline to bound frame overrun. Other branches, NeoGS,
  normal video modes, RAW, and VGA retain their original pacing. `GS::int_count`
  is now volatile (pump owner writes, core0 once/s reader); the live Speed Test shows
  `Game GS int/s` with target 37500. A low number confirms GS time deficit; a
  return to ~37500 alongside normal listening confirms the assist works.
  Test image: `debug/PCp2-fastaudio-tmds-gsassist-1.0.6.uf2`, built with TMDS,
  live audio diagnostic and assist ON. Linked bss +8 B vs previous `-live`,
  SCRATCH_X 4016/4096 B. This is a TMDS experiment, not a RAW fallback and not
  yet a validated fix. AUTO has been restored to TMDS; assist stays opt-in until
  hardware confirms it. The prior `-auto-raw` UF2s remain comparison artifacts.
- **TMDS GS follow-up, core0 handoff (2026-09-24; hardware pending):** The
  first idle-assist build was tested on PCp2 at classic GS 14 MHz / RP2350
  378 MHz / 640x480 @90. Music still slowed, although some passages improved.
  Live Speed Test while the game ran: Game GS **34975 int/s** vs 37500 target,
  Game PCM 31250 Hz, HDMI 12000 pkt/s, q 64..66, no und/skip/dup/late,
  ISR max 30 us (active 27 us). Thus the remaining ~6.7% deficit is GS-Z80
  execution, not the HDMI sample clock or packet transport. The first assist
  let core0 call GS::pump() during frame idle, but core1's tight loop could
  immediately reacquire the atomic pump lock. The new experimental handoff
  asserts gs_core0_assist_requested for that idle window; render_core skips
  GS::pump() until core0 releases it. The pump lock still drains any in-flight
  core1 call before core0 changes the GS state. The live Speed Test now also
  reports "GS core0" in T-states/s, counted after a successful core0 step,
  so hardware can establish how much work the assist actually moved. Built
  as PCp2 TMDS with the same diagnostic options; SCRATCH_X 4032/4096 B
  (16 B above the prior candidate). Keep HDMI_TMDS_GS_IDLE_ASSIST opt-in
  until the new hardware result reaches ~37500 int/s with normal listening
  and FPS/IDL.
- **Core0 handoff rejected; GS batching candidate (2026-09-24):** Hardware
  retest of `PCp2-fastaudio-tmds-gshandoff` on the same 14/378/@90 setup:
  Game GS **28817 int/s**, GS core0 **705846 T/s** (the counter is
  GS-Z80 T-states actually stepped on core0). HDMI remained healthy:
  Game PCM 31249 Hz, pkt 11999/s, q 64..66,
  zero und/skip/dup/late. Exclusive ownership made GS much slower than the
  34975 int/s of the nonexclusive assist: core1 lost more work than core0
  added. The handoff flag/check has been removed; both cores may pump with the
  existing atomic GS state lock. Next candidate changes only the minimum
  GS::pump credit in the opt-in TMDS assist build from 128 to 256 T-states,
  reducing short z80_run/step dispatches; the core0 T/s diagnostic remains.
  Test image: `debug/PCp2-fastaudio-tmds-gs256-1.0.6.{elf,uf2}`. Hardware
  validation pending, and assist remains OFF by default.
- **GS-side experiments REVERTED; the fix is the TMDS ISR itself (2026-09-24, owner:
  "чинить TMDS, а не GS"; hw-confirmed on PCp2 the same day — owner: "играет
  отлично на всех частотах", classic GS in a fast mode included).** The last assist build (`gs256`) read 33047
  int/s = 88% — worse than 34975 — and every GS lever only moved core1's deficit
  around. Removed: `HDMI_TMDS_GS_IDLE_ASSIST` (core0 pumping GS in frame idle), the
  256-T pump minimum, the `GS core0` counter. Kept: the VIC fix, the live Speed Test
  diagnostic (`HDMI_LIVE_AUDIO_DIAG`, incl. `Game GS int/s`), the blank/active ISR
  split. What TMDS pays that RAW does not is the per-pixel render: a bounds-checked
  byte loop into `hdmi_idx_line` (~13 cycles/px) plus a SECOND pass
  (`hdmi_idx_to_px`), where RAW's PIO converter does the palette lookup in hardware.
  `hdmi_fb_to_px` does both in ONE pass for the normal case (shift 0, row >= active
  width): 32-bit fb load rotated by 16 (= the x^2 order) and each byte straight
  through its palette page into the command list, Bayer masks ORed in (~6 cycles/px,
  23 instructions per 4 px). The shifted/narrow case is `hdmi_px_slow`, off-screen
  rows `hdmi_px_blank`. **All three are noinline in MAIN RAM, not SCRATCH_X**: that
  bank is 2 KB of ISR code + core1's 2 KB stack and every inlined copy of the loop
  overflowed it; `hdmi_tl_active` must keep ONE call site for the same reason.
  SCRATCH_X 4032 -> 3800 B. Host-checked bit-exact against the old two-pass path
  (20000 random rows, 320/360, dither on/off). Test ELF
  `debug/PCp2-tmds-fused-1.0.6.elf`. Owner re-checked the same day: DS80, GMX
  640x200, Timex hi-res, HDMI dither and the CRT grille all work (no Speed Test
  figures taken). A MURM2 TMDS build is out with a tester, verdict pending. Levers left if core1
  ever runs short again: the one-line island deadline + spin (rotate the list so
  hsync+island is its TAIL and refill the second play from the cheap ISR), then a
  PIO-converter hybrid. The same one-pass trick would also speed the RAW/PIO
  paths' byte loop — untouched, they are hw-proven as they are.
- **`gap == dur` is SATURATION, not a late ISR, and in a fast mode it is the normal
  reading.** Every fast mode has `line_bytes = 400`, i.e. h_total 800 px at
  37.8 MHz = a **21.16 us line and a 42.3 us pair**, and the render ISR measures
  **26 us** there (22 at 31.75 us — the same work, but the line DMA runs at 130 MB/s
  instead of 87 and steals more from core0, plus up to ~1 us of the new island spin).
  So the render ISR always overruns its own line: the following CHEAP ISR is already
  pending when it returns and fires immediately, and its measured gap is the render
  ISR's duration rather than the line period. Nothing is lost — the cheap half only
  re-points the ctrl channel, whose deadline is the end of the line it is already
  inside, and the render half's descriptor is not read until the end of the line
  after next. **The budget to compare against is the PAIR (42.3 us), not the line**,
  so what is left is 16 us; `blank` and `active` both reading the line period would
  be the healthy standard-mode picture, and both reading the same number well under
  it is the fast-mode one.
- **Help > Speed Test > Video path** is the back-end benchmark: back-end name,
  `DMA/line` bytes, core0 SRAM copy throughput WHILE the display DMA streams, and the
  line ISR's worst `dur/gap` over one second (VGA has no counters). Measured PCp2
  480p, first run 2026-09-22: TMDS 2760 B/line, SRAM cp 710 MB/s, ISR 19/62 us;
  RAW 5200 B/line, 709 MB/s, 16/33 us; PIO 8400 B/line, 694 MB/s, 17/33 us — i.e.
  ~2% of core0 SRAM bandwidth back from either HSTX back-end (the video DMA's bus
  share), a third of the DMA under TMDS, and the expected early-cadence gap there.
- **Hw owed for TMDS (PCp2)**: picture at 252/378/504, colours, HDMI audio, scanlines,
  CRT grille, dither, DS80/GMX/Timex, a capture card, menu/F8/FDD lamp, the Speed Test
  row against RAW and PIO, a TS-Conf 256c title (pool 240).

## The 720-wide HDMI modes carry an 832-px line, not 800 (2026-09-25; PCp2 hw-confirmed, m2p2 CRT verdict pending)

An HDMI->VGA converter in front of a CRT (m2p2) showed the picture but took **no
audio in any 720-wide mode on ANY back-end** — PIO, HSTX RAW, HSTX TMDS — while
640x480 played. The line was 800 px at 25.2 MHz, i.e. only **80 px of horizontal
blanking** (fp 16 / hsync 32 / bp 32; CEA 576p has 144).
- **Placement inside those 80 px does not matter**: five layouts were all silent.
  Symbols, packet schedule, pads and DMA priority were checked identical PIO vs HSTX.
- **The author's HSTX test card (`debug/HSTX`) was the bench**, because its driver
  demonstrably works on that converter. Modes added to it (`debug/testcard-sp*.uf2`)
  bisected: 816 / 832 / 848-px lines at 25.2 MHz all play, **only the 800 line is
  silent**. 640x576 is not accepted by that converter at all. Its own driver refuses
  audio unless the island fits wholly in hsync or in the front porch.
- **816 came first (fp 12 / hsync 48 / bp 36, 632/617/515 lines) and broke PIO on
  PCp2 + Xiaomi TV**: sound only after an HDMI replug, TMDS fine on the same 816. The
  PIO bisect, Pentagon 720x576@50, 5x F12 each (hw 2026-09-25): 816x632 no, 816x633
  no, 816x636 YES, 816x639 no, 816x642 YES, 816x645 YES, 800x632 no, 800x645 (the
  release) YES. **Not monotonic in anything we could name** — not the line length,
  not the line count, not its parity, not the refresh. Most likely the TV classifying
  non-standard timings, or a start-up lottery (an 816 build once "sang after the
  third F12"). The PIO code was checked and has nothing keyed to the line count
  beyond the ACR/InfoFrame cadence and the credit cap, both equal in both cases.
- **832 x 620 (48.85 Hz) and 824 x 626 (48.85 Hz) both play on PIO there**, and so
  does TMDS at 832. Shipped: **832 = fp 12 / hsync 64 / bp 36** (`HDMI720_*`, 416
  bytes, the test card's own SP7, which the owner also wanted for SP6's slight left
  skew), lines Pentagon 620 (48.85 Hz) / 48K+128K 605 (50.06) / 720x480@60 505
  (59.98); the 75/90 Hz twins keep the same v_total (x1.5). The island (44 px) sits
  wholly inside the 64 px hsync. VGA is separate (`vga_*`, front porch pinned).
  `HDMI_LINE_BYTES_MAX` 416 (`conv_color` fit asserted).
- **Speed Test > Video path now prints the live timing**: mode index, pixel clock,
  H total with act/hs/bp/fp, V total with active and the vsync lines, line rate, the
  calculated refresh and the MEASURED one (a frame counter in the line ISR, read over
  the test's one-second window). HDMI reads the ISR's own snapshot (`hdmi_live_mode`,
  v_total as published per machine); VGA reads the `vga_*` fields with vga.c's
  inherit-if-zero rule.
- **What actually fixed the m2p2 CRT converter: AUDIO ON THE VSYNC LINES** (hw
  2026-09-25, m2p2 TMDS on 832: D silent, D+F silent, D+V plays, D+F+V plays). We used
  to send the Null packet on every vsync line — a ~6-line hole per frame in the sample
  stream, which that converter will not take; the test card sends audio there too.
  Now unconditional in BOTH paths: the expander's `hdmi_di_fill` and the PIO/RAW
  `hdmi_di_load` pop the queue on a vsync line and encode with `di_ch0_data_vs`
  (VSYNC=0 baked into ch0); ACR and InfoFrames stay out of vsync. Also unconditional
  now: the IEC 60958 channel status (LPCM, 48 kHz, 16-bit — it was all zeros, i.e.
  copyright asserted and 44.1 kHz) and the Audio InfoFrame's CT/SF/SS = 0 ("refer to
  stream header", the CEA-861 value for HDMI LPCM; not what fixed the converter, kept
  because it is the spec value and harmless on every sink tried). The refuted
  experiments were deleted with their CMake options: `HDMI_AVI_EXPERIMENT`,
  `HDMI_NO_VSIF_EXPERIMENT`, `HDMI_SPARSE_ISLANDS`, `HDMI_TEST_TONE` (1 kHz sine).
  Still OPEN on m2p2: sound on DV/DFV stutters after power-up until an HDMI replug,
  then plays normally — compare Speed Test > Video path before and after the replug.
  PIO/RAW with vsync audio has not been on that converter yet.
- **The test card's PICO_PC builds**: its GPIO28 layout probe and its NESPAD on
  GPIO26 are Murmulator-2 only — on PCp2 that pin is the beeper/MIDI output, and
  the noise read as pad presses switched modes by itself on a TV. `-DFORCE_PICOPC`
  builds pin the PCp2 lane map and skip the pad.
- **Hw 2026-09-25, owner, PCp2 (Xiaomi): h832 PIO and h832 TMDS both play.** Still
  owed: the m2p2 CRT converter on `debug/m2p2-{pio,tmds}-h832-1.0.7.uf2` and
  `m2p2-tmds-h832-DFV` — audio in 720x576@50/@75 and 720x480@60/@90 — plus the
  capture card and the Dell on 832.
- **OPEN 2026-11-28, m2p2 HSTX TMDS, 720x576 (832x620 Pentagon, 48.85 Hz): rare,
  random ~1 s audio mutes during AY music, picture fine; 640x480 on the same board +
  TV is clean (owner).** The Speed Test window showed a clean source (11998 pkt/s,
  q 64..66, und/skip/dup 0, ACR 6144/25200, ISR max 49 us in blank) but it measures
  ONE second with the OSD up and the guest paused, so it cannot catch a rare event.
  Added Speed Test "Session" rows (`hdmi_audio_session_tick/_stats`, core0 folds the
  1 s counters once a second, flash only, ~60 B .bss, ISR untouched): seconds, bad
  seconds (und/skip/dup), seconds since the last one, totals incl. PCM `hold`, lowest
  queue depth, worst ISR gap, seconds with a gap > 100 us. Test images
  `debug/m2p2-ausess-{4MB,16MB}-1.1.4`. Reading: a mute with every total still zero
  = the source sent a clean stream and the sink muted on its own (non-CEA 48.85 Hz
  timing is the 720 vs 640 difference); und = core0 producer stall; skip/dup = late
  line ISR; hold = late emulated frame. NOT hw-tested.
  Same day, owner: DVp2 HDMI PIO at 720x576 plays clean, so it is HSTX TMDS + 720x576
  only (same 832x620 timing on PIO is fine -> the sink's tolerance of 48.85 Hz is
  probably NOT the cause).
  Then on the ausess build (HEAD 8aece243 + the counters), hw 2026-11-28 m2p2 owner:
  4 MB and 16 MB, 720x576 at 504 and 252 MHz — no mute heard, Session totals all zero
  (gap max 51 us at 252, i.e. well inside the 66 us pair). The mutes were heard on an
  older m2p2 image (which one unknown); not reproduced since. The Session rows stay in
  for the next report.
- **2026-12-01, owner: ms audio dropouts on SOME sinks, 720x576 only, PIO and HSTX,
  emulator AND Pico-Zx-Player alike; 640 clean.** Speed Test clean throughout (11998-12000
  pkt/s, q 64..66, und/skip/dup 0, ACR 6144/25200, Session bad 0; `hold` is the guest's
  late frames/OSD time, and the player does not use that path at all, so the producer is
  out). "48.999 Hz measured" against 48.852 calc is NOT a clock error: the window counts
  whole frames over ~1 s (49 / 1.00002 s), 1-frame granularity. The structural 720 vs 640
  difference: ACR went out only in vblank (every 4th blanking line), so 720x576 had
  ~11 ACRs packed into 44 lines (1.45 ms) followed by **19 ms with none** (576 active
  lines); 640x480@50 spreads its ACRs over 164 blanking lines and its gap is 480 lines.
  Real sources send one ACR per CTS period (N/128fs = 1 ms at 48 kHz), evenly. Fix
  (`HDMI_ACR_ACTIVE_LINES`, default 32, 0 = off): on an active line (vbl 0) a Null slot
  carries the ACR when 32 lines have passed since the last one, in both `hdmi_di_load`
  (PIO/RAW) and `hdmi_di_fill` (expander). Only Nulls are replaced, so no audio packet
  moves; +2 B .bss, ISR/SCRATCH_X untouched. Images `debug/{DVp2w,m2p2-hstx,m2p2-pio}-acr32-1.1.4`.
  NOT hw-tested.

## VGA per-pixel PWM: a runtime setting, on the PIO as well as HSTX (2026-09-23; the HSTX half hw-confirmed on m2p2, the PIO half NOT hw-tested)

**Video > VGA > Colour** — `Config::vga_pwm` (NVS `vga_pwm`, `SET_VGA_PWM`,
**AC_REBOOT**) — picks between four PWM sub-samples per output pixel and the Bayer
2x2 block, and it works on **every** board, not just the GPIO 12-19 ones. The plan
file always said this belonged on the PIO; what makes it one feature rather than two
is that the packing is IDENTICAL: `out pins, 8` with a right-shifting OSR emits a
32-bit word's bytes in the order p0, p1, p2, p3 — exactly the order HSTX's
`SHIFT = 16` rotate produces — so `vga_pwm_word()` serves both and only the clock
and the DMA sink differ.

- **A pair is the unit and it has two WIDTHS, chosen at boot.** Narrow (2 B) is one
  VGA pin byte per pixel, the 2-bit DAC code the Bayer block quantised to — what the
  PIO has always driven. Wide (8 B) is four bytes per pixel. `vga_wide` and
  `vga_pwm_live` are separate flags because HSTX pins the WIDTH but not the CONTENT:
  one pixel is one 32-bit FIFO word there whatever it carries, so PWM off on HSTX
  still sends wide words holding the same byte four times — which is the
  colour-vs-transport bisect, and it replaced the `VGA_HSTX_PWM` CMake option and
  its `-NOPWM` image. A menu row beats a second firmware for a remote tester.
- **On the PIO the SM runs at FOUR times the pixel clock** (`vga_pio_set_pixel_clk`,
  the one place that knows it) — one byte per SM cycle, four phases per pixel. Both
  rates are exact 16.16 dividers at 252/378/504 for every clock in the shipped table
  (21 MHz -> 3 / 4.5 / 6 narrow and 12 / 18 / 24 wide; 25.2 -> 2.5 / 3.75 / 5 and
  10 / 15 / 20), which is a second payoff of the re-timing: 19.894737 could not do it
  even at 1x. Video > Mode's divider label divides by `vga_sm_px_bytes()` so it keeps
  saying what the PIO is actually given.
- **Why AC_REBOOT**: the width decides how many bytes a palette entry and a
  line-buffer pixel are, and both are allocated once at boot. Cost when on:
  templates 3.5 -> 14 KB, palettes ~5 -> ~20 KB, and the line DMA 21 -> 84 MB/s (the
  HDMI path is hw-proven at 100). Cost when off: **+256 B** — the 1 KB level table
  is heap and only exists while PWM is live, and a failed allocation falls back to
  the dither with a log line rather than to nothing.
- **The four line templates are allocated SEPARATELY** (`vga_alloc_templates`), and
  under PWM that is what makes them fit: the control channel is pointed at one of
  them per line and the data channel never runs past its end, so nothing requires
  them to be adjacent — one 14 KB contiguous request became four of 3.5 KB, against
  a heap that at this point (core1, right after setup) is both thin and fragmented.
  `VGA_MAX_LINE_SIZE` also came down 1024 -> **896** and moved into
  `video_modes.h`, where `tools/vga_timing_test.c` pins it against the SHIPPED
  table instead of the copy it used to keep (the widest mode is 840 — 640x480 50 Hz
  at 21 MHz; every other one is 800 or 824). Raise it there the moment a mode needs
  a longer line: under PWM a pixel is four bytes and this is four buffers.
  `lines_pattern_data` survives only as the "templates exist" flag (= `[0]`).
- **Default follows the back-end**: ON where a wide pixel is free (HSTX), OFF on the
  PIO, where it is a real 4x of DMA. NVS overrides either way.
- **Interface > Theme > VGA menu colors goes with it** (owner, 2026-09-23): the
  on-grid UI palette (`kUiPaletteVga`) exists only to stop the Bayer block
  shimmering under the menu's own colours, so with PWM there is nothing for it to
  avoid — and leaving it ON was not merely a pointless row, it quantised the menu to
  64 colours that PWM would have rendered exactly. `uiPaletteActive()` ignores
  `ui_vga_solid` while `vga_pwm_active()`, and the row hides on the same predicate.
  NB that accessor is the LIVE flag, not `Config::vga_pwm`: the level table is heap
  and a failed allocation falls back to the dither, where the on-grid twin is again
  the right answer.
- **The Bayer row is hidden while PWM is live** (`p_vgaDither`, reading the STAGED
  value so it appears and disappears as the row above it is edited): with PWM the
  solid and dithered setters produce the same pair, so Colour depth would be a switch
  that does nothing.
- **PRESS AUTO ADJUST ON THE MONITOR after turning VGA PWM on (hw 2026-09-23,
  m1p2 — the owner's own finding, and it resolved every colour symptom in this
  section at once).** The feature depends on where inside the output pixel the
  monitor puts its sample point, and a monitor still carrying the settings it
  derived for a different signal puts it in the wrong place. The symptoms that
  produces are worth recognising, because none of them looks like a sampling
  problem: every colour BRIGHT, the dark end crushed to black, or a channel ramp
  that only changes on every OTHER step. They are one phenomenon — the eight 3-bit
  ULA+ levels collapsing pairwise onto the four DAC codes — and which one you get
  depends on the phase. First thing to try, before reading any of the below.
- **The analogue path does NOT integrate the sub-samples — and the answer is the
  MONITOR, not the table (hw 2026-09-23, m1p2).** The ladder's RC is faster than a
  phase and the monitor's ADC takes ONE point per output pixel, so the temporal
  average never happens and it reads one sub-phase of every pixel. The proof is
  unusually clean: with **byte-identical firmware** (7 differing bytes, all ASCII
  digits inside the build timestamp) turning the monitor's phase moved the symptom
  between "every colour is BRIGHT" and "the dark end is crushed to black". Auto
  Adjust settles it; see the note above.
  - **TRIED AND HW-REFUTED the same day: offsetting the RIGHT pixel of a pair by one
    phase.** It makes adjacent output pixels carry adjacent phases so the eye
    averages ph[p] and ph[p+1], and on paper it is a clear win — every EVEN level
    becomes exact at every sample point and the odd ones halve their error (measured:
    the 8 ULA+ levels went from 4 distinct readings out of 8 to 5-7). On the screen
    it put a **1-pixel vertical stripe** on every colour whose adjacent phases
    differ, i.e. most of them: it had traded the level error for the very dither PWM
    exists to remove, and at a 1-pixel period that is MORE visible, not less. Owner:
    "это не вариант". Both pixels of a pair carry the same word; the only ordering
    that matters is the one INSIDE a pixel (the ripple criterion below). The idea is
    pinned in `vga_pwm.h` and in the host test so it cannot come back by accident.
  - The general lesson, and it is the third time this feature has taught it: **on a
    2-bit DAC you cannot buy levels without averaging somewhere, and the only
    question is who does it.** The Bayer block makes the EYE do it (always works,
    costs a visible pattern). PWM makes the ANALOGUE do it (costs nothing visible —
    when the monitor's sample point allows). Moving the averaging back to the eye is
    not a fix, it is the dither again under another name.
- **The ARRANGEMENT of the four phases is load-bearing, and getting it wrong looks
  like BRIGHT (hw 2026-09-23, m1p2).** The level search picks the nearest weighted
  sum, then the flattest set of VALUES — and that is not enough: enumerating the 256
  combinations in ascending order puts the high phases FIRST, so a non-BRIGHT ZX
  colour came out `FF FF EA EA`, i.e. the first half of the pixel at the full DAC
  code. A monitor samples one point per pixel (and the ladder hands it one, its RC
  being faster than a 12 ns phase), so every normal colour read as BRIGHT. The third
  tie-break is the 4-point sequence's component at the PIXEL rate,
  `(p0-p2)^2 + (p1-p3)^2`: minimising it pushes the ripple to Nyquist and turns
  3,3,2,2 into **3,2,3,2** (`FF EA FF EA`). This is exactly what the original
  header's `vga_pwm_bump_order = {0, 2, 1, 3}` did — it was lost when the table was
  generalised to weighted sums, and nothing caught it because every test measured
  the AVERAGE, which a permutation does not change. `tools/vga_pwm_test.c` now pins
  the criterion for every value and the 0xCD case by name; dropping the tie-break
  fails it 289 times.
- `tools/vga_pwm_test.c` covers **k=2, which IS the PIO path** (four equal phase
  slots, weights 1,1,1,1, all 13 levels reachable with zero error) alongside the HSTX
  k=3..8. Same table, same test, 12519 checks.
- **The HSTX half is hw-confirmed** (m2p2, 2026-09-23 — see the VGA-on-HSTX
  section): a wide pixel there carries the four PWM sub-samples and the ladder
  integrates them. What that does NOT cover is the PIO half, which is a different
  question — there the four phases cost 4x the line DMA and the SM runs at 4x the
  pixel clock, neither of which HSTX exercises.
- **Hw check owed, and this half IS testable — m1p2 VGA**: turn Colour to PWM,
  reboot, and compare against Dither on a ULA+ title, a TS-Conf 256c screen and a
  plain ZX screen — the 2x2 pattern should be gone with the same 13 levels per
  channel. Then the cost: FPS/IDL in the F8 box against the same scene with PWM off
  (84 MB/s of line DMA), scanlines, the CRT grille, DS80/GMX/Timex, and a machine
  switch between 640x480 and 720x576.

### ...and 576p on m1p2 landed the sample point on the BRIGHT phase: Video > VGA > PWM phase (2026-09-28, NOT hw-tested)

Owner, m1p2 (PIO VGA) with PWM on at **720x576**: vertical stripes, the monitor's
Auto Adjust removes them, and then **every colour reads BRIGHT** — while 640x480 on
the same board and monitor is right. This is the single-sample mechanism above
playing out per MODE, not a table or divider bug: on that ladder + monitor the ADC
takes one point per pixel, a non-BRIGHT ZX colour (0xCD -> 3,2,3,2 on the PIO's k=2
table; 0xA2 -> 2,2,2,2 and BRIGHT -> 3,3,3,3 are invariant) reads 3 or 2 depending
on which phase the point lands in, and Auto Adjust picks that point afresh for
every video mode. At 480p it landed on a 2; at 576p on a 3. Nothing in the pattern
can help a single sample read the mean, and the stripes before Auto Adjust are the
same thing with the point drifting across the pixel.

- **What differs between the two modes on the PIO, for the record**: the SM runs at
  4x the pixel clock, so 480p is 84 MHz (clkdiv 3.0 at 252, 4.5 at 378) and 576p is
  100.8 MHz (2.5 / 3.75). A FRACTIONAL divider makes the four phases UNEQUAL in
  length — 2,3,2,3 sys cycles per pixel at 252 (7.9 / 11.9 ns), 4,4,4,3 at 378 — the
  pattern repeats per pixel (4 SM cycles is a whole number of sys cycles in every
  case), so it is stable, but a monitor's Auto Adjust plausibly settles on the
  longest flat stretch, which is a different phase than at 480p. The k=2 table
  assumes equal weights; the bias that costs is small (the sum moves by at most one
  short phase) and is not what the owner saw.
- **The knob: `Config::vga_pwm_phase` (NVS `vga_pwm_phase`, 0..3), `SET_VGA_PWM_PHASE`
  AC_LIVE + F_PREVIEW, Video > VGA > PWM phase**, shown while PWM is staged on. It
  rotates the WHOLE 32-bit word of every palette entry by that many phases
  (`vga_pwm_rotr(w, 8 * phase)` in `vga_make_pair`); the sync/flat words are
  rotation-invariant, so hsync/vsync and the templates are untouched, and every
  pixel moves the same way — no stripe, unlike the hw-refuted per-pair offset. Live
  via `vga_set_pwm_phase()` = one `vga_repack_palette()` (256 entries from the
  recorded colours, no allocation); the DS80/GMX/Timex pair tables pick it up at
  their next driver set, not at the keypress. The boot line prints `phase N`.
- **What it does and does not buy**: on a non-integrating monitor one step turns
  the 3 under the sample point into the 2 (or the reverse), i.e. the 16 ZX colours
  come out at their intended levels again — but that monitor still only ever sees 4
  levels per channel, so an arbitrary palette (TS-Conf 256c, ULA+) is quantised to
  the 2:2:2 grid however the phase is set; Dither is the better pick there. On a
  ladder that integrates (m2p2 HSTX) the rotation changes nothing visible.
- The setting is ONE value: Auto Adjust's landing differs per mode, so a user who
  switches 480p <-> 576p (a reboot anyway) may have to re-pick it. A per-mode value
  was judged not worth a second row until someone actually switches modes often.
- **Found while building it: the m2p2 HSTX (TMDS) image had overflowed the `.tsovl`
  window by 48 B** — nothing to do with this change (vga.c, Config and the menu are
  outside the window). Its `.tsovl_bss` is 9348 B against the PIO variant's 9036: the
  expander's 240-slot ts256 pool grows the per-slot `TS_OVL_BSS` tables by ~312 B, and
  the window had 264 B of slack. The AUTO block in CMakeLists now adds 512 B when
  `HDMI_HSTX` is TMDS, or AUTO on PICO_PC/MURM2 (the same predicate `HDMI_HSTX_ON`
  uses later — that variable is computed after the AUTO block). 23 088 of 23 552 B
  there now; PIO variants unchanged (22 776 of 23 040 on m1p2).
- **Hw check owed**: m1p2 at 576p, PWM on, Auto Adjust, then cycle PWM phase 0..3
  with the 128 menu on screen — one value must give the normal white/paper, the
  next the BRIGHT one; then 480p to confirm phase 0 is still right there (or which
  one is); and that the row is absent with PWM off / on HDMI.

## VGA on HSTX (2026-09-23; hw-confirmed on m2p2 — and separately: re-timing on m1p2, transport on PCp2)

The VGA half of the GPIO 12-19 boards runs off the same serializer as HDMI, with
**four PWM sub-samples per pixel** instead of one 2-bit-per-channel byte: the
resistor ladder and the monitor's input integrate them, so every pixel carries its
own level, there is no Bayer block to beat against 1-pixel detail, and the 16 flat
ZX colours stop needing the solid / `vgaGridSnap` fork. `VGA_HSTX=1` rides on
`HDMI_HSTX` in CMakeLists (same eight pins, same board rule: PICO_PC, MURM2,
MURM2_WS).

**The blocker that had to move first, and it was the MODE TABLE, not the code.**
`CLOCKS_CLK_HSTX_DIV_INT` is a TWO-BIT field with no FRAC (verified in the SDK
headers), and `clk_hstx` AUXSRC offers only clk_sys / pll_sys / pll_usb (48 MHz,
USB's) / gpin — so clk_hstx is clk_sys/{1,2,3,4}, i.e. **126 MHz at 252, 378 and
504 alike**, exactly as HDMI uses it. A pixel then lasts `k` clk_hstx cycles
(`CSR.N_SHIFTS = k`, `SHIFT = 16`), so the reachable pixel clocks are **126 MHz / k,
k an integer 1..32** — and the shipped 19.894737 and 27 MHz were in that set at no
CPU clock. The docs/plan file's conclusion ("the VGA half cannot use HSTX at all")
followed from treating those two clocks as fixed; they are not, they are a choice
the PIO's fractional divider made possible.

- **640x480 50 Hz** (`[1][2][3]`): 19.894737 -> **21 MHz** (126/6), h_total 800 ->
  **840**, so the 25.0 kHz line rate and with it v_total and the whole vertical
  geometry stay put; the extra 40 px go to the porches and the active area is 76.2%
  of the line instead of 80%. v_total 511/499/498 -> **512/499/500**, and Pentagon
  becomes EXACT: 25000/512 = 48.828125 Hz, which is 3500000/71680 to the digit.
- **720-wide** (`[4][5][6][7]`): 27 -> **25.2 MHz** (126/5), h_total 880 -> **824**,
  v_total 628/614/612/521 -> **626/611/611/510**. The active area GROWS, 81.8% ->
  87.4% of the line, and the vertical fraction is unchanged.
- **`[0]` and `[8]` do not move at all**: they were already at 25.2 MHz, because
  vga.c's truncated CLKDIV turns the 25.175 nominal into exactly 25.2 at all three
  CPU clocks. They now say so (`vga_pixel_clk = 25200000`) instead of relying on the
  coincidence.
- **The old comments were wrong twice and both mattered.** `vga_h_fp_bytes = 0`
  means INHERIT, so the 720-wide h_total was 880, not the 864 the comment claimed —
  which is why `[7] 720x480 60Hz` ran at **58.89 Hz**, 1.85% slow, and is now 59.97.
  Every other mode's refresh error also shrank (worst 0.22% -> 0.06%).
- **Free side effect on the PIO path**: 21 and 25.2 MHz are exact integer dividers
  of 252, 378 AND 504 (12/18/24 and 10/15/20), where 19.894737 lost a whole 1/16
  step to the truncation and came out 0.33% high at 252/378 and 0.25% low at 504.
  So the VGA refresh no longer depends on the Overclock setting.

**k need not be even, and assuming it did was the second wrong turn.** An odd k
gives the four phases UNEQUAL weights — k=5 is 3,3,2,2 half-cycles of 10 — which is
what puts 25.2 MHz in reach at all and buys MORE levels, not fewer: 3a+3b+2c+2d
reaches 29 of the 31 sums 0..30 (1 and 29 are the two it cannot make) against 13
evenly spaced for k=4 or 6. So the 720-wide and 60 Hz modes get **29 levels per
channel** and the 640x480 set **13** — the same count the Bayer block reaches
today, but PER PIXEL. 18 MHz (k=7, 37 levels) is the lever if depth ever matters
more than the 640x480 geometry; it wants h_total 720 and a 1.33 us back porch.

- **The pair is the unit.** `vga_pair_t` is a `uint16_t` on the PIO and two
  `uint32_t` on HSTX, and every palette table, the background and the render loop
  are written in pairs — one source byte is two output pixels either way — so the
  ISR, the `x^2` swizzle and all the pointer arithmetic are the SAME code and only
  the type, three DMA numbers and the engine bring-up differ. The PIO path is
  byte-for-byte what it was (+32 B of RAM for the background-colour cache).
- **`vga_pack_pair_c()` is the one place a pair is built**, and the two
  representations take DIFFERENT inputs: the PIO gets the 6-bit values the Bayer
  block quantised to, HSTX gets the tap COLOURS. That is why `vga_crt_subpixels()`
  now also hands back `tap[4]`.
- **The bisect is Video > VGA > Colour = Dither** (it was a CMake option and an
  image until the setting landed the same day): on HSTX that still sends wide words,
  they just carry the same byte four times, i.e. exactly what the PIO would have
  driven. A wrong colour there is the transport; a wrong colour only with PWM is the
  table.
- **Every arbitrary guest palette loses the Bayer block, not just the ZX 16** —
  ULA+ (`applyUlaPlusPalette` -> `graphics_set_palette` -> `vga_set_palette_entry`),
  TS-Conf CRAM, Gigascreen blends and the custom palettes all arrive through the
  dithered setter and come out as per-pixel PWM. In the 640x480 set (k=6) the LEVEL
  COUNT is the same 13 the 2x2 block reached, so only the spatial pattern goes; in
  the 720-wide and 60 Hz modes (k=5) it is 29, which the PIO path cannot reach at all.
- **Two things that were right for the PIO and wrong for HSTX, found by asking what
  ULA+ does (2026-09-23):** `vgaGridSnap()` pre-quantises to {0,85,170,255} before
  the solid setter — it exists because the PIO's solid path TRUNCATES (`vga6_of`,
  c/85), and on HSTX, which does not quantise at all, it only throws precision away
  (162 -> 170 is 8/255 against a level step of 255/29). It is the identity under
  `VGA_HSTX`. And **Video > VGA > Colour depth has nothing left to govern**: the
  solid and dithered setters produce the same pair, so the row (and its now-empty
  submenu) is hidden by `p_vgaDither` rather than left as a switch that does
  nothing — the same call the expander's Capture-safe colours row got.
- **The 90/75 Hz set is hidden on a VGA-HSTX build** (`vmFastOffered`, plus
  backstops in `VIDEO::Reset` and `Config::load`): 126/37.8 = 3.333 is not a whole
  number of cycles. The HDMI half already hid them for the other reason (189 MHz
  clk_hstx, past the rating).
- Cost: ~24.6 KB of heap on a VGA boot (templates 4 x 3.5 KB + palettes ~10 KB,
  against ~6.6 KB), all lazily allocated behind `getLargestAllocatable()` as before;
  +1 KB of `.bss` for the PWM table. Video DMA 20 -> ~100 MB/s, the same figure the HDMI
  TMDS path is hw-proven at.
- **Two host tests, and they are the only thing standing behind this:**
  `tools/vga_timing_test.c` reads the SHIPPED `video_mode_table.h` and pins every
  VGA mode's clock (126/k), its exact PIO divider at 252/378/504, `line_size % 4`
  and `shift_picture % 4`, the refresh against the machine it is for, and the sync /
  porch widths — six hand-applied mutations each fail it. `tools/vga_pwm_test.c`
  pins the weights against a brute-force count, the level table's monotonicity,
  accuracy and flatness, the half-cycle ORDER against a sequence written from the
  datasheet rather than from the model, and which pixel clocks are reachable —
  seven mutations each fail it. **Re-run both after any change to
  `video_mode_table.h` or `vga_pwm.h`.**
- **The unknown nobody here can close**: a phase is one half of a clk_hstx cycle,
  **3.97 ns**, so the ladder sees 252 M transitions/s. The pads do it already (the
  TMDS path drives the same GPIOs at 252 Mbps) and a ladder's RC has to settle
  inside a 40 ns pixel anyway, but whether the INTEGRATED level is linear at that
  rate is a measurement. Pads are left at the PIO path's 4 mA — the ladder's
  resistors were chosen around that impedance — with FAST slew, which is the one
  thing that had to change.
- **Hw 2026-09-23, m1p2 (PIO): the re-timed modes are accepted.** Every 50/60 Hz
  mode locks and the monitor labels it as before, except `720x480@60`, which it now
  calls 848x480@60 — its own nearest-entry guess from (30.58 kHz, 59.97 Hz) and NOT
  a fault: a VGA monitor cannot see how many active pixels there are, and the
  standard 720x480@60 (31.469 kHz / 59.94) is indistinguishable from 640x480@60
  anyway, so no choice of numbers makes it say "720x480". Press AUTO if the picture
  in that mode sits off-centre. The 75/90 Hz set behaves as it always did (that
  board's monitor takes 720x576@75 = 47.25 kHz / 73.37 Hz and calls it 800x600@73,
  and refuses the rest) — untouched by any of this.
- **Hw 2026-09-23, PCp2 with `video_driver=vga` in storage.nvs: the TRANSPORT is
  confirmed end to end.** That board has no VGA connector, so this is a log-only
  run and it is what the line-rate counter was added for:
  `clk_hstx` exactly 126 MHz (378/3, integer, no "using the nearest" warning);
  `csr=10061001` = CLKDIV 1, N_SHIFTS 6, SHIFT 16, EN 1, EXPAND 0 — the designed
  engine; `bit[i] = SEL_P i / SEL_N i+8` for all eight with `func=0`, i.e. the pads
  really are the serializer's; **24999 line IRQs/s x 840 px = 20 999 160 Hz**, i.e.
  21 MHz within 40 ppm (the shortfall is the +-1 count of a one-second window), and
  the chain is paced by `DREQ_HSTX` so that figure IS the pixel clock; `fifo_stat`
  cycling 0x007/0x107/0x108 — level 7-8 of 8 with **WOF (0x400) never set**, the
  same signature the HDMI half gave on this board. Note the line ISR is DMA-driven,
  so a steady rate proves the VIDEO chain, not that core0 is alive.
- **Hw 2026-09-23, owner: m2p2 VGA on HSTX works.** That is the half nothing here
  could answer — the ANALOGUE one. A picture at all on that board settles the
  question the whole design rested on: the resistor ladder DOES integrate a
  **3.97 ns phase** (252 M transitions/s on eight GPIOs, four PWM sub-samples per
  pixel), the pads drive it, and the re-timed clocks (21 MHz = 126/6 for the
  640x480 50 Hz set, 25.2 = 126/5 elsewhere) come out of the serializer as a
  signal a monitor locks to. With `Config::vga_pwm` defaulting ON for an HSTX
  build, the run also exercised the PWM table rather than the flat-byte fallback.
  The verdict is NOT itemised, so read it as "picture and colours", nothing more.
  **Still owed on that board**, in order of risk: the colours against the
  `-NOPWM` image (a wrong colour there is the transport, a wrong colour only with
  PWM on is the level table — that is the one bisect worth keeping); a machine
  switch between 640x480 and 720x576 (k 6 -> 5, the ONE path that reprograms the
  engine live); scanlines, the CRT grille and the DS80/GMX/Timex pair modes;
  378/504 MHz (clk_hstx is 126 at all three, but the PIO-side divider and the
  audio ISR are not); and `[PERF] 60f` against the PIO path — the video DMA goes
  20 -> ~100 MB/s, which is the figure the HDMI half is hw-proven at.
- Hand-out images live in `debug/`: `m2p2-vgahstx-*.uf2` (plain / `-trace` /
  `-nopwm`) and `PCp2-vgahstx-*`. `VGA_HSTX_PWM=OFF` is a CMake option and tags the
  name `-NOPWM`, because two images that differ only in palette CONTENT and look
  identical on screen are how a verdict gets attached to the wrong one.

## HDMI on MURM1: "no video at all" — PIO0 instruction memory (2026-08-12)

**hw-confirmed 2026-08-12 on BOTH boards: m1p2 (the broken one) now has a picture,
PICO_DV (the regression check — it moved to pio2 as well) still works.** m1
(Murmulator 1 + Pico 2) showed no HDMI picture from v1.0.1 on while the firmware
itself ran fine; pico-spec 1.2.30 on the same board works. Cause was found by
counting PIO instructions, without hardware:

- MURM1 is the ONLY board whose SPI PSRAM runs through PIO, and it sits on
  **pio0** (`psram_spi.c`; pio1 only under SOFTTV): `spi_psram` 9 + `spi_psram_32`
  9, or 10 + 10 when the >83 MHz "fudge" variants are picked. `init_psram()` runs
  long before video.
- HDMI was on pio0 too and needs 18 (address converter 8 + TMDS out 10). pico-spec
  fits at exactly **32/32** because its converter is 4 instructions; pico-speccy's
  is 8 since the two-page CRT palette (`8d43092`, hence "broken since v1.0.1"),
  so **36 > 32** and `pio_add_program` hard_asserts.
- Why it looks like a working firmware with a dead screen: `graphics_init()` runs
  on **core1**, and core0 waits for it only in SOFTTV builds. core1 dies, core0
  keeps emulating.
- Fix: HDMI moved to **pio2** (`PIO_VIDEO`/`PIO_VIDEO_ADDR` in hdmi.h). pio2 is
  free on every board here — pio0 = PSRAM/VGA/SOFTTV/ST7789, pio1 = PS/2 keyboard,
  NESPAD, I2S audio, PICO_DV's SD — and always exists (RP2350-only firmware).
  Budget after the move: 14 free on pio0, 14 on pio2.
- Two latent bugs fixed with it: the three DMA DREQs were hand-picked with
  `if (PIO_VIDEO == pio0) ... else DREQ_PIO1_*`, which silently yields a **pio1**
  DREQ for anything else — now `pio_get_dreq()`; and the FIRST `hdmi_init()` call
  ran `pio_remove_program(..., offs=0)` with `offs_prg0/1` still 0, freeing
  instruction slots it never owned (release builds do not assert) — now gated on
  `hdmi_progs_loaded`. A `pio_can_add_program()` check + `printf` now names the
  overflow instead of dying silently on core1.
- **Rule: pico-spec's HDMI lives at 32/32 with no headroom.** Any instruction
  added to the converter or the TMDS program breaks m1 there, and would have
  broken it here too before the move.

## TMDS pair: the identical-colour pair was never DC balanced (2026-08-12)

**hw-confirmed 2026-08-12 on PICO_DV and m1p2** (picture clean on both, no visible
colour shift from the second character's ±1 LSB). Ported from pico-spec 1.2.30 (`HDMI_TMDS_BALANCED_PAIR`,
hw-confirmed there on m1p1 + Samsung S27AG300N — it is the fix for yellow
horizontal streaks over a white screen and a coloured left-edge column; a
tolerant NEC panel never showed either).

Every framebuffer byte is sent as TWO TMDS characters (hardware pixel doubling).
The pair used to be "character, character with D0-7 and D9 flipped", whose
one-counts add up to 9 or 11 — **never 10** — so every doubled pixel left ±2 of
running disparity behind, ±640 per 320-byte line, content-dependent and therefore
stepping from line to line. Now both characters are legal words whose one-counts
sum to exactly 10; the second may carry v±1 (verified: ±1 always suffices, and one
LSB on every other pixel of a doubled pair is invisible).

- Second, unrelated win: the old FIRST character decoded to v with bit 0 flipped
  for the 128 XNOR-coded values — `tmds_encoder()` emits `{D9=1, D8=0, q_m}`,
  which is legal but is the legal word for the neighbouring level. The new first
  character always decodes to exactly v.
- **Scope is the identical-colour case only** — i.e. every palette slot while the
  CRT aperture grille is off (the default). With the grille on, left != right and
  the pair still uses the per-channel complement rule and its own balancing
  (`hdmi_balanced_near`/`hdmi_crt_dim_lut`); pico-spec has no grille and no such
  path.
- `HDMI_TMDS_LEVEL_SNAP` is still NOT ported — it broke the nm:: UI on hardware
  (see the LEVEL_CLAMP comment in hdmi.c). This is a different mechanism and CLAMP
  still runs upstream in `hdmi_emit_slot`.
- The construction lives in **`src/drivers/hdmi/tmds_pair.h`** so the host validator
  builds against the shipped code, not a copy:
  `gcc -O2 -Wall -Isrc/drivers/hdmi -o /tmp/t tools/hdmi_tmds_pair_test.c && /tmp/t`.
  **Re-run it after any change there** — these properties are invisible in a
  picture until a marginal receiver breaks on them. Measured over all 256 values:
  old pair 256/256 unbalanced, mean run 5.55 / worst 11; new pair all balanced,
  mean run 4.64 / worst 9 (clamped 0x08..0xF6: worst swing 7, worst run 8).

## An HDMI capture card needs SINGLE-SYMBOL palette entries (hw-confirmed 2026-08-30)

Through a USB3 HDMI grabber every solid colour of the nm:: UI came back as **two
alternating colours, one per output pixel of the doubled pair**, while a monitor on
the same output stayed clean. Measured 1:1 against a framebuffer dump:
`C_ACCENT 0x4ADE80` → `(209,252,255)` on even pixels, `(0,8,30)` on odd;
`C_SEL_BAND 0x2B3346` → `(39,46,28)` / `(22,28,11)`.

**The rule.** With `HDMI_TMDS_BALANCED_PAIR` the two characters of a doubled pixel
normally carry v and v±1 (invisible on a monitor). A colour whose pair is ONE
repeated symbol — `tmds_balanced_pair()` returns `A == B` on **all three** channels —
gives the card's pixel-phase-dependent stage nothing to act on and comes through
exactly. **118 of the 256 levels are single-symbol, and all 64 colours on the
{00,55,AA,FF} DAC grid are** — which is why the ZX Spectrum theme (9/9 single-symbol)
always rendered correctly on the same card while Slate (14 of 16 entries splitting)
did not. That contrast is what identified the rule; the user spotted it from two
screenshots before any of it was derived.

- **The test is per COLOUR, not per channel.** A split in any one channel splits the
  whole pixel, including channels whose own pair is a single symbol — `C_ACCENT`'s
  red is `A == B == 0x1C6`, one constant symbol across the whole span, and the card
  still returned 209 even / 0 odd in RED. Its G and B were the ones that alternated.
- `kUiPalette` (UiGfx.cpp) is snapped to single-symbol levels: **worst channel moved
  4 code units (1.6% of full scale)**, most 1-2, old values kept in the comments.
  `kUiPaletteVga`/`kUiPaletteZx` need nothing — they are on the DAC grid already.
- Verified single-symbol under **both** `HDMI_TMDS_LEVEL_HI` 0xF6 and 0xEF, so the
  clamp ceiling and the palette are no longer coupled. That took a re-snap: the
  ceiling decides where a channel above it lands, and the first pass (computed for
  0xEF) left `C_TEXT`/`C_SEL_BG`/`C_ICON_Y` splitting at 0xF6.
- **NOT covered: guest screens.** `spectrum_rgb888` through `paletteFinal` (gamma,
  CRT filter, ULA+, custom palettes) produces arbitrary values, so games can still
  split on the card. The same snap would apply to `builtin_palette_defs`.
- Host-side check: build any small program against `src/drivers/hdmi/tmds_pair.h` and
  compare `A == B` per channel after applying the LO/HI clamp. The property is
  invisible on a monitor — only a capture reveals it — so re-check after retuning
  any UI colour.

**`HDMI_TMDS_LEVEL_HI` stays 0xF6, and that was measured too.** 0xF6 lands white on
one of only TEN values in 0x08..0xF6 whose pair has run 10 (9, 17, 33, 65, 126, 129,
190, 222, 238, 246) — the ceiling was picked for level, not for bit pattern, and its
own comment's "worst run 11 → 10" was landing ON the worst. 0xEF measures swing 4 /
run 5 against 5 / 10 and was tried; on hardware it dropped sync occasionally, so
0xF6 stands. Note 222 is on that list and is the green channel of the old
`C_ACCENT` — the snap moved it anyway.

**`HDMI_TMDS_BALANCED_PAIR 0` is NOT the escape hatch** (tried, hw 2026-08-30: sync
dropped at boot and white went yellow — blue is the marginal channel at display base
6, its pair on GPIO 8/9 sits beside the clock on 6/7). **No value is DC-neutral
there: 0 of 256.** The two characters are the two legal representations of the same
q_m, `w` and `w ^ 0x2FF`, and that XOR leaves **D8** — the XOR/XNOR flag, part of the
value's identity — untouched, so `ones(w) + ones(w') = 9 + 2·D8` and the residual is
+2 for XOR-coded values, −2 for XNOR-coded, always. A uniform bright fill therefore
drifts ~−1280 per line in all three channels at once, which is why the white-paper ZX
theme and the white 48K boot screen both killed the link. pico-spec's independently
confirmed symptom for the same pairing is "yellow streaks over a WHITE screen" — same
trigger, less of it. **No palette or level choice can fix that**, which is what makes
the single-symbol snap the only lever, and it only exists with the pair at 1.

**Two dead ends from the same session, do not re-derive:**
- **AVI InfoFrame quantization range** (declaring Q=2 Full instead of Q=0 Default,
  hdmi.c `hdmi_build_avi_if_blob`). A no-op here — reverted. The card already carried
  the levels correctly: background `(15,18,24)` → `(14,18,21)`, text `(230,235,242)` →
  `(230,235,238)`, in captures taken both before and after. If a limited→full
  expansion had been happening, 15 would have gone to 0.
- **"It is MJPEG chroma subsampling + DCT ringing."** Wrong. The alternating columns
  are the two characters of the doubled pair; a framebuffer dump settles it in one
  frame, and the dump is the first thing to take — it goes over GDB, not over HDMI,
  so it separates "the UI never painted" from "the link mangled it".

## HDMI audio instability ("звук или картинка срывается") — session 2026-08-09

**ROOT CAUSE + FIX both hw-confirmed 2026-08-09: the line ISR had
flash-resident code on its hot path, and GS/Gigascreen saturate the shared XIP
port.** After the fix, with NeoGS running: worst `dur` over a whole session =
**19 µs** (was 41–54 µs; even GS-off used to be 31–36 µs — the per-IRQ flash
memcpy was costing double-digit µs on every configuration), worst `gap` 34 µs,
skip/dup/und all zero, queue pinned at 64..66. `graphics_get_video_mode()` returns its 88-byte struct BY
VALUE → GCC emits a call to libc `memcpy` (FLASH, 0x1009xxxx) on every one of
the 31.5k line IRQs/s, and the copy loops in `hdmi_di_load` were converted to
flash memcpy calls too (GCC loop-distribute-patterns). RP2350 flash and butter
PSRAM share ONE XIP path and cache: with the GS-Z80 running on core1
(backend=XIP, 3.36M PSRAM fetches/s) or Gigascreen reading its prev-frame from
butter PSRAM, every ISR flash fetch misses the thrashed cache and queues behind
the PSRAM stream. Measured (HDMIAU line, Pentagon idle at 504 MHz): worst-case
ISR duration 33 µs with GS off → **41–54 µs with GS on**, against a 31.75 µs
line period, a 45 µs Data-Island rewrite guard and the 63.5 µs two-line render
budget — hence "sound or picture drops when GS/NeoGS or Gigascreen is enabled".
Note how it hid: the lateness lands on the cheap EVEN-line ISRs (the render ISR
that follows enters nearly on time), so skip/dup stayed 0 while the margin was
gone. Fix: `hdmi_isr_mode` static snapshot (filled in `hdmi_init`, ISR reads a
pointer — the per-IRQ struct copy is gone entirely) + `nf_copy64` (volatile
dest blocks the memcpy libcall) in `hdmi_di_load`. Verified by disasm: every
`bl` in `dma_handler_HDMI` and `hdmi_di_load` now targets 0x2xxxxxxx. **Rule:
anything the HDMI line ISR calls must be RAM-resident — check the disasm, not
the source; GCC inserts flash memcpy into innocent-looking struct returns and
copy loops. `hdmi_irq_max_dur_us` (HDMIAU `dur`) is the regression detector.**

Three changes from the same session, before the root cause was found:

- **ACR N was 4096, now 6144 (48 kHz)**: `hdmi_pick_acr`'s candidate list began
  with a flat 4096 — the recommended N for the OLD 32 kHz rate — and both 4096
  and 6144 divide 25.2 MHz exactly, so the scan always returned the marginal
  one (N=4096/CTS=16800 in every boot log). 4096 at 48 kHz is the exact bottom
  of the HDMI-allowed window (128*Fs/1500); strict sinks size their
  clock-regeneration PLL for the recommended value. Candidate list now puts the
  CEA-recommended N for the configured Fs first (32k→4096, 44.1k→6272,
  48k→6144). Boot log should now read N=6144 CTS=25200.
- **Late-ISR skips now compensate duplicates**: when `isr_gap >= 45` skips the
  `hdmi_di_load(b^1)` set rewrite, the stale set transmits AGAIN. A repeated
  Null/ACR is free, but a repeated AUDIO packet is 4 extra samples the pacing
  never accounted for — a burst of late ISRs (flash_safe_execute freezing
  core1, IRQ storm) floods the sink's FIFO exactly into the known "~0.5 s
  mute". `aq_set_audio[2]` tracks what each set holds; a skipped audio set
  burns one packet of pop credit so long-run delivery stays rate-exact.
- **`HDMIAU:` 1 Hz health line** (ESPectrum::loop → `hdmi_audio_health_dump`,
  no-op unless HDMI audio live): packet-queue watermarks `q=min..max/128`
  (min pinned 0 = producer starved → underrun holes; max pinned 128 = consumer
  starved), `skip/dup` (late-ISR skips / audio duplicates), `und` (pops that
  found the queue empty), `gap/dur` (worst inter-ISR gap and time inside the
  ISR, µs — read against the 45 µs guard and the ~32 µs line period). Same
  lesson as NGS_TRACE: these failures leave no other trace. NB Video.cpp's
  PERF_TRACE block read-and-resets gap/dur too — with both on, each line only
  sees its share.

Diagnosis guide for the next hw session: sound cut + `dup>0` bursts = ISR
lateness (find what blocks core1/IRQs); sound cut + `und>0`/qmin=0 = core0
producer starvation (flash ops, IRQ-off regions); picture drop with clean
counters = link/TMDS-level issue (SOFT_CLK/CLAMP territory), not timing.

### ...and that snapshot froze the PER-MACHINE refresh (hw-confirmed 2026-09-10)

"Pentagon 128 -> ZX Spectrum 128 in the menu: the timings do not switch, F11 does
not switch them either, only a full restart does." Everything the emulator derives
per machine was already correct — `CPU::updateStatesInFrame` (71680 -> 70908),
`ESPectrum::target` (20480 -> 19992 us), the audio set, `VIDEO::Reset`'s line
timing — all re-derived on every `ESPectrum::reset()`. What did NOT switch was the
DISPLAY: the 50 Hz video modes are **per machine** and differ ONLY in `v_total`
(640x480: [1] 644 = Pentagon 48.83 Hz, [2] 628 = 48K/Profi/Scorpion 50.08,
[3] 629 = 128K 50.02; the 720x576 family [4]/[5]/[6] the same way), `VIDEO::Reset`
re-picks the index into `VIDEO::video_mode` on every machine reset — and **nothing
carried it to the driver**. With V-Sync on, `ESPectrum_vsync()` fires once per
display frame, so the display's refresh IS the emulated frame rate: the new machine
kept running at the old machine's fps (with V-Sync off the pacing is right and the
mismatch shows as ~1 judder/s instead).

- **The regression is `hdmi_isr_mode` (f2632b9, 2026-08-09, v1.0.2)** — before it the
  line ISR called `graphics_get_video_mode(get_video_mode())` EVERY LINE, so the
  refresh followed a machine switch for free. Freezing the struct to kill the
  per-IRQ flash memcpy also froze `v_total`. **VGA never had the bug**:
  `dma_handler_VGA` still reads the table per line, and within one resolution the
  50 Hz variants share `vga_pixel_clk` and layout — only `vga_v_total` differs. So
  the broken combination was exactly HDMI + V-Sync.
- Fix: `hdmi_update_mode_timing()` (hdmi.c) publishes `v_total` into the snapshot —
  one aligned 32-bit store, so the ISR either sees it or does not and at worst one
  frame is a line long/short; it REFUSES if any other field moved (that means the
  configured video mode changed, which is reboot-class here). Reached from
  `VIDEO::Reset()` through `graphics_update_mode_timing()`, which is a no-op on
  VGA-only/TV/SOFTTV/TFT.
- Lesson to carry: **an ISR snapshot of state that used to be read live is a
  cache, and every writer of that state now needs a publish path.** Also, when a
  machine-switch symptom survives F11 but dies at a power cycle, the stale thing
  is on the far side of a boot-only init (here: core1's `hdmi_init`), not in the
  reset path — that is where to look first, not at `Config::arch`.

## Gigascreen blends lost after applyPalette (2026-11-24, bench-confirmed, hw owed: `debug/DVp2w-gsblend-1.1.3`)

Owner (eLeMeNt, VGA, Gigascreen On): "wrong attributes show". The blends live in palette slots
17..136 (`initGigascreenBlendLUT`), and `applyPalette` rewrites 0..239 with the plain cube and then
"re-applies" them - but `initGigascreenBlendLUT` is one-shot (`gigsBlendLUTReady`), so once built it
returned at once and every blended pixel showed a cube colour: whole 8x8 cells in a wrong colour.
Callers that hit it: the eLeMeNt leaving its extra video (HGFX / Radastan / KeyLayer use slots 16..239,
`Hgfx` `s_live` off), Hgfx reset, a palette change from the menu (any machine, any output), the palette
preview end. Not VGA-specific. Fix: `applyPalette` calls `rebuildGigascreenBlendLUT()` (ready = false,
then init). The one-shot guard stays for the other callers. Bench: `PICOSPECCY_APPLYPAL=N` (host_main.cpp)
calls applyPalette at emulated frame N; GIGASCRS on the eLeMeNt (FRAM #1D = 01) with N = 2000: before the
fix 7F7F7F/7F0000/FF7F7F became DB0000/926DFF/6D6DAA and red cells appeared, after it the colours stay.

## Gigascreen auto-yield + boot notices (2026-08-13, NOT hw-tested)

The menu commit path never shows `featureBudgetGate`'s free-list (it reboots
mid-batch), and boot-time self-disables only went to `Debug::log` — so on
m1p2 + MIDI + Gigascreen, enabling GS ended in "Apply & reboot and nothing
happens" (either the enable was silently reverted with a 2 s toast, or the
reboot came back with `GS::init` refusing and Config still claiming GS=On).
Two mechanisms fix the two halves:

- **`gatedBudgetCheck` (UiStage.cpp)** wraps all three commit-path `budgetCheck`
  sites (reconcileSubsystems, F_GATED loop, GM.DLS special case). On
  `BUDGET_NEEDS_FREE`, if Gigascreen is enabled and its cost covers the WHOLE
  deficit, it is sacrificed automatically: `put(SET_GIGASCREEN, 0)` (persisted by
  the commit's single save), `pre_gs(false)`, live `GsSubsys` disable (prev-FB
  frees without reboot), `rep.note = " Gigascreen off: RAM freed for <feature> "`,
  then re-check (can only be ALLOW or NEEDS_REBOOT — total free suffices by
  construction, contiguity may not). ONLY Gigascreen gets this: purely cosmetic,
  frees live, one hotkey to bring back (Alt+PgUp — where featureBudgetGate still
  offers the interactive free-list). Auto-disabling DivMMC/MIDI/ZiFi would
  destroy function; they stay a user decision. On vs Auto is deliberately not
  distinguished. Edge: Gigascreen enabled in Config but prev-FB never landed
  ("off this session") frees ~nothing → the re-check refuses again, the enable
  reverts as before, and the Off left behind matches what was already true.
- **Video-mode budget gate (UiStage.cpp commit) + boot self-heal (Video.cpp)**:
  switching to 720x480/576 on a board that cannot place the bigger main FB used to
  HANG on the next boot — `VIDEO::reserveFrameBuffer` fails, `Init()` falls back to
  the legacy allocator path and pico_malloc PANICS, every boot, with no menu to
  undo the mode. Two layers: (a) the commit gates `SET_VIDEO_MODE` — grow =
  Δ(main FB) + Δ(Gigascreen prev-FB, butter-less + want_gs() only), measured by the
  new `VIDEO::fbBytesForVM(vm, &prev)` (pure arithmetic mirroring `fbModeIndex`:
  640x480→77 120, 720x480→86 760, 720x576→104 040; prev 38 560/43 380/52 020);
  needs `getFreeHeap() >= grow + SRAM_MARGIN` (total free is right — the reboot
  defragments, FB is claimed first). Short → Gigascreen yields (same policy/helper
  `yieldGigascreen` as the feature gate) → still short → mode reverts with note
  " Not enough RAM for 720x576 ". (b) `reserveFrameBuffer`'s failure branch: if the
  active mode is full-border, downgrade to the 640x480 sibling (same refresh),
  `Config::save()` (else every boot repeats it), `clearPendingVideoMode()` (no
  "keep this mode?" dialog for a mode that never ran), retry, bootNotice
  "720x576: not enough RAM - using 640x480". The hotkey mode switches (HK_VIDMODE_*)
  only go TO 640x480, so the menu is the only path that needs the gate.
- **`OSD::bootNotice`/`flushBootNotices` (OSDMain.cpp)**: setup()-time failures
  queue one line each (192 B buffer, keeps the EARLIEST on overflow — the first
  failure is the cause); the first `ESPectrum::loop` frame shows them in one
  centered 4 s box, then the mechanism goes dead for the session (mid-session
  failures already report via menu/gate toasts). Wired into `gs_init_failed()`
  (now takes a `why`; GS.cpp reaches it via the C-linkage `osd_boot_notice`
  forward — it does not include OSDMain.h) and both failure branches of
  `GsSubsys::apply` ("Gigascreen off: not enough memory"). Cost: ~250 B .bss.

## Video > Render border = No — the paper scaled to fill the screen (2026-09-27, NOT hw-tested)

The row is **Video > Render border** (`Config::render_border`, Yes = normal border); earlier notes called it "Hide border" — same setting, inverted wording.

`Config::render_border` (NVS `render_border`, `SET_BORDERLESS`, AC_PURE) → `VIDEO::bl_live`,
re-decided at EVERY EndFrame by `VIDEO::blRecalc()` (right after the DS80/GMX/Timex/
TS-Conf mode applies, before `gigascreenModeGate`), so the menu only writes Config.

- **The renderer is untouched; only its destination moves.** While live,
  `MainScreen_Blank*` point `lineptr32` at a 256-byte staging line (`BlState::stage`,
  same x^2 layout as a fb row's content), and the line-completion block of
  `MainScreen` / `MainScreen_Snow` / `_Snow_Opcode` sets `bl_line_done`; `BL_FLUSH()`
  at every exit of those functions (the completion block runs BEFORE the column
  loop, and `_Snow_Opcode` has an early return) scales it with `blExpandLine(curline)`.
  So multicolour, ULA+, Timex hi-colour/screen 1, 16col, snow and the Timex hi-res
  OR-merge fallback all work for free, and guest timing/contention does not move.
  `paper_off` is ignored while live.
- **Ratios, integer-patterned so every character cell is distorted identically**
  (host-checked: each fb row covered exactly once, one pattern per cell): 320x240 =
  5/4 x 5/4, no frame; 360x240 = 11/8 x 5/4 and 360x288 = 11/8 x 3/2, with a 4-byte
  (8 output px) frame each side painted per line with `brd` at line end — a coarse
  border effect survives there. Tables `hsrc[q] = map(q^2)^2`, `vrow[c]` (bit 15 = dup).
- **Not live under** DS80 / GMX 640x200 / Timex hi-res (all `profi_ds80_active`) and
  TS-Conf whole-line modes; TS-Conf ZX mode IS scaled. Gigascreen is SUSPENDED via
  `gigascreenModeIncompatible()` (owner's call — the prev-FB is laid out for the
  bordered row). Border machine parked (`Border_Blank` in EndFrame and Reset).
- **Overlays sit on content, so the scaler carves them** (`blPutRow`): the F8/volume
  rect (same test as TS-Conf), the `OSD::notify` rect (`ts_notice_*`, notify takes
  the carve path via `bandBorderMode()`), and `BL_CARVE_LAMP` / `BL_CARVE_LED` set by
  the corner lamp and `LED::draw`, which also back their cell with `brd` so no frozen
  scrap of picture shows through. Clearing a carve hands the rows back next frame.
- State is ONE heap block (~1.4 KB, `tryMalloc`, only while live). `blExpandLine`
  (540 B) + `blPutRow` (376 B) are in FLASH since 2026-09-30 (they were RAM code paid
  by every session); `-O2 no-unroll no-loop-distribute` keeps libc calls out of them.
  Test ELF `debug/DVp2-borderless-1.0.7.elf`.
- **Hw check owed**: picture at 640x480 / 720x480 / 720x576 on HDMI and VGA; a
  multicolour title; ULA+; snow (48K/128K); F8 stats, F9/F10 volume, FDD lamp, LED
  strip, notify banner over the picture (no blinking); toggling on/off; Gigascreen
  suspend/resume; Profi DS80 / GMX / TS-Conf mode switches in and out; FPS cost.

### Render border = No, stage 1: pair scaler + scanout line map (2026-09-27, NOT hw-tested)

The 5/4 / 11/8 / 3/2 fb-level scaler above gives pixel widths 2,2,2,4 and line heights
2,2,2,4 (480) / 2,4 (576) — uneven, visible in text. Two independent improvements, each
falling back to the old path:

- **Horizontal = packed-pair driver** (`VIDEO::bl_pair_live`, the Timex hi-res recipe:
  the machine's own ZX palette through `profi_ds80_driver_set`). One fb byte = two
  different output pixels, so the scale is in OUTPUT pixels: 640 wide x2.5 (3,2,3,2),
  720 wide x2.75 = 704 px (3,3,3,2) + 8 px frame. `hsrcL/hsrcR` per content byte,
  `profi_pair_lookup[left][right]`. Off (byte scaler) under ULA+, TS-Conf, ATM, Profi,
  GMX machines and where there is no pair driver (TFT/TV/SOFTTV, refused snapshot).
  Every pair-palette site that knew `timex_hires_live` now knows `bl_pair_live` too
  (restoreUiDS80Palette, profiPaletteApplyPending, applyPalette, getBmpPalette).
  `blPairForceOff()` in VIDEO::Reset and ESPectrum::reset (Reset rebuilds the driver
  tables); blRecalc re-arms it at EndFrame. Turning it off never touches the driver when
  another pair owner took over (foreignPair test in blRecalc).
- **Vertical = scanout line map** `graphics_set_vmap(map, v_active)` (HDMI PIO/RAW,
  HSTX TMDS expander, VGA; stub elsewhere). The content still goes into the fb rows as
  before (so plain doubling shows the old picture), and the map re-points display lines:
  576 = exact x3 (rows 3k,3k+2; 3k+1 is the dup), 480 = 3,2,3,2 (rows 5j,+1,+2,+4). The
  map is in BLOCKS (6 lines / 3 rows at 576, 10 / 5 at 480) whose first and last rows
  agree with plain doubling, so a block under an overlay (F8/volume box, notify, FDD
  lamp, LED strip — `blOverlayRows`) falls back to doubling by itself. The whole map is
  dropped by `VIDEO::blVmapSuspend()` in do_OSD / gfxBegin / osdCenteredMsg /
  progressDialog and while CPU::paused; EndFrame re-publishes. Double-buffered; the
  ISR latches it at the frame wrap; a table is freed only after 2 frame wraps
  (`graphics_frame_count`). HDMI ignores it with scanlines on.
- **HDMI ISR generalisation** (the risky part): ISR `line` sets the buffer of line
  `line`, and with a map decides for q = line-1: RENDER when line+1 starts a new fb row
  (into the other buffer), RELOAD when line `line` replays the playing buffer (its island
  set / TMDS island refilled for this line — the old "second play", now also a third).
  Every line still gets exactly one island load; the audio credit accrues one line per
  ISR in map mode (`hdmi_vmap_step`, main RAM — SCRATCH_X had no room: the TMDS build
  overflowed it by 8 bytes inline). Requires every run of equal rows >= 2 lines. Without
  a map `do_render = do_reload = true` and `playing = b^1`: byte-for-byte the old path.
  `hdmi_isl_second_play(o, sl)` takes the scheduling line explicitly now.
  Host models (session scratch): table invariants + a timeline sim of the ISR (correct
  row per line, never renders into the playing/next buffer, one island per line, legacy
  equivalence) — two hand mutations of the formulas each fail it with 60k+ errors.
- Cost: BlState heap 1.4 -> ~4.5 KB (two 576-entry maps). Test builds
  `debug/{DVp2,PCp2-tmds,m1p2}-blscale-1.0.7.{elf,uf2}`.
- **Hw check owed**: 640x480 and 720x576, HDMI PIO + HDMI audio (the island reloads —
  listen for dropouts, Speed Test und/skip/dup), PCp2 TMDS, VGA; picture: even widths
  and heights, no torn lines; F8 box / notify / FDD lamp / LED strip readable; menu over
  the scaled picture; pause; ULA+ title (must drop to the byte scaler); Gigascreen;
  HDMI scanlines on (map ignored, old heights).

## Debug > Paper (toggleable paper rendering, 2026-08-24, NOT hw-tested)

`Config::render_paper` (NVS `render_paper`, default on) → live mirror
`VIDEO::paper_off`. Off = the paper area is not rendered and the border state
machine paints straight through it — the middle rows become full-width border,
per-T-state, so multicolour border effects show what the raster carries "under"
the paper. A border-timing debugging aid (SET_PAPER, AC_LIVE, hook_paper).

- **The border side is one gate, not new code**: `MiddleBorder`'s paper skip is
  exactly `brdcol_cnt += 128; lastBrdTstate += 128` (1 col per `brdcol_step` T
  in every geometry, DS80 included — its 512 px = 128 cols at 4 px/col), so NOT
  skipping paints the same time span through the same fb columns. Both skip
  points (the span `stop` and the `== brdcol_end1` jump) are gated on
  `!paper_off`.
- **The content side is `MainScreen_NoPaper`**: MainScreen's timing skeleton
  (contention `wait_st`, `video_rest`, line advance) with every pixel write
  removed — guest-visible timing is unchanged. All three MainScreen_Blank*
  variants branch to it right after their `brdChange` catch-up, BEFORE touching
  `prevRowContent` (keeps the pw content stream out of the row). It parks at
  plain `&Blank` at lin_end2 — required by `CPU::FlushOnHalt`'s
  `while (Draw != &Blank)` flush; `RedrawPausedFrame`'s guard accepts both
  blanks for the snow case.
- **pw window**: with paper off the border stream owns the WHOLE middle row
  (`pwSegs`), or gigascreen blending loses prev history in the paper segment;
  `paper_off` is XORed into `pw_geom_sig` so a toggle drops buffered rows like
  a geometry change. The DS80 640×480 stats carve in `Update_Border_DS80`
  widens from col 144 to col 84 (the full stats rect) when the machine also
  paints the content columns.
- `hook_paper` only flips the flag + `brdChange`/`brdnextframe` (the border
  renderer erases/hands back authoritatively — same pattern as the FDD lamp);
  `VIDEO::Reset()` re-syncs the flag from Config. Known cosmetic gaps: in-paper
  OSD stats rows (176-191) don't draw while off; an OSD box in the paper area
  is erased only by the next border repaint.

## CPU 630 MHz + core voltage 1.90 / 2.00 V (2026-10-17, NOT hw-tested)

Overclock > CPU clock gained **630 MHz** (PLL VCO 1260 / 2 / 1), Core voltage gained
**1.90 V** and **2.00 V** (NVS `1_90` / `2_00`; Hardware Info's table already had them).
Picking 630 raises the voltage to 1.90 V (the 540 EDGE pattern in resolveConstraints).
- **No twin table needed**: HDMI PIO runs the standard 25.2 MHz modes at divider **2.5**
  (half-integer, the 1.5-at-378 class), VGA PIO at **25** (25.2) / **30** (21 MHz), PWM
  6.25 / 7.5, the VGA big modes at 10 (63 MHz) / 15 (42 MHz) — all exact. HDMI big
  modes and the 90/75 Hz set are not offered at 630 (bigModeClockOk / VM_FAST_CPU_MHZ).
- **`CPU_630_OFFERED`** (Config.h): VGA_HDMI and NOT ZERO2_PIO_USB_HOST (630/48 and
  630/96 are not whole). Elsewhere Config::load folds 630 -> 504.
- **HSTX: 31.5 MHz twins** (`TMDS_630_MHZ` 315, `VMODE_630_BASE` 46, `graphics_630_mode`,
  HSTX builds only): clk_hstx cannot be 126 at 630 (clk_sys/5, CLK_HSTX DIV_INT is two
  bits, 1..4), so clk_hstx = 630/4 = 157.5 MHz and each of [0]..[8] has a twin with the
  SAME line rate and line count as the 25.2 MHz mode — line x1.25 (1000 px for 640 /
  [8], 1040 px for 720), refresh per machine identical, only the horizontal blanking
  grows. Those lines are longer than conv_color's `HDMI_TL_MAX_WORDS` (896), so the
  expander takes two heap line buffers (~8.6 KB, the big-mode path with scale 0); no
  heap = `hdmi_init` returns false with a log line (no picture, no overrun — the big
  modes used to overrun conv_color in that case). PIO HDMI does not use the twins
  (2.5 is cleaner than a wide nonstandard line).
- **VGA on HSTX at 540 AND 630** (no longer folded to 504): `vga_hstx_clk_for()`
  (vga_pwm.h) picks clk_hstx = 126 MHz where clk_sys is 126 x 1..4, else clk_sys/4 —
  135 at 540, 157.5 at 630. The 540 twins [17..24] and 630 twins carry `vga_*` fields
  under `#if VGA_HSTX`: 27 MHz (k 5, 29 PWM levels) / 26.25 MHz (k 6, 13 levels), the
  line chosen to keep the current VGA line rate (640@60 856/832, 640@50 1080/1048,
  720 880/856 px; multiples of 4) and per-machine vga_v_total within 0.07 %. Lines
  over 896 raise vga.c's templates to the boot mode's line (as the big modes do).
  Video.cpp / UiTree pick the twin for VGA too when VGA_HSTX. PIO VGA unchanged.
  `tools/vga_timing_test.c` checks the 540 twins (and the 630 ones when
  VMODE_630_BASE exists); the old fast-set loop now stops at VMODE_540_OFFSET.
- **Butter PSRAM SCK is capped at 135 MHz** (`PSRAM_QMI_SCK_HW_MAX_MHZ`, main.cpp
  psram_retiming): 630/4 would be 157.5. Only 630 is affected (-> /5 = 126).
- Rest follows clk_sys by itself: flash /10 = 63 MHz SCK, PIO SD 22.5 MHz, CYW43
  divider 9, SPI PSRAM, I2S/PWM, PS/2, NESPAD, UART, HDMI ACR (TMDS/10).
- **Latent, not touched**: QMI RXDELAY is a 3-bit field and flash_timing_for() writes
  `rxdelay = divisor`, so it overflows from 504 MHz up (504: 8 -> 0, 540: 9 -> 1,
  630: 10 -> 2, the high bit lands in reserved bit 11). 504/540 are hw-proven like that.
  If 630 crashes in flash code at a voltage that should hold, clamp it to 7 first.
- Test ELFs `debug/{DVp2,m2p2-hstx,PCp2-hstx}-cpu630-1.0.10`.
- Hw check owed: boot at 630 + 1.90 V on HDMI (div 2.5, Dell + capture card) and VGA,
  HSTX twins (sink accepts a 1000/1040-px line; `hdmi: N px line on heap line buffers`),
  VGA on HSTX at 540 and 630 (m2p2: monitor locks, Auto Adjust, PWM colours),
  HDMI audio, a heavy TS-Conf / Next scene, SD + PSRAM under load, then 2.00 V if 1.90
  is unstable.

## CYW43 radio DMA starved the HDMI TMDS FIFO — vendored bus driver, CPU FIFO copy (2026-10-22, hw-confirmed DVp2w)

"Web Archive over the on-chip radio blacks the monitor out" — Pimoroni Pico Plus 2 W in
a Pico DV base, Next at 720x576, 504 MHz; ESP-01 on GP0/1 fine, 640x480 fine, Pentagon
reported fine. `hdmi: TMDS FIFO underrun in N of M frames` 1-9 a second whenever the OSD
was open with the radio up (the catalog's index reads from SD made it worst) — the 8-word
TMDS FIFO (~160 ns) running dry; a strict sink loses lock on that.

- **Fix**: `src/net/cyw43_bus_pio_spi_speccy.c` = the SDK 2.3.1 `cyw43_bus_pio_spi.c`
  compiled INSTEAD of the SDK's (cmake/wifi.cmake strips it from `cyw43_driver_picow`;
  the file is an empty TU on non-W boards), with the gSPI words fed to / drained from
  the PIO FIFOs by core0 (`CYW43_SPI_CPU_COPY`, bswap per 32-bit word as the DMA did).
  No DMA channels for the radio at all. core0 only ever busy-waited for them, so nothing
  is slower; hw: zero underruns in the same session, download speed unchanged. The DMA
  path stays under `CYW43_SPI_CPU_COPY=0`. Also in the file, kept but measured NOT to be
  the cause: busy-polls paced every 256 cycles by a NOP pause, `dma_channel_abort` only
  for a busy channel, the radio preferring pio0 over the SDK's first-fit (which put it in
  pio2 with the HDMI SMs). Boot log: `cyw43 bus: pico-speccy driver (CPU FIFO copy, …)`
  and `cyw43 bus: pioN smN, dma A/B`.
- **The mechanism inside the DMA engine was NOT established** — only that triggering and
  running two low-priority channels beside the four high-priority HDMI feeders does it.
  `bus_ctrl` priority was set, no DMA touched XIP, the line ISR was on time (gap 34 us,
  dur 23 us) throughout.
- **Why "only Next / only 576p / only with the menu"**: with the machine running,
  `WifiNet::poll` runs from `ESPectrum::loop` at one raster phase per frame; from
  `uiIdle` it runs at random phases, 95 % of them in active video. The other two are
  most likely degree, not mechanism — not re-checked after the fix.
- **How it was found, in order (each a build + a hardware run)**: ISR gap/dur in the
  underrun line (ISR exonerated); BUSCTRL counters (FASTPERI contested went 3k → 900k
  with core0's polling — a red herring: throttling the SD and radio polls cut it to
  150k and the underruns stayed); per-master activity counters (radio xfers tracked the
  underruns); stall raster lines (random → not structural); then the one that worked:
  **core0 tags its code sections in a byte, idle core1 polls the video SM's TXSTALL
  flag every ~200 cycles and buckets each hit by the tag** — 100 % inside
  `cyw43_spi_transfer`; splitting that tag put the densest cluster at the DMA trigger.
  The diagnostics were removed again; `hdmi_tmds_stall_log` keeps ISR gap/dur and the
  four BUSCTRL counters in the underrun line (`fastperi cont/dn/up`, `xip stall`,
  `prio`), cheap and enough to separate "the bridge is busy" from "nothing on the bus
  explains this". The probe pattern is the thing to rebuild first on the next
  "DMA feeder starves" report; counters alone cost five rounds here.
- Owed: Pentagon and 640x480 on the same build (the "only Next" claim is pre-fix), the
  other W boards (`m1p2ws`/`m2p2ws`: radio ≥ GPIO32, the pio0 preference falls back to
  the SDK search when pio0 is VGA's), and a long download for throughput.

## Packed-pair modes in the x4 / x3 / x1.5 scalers (2026-11-05, x4 fix hw-confirmed DVp2w 2026-11-05)

Pair modes (DS80 / ATM hires+text / GMX / TS TEXT / Timex hi-res) store one fb byte =
pair slot (L, R), 2 source px. The integer scalers repeat whole BYTES, so:
- **x2 (640x480, 720x576)**: byte -> 2 px = L R, exact 1:1.
- **x3 (1280x720, 1440x576, 1024x768 x3, PIO)**: x3 page `[L L R R]` -> L L R / L R R,
  source widths 2,1,1,2 (x1.5 cannot be integer); in an 8-px glyph cols 0,3,4,7 are
  double, so the middle of a letter is fat. Inherent, no 4-word slot pattern fixes it
  (even byte reads words 0..2, odd 1..3). The HSTX expander x3 did
  L R L | R L R (doubled glyph strokes, owner's photo of the Profi menu at 800x600 x3,
  2026-12-20): `hdmi_big_line` now picks the slot half per mode and
  gives the PIO pattern, hw-confirmed 2026-12-20 (`debug/UVp2w-x3pair-1.1.7`). No separate loop on
  purpose: +126 B there moved the Z80 registers over 0x20040000 (24 B of slack).
  **VGA x3 / x4** (`vga_big_scale`, dma_handler_VGA) repeated the pair the same way; fixed
  2026-12-20 with a pair loop (x4 L L R R, x3 as above), NOT hw-tested,
  `debug/UVp2w-vgapair-1.1.7`. Its RAM came from the handler's own duplicates
  (`vga_bg_line`, `vga_row_tables` are now one copy each): -76 B in total.
- **x4 (1024x768 x4)**: the byte twice gave **L R L R** (owner: "lost the second
  pixels"). Fix: `hdmi_pair_solid[256]` (heap 512 B, built in
  `hdmi_set_profi_ds80_mode`): pair slot -> its (L,L) and (R,R) solid slots, so x4 emits
  L L R R. Both the PIO ISR (x4 branch) and the expander `hdmi_big_line`. ISR +72 B,
  SCRATCH_X 3908/4096. x4 still shows only the centre 256 of 320 bytes = 512 of 640
  pair px. Test ELF `debug/DVp2w-x4pairs-1.1.2`.

## Video > Frame skip (2026-11-22; TS-Conf hw-run DVp2w fskip3, the rest NOT hw-tested; host-checked 48K)

Replaces Options > Frameskip (`Config::throtling`, nvs `throtling2`), which never
skipped a frame: with the last frame's idle under its 1-3 ms it left the frame's
SOUND unfinished (the end-of-frame AY/beeper/DAC fill in ESPectrum::loop). Now
`Config::frame_skip` (nvs `frame_skip`, default Off), rule from pico-amiga (main.c
there, A1200): a frame that starts over 1 ms behind its time is emulated but not
drawn, at most 4 in a row (then one is drawn whatever the delay).

- Decision: `ESPectrum::frameSkipDecide()` (flash) once a frame at the top of
  `VIDEO::EndFrame`: lateness = the ending frame's overrun so far + the pacing debt
  (`s_debt`, now file scope; V-Sync on: the overrun alone). Result in `VIDEO::skipLate`
  for the frame that begins. `[SKIP] n frames not drawn in t ms` once a second while
  it skips; `g_frame_skips` counts. Host: `PICOSPECCY_SKIP=N` forces N of every N+1.
- Classic path (ZX family, Pentagon, Scorpion/GMX, Profi DS80, Timex, ATM, TS-Conf ZX):
  the beam chain keeps its timing - `paper_skip` sends `MainScreen_Blank*` to
  `MainScreen_NoPaper` (contention, MOON_LINE_PUB, line hand-back as MainScreen);
  whole-line counters (ATM EGA/text, 16col, eLeMeNt turbo) are parked at Blank with
  `ts_line_t` = MAX (`lateSkipPark`, flash); TS-Conf whole-line takes the maxSpeed
  skip branch as is. Border machine parked (Border_Blank); the first drawn frame
  after a skip sets `brdnextframe` so its border is repainted whole at its end.
  Not with Gigascreen (the blend pairs N with N+2 = same page), VDAC2, HGFX.
- Next: `NEXTVID::skipFrame` with the autoskip's `coherent` exceptions.
- SAM: `Sam::frameStart` arms no rows (and no change log). Enterprise: `Nick::skipPx`
  per line - `skipSpan` moves ld1/ld2 as slotT would and runs the run's last slot into
  scratch (data bus); LPB slots, IRQ, VSYNC unchanged; the pair-driver decision of a
  skipped frame is kept. eLeMeNt HGFX pair frames: the existing GS-behind skip branch
  (never two in a row).
- Counting (round 2, `debug/DVp2w-fskip2-1.1.3`): a machine that cannot skip is asked
  and draws anyway, so only `VIDEO::skipTaken` (set by the renderer that did skip)
  counts: `[SKIP] n frames not drawn (m late) in t ms`, m > n = asked, not taken.
  Round 1's line counted the asks: on eLeMeNt HGFX mode 3 (HAMCOLOR, hw log
  2026-11-22 21:39) it said ~10/s while nothing was skipped. F8 (OSD 2) shows
  `FPS / DRW` (frames drawn a second) instead of `FPS / FND` while the option is on.
- eLeMeNt HGFX outside the pair modes (round 2): a late frame end with core1 still on
  the last picture neither waits (that wait was ef up to 24 ms in the log) nor posts a
  draw; runs still flushed, `s_fbDirty` kept. The worst frames in that log were mostly
  Z80-bound (cpu 24-30 ms with ef < 1 ms): no skip helps those.
- F8's FPS is a 10-frame window: catch-up pacing keeps the 60-frame period at 20.5 ms
  (48.8 FPS, [NEG3]) while single 25-35 ms frames show as ~40 for one window.
- TS-Conf (round 3, `debug/DVp2w-fskip3-1.1.3`): round 1 parked the whole-line renderer
  at Blank (the maxSpeed skip). tsDrawTick is more than the renderer: it completes the
  TS DMA (`TsConf::dmaLineTick`), applies the beam-scheduled palette and publishes the
  MoonSound line - with it parked the frame rate FELL (hw log 2026-11-22,
  demorama_TS at 14 MHz, round-1 build). Now `ts_skip_render`: the tick and the row
  counters run, no row is rendered or posted. ATM and 16col ticks only render: they
  stay parked (lateSkipPark). The maxSpeed skip still parks TS-Conf (not touched).
- F8 (OSD 2): FPS / FND / DRW over a rolling 50-frame window, still redrawn every 10
  frames (that period drives the other F8 pages too); reset after a > 0.5 s gap.
  Host: 48K, PICOSPECCY_SKIP=1 -> `FPS 50.08 / DRW 25.04`.
- Round 4 (`debug/DVp2w-fskip4-1.1.3`): lateness = overrun at EndFrame + the last
  frame's tail after it (`s_postLast`: frame-end sound mix, NeoGS, I/O) + debt; the
  `[SKIP]` line prints every second while the option is on: frames, not drawn, late,
  over / post / debt avg/max, vsync. hw 2026-11-22, eLeMeNt NETHER at 28 MHz in HGFX
  mode 4: `30 frames, 3 not drawn (24 late) | over 12000 post 1500 debt 17000` with
  [NEG2] cpu 38-46 ms, ef 0.3 ms - core0 is the Z80 alone (the picture is core1's), so
  there is nothing to skip; F8 FPS 28.7 / DRW 26.4 is the emulation's own speed. Frame
  skip cannot help a CPU-bound frame; only a slower emulated clock would (pico-amiga's
  fast-RAM throttle), not done.
- eLeMeNt HGFX, round 5 (2026-11-24, PF2026 at 378 MHz, hw): the frame end waited for
  core1 whole when core1 was on a full redraw (the HAM re-check moves palette slots twice a
  second, a full draw is 17-21 ms of core1): ef 25-36 ms behind a short Z80 frame, and the
  skipLate branch never saw those frames (the lateness is decided at the frame start).
  Now, with the option on, `Hgfx::frameEnd` waits at most what the frame still has of its
  target and otherwise gives the draw up (s_fbDirty kept, VIDEO::skipTaken), at most 3 in
  a row (now `Config::frame_skip_max - 1`); the HAM re-check sets `s_fullDraw` only when
  slots actually moved (`s_hamWrote`), and while the machine is behind (skipLate or idle <
  3 ms) it waits for a frame with slack instead of running every 0.5 s (a palette change
  of the picture itself, `s_palDirty`, still runs at once). hw: ef of the worst frames 25-36 -> under 1 ms typical (one 24 ms), FPS
  unchanged - because the frames are CPU-bound, see below.
- **What a CPU-bound eLeMeNt frame is made of** (PERF_HIST core0 PC samples, PF2026 car part,
  378 MHz, NeoGS off, 2026-11-24): exec_nocheck_elm 25 %, chunkyWriteRows 24 % + memcpy 9 % +
  execRun 6 % + fdmaRun 3 % (the demo's FastDMA into VRAM), Ports::output 6 %, HDMI audio
  sample write 5 %. CPU::loop 21 ms average of a 20.5 ms budget, peaks 34-43 ms, 33-37 late
  frames/s, 9-14 skipped/s; identical with the SD at 25 or 42 MHz and with NeoGS off. Nothing
  in it is picture work a skip could drop (the picture is core1's, 4-6 ms); the music breaks
  up because the guest runs behind real time. 504 MHz runs the same part at 16.3 ms / 49 FPS.
  The lever left on core0 is the FastDMA-to-VRAM path (~8 ms/frame here), or the guest slowed
  evenly (pico-amiga's throttle) - the owner judged the even slowdown (frame skip off: 41.8 FPS)
  worse than the skips.
- **FastDMA rounds, PF2026 car part at 378 MHz (2026-11-24, hw DVp2w, PERF builds fdma1..fdma6):**
  - Blit rows (`chunkyWriteRows`, 8 B, ~2 400 a frame) into PSRAM go through the
    non-allocating alias (`psramRow8`: clean the line(s), two word stores to
    XIP_NOCACHE_NOALLOC, invalidate): no line fill, no write-back. Gate on the ROW's address,
    not the buffer's - a row in the SRAM half took a maintenance op on an SRAM address = bus
    fault (fdma2 SIGBUS, BFAR = XIP_MAINTENANCE_BASE + SRAM). PERF self-check: every 64th row
    read back cached, `[HGFX] nc: ... bad 0` on every run.
  - COPY runs (`execRun`, whole mask) into PSRAM the same way (`psramCopyRun`), only when
    source and destination do not overlap (HE2025's replicating copy reads what it wrote).
  - The arena half follows the blits: their traffic counts x8 in `s_use` (scattered 8-byte
    stores cost ~3x a sequential draw byte), and buffer 1's half ends on an 8 KB slot boundary
    so a chunky window never straddles it (no `windows reach past the arena` bounces).
    hw: `h1=1` after the first half-second, rows 2.0 -> 1.25 ms.
  - FRAM / flash write-back (`ElmFlash::flush`, 20-27 ms of SD inside a frame) only on a frame
    with 3 ms of slack, at the latest 30 s after the first dirty mark.
  - Frames skipped in a row: `Config::frame_skip_max`, for frameSkipDecide and the eLeMeNt
    frame-end give-up alike. Was a "Skip up to" 4 / 8 / 16 menu row (nvs `frame_skip_max`);
    removed 2026-11-24 (owner), now a constant 8. An old nvs key is simply ignored.
  - Tried and REVERTED (fdma3): the beeper tail in RAM + rdPtr / Elm::memRead in `.elmovl`
    (owner: the sound got worse; not isolated which part).
  - Verdict on the numbers: at 378 the car part is bound on BOTH cores (core0 loop 21-22 ms,
    core1 busy 18-19 ms of 20.5: draw 10 + SD read-ahead 2-3); the rounds move PSRAM cost
    between them. 504 MHz runs it at 17.8 ms / 49 FPS. A log with the heavy part at 504 is
    not a 378 comparison - check `clk_sys` in the `[SD] high speed:` line of the boot that ran it.
- [NEG2] cpu/post trap (fixed 2026-11-24): cpu was the delta of cpu_frame_us, which the PERF
  stats zero every frame inside EndFrame - the delta was the difference of two frames' loop
  times and "post" absorbed the rest (25 ms of phantom tail, chased with seven tail timers
  before the PC sampler named the Z80). cpu is now n3_c1 - n3_c0; [NEG2+] prints pre/loop,
  the Z80 slice timers (Next-shaped loops only - zeros on the eLeMeNt) and the tail split.
- Cost: SRAM +313 B (EndFrame +216, MainScreen_Blank* +60, flags/veneers).
- Host check: 48K TT48 with `PICOSPECCY_SKIP=1` - drawn frames correct, the shots
  differ from the no-skip run only in the FLASH phase (which emulated frame the shot
  caught). Owed on hw: Pentagon/128K heavy titles, TS-Conf, ATM EGA, Profi DS80, SAM,
  EP, Next, eLeMeNt HGFX - picture and border after skips, sound kept, FPS.

## Profi/Karabas DS80 raster = Karabas RTL window; paper at line 55 (2026-11-26, host-checked vs owner's Karabas GO video, NOT hw-tested)

Owner report: Karabas ROMain Test&Tools > Palette Test showed a solid band on the right and on top.
Reference: Karabas-Pro `profi_video.vhd` (DS80: 24 MHz bus / 8 = CPU 3 MHz, 768 h/line, 4 h per T,
v_cnt steps at h=591, INT v=257 h=657) and the owner's Karabas GO capture
`debug/2026-11-26 12-34-36.mp4` (Palette Test, profi513.tap).
- Visible window after INT: border line phase 15.75..167.75 T, i.e. 12.75..164.75 in our T
  (Ports::output sees OUT (n),A at its 8th T, the port latches ~3 T later); lines 39..310,
  paper v=0 = line 55 phase ~30, 16-line top/bottom borders. The GO shows exactly this
  window (152 T x 272 lines), black around it.
- Columns: `Update_Border_DS80` times only cols [DS80_VIS_C0=3, DS80_VIS_C1=155) (col c <->
  phase c + 10, now c + 13, see the 2026-11-28 entry below); the rest of the row (h-blank + 720x576 pads) repeats the edge tact. Before,
  cols 155..159 were timed and the pad copied col 159 = the test's colour switch at 166.
- Rows: TS_SCREEN_PROFI_DS80 48 -> 55 was tried and REVERTED the same day (owner: the tests
  paint 288 lines = our window, see docs/ds80-line-palette-plan.md round 4); the paragraph
  below is the Karabas-window measurement, now the Black mode of Machine > Profi/Karabas > Options > DS80 edges
  (default Timed = everything, as before); Black = the whole Karabas raster: paper 55 + its
  window (cols 4..155, rows 8..279 of a window starting on line 31); Timed = paper 48, all timed.
  **2026-11-26 later: Timed moved to paper 55 as well** (owner, mcprofi3 Palette Test: Timed
  had 7 more lines of squares above the yellow band than Black / the GO). Both modes now share
  the Karabas raster; Timed = the whole 288x180 window timed, Black = the crop. Host-checked
  (yellow at y=130 in both), hw-confirmed 2026-11-27 on m2p2 (`debug/m2p2-ds80p55c-4MB-1.1.4`, with the re-patched Palette Test). profi513
  on the GO: its coloured tile row fills the whole top border and ~8 lines of the bottom one,
  then black (effect over); at line 48 our paper cut the top row to 9 rows with a grey row
  above. Now identical. The 720x576 band has 24 rows, the machine shows 16: rows outside
  DS80_VIS_ROW0..1 (8 / 279) repeat the nearest visible row (`ds80Put`).
- mcprofi2016's tile rows no longer line up with the paper edges (its "aligned at 48" was an
  emulator-side fit). Horizontal border jumps by a few T per launch on the GO (owner: we used
  to have that, fixed by the FlushOnHalt phase snap) — the column calibration is within it.
- Cost: SRAM `.data` +304 B (ds80Put 480 B, Update_Border_DS80 304 B, carve helper 120 B;
  was 600 B in one function; always_inline carve checks made it 2.3 KB). All bl in RAM.
- The Palette Test itself rewrites palette cells 0/1 on EVERY line (#7E at phases 177 and 12,
  i.e. in h-blank), so on the GO every line has its own colour across the whole screen, paper
  included. Was two colours a frame (palette at vblank only); now the DS80 row palette,
  `docs/ds80-line-palette-plan.md` (HDMI PIO/HSTX-raw + host; VGA still per frame).
  hw-confirmed DVp2w 2026-11-26 (stripes straight, IDL 3300, ~0.5 ms faster than HEAD on the
  test: A/B numbers in the plan).
- Frame length: was 69888 T in DS80 (364 lines of 192 T = ZXMAK2's 3.5 MHz Profi), Karabas
  59904 T (312 lines, 3 MHz). **Now 59904 for every Profi romset (2026-11-30), see "DS80 clock"
  below.**
- shockmpr runs in the STANDARD screen (224 T lines), unaffected by this: it paints the border on
  lines 40..288 (our 360x288 window starts at line 8 -> top 32 rows never painted), and every
  other line OUTs at phase 169 = paper end, so the right border shows the next line's colour.
  Karabas runs the standard screen on `pentagon_video.vhd` timing; ours is a Profi 69888 frame
  with paper at line 56. DROPPED (owner 2026-11-26): shockmpr runs right in no emulator and
  the hardware it was written for is unknown — not a reference.
- Build: `debug/DVp2w-lpal-1.1.4` (raster + row palette + DS80 border span, 13:20:51), hw-ok.

### DS80 row palette vs Scanlines: refusal no longer sticks (2026-12-15, NOT hw-tested)

Owner: Scanlines on (Darkest) -> Palette Test goes two-colour; Scanlines back off -> still
two-colour until F11. The first half is a limitation: the HDMI PIO `hdmi_lpal_enable` refuses
with `hdmi_scanlines` (also CRT grille, x3/x4/pad modes, a non-pair conv program; the HSTX
build refuses only CRT/big scale), so the test falls back to the per-frame palette. The second
half was a bug: `lpalStart` set `s_lpRefused` for the DS80 session and only
`profi_ds80_driver_set(false)` (DS80 off; F11 does it) cleared it. Now
`restoreUiDS80Palette()` (the menu closing over DS80, where every one of those settings is
changed) clears it too, so the next mid-frame write asks the driver again. Not in
`profi_ds80_driver_set`: a refused guest keeps `profi_palette_dirty` and pushes every frame.

**Scanlines no longer refuse (hw-confirmed 2026-12-15 by the owner, `debug/UVp2w-lpalscan2-1.1.6`, linked 16:45).**
`hdmi_lpal_enable` no longer checks `hdmi_scanlines`; scanlines toggled live with the row
palette on just switch the ISR branch. VGA never refused scanlines; HSTX never did either.
In the ISR, `line` is the value AFTER its `++`: the ISR with line L chooses the buffer of the
line that plays NEXT. With scanlines the even ISR 2r chooses grey and renders row r
(y = line >> 1), the odd ISR 2r+1 chooses row r's buffer, so row r plays once and its page
word must come from ISR 2r+1: `(line-1)>>1` (the pair formula `(line-2)>>1` gave row r-1).
The odd ISR (idle with scanlines) writes row r into set r & 1 while the grey line plays.
The grey slot (244) is the same on both pages and outside pair_lut.

- First cut (`debug/DVp2w-lpalscan-1.1.6`) kept the pair formula: hw DVp2w, every row
  showed the row above's palette (owner: stripes out of step, on the monitor too).
- Found with a one-shot `[LPALD]` diagnostic (1 Hz from `hdmi_lpal_base`, removed after
  the fix; `debug/UVp2w-lpald-1.1.6` has it): where the line data DMA reads at both ends of each set write.
  Scanlines on: `2>2` on ~13.9 k writes/s (grey buffer at both ends), dmax 9 us, late 0,
  so the ISR runs one line later than the first cut assumed. The data DMA is only a few
  bytes ahead of the pins, so its read address is a fair "what is on screen now".

### DS80 row palette in the big modes (2026-12-20, `debug/UVp2w-lpalbig-1.1.7`, build 18:31:09)

hw: x4 and HDMI PIO x3 (`debug/UVp2w-lpalx3-1.1.7`) confirmed by the owner 2026-12-20 (board, the
output of the x4 run and the x3 resolution not stated); x2, the other outputs and other machines in
PIO x3 (new converter program) NOT reported.

The Palette Test fell back to two colours a frame in x2 / x3 / x4: all three drivers refused.
- **HSTX, VGA: every big mode.** The pair table is read when a row is rendered, so the big
  branch calls `hdmi_lpal_row_x(y)` / `vga_lpal_row(fy)` before its render.
- **HDMI PIO: x4 and x2-pad.** `hdmi_lpal_line` has one schedule now: q = line - 2 (line - 1
  with scanlines) is the active line whose row plays on line+1, row = vm[q] or q >> 1; the
  page word comes from it, and the set is written when that row is new. The first shown row
  also takes the entries of the rows cut off above it (v_offset). A model of the buffer /
  page / set order (x4, x2, pairs, scanlines, odd and even v_total) had no race and no wrong row.
- **HDMI PIO x3 (800x600 x3, 1024x768 x3, 1280x720, 1440x576), hw-confirmed 2026-12-20,
  `debug/UVp2w-lpalx3-1.1.7` (build 18:39:07):** the x3 block gets a second 8 KB palette
  set. x2 / x4 need none: their two 4 KB pages exist anyway for the CRT grille and hold the
  same colours with it off. The set is allocated once, at boot, and only when the machine
  is a Profi / Karabas then (`hdmi_x3_two_sets`, VIDEO::Init): a live switch to Profi from
  another machine keeps the per-frame palette until a restart (`hdmi_lpal:` log line).
  Converter: 22 instructions, the PIO block is FULL in x3 modes (22 + 10). The set is the
  instruction at `HDMI_CV3_PAGE_AT` (`in null,1` / `in osr,1` with OSR = ~0); the control
  slots moved behind the sets, their address sits bit-reversed in Y's free high bits
  (`hdmi_cv3_y`, `mov osr, ::y`). Other machines: the block is 9.8 KB, was 11.4 KB.
  Host model: 5.4 M checks over every 16 KB block of SRAM, both sets; the row schedule
  model has no race at x3 and at 1440x576 (x2 down).
- CRT mask still refuses everywhere.
- Three separate branches cost +116 B and moved the Z80 registers over 0x20040000; the one
  formula is +4 B.

### DS80 pads striped after a hot key: clearDS80Padding (hw-confirmed 2026-12-15 by the owner, `debug/UVp2w-ds80pad-1.1.6`, linked 17:19)

Owner video `debug/2026-12-15 16-50-58.mp4` (Palette Test, 720x576): each F9/F10 press
striped the 720x576 pads for 1-2 frames (the bottom band, then the top band and the upper
side pads), then teal again.

- Cause: every `do_OSD` (hot keys included) ends in `DS80Guard` -> `VIDEO::clearDS80Padding()`.
  That memsets the bytes outside the 256 content bytes of EVERY row to 0. Slot 0 is the pair
  (cell 0, cell 0), and the Palette Test recolours cell 0 on every line, so the pads showed
  the row effect until the border machine painted them over.
- The function predates the DS80 border geometry. Now that geometry is always live and
  every non-content byte belongs to `Update_Border_DS80` (timed border, edge-tact pads,
  slot 255 in Black).
- Fix: under `ds80BandMode()` it only sets `brdnextframe` (do_OSD's caller sets it too).
- Host: F1 menu open/close over the Palette Test leaves no residue in the next frame
  (640x480). The host has no 720x576 pads, and F10 never shifted the effect there
  (1 line a frame before and after the press).

### DS80 border phase from the VHDL, HALT snap removed (2026-11-28, NOT hw-tested)

Owner: the old fit (TS_BORDER_240 = 10570 + Profi HALT-wake phase-0 snap in `FlushOnHaltTo`)
was a hardcode. Derived from Karabas-Pro `profi_video.vhd` + `t80se/T80a.vhd` (derivation in the
Video.h comment): border at the paper's left edge sampled 55*192 + 29.75 T after INT; #FE
latched 8.06 T into OUT (n),A (T80a drops /WR in T2, not T3 as a real Z80); INT served 1.06 T +
HALT phase (0..3) after INT. -> TS_BORDER_240 = 10573, _288 = 5965, TS_SCREEN 10585; snap
removed (all archs now keep the HALT's inherited phase, so the per-launch 0..3 T jitter is back,
as on the GO). The old 10570 + snap equals hw with a 3.7 T latency (inside 1..5).
lpalRecord's row base moved with it (tStatesBorder - 13), so the row assignment is unchanged.
Unknown: CPU clock vs h_cnt phase inside a T (+-0.75 T).
Host bench (one launch, deterministic there): mcprofi2016 and profi515v5 border 1 T (4 px) left
of the old fit, paper unchanged. Test build `debug/DVp2w-ds80vhdl-1.1.4` (build 23:15:18).

### DS80 border 1 T later: 10573 -> 10572 (2026-11-30, hw-confirmed DVp2w)

prof_v12fin.trd (author synchronises the 0..3 T HALT phase, calibrated on the 59904 T Karabas
frame — see "DS80 clock") draws squares across the border/paper edge. On the VHDL fit they were
offset; with the border 1 T (4 px) later they line up (owner video `debug/2026-11-30 17-04-15.mp4`,
test build `debug/DVp2w-ds80brd1-1.1.4`). `TS_BORDER_PROFI_DS80_240` = 10572, `_288` = 5964;
`TS_SCREEN_PROFI_DS80` (paper) unchanged at 10585. This settles the "+-0.75 T unknown" of the VHDL fit.
lpalRecord / the last-row clamp keep their absolute T through `DS80_ROW_BASE` 13 -> 12, so the
Palette Test row assignment is unchanged (not re-checked on hw).

### DS80 clock: 3.0 MHz, 59904 T, AY 1.5 MHz (2026-11-30, hw-run DVp2w on prof_v11fin; Palette Test, AY pitch, CP/M disk NOT hw-checked)

Karabas-Pro VHDL: `#DFFD.7` (DS80) drives `clk_ctrl` (karabas_pro.vhd:583), the whole bus goes
28 -> 24 MHz. CPU = bus/8 = 3.5 / **3.0 MHz**, AY/TurboSound = `ena_div16` = 1.75 / **1.5 MHz**
(SAA1099 is on a fixed `clk_8`). DS80 raster 312 x 192 = **59904 T** (`pcpm_v_end 311`,
`pcpm_h_end 767`, 4 px/T); ZX mode = `pentagon_video.vhd` 224 T x 320 (Pentagon) / 312
(classic). Both frames last 19968 us, so host pacing, HDMI and samplesPerFrame do not change.
INT in DS80: line 257, h 657..767 = 27.75 T -> `INT_END_PROFI_DS80 28`; INT -> paper = 312-257
= 55 lines, the raster constants above stay. Owner: every Profi romset, AY 1.5 MHz as hardware.

Code: `Profi::clockSet(on, frameEnd)` / `Profi::clockAudio()` (machines/Profi), `Profi::ds80Clock`
read by `CPU::updateStatesInFrame`. Switched with the DS80 geometry: EndFrame activate /
deactivate (frameEnd: the length change folded into tstates and prev_tstates, as
`nextRasterApply`), VIDEO::Reset (DS80 branch on, every other branch off). clockAudio:
AY/Covox divider 112 -> 96 (624 samples: both exact), tstatesPerSampleFP, chip0/chip1
`set_chip_freq(1500000)` (AySound tacts = 6 a sample at 31250 Hz, was 7 = 1.75 MHz), WD byte
time `wd_step_t` 112 -> 96 T (32 us; was the WD177XSTEPSTATES constant, now a RAM byte, the
hot-path divisions are inline `udiv`). Re-applied after the audio re-init in setup/reset and
after TurboSound allocates chip1 (Subsystem.cpp). Timed 720x576: the frame ends 7 rows before
the window does (lines 312..318 = after the next INT): `ds80_vis_r1` clamps to row 280, the rows
below repeat it. ROMain 2.A1 Palette Test patch reverted to stock (`B=#24`, `IX=#0112`, lines
37..310) — the patched 31..318 would run past INT and miss its HALT.
RAM (DVp2w nm -S): +12 B total (EndFrame +20, FDDStep +8, a clockSet veneer +8, two bytes).
Host bench, prof_v11fin.trd (its v11 IM2 sync, `CALL #E541`: two INTs caught in a 7T
`LD A,(HL)` run and a 5T `RET NZ` run, calibrated for exactly 59904 T + 19 T IM2 ack): INT now
taken at #E57C / #E5A7 with halted=0; at 69888 both stages fell through to plain HALTs, so the
0..3 T per-launch jitter stayed. Model of all four HALT phases: one final phase at 59904, 2-3
at 59904 +-4. profi513x/514x (288-row copies) will now miss INT at line 312 like on hardware.
Test build `debug/DVp2w-ds80clk-1.1.4` (build Nov 30 10:58:00).
Not a bug (owner 2026-11-30): the 6-line strip of coloured tiles under (and over) the paper in
prof_v11fin — its tile band is 14 x 18 = 252 lines (lines 49..300 after INT), symmetric around
the 240-line paper (55..294, the VHDL raster). The program's own geometry, not a raster offset;
the clock change does not move it (192 T lines either way).

### DS80 F8 stats torn into stripes: drawStats every frame (2026-11-30, hw-confirmed DVp2w on ds80st3)

Owner (prof_v11fin, DVp2w, ds80clk): the F8 box flickers, horizontal stripes over it. A
`[STPROBE]` build (rect compared with drawStats' own result before each redraw, text-update
frames skipped) on hw: 0 foreign writes over 400 frames (one 1810-byte hit = the DS80
activation fb clear), lpal=0 — the fb was intact. The stripes were the redraw itself: DS80
called drawStats EVERY frame (from the days before the carve), and drawStats paints the paper
(`fillRect`) first and the text after; HDMI scanning rows 266..285 between the two shows the
text torn. With core0 busy ~19 of 19.97 ms (`[NEG3] el=19000`) the redraw sat on the same
scan phase every frame. Fix: `OSD::keepStatsDS80` redraws only when the rect differs from
the copy drawStats left (3 KB, tryMalloc; no memory = the old every-frame redraw). Every
writer carves the rect (Update_Border_DS80 / span, the content renderer's skip_stats_row).
Test build `debug/DVp2w-ds80st2-1.1.4` (build Nov 30 11:34:27).
Round 2 (owner on ds80st2: "still there, but less"): the 10-frame text update still did
fillRect + text. drawStats now writes the text cells only while the box is intact and the
paper colour unchanged (drawChar paints each cell's background: every pixel goes straight to
its new value); a mismatch = full redraw, counted: `[DS80] stats box redrawn N times in 250
frames` (host: 1 = the activation clear). Test build `debug/DVp2w-ds80st3-1.1.4` (build Nov 30 11:40:17).
hw (owner, DVp2w, prof_v11fin + F8): stable; the log has no `stats box redrawn` line.

### DS80 F9/F10 volume box flickered at 59 Hz: it was not carved (2026-12-15, NOT hw-tested)

Owner video (Karabas/Profi DS80, 1024x768 @59 = CPU 540, V-Sync off; at 50 Hz fine): the VOL
box now and then shows the paper under it for one frame (the phone's rolling shutter makes it
look like a horizontal cut). The volume box was left out of every DS80 carve
(`(OSD & 0x03) && !(OSD & 0x04)` in the content renderer's `skip_stats_row`,
`ds80_osd_carve`, `osdBoxCarved`) and instead `ESPectrum::loop` called `drawVolumeBox()`
every frame. The renderer overwrote it each frame; at 50 Hz with V-Sync the scan never
reached those rows between that write and the repaint. At 59 Hz, with V-Sync off, the scan
drifts against the frame, so some frames showed the paper.
Fix: all three carves take `(OSD & 0x07) != 0`, as the non-DS80 modes do; the per-frame
`drawVolumeBox()` is gone and `keepStatsDS80` keeps either box (the shared `statsSnap`
copy, `s_snapIsVol` says which box it holds, so the stats box comes back in full when the
volume box times out over it). Host (640x480 DS80, Profi boot menu): box intact in every
3rd frame from the press to the timeout, rect identical to the pre-press frame afterwards;
F8 then F9: stats -> VOL -> stats, one `stats box redrawn` (the switch back).

### DS80 + HDMI audio: dots on odd pixels = the pair-slot diet; table by colour (2026-11-28, hw-confirmed DVp2w 2026-11-29 on ds80pair2)

Owner (profi515v5, DVp2w, HDMI audio): dotted light areas on monitor AND capture. The board's
own fb dump (Ctrl+Alt+S) had them too: 10052 of 11012 differing px on odd x. Cause:
`init_profi_pair_lookup` with `audio_driver == 4` has 210 slots and merges bright-ink x
other-bright-paper pairs onto paper-8, so the RIGHT pixel of such a pair loses its bright bit
(white 15 -> 7, yellow 14 -> 6). Index-blind: profi515v5's palette has 12..15 all white (13
colours, 169 pairs) and would fit losslessly.
Fix (Video.cpp `ds80AwareBuild` / `ds80PairPrepare`, called from `profi_ds80_driver_set`): for
the Profi guest palette only (not GMX/TS/Next/Timex/SAM/BL, not the menu palette) the table is
built per colour class: equal-colour cells share slots, every class pair gets one; diagonals
stay static (border, LEDs, slot 0). If k(k-1) > slots-16 the static table stays. Cells the row
palette changes mid-frame (`lpalRecord`) leave their class (`s_awareMut`) and EndFrame rebuilds;
a vblank change that splits a class is caught by `ds80AwareValid`. A table switch re-encodes
the fb in place (old slot -> first pair -> new slot). UiGfx rebuilds `ds80_unpair` after the
menu palette install (the menu gets the static table back).
Host bench: `PICOSPECCY_PAIR_DI=1` models the 210-slot diet, `PICOSPECCY_PAIR_STATIC=1` turns
the colour table off. profi515v5 paper: static+DI 9096 px off, colour+DI 0 px vs the full
250-slot host. Border in the hidden (Black-cropped) area varies run to run on the host with
either table (0 / 30032 px), not this change. Cost: .bss +22 B, lpalRecord (RAM) +44 B.
Test build `debug/DVp2w-ds80pair-1.1.4` (build Nov 29 00:00:24, includes the VHDL phase above).

Round 2 (owner hw on ds80pair: "dots first, gone after a couple of seconds; SPACE brings them
back"): (1) under LPAL nothing ever pushed, so the colour table only arrived when LPAL went
idle (100 frames) -> `ds80AwareCurrent` now runs at EVERY frame end, LPAL or not, and pushes
when the table is not the one the palette wants (rate guard: 8 rebuilds without 25 quiet
frames between them -> static for the session). (2) every mid-frame palette load (each SPACE
screen) marked its cells as row-effect cells for good, until 15 classes no longer fit (194
slots) -> `ds80MutTick`: a cell is a row-effect cell only when written mid-frame on two frames
in a row, and stops being one after 50 frames without that. Host (DI): profi515v5 with 12
SPACEs, every dog frame 0 px off; dots gone by the first finished frame (780). ROMain Palette
Test: rows solid at both edges, 5 rebuilds at start then quiet. .bss now +38 B, lpalRecord
+24 B. Test build `debug/DVp2w-ds80pair2-1.1.4` (build Nov 29 00:15:34).

Round 3 (2026-12-01, owner hw on 1.1.4 / `NY2026-332.pro`, Profi CP/M slide show, HDMI audio:
single-pixel dark-purple stripes over skin). The hw log said `pair table static` for every
picture: 15-16 distinct colours = 210-240 class pairs, more than the 194 free slots, so the
index merge (bright paper -> paper-8) came back, and with a guest palette paper-8 is an
unrelated colour. Now the table is built by colour even then, lossy (`ds80AwareLossy`): a
surplus class pair is drawn through the pair that changes ONE pixel to the nearest colour
(weighted RGB²; the other class's diagonal slot is always a candidate), cheapest stand-ins
first, a stand-in is locked (no chains); one sorted pass. `ds80AwareCurrent` then also
compares the palette (non-LPAL cells) against `s_awarePal`, since the merges follow the
colours. Log: `[DS80] pair table by colour (..., lossy N)`. Host (DI) NY2026 frame 2000 vs the
lossless 250-slot table: static 13690 px off, lossy 1012 px off (neighbour shades), no
stripes. Also covers 16 distinct colours without HDMI audio (240 > 234: 6 pairs, was the
paper-8 -> 0 merge). Cost: .bss +66 B, ds80PairPrepare frame 2980 -> 3172 B, all flash.
Test build `debug/DVp2w-ds80lossy-1.1.4` (build Dec 1 11:50:24). NOT hw-tested.
**That 3172 B frame overflowed core0 (2026-12-15):** a Pent1024 .pss loaded from the menu
over a Karabas DS80 screen reached `profi_ds80_driver_set(true, ...)` with ~6.3 KB of the 8 KB
stack used; `subw sp, #0xc64` in the prologue hit MSPLIM (SIGBUS CFSR=00100000 STKOF, PC in
ds80PairPrepare, right after `[PAL] UI palette installed`). The prologue runs on EVERY
active push, so any deep caller died. Fix: all tables of one push (old/t/seen remap,
safe/diag/to/off, lossy st/key) are one heap `Ds80PairScratch` (`ScopedHeap`, ~3 KB, freed
on return; no heap = table kept, one log line); `safe[]` is uint8_t, `ds80AwareCurrent`
only counts slots (null safe), `init_profi_pair_lookup` / `ds80AwareBuild` /
`ds80AwareLossy` noinline. Peak on the path ~460 B (driver_set 176 + build 192 + lossy 88).
RAM: +1 B .bss, no RAM code moved. Test build `debug/UVp2w-ds80stk-1.1.6`: hw 2026-12-15 the
same load then died one level down, in `hdmi_set_profi_ds80_mode_P` (2348 B frame). The real
eater was `Pss::load`: a 3084 B frame (every record buffer on the stack) reserved at entry and
live through `Config::requestMachine`. Its record buffers + page bitmap are now one heap
`Recs` block taken at pass 2 (after the machine switch; no heap = "PSS: not enough memory");
frame 1124 B. HDMI PIO driver tables narrowed (uint16 symbols, int8 disparity, bitmask
written/seen): 940 B. The SIGBUS handler now also prints `SIGBUS ret:` lines: every word up to
the stack top that looks like a Thumb return address (flash .text or RAM .data code), so a
stack overflow names its deep callers. Test build `debug/UVp2w-pssstk-1.1.6`: hw-confirmed
2026-12-15 (owner, UVp2w: persist15.pss = TheLink+Dragon P1024 + NeoGS loads from Karabas, no SIGBUS).
Frame list for the next hunt: `objdump -d` + awk on `sub sp` in the first prologue lines
(top 2026-12-15: Tape::inflateCSW 2756, HttpsGet::get 2548, td0_unpack 2084, CaptureToBmp 1788).
Level scale (owner's call, same day): `profi_color_to_rgb888` was {0,43,85,128,170,213,255,255}
(6 and 7 one colour, so the default palette read AA/FF); the RTL DAC is linear (video.vhd
VIDEO_R/G/B = the palette bits), now n*255/7 = {0,36,73,109,146,182,219,255}. Guest-written
standard colours read 146/219 like the board; the reset palette constants are unchanged.
NY2026 332 and 333 (3:3:2 / 3:3:3 with BX0) now have 16 distinct colours each (were 15: a 6/7
pair collapsed) -> lossy 46 pairs under HDMI audio, 6 without (240 > 234). Host, frame 2000,
DI vs the no-audio table: 332 2652 px, 333 7464 px (of 307200), neighbour shades, no stripes.
Test build `debug/DVp2w-ds80lin-1.1.4` (build Dec 1 12:05:54, lossy table + linear scale).
NOT hw-tested.
Round 4 (owner hw on ds80lin: "colours better, stripes still there" on the globe picture,
5th in the slide show): the rebuild rate guard. Each picture costs 2 forced rebuilds under
the row palette (palette blanked to one colour, then the picture's), and the decay (1 per 25
quiet frames) ran only in the LPAL branch, which goes off after 100 idle frames between
pictures: the count only grew, the 5th picture tripped it (> 8) and the static table stayed
for the session. Same family as round 2 (dog test), where SPACE came faster than LPAL went
idle. The decay now runs every frame (`profiPaletteApplyPending`); tripping logs
`[DS80] pair table: N rebuilds without 25 quiet frames, static for this session` once.
Host (DI): 8 pictures, the count stays <= 2, every picture by colour, no stripes on the globe
face. RAM symbols unchanged. Test build `debug/DVp2w-ds80lin2-1.1.4` (build Dec 1 12:19:34).
hw-confirmed DVp2w 2026-12-01 on ds80lin2 (owner: NY2026 332/333, HDMI audio, all pictures clean;
covers rounds 3 + 4 and the linear scale).

## Audio > Driver = Auto plays HDMI too (2026-12-01, hw-confirmed same day by the owner: HDMI + headphones at once)

As pico-amiga's Audio > Output Auto: on an HDMI display, Auto now feeds the HDMI data
islands AND the analog output it picks (PCM5122 / I2S DAC by testPins / PWM). The
HDMI driver (4) stays HDMI only. One predicate, `Config::hdmiAudio()` (driver 4, or
driver 0 with `!SELECT_VGA`), replaces every "is HDMI audio on" `audio_driver == 4`:
the HdmiAudioSubsys request, the DI palette reserve (`reserve_di`, PIO/RAW), the
Speed Test Session tick, the live diag, `FEAT_HDMI_AUDIO`. The tick latches it in
`s_hdmi_au` at init_sound (the menu stages the driver before the reboot) and returns
before the analog write only for driver 4. Kept on `== 4` on purpose: the analog
setup/cleanup branches and the Next NR 09 bit 2 mute (it mutes HDMI only on the board;
in Auto the one mix feeds both outputs, so the bit is ignored there).
Costs that now apply to Auto on HDMI, where they used to need the HDMI driver: the
3 KB of HDMI audio buffers (128 x 16 B queue + 2 x 256 x 2 B rings; the old
"~36.9 KB" comments predated the 16-B queue entries of 2026-09-22; an OOM leaves Auto analog-only — hdmi_audio_write_sample
returns on `!hdmi_audio_enabled`), ~16% of core1 in the line ISR, and on PIO/RAW the
210-slot pair palette. Budget off (`FEAT_HDMI_AUDIO` false) now goes to the analog
driver running (I2S if found, else PWM), never back to Auto. +16 B .data, +1 B .bss.
Images `debug/{DVp2w,m2p2-hstx}-autohdmi-1.1.4`.

## Video-mode rollback survives a boot that dies before the dialog (2026-12-06; NOT hw-tested)

Field report (v1.1.5, Olimex RP2350pc, HDMI HSTX 16 MB): Settings → new video mode →
reboot → black screen on every boot; `vmode_pending.nvs` stayed. The "Keep this video
mode?" dialog (`OSD::videoModeConfirm`, 15 s auto-revert) lives in `ESPectrum::loop`, so
a mode that panics/hangs in `setup()` never reaches it, and the new mode is already in
`storage.nvs` (UiStage writes it in the same persist), so deleting only the pending file
did not help either; deleting `/.config/pico-speccy` did (defaults). The reporter's guess
that the per-version dirs (`1.1.3/PC2p2`) keep the mode alive is wrong: a build reads only
its own `CONFIG_DIR_BOARD`, and the loop-path revert saves into that same file.
Fix: `Config::armPendingVideoMode()` runs right after `Config::load()`, before any FB /
video init. First boot with a record rewrites it with `armed=1`; a boot that finds it
already armed knows the last one never got to the dialog, restores the old
hdmi/vga mode, saves, drops the record and shows a bootNotice. An unreadable record is
dropped. Cost: powering off while the dialog is up also reverts next boot (fine). Still
open: WHY that mode died on the RP2350pc HSTX build — needs the UART log of the failing
boot (which mode, `VIDEO: FB reserve ...` line, PANIC text).

## HDMI ULA+ dither removed (2026-12-03, owner's decision; NOT hw-tested)

The Video > HDMI > Dithering row (`Config::hdmi_dither`, NVS `hdmi_dither`, `SET_HDMI_DITHER`) and the driver side are
gone: `hdmi_set_dither` / `graphics_set_dither`, the `idx | 0x40` Bayer branches in the line ISR (`hdmi_fb_to_px`
masks, `hdmi_px_slow`, the byte loop), and the ULA+ "neighbour" writes into slots 64..127 (`applyUlaPlusPalette` now
writes 0..63 only). Why: the ISR ORed 0x40 into EVERY index, not only ULA+ 0..63, so any mode owning slots 16..63
(eLeMeNt HGFX, Gigascreen blends) showed them as a checkerboard with slots 80..127; ULA+ also overwrote 64..127
under those owners. An old NVS key is ignored. DVp2w: SRAM -128 B (EndFrame -136, dma_handler_HDMI -64 in
SCRATCH_X), every `bl` from the ISR still targets RAM. VGA's own dither (`vga_dither`, Colour depth) is untouched.

## Auto + HDMI audio rolled back (2026-12-09, owner)

A DVI monitor shows no picture once the data islands are on, and the boards cannot
tell DVI from HDMI: that needs the EDID HDMI VSDB (OUI 03 0C 00) over DDC, wired only
on PiZero (GP44-46) and Olimex PC2 (GP32/33). So Auto went back to analog only:
`Config::hdmiAudio()` = `audio_driver == 4`, menu label "Auto" again, the info pages
lost "+ HDMI". The predicate and the rest of 7b5252d1 stay (the tick still writes
HDMI then the analog output only when both are on, which no driver does now).
HDMI audio = Audio > Driver = HDMI. NOT hw-tested.

## Clash fix and Remaster (ZXRay-style, 2026-12-02, NOT hw-tested; test ELF `debug/DVp2w-declash-1.1.4`)

Idea from zxray.win (closed Windows emulator: Scale2x "Remaster", Real-ESRGAN, beta clash fix).
- **Video > Clash fix** (all builds, `Config::declash`, `src/speccy/video/Declash.cpp`): per 8x8 cell
  a learned background; foreground = set pixels not in it; touching foreground cells = one sprite;
  its ink by pixel vote (empty-background cells x1, attribute changed by the game within 50 frames
  x8, the sprite's colour of the last 6 frames x4). Fix = sprite pixels in its ink; restore = the
  background's pixels in the background ink where the game painted the cell for the sprite.
  Host-checked: Manic Miner (Willy under the red ledge), Chuckie Egg (hens on ladders), Treasure
  Island Dizzy (mostly white, spots left near palms; multi-colour sprites get one colour).
- Board wiring: analysis once a frame from `EndFrame` (`declashFrame`, flash, only while wanted;
  `Declash::wanted()` is an inline bool read); repaint per paper line in `blExpandLine` via
  `hookPaperRow` (fb row, borderless stage or big-mode stage). The line-end flag is
  `VIDEO::line_hook` = len_glitch | dc_line, read by MainScreen in place of len_glitch: `.zxovl`
  size unchanged. DVp2w vs HEAD: `.data` +56 (EndFrame +48, veneer 8), `.bss` +12, 0 symbols
  crossed 0x20040000. State ~31 KB `tryCalloc`ed at the first classic frame, freed when off or
  on a non-classic machine. Not in the Snow renderers (they do not raise line_hook).
- Gaps: a sprite standing still > 3 s becomes background; first frame in a new cell still clashes
  (decisions lag one frame); Gigascreen On / Auto with flips, ULA+, hi-res, 16col: off.
- Round 2 (2026-12-02, Treasure Island Dizzy, host-checked, NOT hw-tested): (1) a room drawn
  over ~20 frames made all of it "sprites" (late cells = pixels added, kSlow; 64 comps full) and
  its one-frame attribute pass re-fired the scene 16 frames later -> scene needs a busy frame
  (>=24 cells changed now), cells changed while settling learn in 5 frames with bg = AND of
  frames since, settle = no decisions, attrs painted then are not "recent"; (2) the game erases
  and draws Dizzy in different frames: a cell keeps its ink 3 frames without a component, plus a
  halo of empty neighbours; (3) "transparent" Dizzy: sprite pixels = row hull across the
  sprite's cells | column hull (fg above and below, 12 rows); (4) hero memory (biggest coloured
  sprite's ink, 500 frames) for a same-size sprite with no vote after a new screen; (5) empty
  cells in the ink of the scenery beside them vote x1/4 (red around a trunk made Dizzy red for
  the rest of the room). Host diag: `PICOSPECCY_DCLOG=<frame>`, `PICOSPECCY_DCCELL=col,row`.
  Gap: ~12 frames of bush pixels painted white when Dizzy is drawn inside a new room's bush.
  hw (DVp2w, declash2): white kept on 48K bench, but red after a room change + yellow on the
  first step on the owner's machine; reproduced on a Pentagon bench: the first colour came from
  ONE pixel vote (v=1, a toe in the red around a trunk) and the colour memory kept it -> a first
  colour (no remembered one) now needs votes >= 1/4 of the sprite's pixels, else the hero
  fallback. Dead end: hero ink as a prior vote for the nearest hero-sized sprite - the animated
  DIZZY logo became the "hero" and Dizzy + the water line turned magenta. Bench: arch is set in
  the newline-separated storage.nvs (`arch=Pentagon`, `romSet=128Kp`).
  declash3 on hw: still yellow when Dizzy STANDS ~5 s, then walks or jumps (owner's recipe).
  Standing > kSlow makes him background; moving again he has no vote -> hero fallback, and the
  hero was the biggest coloured sprite = the in-place animated logo / score (magenta on the
  bench, yellow on hw). Hero now only from a sprite that took cells no sprite coloured lately
  (compNew, it moves); kHeroKeep 1500 frames. Bench recipes: `1000:Z:300` and `1000:Space:6`
  after the Enter at 600. declash4 `debug/DVp2w-declash4-1.1.4`: hw-confirmed 2026-12-02 on DVp2w
  (Dizzy white: stand + walk / jump, room changes).
- Round 3, sprite shapes (Manic Miner: Willy's head under the Central Cavern ledge, 2026-12-02,
  host-checked, NOT hw-tested, `debug/DVp2w-declash6-1.1.4`): MM draws Willy with OR and the
  ledge's top two rows are solid, so the head there cannot be told from one frame. Now a sprite
  whose box has no background pixel inside or right around it has its shape remembered (48
  shapes, ink-tagged, + the mirror image, LRU, >= 8 rows and 24 px); a sprite crossing scenery
  is matched (every shape pixel set on screen, every fg pixel in the shape; own ink first, then
  any ink: MM's lives at the bottom are Willy's walk frames in cyan). line() paints the shape in
  the sprite's ink and the gaps inside it (Willy's eye) in paper; a match is used only if it
  still fits the live screen (`ok` checked once), a frame without one tries last frame's.
  Dead ends: a single "hero" for shapes (MM's guardian is a bigger moving sprite; a position
  anchor lost Willy); clean = all cells empty (Willy is never clean in Central Cavern). Bench:
  start-under-ledge 304/351 frames matched, return walk 83/88. `PICOSPECCY_DCSHAPE=1` logs it.
  First-colour threshold relaxed to "fewer than 4 vote pixels" (1/4 of the sprite kept Dizzy
  green after a long rest). **declash6 on hw (DVp2w): works, but 15 FPS** in Manic Miner.
  Cause, measured on the host (`PICOSPECCY_DCTIME=1`: shapes() avg/max us per 250 frames +
  comp/search/candidate/screen-row counters): MM's conveyor is 19 animated 4x3 fragments a
  frame, each a full search (every shape x every offset, ~1000 placements, bits32 per row),
  160 us avg / 600 us max on x86. Fixed (declash7, `debug/DVp2w-declash7-1.1.4`, NOT
  hw-tested): no search under 16 fg px (`kSearchMin`); placements only where the sprite's
  first pixel (top row, leftmost) lands on a shape pixel, fg checked in registers before the
  screen; all boxes in one pass over the cells (was nComps x 768); Declash.cpp at `-O2`
  (cmake/source-flags; at -Os fgAt/bmpAt/bits32 were out-of-line calls, +~2 KB flash).
  Host: 11 us avg / 27 us max, candidates 650k -> 7k per 250 frames, Willy matched in more
  frames than before (the old first-fit scan missed some), Dizzy unchanged.
  **declash7 hw-confirmed 2026-12-02 (DVp2w): works, 50 FPS.**
- **Clash fix vs Gigascreen Auto** (2026-12-02, host-checked, NOT hw-tested,
  `debug/DVp2w-declash8-1.1.4`): Dizzy 7 Redux 128K RUS double-buffers through #7FFD D3,
  every flip arms Gigascreen Auto, and `declashFrame()` returns early while the blend is
  live, so the Clash fix was OFF for the whole game (Dizzy yellow on a trunk, green in the
  grass, "after standing" only because he stood on one). Tell: the `[DC] f=` counter stops
  at the game start. Now Auto does not engage while Clash fix is on (Video.cpp EndFrame,
  the Auto block; the `[GS] auto:` stuck follow-up is quiet then too); Gigascreen On still
  wins. Host: white standing on the trunk, jumping, walking, as with Gigascreen Off.
  Owner: with Gigascreen Off it still went yellow — repro: start, wait 5 s, Q (password
  box), Enter, wait. The game draws Dizzy WITH the room, so the settle learns him as
  scenery; only his idle-bob rows stay foreground (two 25 px pieces), kept white by the
  cells' `lastWin` continuity and filled by the hull. The password box is a new scene: it
  clears `lastWin`, the restored room has the same baked Dizzy, the pieces have no vote
  but the yellow attribute -> yellow, also when he walks off (the alone cells vote the
  attr). The hero rule does not help: Dizzy's 25 px pieces lose "biggest moving sprite" to
  an animated plant. Dead end: a hero pixel mask un-learnt from the background at settle
  end (the mask was the plant's). Fix (declash9, `debug/DVp2w-declash9-1.1.4`, host-
  checked; **hw-confirmed 2026-12-02 DVp2w: Dizzy stays white**): **colour memory by cell content** — every decided cell records
  {cell, ink, FNV hash of its 8 bytes + attribute} in 64 slots (`State::mem`, slot in
  `Cell::pad`, LRU); when a settle ends, a cell whose content hash is unchanged gets
  `lastWin` back (within kHeroKeep). Host: white after Q/Enter, walking both ways;
  Treasure Island and Manic Miner unchanged.
- **Chuckie Egg ladder: the attribute flips every frame** (declash10, 2026-12-02, host-checked,
  NOT hw-tested; `debug/DVp2w-declash10-1.1.4`, also carries Remaster Tones). On a ladder
  the game paints Harry's cell yellow (06) and magenta (03) on alternate frames (trace: `a=`
  in line() alternating; Clash fix off shows Harry and the ladder blinking). The decisions
  are made at a frame end and used a frame later, so "paint the sprite yellow" met the
  yellow attribute and "restore the ladder" met the magenta one: every other frame wrong.
  Fix: frameEnd keeps the sprite ink (`fixInk`) and `restore` whatever the attribute is now;
  **line() compares both with the attribute of the line it draws** (doSpr / doBack). Also a
  cell the sprite left within kHoldWin, and one beside a sprite cell in the same attribute
  regardless of that cell's bgAttr, counts as sprite (the empty cells by the ladder are
  yellow in their own right). Host: walk across and climb, Harry yellow and ladder magenta
  in every frame; Treasure Island, Dizzy 7 (Q/Enter), Manic Miner unchanged.
- **The Addams Family (Ocean 128K): Gomez green, Clash fix mostly off** (declash11, 2026-12-02,
  host-checked, NOT hw-tested; `debug/DVp2w-declash11-1.1.4`). Bench: the Ocean 128K tzx from
  `~/pico-speccy/!zxnext/games/yarrr/GAMES/tzx/A/`, keys `900:1` (menu), O/P walk, Gomez starts in the
  white cells by the cross. Four causes, four rules: (1) **settle extended by sprites**: the game
  changes 24-38 cells a frame (Gomez + two skeletons), `kBusyCells` saw a screen "still being
  drawn" for kSettleMax after every room wipe -> busy now also needs `recent8` (different cells
  changed within kQuick frames) >= `kBusyWin` 96 (sprites: 25-62 in Addams, 44-57 in Dizzy 7;
  a room drawn over ~15 frames in Treasure Island: 160-500). (2) **no colour at all**: the
  game never paints attributes for its sprites and the scenery fills every cell, so no empty
  cell ever voted -> cells shared with scenery vote their ink (`bgVotes`), used only when the
  sprite has no other colour anywhere (no painted / empty cell, no memory); with the memory x4
  it then keeps that colour over other scenery (Gomez white through the bushes, as ZXRay shows
  it; a skeleton first seen in the bushes stays green on the white fence - the policy is "a
  sprite keeps its colour", the original is white there). (3) **the hero was the title's
  animated skull** (green, 59 px, "moving" by compNew): the hero candidate's box must move
  in kHeroMoves=3 frames (`heroBox`, `heroMoves`; boxes() now runs for every comp before the
  hero pass, shapes() reuses them). (4) **a rest forgets the colour**: lastWin is now valid
  while the cell has not changed since (`winValid`), restarted at the change. Regression set
  (`reg.sh` in the session scratchpad): Chuckie ladder, Dizzy 7 Q/Enter, Manic Miner, Treasure
  Island x2 all unchanged in colour. RAM-resident symbols identical to declash10.
  **declash12** (owner on hw with declash11: Dizzy 7 yellow after walking left into the next
  room; host repro `2600:Z:500` from the root_d7 recipe): not memRestore (it revived only the
  energy-bar cells) - rule (2): in the first frame after the settle, one-cell fragments of Dizzy
  (drawn with the room, baked) took the ground's yellow from bgVotes, their cells remembered
  it, and Dizzy borrowed it x4 next frame over his 3 white pixels and over the hero. Now a
  scenery-derived colour is **weak**: `kWeak` flag in lastWin, counted in `weakVotes` only
  (never in lastVotes/votes, never memRecord-ed), used as the last resort together with
  bgVotes, and only for a sprite-sized component (>= 2 cells, >= kSearchMin px). Dizzy: 3
  white votes fail the evidence threshold -> hero (white) -> memory. Addams side effect: the
  skeletons are white too now (hero-sized, no strongly coloured hero-sized sprite about),
  like ZXRay's shot. `debug/DVp2w-declash12-1.1.4` (build 21:22:37): **hw-ok 2026-12-03 for
  Dizzy** (owner).
  **declash13** (2026-12-03, owner on hw with declash12: Addams "the hero is recoloured to the
  background's colours almost all the time"; the host had it too - Gomez green in the garden
  until the white hall, `[DCH]` trace). The game never paints a cell for Gomez: the only
  evidence is the empty cells he crosses, and their attribute is the region's (the garden's
  green = the scenery's own ink around them, `sceneryInk`). Rule: a sprite whose colour
  evidence is nothing but scenery-coloured empty cells (never a painted cell, never an empty
  cell in a colour the scenery around lacks - Harry's yellow between green platforms stays
  his own) is **white (15)** once it moves into uncoloured cells, and the white is remembered
  as `kAuto` so a rest keeps it; a colour of its own is remembered as `kPaint` (`painted`,
  `paintMem`, `autoMem` per comp). First try without the "colour the scenery lacks" part made
  Harry white (Chuckie Egg paints him once, long before kAttrRecent). Host: Gomez white the
  whole run, skeletons white, Harry yellow, Willy/Dizzy unchanged.
  **Manic Miner head under the ledge (hw video 2026-12-03 09-03-08.mp4): NOT reproduced on
  the host** - standing or walking, 48K or Pentagon, even with `PICOSPECCY_DCLAG=1` (new host
  env: frameEnd analyses last frame's screen while line() draws this one, the board's worst
  case). On hw the head's top rows (the ledge's solid row + first brick row) stay red: that is
  what the shape matcher alone fills (rowHull needs a sprite pixel on both sides), so on the
  board the matcher yields nothing there while the host matches Willy's shape every frame.
  Diagnostic built: **`DECLASH_TRACE`** (cmake/trace.cmake, `#if DECLASH_TRACE`, host prints
  with `PICOSPECCY_DCM=1`): `[DCM]` on a change of the matcher's outcome (shapes known, last
  frame's matches as line() checked them `pk=` 1 fits / 2 not / 0 unchecked / 9 none,
  sprites searched, matches, the biggest searched sprite's box/ink and result, `stale` =
  last frame's match re-used), `[DCL]` per shape learnt, `[DCH]` on a change of the biggest
  sprite's colour with its votes. `debug/DVp2w-declash13-1.1.4` (build Dec 3 09:45:53) has
  the rule AND the trace (+~150 B .bss for the trace statics; Declash code stays in flash);
  `build-all/DVp2w` is configured with `-DDECLASH_TRACE=ON` since then. Host expectation
  for Willy under the ledge: `[DCM] ... i7 -> match x,y`, `pk=1...`, `sh=` 10-20.
  **declash14** (2026-12-03, owner's UART log `logs/devttyACM0_2026_12_03.10.31.04.979.txt`
  with declash13: "Addams white but not everywhere, MM head white but blinks"). The log said:
  (1) MM: Willy's shape IS matched (`i7 -> match x,104`, standing and walking), but every
  ~10th frame line()'s check of a match on the live screen fails (`pk=1229` / `2119`) and the
  whole shape is dropped for that frame -> the head's top rows red for a frame = the blink.
  Also `sh=48`: the shape table is full and churns (`[DCL]` 50 learns in 500 frames, partial
  Willys 8x11, 6x8, 8x14 learnt as "clean" shapes: the frame end catches him part-drawn on the
  board, which the host never showed). Fix: the check is per row (`Match::fit` bitmask,
  `bad` count), a match stays while at most 1/kMatchBad (a quarter) of its rows are off, and
  only the fitting rows paint; a moved sprite still fails (13 of 16 rows off on the host).
  `[DCM] pk=` now prints `ok:bad` per match. (2) Addams: Gomez got the weak wall colour
  (`win=2w`, red cellar) with `hero=15` fresh, because a red game-painted 124 px sprite
  (hero-sized) was about and `sizedDecided` blocked the hero fallback. Now `heroAuto` (the
  hero's white came from the never-painted rule): every uncoloured hero-sized sprite is white
  regardless of other coloured sprites (skeletons too). Regression host-clean (7 recipes).
  `debug/DVp2w-declash14-1.1.4` (build Dec 3 10:41:55, trace still in): **hw-ok 2026-12-03**
  (owner: "MM does not blink, Addams white everywhere"). Its log (same file, second session):
  Willy's rejected fits have 6-9 rows off (a moved sprite - right to reject), the rest 1:0;
  the shape churn remains (`[DCL]` 40-100 per 500 frames in MM, table full at 48; partial
  Willys learnt as clean shapes at the frame end - the host learns 18 in a whole run). OPEN:
  why the board's frame end sees part-drawn sprites; harmless so far (a matched shape refreshes
  its `seen`, the churn evicts the idle ones). `build-all/DVp2w` reconfigured with
  `-DDECLASH_TRACE=OFF` afterwards.
  **declash15** (2026-12-18, host-checked; on hw only together with declash16; `debug/UVp2w-declash15-1.1.6`, build
  Dec 18 19:59:52). Owner: "the fix spoils the background", examples `ADAMS_FA.SCL` (Addams
  Family, TR-DOS) and `AF2_DMAX.SCL` (Action Force 2); launch recipe in
  `docs/recipes/disks-snapshots.md`. Seen on the host: AF2 has no clash at all (masked sprites
  in the wall's ink) and the fix made the hero white WITH the wall bricks around him, left
  white streaks of wall behind him and the crosshair, whitened the torch flame, the panel and
  the "OUCH!" text; Addams: the gate's bars under a skeleton / Gomez white. Causes and rules:
  (1) **masked sprites**: a sprite that also CLEARS background pixels (`compClr`, cleared >=
  half of the set pixels to enter, an eighth to stay: `Cell::masked`, `compWasM`) is painted
  by `rowSpan()`: the pixels CHANGED against the background on the row plus gaps of up to 3
  between them; no column hull. The old hull (whole bytes between cells, 12 rows up and down)
  stays for OR sprites (Dizzy over a trunk). Cells where the sprite only cleared pixels join
  it after the colours are settled (`att`, two rings, no votes, no Mem slot).
  (2) **background under a sprite**: "pixels only went away" is learnt in kQuick frames only
  where no decided sprite was last frame (`body`), else kSlow; and a cell that returns to the
  background it had before the last adoption (`Cell::oldHash`, 16 bits) is known at once -
  a masked sprite that stood still leaves ADDED pixels behind, which were "sprite" for kSlow
  frames (the streaks). One way only: the learnt pose is not kept.
  (3) **animated in place is not a sprite**: `Cell::fgAge` (+2 a frame with foreground, -1
  without, a new screen starts old); a component moves when half its pixels are in cells
  younger than kMoveAge 60. The never-painted white (kAuto, heroAuto) needs a moving
  component; a neighbour's colour memory counts only for a young cell; an old cell with no
  colour of its own inside a sprite with young cells is `foreign` and takes nothing (the
  flame under the crosshair; half of the Manic Miner conveyor - the other half was yellow
  before too, Clash fix off shows it all green: OPEN).
  (4) **painted over scenery**: an attribute changed lately to an ink the cell's background
  does not have votes x8 and counts as painted (the green "OUCH!" drawn over the wall).
  (5) **restore only while the background is there**: >= 3/4 of the cell's background pixels
  still set, else the game redrew the cell (the box border got cyan specks).
  (6) a fitting shape row is exact: no hull beside it.
  Host: AF2 hero white on an untouched wall, flame / panel / OUCH in the game's colours;
  Addams skeleton and Gomez white, gate green. Old set by eye (runs are not frame-exact
  between two launches, a pixel diff of two runs is useless): Chuckie Egg hens on ladders,
  Treasure Island Dizzy at the trunk, Manic Miner unchanged or better. Dizzy 7 and the tape
  Addams NOT re-run. Left: a sprite that is on the screen when a new screen settles is learnt
  as background and its place is "sprite" for kSlow frames after it moves (AF2: dashes by the
  crosshair for 3 s after the start). Cost: State 31 -> ~35 KB heap (Cell 32 -> 36 B), flash
  +1.9 KB (frameEnd 0x1dc0 -> 0x237c, line 0x664 -> 0x7f2), `.data` / `.bss` / `.zxovl`
  sizes and every Declash RAM symbol address unchanged (UVp2w).
  **declash16** (2026-12-19, **hw-confirmed 2026-12-19** by the owner with the UVp2w image,
  "works"; `debug/UVp2w-declash16-1.1.6`, build Dec 19 15:34). Owner on hw with declash15 (`debug/2026-12-19 15-17-41.mp4`, Treasure Island
  Dizzy start screen, Dizzy left of the plant, over the palm trunk): "the background comes
  through the hero's sprite, not only in Dizzy; it was not so before the change". Cause:
  Dizzy IS a masked sprite (eyes, mouth and outline clear pixels), so he took the declash15
  `rowSpan()` path, and that one called every unchanged run longer than 3 pixels scenery:
  the trunk and the leaves under his solid white body were repainted red / green. Found
  with a host switch on the two declash15 rules in line() (masked path off = clean, exact
  shape off = no change), then a per-pixel map of added / unchanged / cleared against the
  off run. Fix, all in the masked path: (a) an unbroken run of set pixels that holds a pixel
  the sprite added is the sprite all through (flood from the added pixels both ways, any
  length); (b) gaps between changed pixels bridged up to 7 (was 3); (c) `colSpan()`: a
  changed pixel within kColGap 3 rows above and below in the column (a leaf across the
  cheek has no changed pixel on its row). Host: Dizzy white over trunk and plant in both
  idle poses, a few single pixels left at the feet / cheek (as declash14 had); AF2 hero
  white on an untouched wall, flame / panel / OUCH own colours; Addams skeletons white, gate
  green. Bench recipe: `720:Z:36` after the start puts Dizzy on the trunk. Flash +568 B
  (`Declash::line` 0x7f2 -> 0xa2c), `.data` / `.bss` / `.zxovl` unchanged.
- **Video > Remaster** (host): Scale2x + 5 light/shade tones in host present().
- **Video > Remaster = Tones on the board** (2026-12-02, host-checked, NOT hw-tested; test ELF
  `debug/DVp2w-remaster1-1.1.4`): `src/speccy/video/Remaster.cpp`, Config::host_remaster = 3
  (board menu Off / Tones; host keeps 1/2 in present() and gets 3 too). Owner's pick of the
  limits: **tones only, no Scale2x** — the HDMI line plays twice (no different lower half)
  and a pair table cannot hold 80 colours. The host rule in SOURCE pixels (diagonals at 1
  and 2: +2/+1 light, -2/-1 shade, -1 drop shadow). Palette: 4 tones x 16 = slots 17..80,
  the Gigascreen blend slots — free because **Remaster suspends Gigascreen** through
  `gigascreenModeIncompatible()` (owner's idea; also frees the prev-FB). Other free slots
  were 137..151 + 200..215 only (UI 152..167, preview 168..183, HDMI islands 184..199 and
  216..239). Slots are (re)programmed by `Remaster::frame` on the first live frame and on a
  `paletteGen` change. `Remaster::line` runs in blExpandLine after Declash, on the bordered
  fb row only (off under Render border = No, the overlay stage, ULA+, hi-res, 16col, non-ZX
  machines): rows above = this frame (already toned: a tone slot decodes back to its colour),
  rows below = last frame's, so no line lag and no tearing; one frame of lag on lower-right
  shade of a moving sprite. Fast path skips 4-px words with a flat 5-row neighbourhood
  (host frame bit-identical). -O2 (cmake/source-flags.cmake): no calls in line(). RAM: EndFrame
  +36 B, a veneer, 4 B .bss; tables 512 B heap while on.
  **remaster2** (2026-12-19, host-checked bit-exact, **hw-confirmed 2026-12-19** by the owner; `debug/UVp2w-remaster2-1.1.6`,
  build Dec 19 15:54). Owner on hw: "FPS / IDL drop with Remaster on". PC profile over
  OpenOCD on `UVp2w-declash16` (Pentagon, a game from SCL, Clash fix on too): core0
  `Remaster::line` 38.4%, MainScreen 12.5%, Z80 ~25%, `Declash::frameEnd` 7.0%,
  `ESPectrum::loop` (idle) 1.5%; core1 idle. The old line() paid 5 table lookups a pixel and
  its fast path took only words flat over 12 px x 5 rows, so a dithered screen went through
  the slow path whole. New line(): the five rows around the line are kept decoded to ZX
  colours in pixel order (`Tables::buf`, 5 x 264 B; the fb word rotated by 16 is the pixel
  order; plain colours and tone slots decode four at a time, anything else by the table);
  rows rotate line to line (the rows above are this frame's decodes, "one below" is the
  last line's "two below"), so 2 rows are decoded a line; a word of 4 pixels equal to its
  four diagonal words is skipped (flat areas AND a checkerboard dither), so is a pixel
  equal to its four diagonal neighbours; the rest take 4 lookups + a 64-entry tone table.
  Diagnostic kept: host `PICOSPECCY_RMCHECK=1` runs the old per-pixel rule (`lineRef`) on a
  copy of every line and compares: 0 of 576 000 lines differ (Action Force 2, Treasure
  Island Dizzy); host time per line 2.1x less (Dizzy: 120 of 256 pixels a line do need a
  tone, that part is real work). RAM symbols, `.data` / `.bss` / `.zxovl` unchanged, line()
  0x702 -> 0x580 in flash, tables 512 B -> ~2.2 KB heap while on. If the board still lacks
  idle: the next lever is core1 (idle now), not more of this loop.
  Owner on hw with remaster2: "better, can stay".
  **remaster3** (2026-12-19, **hw-confirmed 2026-12-19** by the owner with the UVp2w image:
  "works", the interference is gone; `debug/UVp2w-remaster3-1.1.6`, build Dec 19 16:06). Owner: "with Remaster on there is horizontal interference on HDMI at times,
  on the capture card and on the monitor alike". Ruled out over OpenOCD: the tone slots are
  not re-programmed on the run (`s_live` / `s_gen` constant over 6000 reads). Reasoned
  cause, NOT measured on the board: the renderer writes a row plain into the framebuffer and
  line() tones it when the line ends; the scan-out is not locked to the emulated frame
  (Pentagon 48.8 Hz against 50), the emulation draws faster than the beam and passes it
  about once a frame at a wandering row, and the beam spends 64 us in a row (two display
  lines) against ~40 us between the first plain pixel and the tone: that row is shown
  without tones for a frame. (The claim above "no line lag and no tearing" held for the
  rows around, not for the row itself.) Fix: every paper line goes through the big-mode
  stage while Remaster runs (`ovRecalc`: range = the paper, `ov_stage` allocated for it,
  256 B), line() takes the stage as its `cur` argument, tones it there and `ovPutRow`
  copies the toned row into the framebuffer: the beam sees last frame's toned row or this
  frame's. Side gain: Remaster now works under the big-mode OSD rows too. Host: RMCHECK
  0 of 864 000 lines differ, pictures by eye. RAM-resident symbols all unchanged, flash
  +440 B. If the interference stays: build the counter first (beam row from
  `hdmi_beam_row()` equal to the row at the hook), then look at `Remaster::install` in
  EndFrame (64 slot writes mid-scan, once per palette change) and at Clash fix repaint.
- **Video > De-dither and TV soft** (fx1, 2026-12-19, **hw-confirmed 2026-12-19** by the owner
  with the UVp2w image: "works"; `debug/UVp2w-fx1-1.1.6`, build Dec 19). Owner asked for both "to see how it looks", and
  whether they can run with Remaster. Two bool rows under Video > Picture
  (`Config::fx_dedither`, `fx_soft`, NVS keys of the same names); `Remaster::setMode` takes
  kTones | kDedither | kSoft (`Config::pictureFx()`), any together. De-dither: a pixel inside
  a checkerboard of two ZX colours of at least 3x2 or 2x3 becomes their mean (a lone dot
  and a 1-px diagonal line do not qualify: a 2x2 block alone was not taken). TV soft: a
  pixel whose LEFT neighbour is another colour becomes the mean of the two. Per pixel the
  first that applies wins: De-dither, TV soft, Tones - a mean has no tones, so with TV soft
  on the tones survive only where the left neighbour is the same colour (most lit left
  edges go). Slots: the 120 means of two ZX colours in 81..151 + 184..232 (free on the
  plain ZX screen since the counted converter; 137..151 are the boot logo's), tones stay
  17..80; with all three on 200 of 256 slots are spoken for, the UI's 152..183 untouched.
  **The line path was rebuilt for this** (Remaster.cpp): the filters no longer read the
  framebuffer at all. line() is fed the stage, keeps the last FIVE lines as drawn (ZX
  colours, pixel order) and returns line y-2 filtered, which blExpandLine copies into
  its row (`ovPutRow(row, src)`); after line 191 two more calls flush 190 and 191. So the
  tones' "rows below" are this frame's now (the one-frame lag of the lower-right shade
  is gone), nothing has to be decoded back from tone slots, and a line that holds
  anything but the 16 colours goes to its row as it is. De-dither works on bit rows:
  `checker()` makes a 256-bit row of 2x2 checkerboards per pair of lines (word compare
  first), `ditherMask()` ANDs / shifts them. Host `PICOSPECCY_FX=mask` (1 | 2 | 4) and
  `PICOSPECCY_RMCHECK=1` (now a pixel-by-pixel statement of the three rules, compared with
  every row sent out): 0 rows differ in modes 1, 2, 4, 6, 7 on Dizzy and Action Force 2
  (192 000 + 480 000 rows each). By eye: AF2's wall and Dizzy's sand lose the exact
  checkerboards, random stipple stays; TV soft halves 1-px strokes (text dimmer, Dizzy's
  face grey). Cost: `.bss` +8 B (2 Config bools, s_mode, 2 nm:: rows), `.data` / `.zxovl`
  same, flash +704 B, heap ~2.6 KB while any filter is on. CPU on the board NOT measured:
  De-dither adds a pass over two lines per line, expect more than Tones alone.

## SIO TMDS encoder: feasibility bench on TS-Conf rows (2026-12-18, bench hw-run; no SIO output path exists)

The RP2350 has a per-core TMDS encoder in SIO (`tmds_encode_hw`, SIO + 0x1C0), separate
from HSTX: WDATA takes a 16-bit pixel (RGB565 via the L0/L1/L2 ROT/NBITS fields), PEEK/
POP_DOUBLE_Ln give two 10-bit symbols of one lane, PEEK/POP_SINGLE one pixel as 30 bits
in the HSTX shift order (5 chunks of 3 lanes x 2 bits, NOT `ch0 | ch1<<10 | ch2<<20`: see
the re-check below), with real running disparity; CLEAR_BALANCE
once per line, PIX2_NOSHIFT = pixel doubling. The owner's other project (pico-mm, PicoMite
HDMI on PIO, Stage 8-11 docs) replaced its exact software encoder with it: 19 us vs 30 us per
640-px line at 252 MHz, all three modes clean at 378 MHz. That gain is against THEIR per-pixel
encoder. Ours does no per-pixel TMDS work on the PIO path (palette words built once,
applied by DMA + the PIO address converter), so the open question is only what SIO costs per
line against that, and against the HSTX expander's 64-bit page LUT.

`-DHDMI_SIO_BENCH=ON` (`src/app/SioTmdsBench.c`) answers it on the board: every 300 TS-Conf
frames `TsConf::endFrame` runs `sioBenchTick()` on core0 (its own encoder, unused otherwise),
IRQs off per row, DWT cycle counter, over every live fb row with the live host palette
(`sio_bench_pal`, shadowed in `graphics_set_palette`): `copy` (PIO path CPU share), `lut64`
(`hdmi_fb_to_px` replica), `sio3` (planar, 3 lane words per source pixel), `sioraw` (RAW
word per output pixel), `sw` (exact software encoder = the reference; every SIO word is
compared, a mismatch is re-checked once so a guest write is not counted). Prints two
`[SIOB]` lines to the UART, and the first 3 / every 10th run to debug.log. Core1 keeps
running, so the bus contention is real but the numbers are core0's, not an ISR's.

Built with xPack GCC 14.2.1 + SDK 2.3.1 (apt GCC 13.2 overflows `.gsovl`; SDK 2.2.0
lacks POWMAN/btstack names the tree uses). Kernels in RAM (`.data`, +~1.5 KB, `.bss`
start +616 B: a test build only). `sio3` is 10 instructions per source pixel, no calls.
Test image `debug/UVp2w-siobench-1.1.6.uf2`.

**hw-run 2026-12-18 (UVp2 16 MB, `debug/UVp2-siobench-1.1.6`, owner's board, 504 MHz, TS-Conf
fishbone, fb 360x288, ~282 of 288 rows distinct, 3 runs agree within 1 %):** cycles per source
row avg/max: `copy 280/1299`, `lut64 2985/3778`, `sio3 4312/5088`, `sioraw 3224/3601`,
`sw 483218/500012`; ns/row: copy 555, lut64 5922, sio3 8555, sioraw 6396. **`sio3` errors 0
on every row**: the SIO encoder is bit-exact with the DVI reference (RGB565 window,
PIX2_NOSHIFT doubling, per-lane PEEK/PEEK/POP_DOUBLE). `sioraw` mismatched on all 288 rows:
the bench's EXPECTED word is wrong, not the encoder (re-check below); its timing stands. Reading:
sio3 is ~12 cycles per source pixel, ~15x the PIO path's CPU share and 1.45x the HSTX LUT.
No speed gain for our palette modes; what SIO would buy is exact DC balance and per-pixel
colour without the ts256 slot remap, at ~8.5 us per source row at 504 (~11.4 us at 378,
once per row pair) plus a 4-SM planar transport and 12 B per source pixel of line buffer.
The UVp2w image of the same build showed no picture and UART noise on this board (both cores
running, console off, `g_board` = MURM2): not investigated.

**ts256 cost on core0, hw-run 2026-12-18 (`debug/UVp2-siobench2-1.1.6`, 504 MHz, `[TSPAL]` =
DWT cycles per 50 frames in the ts256 functions, `src/app/SioPalProbe.h`):** fishbone ~0 (one
7 us poll per frame); Ninja Gaiden assign 10-16 + flush (incl. program) 60-195 us/frame;
TMNT (bank exhausted -> one bank) assign/reduce 90-290, flush 140-230, release 100-290
us/frame, one window release 1.2 ms/frame. Real palette work therefore 0.1-0.8 ms of a 20 ms
frame. `poll` itself showed 0.3-3.2 ms/frame at 1000-7500 calls/frame, but those are the
ESPectrum frame-pacing wait loops calling tsPalettePoll while the beam travels: idle time,
not FPS. Verdict: a direct-colour SIO path would free ~0.1-0.8 ms of core0 for ~2.5 ms
(504) / ~3.3 ms (378) of new core1 work: no performance case. What it would buy is quality
(no 46-slot bank exhaustion, no nearest-colour fallback, no re-index hold), not speed.

**Re-check of the logs against the above (2026-12-18, `logs/devttyACM0_2026_12_18.09.53*` and
`.10.10*`, both `build: Dec 18 2026 09:45:22`):**
- `[SIOB]` holds: 128 + 52 runs, per-run averages `copy 253-406`, `lut64 2966-2989`,
  `sio3 4276-4327`, `sioraw 3199-3231` cycles/row, worst single row sio3 6090. The bit-exact
  claim rests on the 09:53 log only (128 runs x 288 rows, every one compared, 0 errors); in
  the 10:10 build the reference runs on the first run only, so `err rows sio3=0` on runs #2+
  says nothing. One `hdmi: TMDS FIFO underrun` line per boot (boot time), none during the
  bench runs: the IRQs-off rows did not disturb the scanout.
- **`sioraw` is a bench bug.** SDK 2.3.1 `hardware/regs/sio.h`: POP/PEEK_SINGLE pack "5 chunks
  of 3 lanes times 2 bits", the order HSTX shifts out, and PEEK also advances the DC balance.
  The bench compared against `ch0 | ch1<<10 | ch2<<20`. Not fixed (no consumer: a PIO SM
  cannot shift that packing, HSTX has its own encoder). PIX_SHIFT = 0 is "no shift".
- **The `[TSPAL]` verdict left out the worst title in the log: 3BM_2014_invitro** (lines
  629-676, 256c part, `bank of 46 slots exhausted - back to one bank`, CRAM written ~40-110
  times a frame). Per frame: assign 0.9-1.5 ms in 3-4 calls (all of it `ts256Reduce`, ~330 us
  a call), flush 0.35-0.47 ms (program), release 1.4-2.3 ms. The scopes NEST (release holds
  one assign, the flush, the drain wait and the 240-row re-post), so they must not be summed:
  palette work proper is >= assign + program = **1.4-1.9 ms/frame**, at most ~3.5 ms with the
  release counted whole. Fishbone ~0, Ninja Gaiden 0.06-0.2, TMNT 0.1-0.8 (one window 1.5)
  stand. 5 of 311 `[TSPAL]` lines are garbled by UART drops.
- The 09:40 capture (the UVp2w image) is 9.7 KB of only `00 26 66` bytes: a periodic signal
  on the pin, not text at a wrong baud rate. Still not investigated.

**What follows for "better picture at no speed cost" (analysis, NOT hw-tested):**
- sio3 is 12 cycles per source pixel (one WDATA store, three lane reads, three stores, the
  palette load): no cheaper kernel exists. On a line ISR that is 8.5 us of every 64 us line
  pair at 504 MHz (13 %), 11.4 us at 378 (18 %); the PIO path spends ~0 there. Core1 is the
  paced core exactly where more colours would matter (fishbone `c1=14.4 ms`, Next 20-23 ms,
  eLeMeNt HGFX 18.5 ms), so on PIO boards SIO costs FPS there. Only a 3BM-class title pays
  for it out of the remap it removes (core0 -1.4..3.5 ms against core1 +2.5..3.3 ms).
- What it would buy is 256 exact colours per LINE (a 512 B RGB565 table per palette version,
  no slots reserved for sync/island words, no assign/reduce/program, no re-index hold). It is
  NOT true colour: that needs a 16-bit fb (+104 KB at 360x288) whatever the encoder is.
- It does not improve the signal: the real encoder on 0x00/0xFF emits the worst swing/run
  patterns (the HSTX expander lesson, 2026-09-23), so LEVEL_CLAMP stays.
- Transport cost on top: 3 lane SMs + their DMA instead of conv + out, sync and Data Islands
  rebuilt as planar lane words, 2 x 4.3 KB line buffers, the encode loop in SCRATCH/RAM, and
  both transports alive in UVp2. A new HDMI driver, with the hw rounds that implies.
- Pure speed found on the way: `ts256Reduce` runs 3-4 times a frame on 3BM (every poll that
  sees new CRAM while the hold is on); once per release would give back ~0.7-1 ms of core0.
  **Done, hw-confirmed 2026-12-18 (owner, UVp2w test image)** (`debug/UVp2w-ts256once-1.1.6`, trace twin
  `debug/UVp2w-ts256once-tspal-1.1.6`): (1) `tsPalettePoll` no longer assigns while
  `ts_reindex_hold` is UP (nothing is posted, the release and every flush run their own
  Assign); `held_prev` alone is untouched. (2) EndFrame's pre-assign moved to
  `tsReindexPreAssign()` (flash) and is skipped while the previous one was wasted
  (`ts256_pre_wasted`: CRAM generation at EndFrame != at the release), so a burst writer
  (Kolbass) still reduces off the release's critical path and a continuous one pays only the
  release's own run, which was a cache miss before too. Meter in the `[TSPAL] rel:` line:
  `reduce=` (runs past the generation cache) against `rel=`, target `reduce == rel`;
  `preSkip=` = pre-assigns skipped. RAM: `.data` -40 B (EndFrame 0x17f0 -> 0x17c8), `.bss`
  +5 B, the 0x20040000 boundary still inside `sz53n_subTable`. `TS_VIDEO_TRACE` got its own
  `.tsovl` AUTO term (+2048, measured +1936): the trace build did not link without it.

**The owner's actual goal (2026-12-18): 256 colours on HDMI PIO (eLeMeNt NETHER: 254-256
distinct, 168 slots on PIO, 222 on HSTX), at no speed cost. Design idea, NOT built, NOT
hw-tested:** SIO is not needed for that. The PIO path loses 56 slots only because sync,
preamble, guard and Data Island words are palette entries of the SAME pages as the pixels
(240..254, and 184..199 + 216..239 with HDMI audio). The converter's page field is 5 bits
(32 pages of 4 KB in the 128 KB block), so those words can live in a third "control" page
if the converter picks the page by POSITION in the line: a counted program (X = counter,
page constants from `in null,5` = 0 and `in y,5` = 1, since Y = 0x1001) with the counts as
header bytes in the line buffer, written by the ISR: `[n blank bytes][blank...][n pixel
pairs][pixels...]`, a vblank line = blank records only. Zero CPU per line, like today.
Known obstacles: (1) PIO instruction memory: a straight version is ~23 instructions + the
10 of the output program > 32 where both share one PIO; (2) the line buffer must start at
the front porch (the count has to precede the bytes it covers), which moves the island
offsets and the line IRQ phase; (3) the DS80 row-palette loop and the x3 program need their
own variants; (4) only bytes 184..255 of the control page are used, so it can overlay the
line buffers' block: ~1.2 KB, not 4 KB. Model the program on the host before any hw round.
That gives PIO what HSTX has (222 on eLeMeNt, 240 on TS-Conf). The last 34 are not HDMI's:
0..15 ZX and 152..167 UI (overlays, LED panel, toasts), 244 scanline grey, 255 the fill
outside the fb; they need a policy on BOTH back-ends (lend them to the game, overlays take
the nearest game colour while shown).

**Owner's decision 2026-12-18:** 222 slots are enough (the last 34 stay with ZX / UI /
scanline / fill, no overlay policy wanted). The control-page converter is DEFERRED, an idea
only. The SIO TMDS path is not needed and is closed: no speed case, no colour case.
The `[TSPAL]` probe (`src/app/SioPalProbe.h`, the scopes in Video.cpp, the first-run-only
reference in SioTmdsBench.c) was reverted the same day, never committed. The `[SIOB]` bench
itself (`HDMI_SIO_BENCH`, `src/app/SioTmdsBench.c`, the hooks in hdmi.c and TsConf.cpp) was
removed from the tree as well; it is in git history at 50111d80.

## HDMI PIO: counted converter, control page (2026-12-18, NOT hw-tested)

Built the same day the idea was deferred (owner: "делаем"). The PIO back-end now deals
the same slots as HSTX: **222 on eLeMeNt (`PAL_K`), 240 on TS-Conf (`TS256_POOL`)**, and
`pairSafeSlots` no longer keeps the Data Island / x3 slots away. `hdmi_palette_slot_writable`
is always true; `hdmi_mode_uses_x3` is gone. Still not HDMI's: 0..15 ZX, 152..167 UI, 244,
255. Nothing is spent per line: the ISR writes a few header bytes, the PIO does the rest.

- **Programs live in `src/drivers/hdmi/hdmi_conv_prog.h`** (instruction arrays, control
  slot numbers, the line layout builder) so that the host model
  `tools/hdmi_conv_test.c` runs the very words the firmware loads. Read the header's
  comment before touching either. 19 instructions (2 px per byte) / 22 (x3, 20 until 2026-12-20) + the 10 of
  the TMDS program on the same PIO.
- **The line buffer is a stream of records** `[count][bytes]`, CONTROL and PIXEL records
  alternating, a pixel count of 0 = "no pixels here". Control bytes are slot numbers of
  the control page (`HDMI_CV_*`: 4 sync words, island preamble / guard / 2 x 16 data,
  video preamble / guard, the scanline grey), pixel bytes are palette slots. X counts
  down, Y is the block base. Counts: `out x,8` for control (1..256); `out x,9` for pixels
  reads the replicated byte as b | (b&1)<<8, so a pixel record is odd 3..255 or even
  258..512 (`hdmi_cv_pix_ok`) and the layout pads with one-byte control records
  (`hdmi_cv_layout`: active `[c][hs+bp][p][pixels][c][post][0]...`, blank `[c][<=256][0]...`).
- **The line starts at hsync, not at the active area**, so a count precedes what it
  covers: the island sits at stream offset 1, the pixels at `hdmi_cv_L.pix`. Both line
  kinds are `hdmi_cv_L.len` bytes (the DMA count is fixed per mode).
- **The program has NO line sync.** A malformed stream slides every later line. Hence:
  hdmi_init primes both buffers with whole blank lines before the chain starts, the ISR
  stamps headers (`hdmi_cv_stamp`) only into the buffer that is not playing, a scanline
  line is prepared complete before it is switched in (`hdmi_scanline_prepare`), and
  `hdmi_cv_ok == false` (no layout for the geometry) makes the ISR draw nothing.
- **Pages (2 px):** CRT grille page = the counter's bit 0 (`in x,1`), so the first pixel
  byte reads page 1: `HDMI_PAGE_A` is physical page 1, `HDMI_PAGE_B` page 0, the control
  page is page 2 (`HDMI_CTL`). The grille no longer rewrites the line buffer.
- **DS80 row palette:** the per-line DMA word now overwrites ONE instruction
  (`HDMI_CV2_PAGE_AT`): `in null,1` = page 0, `in y,1` = page 1, idle = the `in x,1`
  already there. No `pio_sm_set_wrap` any more. The DS80 snapshot restore copies all 256
  slots (it used to skip the island ones).
- **x3 (3 px per byte)** (as first built; since 2026-12-20 the control slots have their own
  address and any number, see "DS80 row palette in the big modes"): address = (Y<<14) | ctl<<13 | byte<<5 | phase<<3; the block is
  a 16 KB-aligned heap block, palette half + control half. Control bytes are ODD
  (`HDMI_CV_X3_CTL(n)`), phase = counter bit 0 (`hdmi_cv_phase`), so a control slot is
  written once per phase (`hdmi_x3_cput`). Extra x3 control slots: 4 x video preamble
  tail, EDGE (the active end that falls inside a byte), FILL (an odd pixel count > 255
  ends on a control byte showing slot 255). Slot 255 is mirrored into EDGE / FILL by
  `hdmi_emit_slot` / `hdmi_x3_resync`.
- **RAM (UVp2w 16 MB, against the build before the change):** `conv_color` block
  0x2500 -> 0x2600 (fixed size; line buffer 0 and the layout sit in its tail, exactly up
  to the vector table's ALIGN(512), so `.data` did not move), line buffer 1 in `.bss`,
  the scanline line on the heap (only when scanlines are on). `.dispovl_p` 0xf0c ->
  0xef0, `.dispbss_p` +16, **`.bss` +8 B**, the 0x20040000 boundary still inside
  `sz53n_subTable` (0x2003ffa0 -> 0x2003ffa8). The first cut had `.bss` +200 B and the
  table wholly above the boundary; what brought it back: converter arrays `const`
  (flash), `hdmi_cv_stamp` in SCRATCH_X (4032 of 4096 used now, 64 left),
  `hdmi_x3_mirror` in flash (its callers are flash), `hdmi_pa` / `hdmi_cw` always_inline
  (out-of-line copies landed in flash behind veneers on the island path). No flash `bl`
  from SCRATCH_X or the `.dispovl` window (checked with objdump).
- **Host checks:** `tools/hdmi_conv_test.c` (a PIO interpreter over the header's arrays:
  every 2-px geometry of the mode table, the 11 x3 layouts, grille, both row-palette
  patches, active/blank sequences, phases, lengths): 293641 checks, 0 failed; 4 of 4
  effective program mutations are caught. `hdmi_tmds_line_test` and `hdmi_hstx_test`
  unchanged, pass.
- **hw 2026-12-18 (DVp2, PIO, 720x576 + HDMI audio, build 11:39:58):** picture and
  sound up, eLeMeNt HGFXHAM8 runs, 60/60 frames in time; the one-per-boot
  `TMDS FIFO underrun ... isr gap max 1.2 s` line is the init pause and is in the logs of
  the build before the change too. Everything below is still owed.
- **What else rides on the freed slots** (surveyed 2026-12-18): TS-Conf 256c pool 240
  and the pair modes (done above); VDAC2/FT812 follows the pool by itself
  (`ft812PalLutInit`: 6x8x5 at 240 slots instead of 6x6x5, the adaptive palette too);
  the eLeMeNt HAM cube 6x7x4 -> 6x9x4 (its picture palette went to 222 and back to 168: no gain, `other-machines.md`).
  NOT moved: the Next's fixed RGB333 lattice (`NEXTVID::isSlot`, 6x7x4 minus black):
  an exhaustive search over the level sets gives mean error 27.3 -> 23.6 at 6x7x5 (210)
  or worst 63 -> 51 at 6x8x4 (192), a small gain for retuning a hw-checked table;
  Enterprise (128 slots, 0..127), SAM, ULA+, Gigascreen blends (17..136) need no more.
  The slot table in `src/ui/UiGfx.cpp` above `UI_PAL_BASE` describes the old layout.
- **hw 2026-12-18, owner on DVp2 (PIO, 720x576, v_total 619):** CRT grille OK, DS80 +
  Karabas Palette Test OK, the big x2/x3/x4 modes OK, eLeMeNt NETHER (222 slots) OK.
  **Scanlines NOT OK - the "no line sync" risk, found by `tools/hdmi_line_order_sim.py`**
  (the ISR's bookkeeping: which buffer it writes while which one transmits). With
  scanlines and an ODD v_total (619, 625, 523, 627) line 0 plays for a third time the
  buffer drawn on the last blanking line, and line 0's own draw goes into that very
  buffer: a blank line turned active in mid-play, and the converter slid for good.
  Without scanlines, or with an even v_total, no write ever lands in the transmitting
  buffer (the sim prints `[]`). The old byte-per-pixel buffers did not care. **Fix
  (hw-confirmed 2026-12-18, DVp2 PIO 720x576, owner: scanlines work; `debug/UVp2w-pio222-5-1.1.6`, build 13:48:33):** in that case line 0 only flips the
  buffer and line 1, when it is free, draws it (`cv_late`); the sim then prints `[]`
  for every line count. SCRATCH_X is at 4092 of 4096 after it: nothing more fits in
  the ISR's bank, the next byte has to leave it (and anything moved to the `.dispovl`
  window shifts `.bss`: the 0x20040000 margin is +8 of +96 used).
- **Checked without hardware 2026-12-18 (the back-ends the owner did not run):**
  HSTX TMDS: `hdmi.c` compiled with the MURM2-HSTX flags from HEAD and from the tree
  disassembles identically, less the dead `hdmi_mode_uses_x3` stub - the expander copy
  did not change. VGA: `vga.c` keeps a full 256-entry table and treats no index
  specially, so the pool of 240 / PAL_K 222 it now gets on PIO-board images is what the
  HSTX-board images already gave it. TS-Conf 256c on PIO: the slots are the ones NETHER
  proved on hw, the pool-240 code is the one HSTX builds ran. HSTX RAW (`-DHDMI_HSTX=RAW`,
  the only HSTX variant that uses the PIO converter): does NOT build at HEAD either
  (`graphics.c`: `VMODE_630_BASE` undeclared under HDMI_HSTX == 1), so it was not
  checked and is not this change's regression. Owner 2026-12-18: RAW is not needed, skip it.
- **Owed on hw** (test build `debug/UVp2w-pio222-5-1.1.6`): any picture at all on PIO
  (640x480, 720x576, 720x480), HDMI audio on and off + the `HDMIAU` dur/gap meter and
  the TMDS stall meter, scanlines, CRT grille, DS80 + Karabas Palette Test (row palette),
  the big x4/x3/x2 modes, video mode switches back and forth (the "no line sync" risk
  shows as a picture shifted sideways after a switch), eLeMeNt NETHER (222 slots),
  TS-Conf 256c (pool 240), VGA unchanged on the same image, HSTX boards unchanged.
