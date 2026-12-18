# Debug / trace build options. All OFF by default; each one turns on `#if XXX_TRACE`
# (or similar) diagnostics in the sources. Their compile definitions are in
# cmake/debug-defines.cmake (they need the target, which does not exist yet here).

# Per-boot HSTX diagnostics: the engine settings, the eight bit[] entries, a 4 ms
# line-rate measurement and the Data-Island slot dump. Off by default — that is
# ~20 UART lines and a 4 ms stall on core1 at every boot, and the one line that
# names the back-end and its clock prints unconditionally anyway.
option(HDMI_HSTX_TRACE "HSTX: dump the pad map, the line rate and the Data Island at boot" OFF)

# SIO TMDS encoder feasibility probe (src/app/SioTmdsBench.c): every 300 TS-Conf
# frames core0 times the live framebuffer through the RP2350 SIO TMDS encoder and
# the current paths, and checks the SIO words against a software encoder. A
# ~10-60 ms stall per run; test builds only. Prints [SIOB] lines (UART + debug.log).
option(HDMI_SIO_BENCH "TS-Conf: benchmark the RP2350 SIO TMDS encoder on live rows ([SIOB] lines)" OFF)

# Per-subsystem port-access tracing toggles (debugging). OFF by default — when
# ON, gated `#if XXX_TRACE` Debug::log() calls in the sources become active.
# Add new toggles here following the same option(...) + compile-definition pattern.
option(IDE_PORT_TRACE "Enable PROFI IDE/HDD port access tracing" OFF)
option(FDD_PORT_TRACE "Enable WD1793 (ВГ93) FDD command/port tracing" OFF)
option(HOBBIT_TRACE "PK Hobbit: log configuration changes and unknown ports" OFF)
option(ELM_PALW "eLeMeNt HGFX: log foreign writes into its palette slots and slot-cache / TMDS mismatches ([PALW])" OFF)
option(RTC_PORT_TRACE "Enable MC146818 Mr Gluk RTC port access tracing" OFF)
option(PROFI_PORT_TRACE "Enable 0x7FFD/0xDFFD paging-port write tracing" OFF)
option(COL16_TRACE "Per-ZX-page access counts + #7FFD D3 flip rate for Pentagon 16col ([C16] every 60 frames)" OFF)
option(MC7FFD_TRACE "One-shot capture of #7FFD write tstates when a frame carries >=90 of them (beam-raced multicolor phase diagnosis)" OFF)
option(SCORP_FF_TRACE "Trace Scorpion IN/OUT on port #FF (ТЕСТ SCORPION port-FF diagnostic), capped" OFF)
option(VDISK_TRACE "Trace the SMUC virtual-FDD bridge: #7FBA select + WD1793 RDSEC/WRSEC + HDD LBA, correlated, low-noise" OFF)
option(MALLOC_FAIL_TRACE "Diagnostic: malloc returns NULL instead of panicking and prints the failed size, so the CALLER faults at its own PC" OFF)
option(SMUC_TRACE "Trace SMUC port accesses, including ones the DOSEN/SYSEN gate rejected (capped)" OFF)
option(GMX_TRACE "Trace Scorpion GMX paging: port #00 magic/reset, 7EFD plane, 1FFD writes, romInUse transitions, TR-DOS trap entry/exit (capped)" OFF)
option(TIMEX_PORT_TRACE "Trace Timex TC2068: every #F4/#F5/#F6/#FF access with the Z80 PC, plus the tape mount decision and every CP A in ROM space (the flashload trap) — run-collapsed and capped" OFF)
option(TAPE_WEAR_TRACE "Log every fault the worn-tape emulation injects (Storage > Tape > Tape wear): kind, length, block and phase" OFF)
option(TSFM_TRACE "1 Hz TSFM budget probe: status-read/write counts per frame + how late in the frame the FM player runs" OFF)
option(DECLASH_TRACE "Video > Clash fix: the sprite-shape matcher ([DCM] on a change, [DCL] per shape learnt, see Declash.cpp)" OFF)
option(PAGE_TRACE "Trace ROM selection: every 0x7FFD write, TR-DOS map/unmap, and an alarm when an IM1 interrupt enters the 128K ROM with a dead 0x5B00 stub" OFF)
option(SND_PORT_TRACE "Enable per-port I/O histogram (sound-DAC port hunting)" OFF)
option(PERF_TRACE "Enable per-60-frame CPU/HDMI/FPS performance logging" OFF)
# Per-ACCESS histograms on top of PERF_TRACE (Z80 opcode mix, TS-Conf physical
# page hits, TS-Conf DMA src/dst pages — the `[PERF] z80:` / `pages:` / `dma` lines).
# They cost ~5 ms per TMNT frame (a counter on every guest memory access), so they
# are off unless a profiling session asks for them; PERF_TRACE stays cheap.
option(PERF_HIST "Per-access Z80/TS-Conf histograms in the PERF log (slow; needs PERF_TRACE)" OFF)
# eLeMeNt HGFX core1 queue: SRAM (16 KB of heap, default) or uncached PSRAM for an A/B (ElmHgfx.cpp ELM_Q_SRAM).
option(ELM_Q_SRAM "eLeMeNt: the HGFX core1 queue in SRAM (OFF = uncached PSRAM)" ON)
set(ELM_Q_LOG2 "" CACHE STRING "eLeMeNt: the HGFX core1 queue size, 2^n entries (empty = 12 in SRAM, 14 in PSRAM)")
# PERF_HIST's core0 PC sampler (PcProf.cpp): bucket = 2^PCPROF_SHIFT bytes of code.
# 6 (64 B) names a loop; 8 (256 B) keeps a 13 KB interpreter switch inside the
# 56 buckets one dump prints — the Next core spread over 200 x 64 B buckets left
# 40% of the samples unlisted (STNICCC, 2026-10-15).
set(PCPROF_SHIFT "6" CACHE STRING "PERF_HIST PC sampler: log2 of the code bucket size (6 = 64 B, 8 = 256 B)")
# Hash slots (power of two, 8 B each) and printed lines (14 buckets a line). A wide profile
# (eLeMeNt PF2026: 56 buckets = 5% of the samples) wants 512 / 16.
set(PCPROF_SLOTS "256" CACHE STRING "PERF_HIST PC sampler: hash slots (power of two)")
set(PCPROF_LINES "4" CACHE STRING "PERF_HIST PC sampler: PROF lines printed per window")
# Which core the sampler samples: 0 = the Z80 core, 1 = core1 (GS-Z80, HGFX engine, renderers).
# The SysTick is per core; core1 arms its own from the render_core loop (pcprof_core1_poll).
set(PCPROF_CORE "0" CACHE STRING "PERF_HIST PC sampler: the core it samples (0 or 1)")
# With PCPROF_CORE 1: count only the samples taken while the General Sound card has not been
# pumped for this many us (0 = every sample) - where core1 is when the card starves.
set(PCPROF_GSGAP "0" CACHE STRING "PERF_HIST core1 PC sampler: only while GS::pump has not run for N us (0 = off)")
option(NEG2_TRACE "Enable Profi negative-IDL attribution ([NEG2] lines)" OFF)
option(TS_VIDEO_TRACE "TS-Conf: capped trace of VConfig/TSConfig/page/offset register writes with frame line + PC" OFF)
option(MEM_ACCESS_TRACE "Count Z80 accesses per RAM page between load and eviction (accessor-mode feasibility study; slows readbyte/writebyte)" OFF)
option(GS_PERF_TRACE "Enable General Sound per-second perf counters (GS.cpp)" OFF)
option(HDMI_AUDIO_TRACE "Enable the 1 Hz HDMIAU: audio-health log line (hdmi_audio_health_dump)" OFF)
option(HDMI_LIVE_AUDIO_DIAG "Save HDMI audio rates during gameplay for Speed Test" OFF)
option(OPL_PERF_TRACE "Enable the ~6 s 'OPL: gen us/fr' YMF262 cost line (ESPectrum.cpp)" OFF)
option(GS_DEBUG_TRACE "Enable General Sound port-IO trace ring + auto-dumps (~50 KB SRAM)" OFF)
option(NGS_TRACE "Enable NeoGS 1 Hz health line (GS-Z80 PC / SD counters; ~2-4 ms UART stall per line)" OFF)
option(NGS_SD_TRACE "Also log every guest SD command (NGS_TRACE level 2; thousands of lines per directory scan)" OFF)
# [NXNEG] + the worst frame's core0 PC samples (NxFrameProf without the rest of
# NEXT_TRACE: a 100 us alarm on core0, 4 KB of heap, no 1 Hz dump). 2026-11-21, Fluid.
option(NXNEG_PROF "Next: core0 PC samples of the worst frame of each second on the [NXNEG] line" OFF)
option(NEXT_TRACE "Enable ZX Next 1 Hz health line (MMU/automap/PC/FPS state + nextreg event ring; ~7 KB of static SRAM on every board)" OFF)
option(NEXT_LINE_DIAG "ZX Next: log every line-interrupt pulse that was never acknowledged (line, IFF1/PC/stack when the loop saw it, lateness) — Pogie parallax glitch" OFF)
option(ZC_PORT_TRACE "Enable Z-Controller/DivSD SPI-SD command tracing (CS edges + command frames)" OFF)
option(RZX_TRACE "RZX playback log: machine/ROM sums at start, a checkpoint per second, paging changes, short/overrun frames — same lines as tools/rzx_replay_sim.c RZX_LOG=1" OFF)
option(ATM_PAGE_TRACE "ATM-Turbo paging trace only: page-register ring + page-table writes + RST #38 alarm (no SD flood)" OFF)
option(EVO_CFG_TRACE "ZX-Evo BaseConf: log every #7FFD/#xx77/#EFF7 write with the PC ([EVOP], same lines as tools/evo_sim.c ONLYCFG=1)" OFF)
option(NEO8_TRAP "Wild-jump hunter: log PC history + frame snapshot when execution enters screen memory (per-instruction hook; debug builds only)" OFF)
option(ZIFI_TRACE "Enable ZiFi (ESP-01S WiFi NIC) port/UART tracing" OFF)
option(HID_TRACE "Enable the periodic 'HID kbd:' USB-keyboard health line (stuck-key / dead-endpoint diagnosis)" OFF)
option(FT812_TRACE "TS-Conf VDAC2: [FT812] host/coprocessor/render/SD/GS counter lines every 60 frames (ZUMA loading-speed diagnosis)" OFF)
option(ZIFI_NET_VERBOSE "Per-packet trace of the ZiFi net client (+IPD/chanSend); floods logs" OFF)

# Debug > UART console ON from the first boot (Config default; NVS still wins once
# saved). For diagnostic images on boards where the menu cannot be reached, e.g.
# no picture. The board's DBG_UART_TX_PIN is where the log comes out.
option(DBG_UART_DEFAULT_ON "Debug UART console enabled by default" OFF)
