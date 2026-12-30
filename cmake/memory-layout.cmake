# Linker script, code overlay windows (.tsovl/.dmaovl/.ngsovl/.gsovl), the AY
# stereo slot. Feeds rp2350-memmap.ld via configure_file.

# Custom linker script reserves a fixed 128K region (RAM_PAGES01234567) for
# the 8 Z80 RAM pages backing pages 0-7 (m16c_pages: pages0123/pages46/57).
# All other code/data and the heap (which holds the framebuffer) live in a
# separate RAM region. The two regions sit in different SRAM banks with
# independent AHB ports — HDMI DMA reading the framebuffer cannot stall
# CPU access to Z80 RAM and vice versa.
# The linker script is a configure_file template: Z80_CORE_IN_RAM=ON (default since
# 2026-09-06) places every function of src/speccy/z80/Z80_JLS.cpp in SRAM (.data) instead of
# flash (~24.5 KB at -Os, ~44 KB at -O3). OFF is the escape hatch for a board that
# cannot spare the SRAM — see the TS-Conf performance notes in CLAUDE.md.
option(Z80_CORE_IN_RAM "Place the Z80 core (src/speccy/z80/Z80_JLS.cpp) in SRAM instead of flash" ON)
if (Z80_CORE_IN_RAM)
    set(Z80_CORE_TEXT_EXCLUDE "*Z80_JLS.cpp.o*")
    set(Z80_CORE_RAM_RULE "*Z80_JLS.cpp.o*(.text .text.*)")
else()
    set(Z80_CORE_TEXT_EXCLUDE "")
    set(Z80_CORE_RAM_RULE "")
endif()
# Code overlays (src/app/CodeOverlay.h explains the mechanism, the ordering rule and
# the reachability rule for what may live in a window). Two families of hot code
# are SRAM-resident and useless to most sessions, and code cannot be allocated at
# runtime, so each gets a FIXED VMA under the core0 stack instead of an address
# inside .data; CodeOverlay::apply() copies in the windows a given boot needs and
# our own _sbrk() hands the rest to the heap.
#
#   .gsovl  General Sound / NeoGS: the GS-Z80 redcode core, its memory callbacks,
#           the SD and MP3 paths. ~25 KB. Collected BY OBJECT FILE (src/speccy/devices/gs/ is
#           GS-only) and the same objects are excluded from .data's .time_critical
#           sweep below — an object-file rule cannot be forgotten the way a
#           per-function mark can. Needs no runtime claim: Audio > General Sound
#           is AC_REBOOT and GS::init() has exactly one call site, gated on the
#           same Config::gs_enabled the window is.
#   .tsovl  TS-Conf renderer + #nnAF port/DMA/INT path, ~14.7 KB, marked per
#           function (Video.cpp and TsConf.cpp also hold non-TS RAM code).
#
# .gsovl is the HIGHER window on purpose — there is one sbrk ceiling and the heap
# grows up, so the lower window is the one that can be handed back while the
# upper one is reserved, and TS-Conf is the rarer feature. Measured on PICO_DV:
# a session with neither gets ~40 KB of heap back, GS-on/TS-off gets ~14.7 KB.
#
# OFF puts a family's code back in .data, i.e. resident on every machine, which
# is what it was before 2026-09-10. TSCONF_HOT_IN_RAM / TSCONF_RENDER_IN_RAM
# still decide whether the TS code is RAM-resident AT ALL — with both OFF the
# .tsovl window is simply empty and the heap gets all of it on every machine.
option(TSCONF_CODE_OVERLAY "TS-Conf: put the TS-only hot code in a fixed-VMA SRAM overlay, handed to the heap on other machines (~14.7 KB)" ON)
option(GS_CODE_OVERLAY "General Sound/NeoGS: put src/speccy/devices/gs/'s SRAM-resident code in a fixed-VMA overlay, handed to the heap when GS is Off (~25 KB)" ON)
# .ftovl: TS-Conf VDAC2 (FT812) only — the coprocessor loop, a private copy of
# miniz's tinfl_decompress (FtInflate.c, renamed ft_tinfl_*), TJpgDec's per-MCU
# path, the MJPEG framebuffer sink and the output quantizer. Loaded only on a boot
# that comes up as TS-Conf with Machine > TS-Conf > Options > VDAC2 on (both are
# boot-time facts: Ft812::init has one call site, in setup, under that condition),
# heap on every other boot. It sits BELOW .tsovl, so a TS-Conf boot without VDAC2
# simply has a longer base heap region.
option(VDAC2_CODE_OVERLAY "TS-Conf VDAC2: put the FT812 hot code (coprocessor, inflate, MJPEG) in a fixed-VMA SRAM overlay loaded only when VDAC2 is on" ON)
option(NEXT_CODE_OVERLAY "ZX Spectrum Next: put NextVideo.cpp's SRAM-resident renderer in a fixed-VMA overlay loaded only on a Next boot (~20 KB of heap back on every other machine)" ON)
option(DMA_CODE_OVERLAY "Z80 DMA / zxnDMA: put Z80DMA.cpp's SRAM-resident code in a fixed-VMA overlay, handed to the heap when DMA is Off (~5 KB)" ON)
option(ELM_CODE_OVERLAY "eLeMeNt ZX: put Z80::exec_nocheck_elm (the opcode switch loop) in a fixed-VMA overlay at the top of the Next window, loaded on an eLeMeNt boot only (~10 KB)" ON)
# .zxovl (2026-12-01): the CLASSIC ZX renderers (VIDEO::MainScreen and its Snow / Blank /
# OSD twins, the Top/Middle/Bottom border walkers, Update_Border_* incl. DS80 and
# Gigascreen, the Gigascreen prev-FB window) - ~19 KB of SRAM code the ZX Next never
# runs (host gcov, docs/notes/memory-sram-flash.md "Next session SRAM"). Not under the
# stack like the others: it sits BETWEEN .data and .bss, so .bss and the heap base keep
# the addresses they had with this code in .data (SRAM bank groups 0-3 / 4-7 split at
# 0x20040000: after .bss it pushed ~20 KB of hot .bss into group 0-3, beside the RAM
# code, and the Next lost FPS, hw 2026-12-01). A Next boot does not load it and gives
# the range to the framebuffer as a donor. No size term. Marked per function:
# ZX_OVL_CODE (src/app/CodeOverlay.h).
option(ZX_CODE_OVERLAY "Classic ZX renderers: put them in an SRAM overlay between .data and .bss that a ZX Next boot gives to the framebuffer (~19 KB)" ON)
# The AY stereo slot is a different shape from the three windows above: it is not
# "reserved or released" but "one of four bodies loaded". ABC, ACB, BAC and
# Mono share ONE slot (ld OVERLAY + NOCROSSREFS) sized max instead of sum.
# CBA reuses ABC with exchanged output buffers. It lives in .data, NOT in the window
# chain: AY is always present, so a slot there would be permanently reserved and
# would strand every releasable window above it.
option(AY_STEREO_SLOT "AY: share one SRAM slot between the four stereo mixers instead of keeping all four resident" ON)

# A window base is fixed, so its size cannot be derived from the collected
# content (ld places the section before it knows the size) — hence a constant and
# the ASSERTs in the script. AUTO sizes each window from the options that feed it,
# because spare bytes ARE wasted on a session that loads the window (they are
# heap on every other one). Measured on PICO_DV/MinSizeRel 2026-09-10:
#   .tsovl  23 520 B (13 460 loaded + 10 060 .tsovl_bss) on 2026-09-19, and it
#           is now the SAME on every variant — VGA-HDMI, SOFTTV, TFT_ST7789,
#           ZERO2-PIOUSB and MURM_WS all measure byte for byte identical, because
#           the 2026-09-13 renderer split moved the display-dependent halves to
#           flash. It was NOT always so (14 724 B on PICO_DV against 16 900 on a
#           SOFTTV build in 2026-09-10, which cost one broken build_all run), so
#           re-measure ACROSS VARIANTS after touching the renderer rather than
#           trusting this line.
#   .gsovl  redcode 13 900 + GS.cpp 9 932 + NgsSd 1 444 + NgsMp3 146 = 25 422
#           (identical on SOFTTV — only the TS window varies)
# Override with a number or an ld size suffix if an ASSERT fires; re-measure with
# `arm-none-eabi-size -A <elf> | grep -E '\.(ts|gs)ovl'`.
set(TSOVL_WIN_SIZE "AUTO" CACHE STRING "Size of the TS-Conf code overlay window, or AUTO (rp2350-memmap.ld)")
set(GSOVL_WIN_SIZE "AUTO" CACHE STRING "Size of the GS/NeoGS code overlay window, or AUTO (rp2350-memmap.ld)")
set(NGSOVL_WIN_SIZE "AUTO" CACHE STRING "Size of the NeoGS-only code overlay window, or AUTO (rp2350-memmap.ld)")
set(FTOVL_WIN_SIZE "AUTO" CACHE STRING "Size of the VDAC2 (FT812) code overlay window, or AUTO (rp2350-memmap.ld)")
set(NXOVL_WIN_SIZE "AUTO" CACHE STRING "Size of the ZX Next renderer code overlay window, or AUTO (rp2350-memmap.ld)")
set(DMAOVL_WIN_SIZE "AUTO" CACHE STRING "Size of the classic Z80 DMA byte-loop overlay window, or AUTO (rp2350-memmap.ld)")
set(DMAROVL_WIN_SIZE "AUTO" CACHE STRING "Size of the Z80 DMA register/service overlay window (.dmarovl), or AUTO (rp2350-memmap.ld)")

if (TSOVL_WIN_SIZE STREQUAL "AUTO")
    # Each term is ONE contributor of the window, measured from the map file
    # (`awk '/^\.tsovl/{p=1} ...'` on <elf>.map gives the per-object split; the
    # ELF-level totals come from `arm-none-eabi-size -A <elf> | grep tsovl`).
    # Figures below are 2026-09-19, MinSizeRel, and identical on all five
    # variants measured — see the note above before assuming that still holds.
    set(_TSOVL_BYTES 0)
    if (TSCONF_RENDER_IN_RAM)
        # Video.cpp's .tsovl: 8068 B, plus its 28 B .tsovl_ro and most of the
        # 248 B of linker veneers the window needs for calls out of it. It was
        # 14 776 B before the 2026-09-13 renderer split (tsRenderExec at -O2
        # without unrolling, the GFXOVR merge left in flash). +768 on 2026-10-14:
        # the two-renderer queue (claim/release under a spinlock, the core0
        # helper) added 624 B.
        math(EXPR _TSOVL_BYTES "${_TSOVL_BYTES} + 9216")
    endif()
    if (TSCONF_HOT_IN_RAM)
        # TsConf.cpp's .tsovl: 4556 B (portRead/portWrite, dmaStatus/dmaStart/
        # dmaExecBulk, tsIntPoll, endFrame, fmWrite, cpuWriteGate). It was 3840
        # here and the DMA's IDE device (2026-09-18) is what took it over — the
        # term had in fact been under-counting for a while and was living on the
        # renderer term's slack, which is exactly how an AUTO that is a sum of
        # lumped terms fails: raise the term whose CODE grew, not the total.
        math(EXPR _TSOVL_BYTES "${_TSOVL_BYTES} + 5376")
    endif()
    # CPU.cpp's .tsovl: CPU::tsFrameLoop, the TS-Conf frame ("Stage D") moved out
    # of the RAM-resident CPU::loop — 736 B measured 2026-09-30 (m2p2, both HDMI
    # back-ends), + room for its veneers. Not option-gated: TS_OVL_CODE is.
    math(EXPR _TSOVL_BYTES "${_TSOVL_BYTES} + 1024")
    # PERF_TRACE pulls TsConf::intTrace + the INT-ring code into the window as
    # well (measured +2572 B: TsConf +2484, Video +80). Without this the ASSERT
    # fires on every PERF build, which is exactly when you need one.
    if (PERF_TRACE)
        math(EXPR _TSOVL_BYTES "${_TSOVL_BYTES} + 3072")
    endif()
    # TS_VIDEO_TRACE ([TSPAL] / [TSYGC] counters inside the renderer and the tick):
    # .tsovl 17 380 B against 15 444 plain (UVp2w 16 MB, 2026-12-18) = +1936 B.
    if (TS_VIDEO_TRACE)
        math(EXPR _TSOVL_BYTES "${_TSOVL_BYTES} + 2048")
    endif()
    # TS-Conf-only DATA rides in the window too and is NOT gated by either
    # option above (the TS_OVL_BSS/TS_OVL_DATA macros are unconditional), hence
    # a flat term: .tsovl_bss 10 060 B (TsConf 2600 = the DRAM-cache tags and
    # the ts256 reduce tables, Video 7460 = the ts256 palette-bank maps, the TSU
    # line buffers, s_pairmap, ts_band_slot) + .tsovl_data 560 B (the DRAM-cache
    # rows' 0xFF fill and the row->page maps, loaded so a claim re-initialises
    # them from flash) = 10 620 B.
    # + 1 KB (2026-10-11): TsConf::cram / sfile moved into the tail too (they were
    # .bss on every machine; a Next session at 720x576 wanted the 1 KB).
    math(EXPR _TSOVL_BYTES "${_TSOVL_BYTES} + 10240")
    # The HSTX command-expander build (HDMI_HSTX=2: TMDS, or AUTO on the GPIO 12-19
    # boards) has a 240-slot ts256 pool instead of 184, and the per-slot tables
    # (ts256_slot_col/ref, ts256_pool, the dirty words) are TS_OVL_BSS: measured
    # .tsovl_bss 9348 B against 9036 on the PIO variant (2026-09-28, m2p2 HSTX
    # overflowed the window by 48 B). Same predicate as HDMI_HSTX_ON in cmake/display.cmake, which
    # is computed too late for this block.
    if (HDMI_HSTX STREQUAL "TMDS" OR (HDMI_HSTX STREQUAL "AUTO" AND (PICO_PC OR MURM2 OR PICO_PC2 OR FRUIT_JAM)))
        math(EXPR _TSOVL_BYTES "${_TSOVL_BYTES} + 512")
    endif()
    # 23 040 B against ~22 500 B in use (2026-09-22: Video ~8.1 K + TsConf 5116 +
    # veneers 248 loaded, 9 036 .tsovl_bss after s_gline left), i.e. ~0.5 KB of slack —
    # spent only on a TS-Conf session, since every other machine gets the whole
    # window as heap. Tight on purpose: the ASSERT is the guard, and a term is
    # raised when ITS code grows, not the total.
    set(TSOVL_WIN_SIZE_EFFECTIVE ${_TSOVL_BYTES})
else()
    set(TSOVL_WIN_SIZE_EFFECTIVE ${TSOVL_WIN_SIZE})
endif()
if (NOT TSCONF_CODE_OVERLAY)
    set(TSOVL_WIN_SIZE_EFFECTIVE 0)
endif()

if (GSOVL_WIN_SIZE STREQUAL "AUTO")
    # 2026-09-30 (m2p2, both HDMI back-ends): .gsovl 21 280 B of code + .gsovl_bss
    # 1 500 B (GS_OVL_BSS: host/g2h/cmd FIFOs, s_cpu, the bank tables) = 22 780,
    # + 260 B slack — tight on purpose: on a NeoGS boot both GS windows are
    # resident and every byte of slack in either is heap that session loses.
    # The NeoGS-only code and data moved to .ngsovl (below).
    # 2026-11-04: 23 344 B measured (DVp2w) after the NeoGS SRAM page cache — the
    # card-PC sampler on the 37.5 kHz tick + ngs_ram_ptr in the ZX-DMA peek/poke.
    # 2026-11-20: 23 840 B (code 22 264 + bss 1 576) - the cache's third slot (lent by the
    # eLeMeNt's HGFX arena) widens every ngs_ram_ptr loop, and the sampler counts the
    # card's write page beside its PC (gs_cb_write keeps the slot).
    # Same day, 25 032 B (code 23 456 + bss 1 576): the redcode core reads the slot tables
    # itself (Z80_compat.h GS_Z80_INLINE_MEM: the opcode fetch inline, READ / WRITE / FETCH
    # one SRAM copy each, direct calls) - the opcode fetch inlined in the dispatch is most of it.
    # Same day, 33 248 B (code 31 672 + bss 1 576): GS_Z80_SWITCH, z80_run's switch loop with
    # the unprefixed bodies inlined and opcode-specialised (tools/gen_gs_switch.py policy "gs";
    # the policy is the size knob: "all" ~ +5 KB more, "none" ~ -4 KB and no gain).
    # 2026-12-03: 34 432 B (code 32 856 + bss 1 576; DVp2w with GS_BB_PROBE, ~40 B of it):
    # GS::hostReadBB moved into the window (TheLink's dragon: 72k #BB polls/s at ~610 ns
    # each from flash).
    if(GS_Z80_SWITCH_EFFECTIVE)
        set(_GSOVL_BYTES 34560)
    else()
        set(_GSOVL_BYTES 25088)
    endif()
    # The GS trace options add code to the same objects (counters, the handshake
    # ring writer, the per-command SD log), so the window has to grow with them.
    if (GS_PERF_TRACE OR NGS_TRACE OR NGS_SD_TRACE OR GS_DEBUG_TRACE)
        math(EXPR _GSOVL_BYTES "${_GSOVL_BYTES} + 6144")
    endif()
    set(GSOVL_WIN_SIZE_EFFECTIVE ${_GSOVL_BYTES})
else()
    set(GSOVL_WIN_SIZE_EFFECTIVE ${GSOVL_WIN_SIZE})
endif()
if (NOT GS_CODE_OVERLAY)
    set(GSOVL_WIN_SIZE_EFFECTIVE 0)
endif()

if (NGSOVL_WIN_SIZE STREQUAL "AUTO")
    # 2026-09-30 (m2p2): .ngsovl 5 704 B of code (NgsSd/NgsMp3 .time_critical +
    # GS.cpp's ngs_cb_in/out, ngs_rebuild_map, ngs_map_half16, ngs_warm_reset,
    # zxDmaRead/Write) + .ngsovl_bss 1 352 B (the card SD state, the MP3 SCI file)
    # = 7 056, + 112 B slack (see the .gsovl note on why tight). Loaded only on a
    # NeoGS boot.
    # 2026-11-04: 7 656 B measured (DVp2w) — ngs_map_half16 / ngs_rebuild_map
    # resolve every RAM slot through ngs_ram_ptr (the NeoGS SRAM page cache).
    # 2026-11-20: 7 808 B (code 6 456 + bss 1 352): the third cache slot in ngs_rebuild_map.
    set(NGSOVL_WIN_SIZE_EFFECTIVE 7936)
    if (GS_PERF_TRACE OR NGS_TRACE OR NGS_SD_TRACE OR GS_DEBUG_TRACE)
        math(EXPR NGSOVL_WIN_SIZE_EFFECTIVE "${NGSOVL_WIN_SIZE_EFFECTIVE} + 2048")
    endif()
else()
    set(NGSOVL_WIN_SIZE_EFFECTIVE ${NGSOVL_WIN_SIZE})
endif()
if (NOT GS_CODE_OVERLAY)
    set(NGSOVL_WIN_SIZE_EFFECTIVE 0)
endif()

if (FTOVL_WIN_SIZE STREQUAL "AUTO")
    # 13 944 B measured 2026-10-01 (DVp2, FT812_TRACE build): ft_tinfl_decompress
    # 5510 at -O2 + its tables, TJpgDec's per-MCU path ~3.9 KB, cpProcess/ramgMove
    # 1.4 KB, the MJPEG sink (ftVidMcu/ftVidFlip/ftCarve) 2.6 KB, the quantizer.
    # Tight: on a VDAC2 boot every spare byte is heap lost.
    # +4 KB on 2026-10-05: the display-list WALK (ft812RenderBand, execWord, vertex,
    # drawBitmap's clip front, clearBand) and the adaptive quantizer moved in — they
    # ran from flash through the XIP queue core0 keeps full, ~30 ms a frame of
    # instruction misses on ZUMA. Measure with `arm-none-eabi-size -A <elf> | grep ftovl`.
    # +8 KB more the same day (mip5): drawBitmapCold and the ARGB4444 / PALETTED4444
    # blit instantiations joined them — ~30 us per in-band cell as flash code.
    # Measured 28 000 B on the trace build (mip5: + the tile builder's texel/pack
    # helpers inlined). The window is heap only on a VDAC2 boot.
    set(FTOVL_WIN_SIZE_EFFECTIVE 30720)
else()
    set(FTOVL_WIN_SIZE_EFFECTIVE ${FTOVL_WIN_SIZE})
endif()
if (NOT VDAC2_CODE_OVERLAY)
    set(FTOVL_WIN_SIZE_EFFECTIVE 0)
endif()

if (NXOVL_WIN_SIZE STREQUAL "AUTO")
    # NextVideo.cpp's .time_critical (the scanline renderer, sprites, tilemap, layer
    # mix, copper). Lowest window: on every other boot it simply extends the base heap.
    # 21 112 measured (DVp2, 2026-10-09 evening; 19 104 / 16 608 earlier — the Next
    # renderer is still growing) + headroom. On a Next boot the slack is heap lost.
    # +Z80DMA's .nxdma_hot (the batched DMA copy loop, 1412 B) since 2026-10-09.
    # +5.7 KB on 2026-10-10 (NXModPlayer): the per-interrupt NextInt path (CTC,
    # sync, nextEventT, ack/reti; .time_critical.nxint) and NextPorts::output +
    # the DAC write, both from flash before, and the fused ula_final mixer. Paid
    # for by moving the sprite / palette logs (6 KB) to PSRAM. Measured 28 704 B
    # with NEXT_TRACE, 28 176 without. +2 KB on 2026-10-10 (NextSID): the blend
    # mixer (layer orders 6/7, nxMixBlendT) from flash — 33 672 B with
    # NEXT_TRACE, 33 016 without; +1 KB the same day (the DAC fast path,
    # the DMA-before-CPU frame head/tail). Still above .ftovl's base, so the early heap
    # of other machines does not move.
    # SD polling batch and headroom for both trace and normal Next builds.
    # 2026-10-11: nextInirBatch / nextSdPollBatch (rare) moved to flash;
    # decodeZ80N and nextLdirBatch stay here — both run per guest instruction
    # (and the LDIR batch per iteration when it declines), see Z80_JLS.cpp.
    # +1 KB 2026-10-11 (NXModPlayer, ~630 CTC interrupts a frame): MemESP::applyMMU,
    # NextReg::writeHot, NextMf::portWrite and the DAC publish left flash.
    # +8 KB the same day: Z80::exec_nocheck_next moved here with its opcode SWITCH
    # (src/speccy/z80/next_dispatch.inc) — the base-opcode handlers inlined into
    # it, 7.8 KB at -O2 (content 42 936 B; trace 43 776). The switch then got the
    # handler BODIES pasted in with the NextMemory accessors (tools/
    # gen_next_dispatch.py): content 47 408 B, trace 47 688. +440 B the same day,
    # the CTC independent-timers fast path (NextInt ctcRefresh): content 47 848 B,
    # trace 48 120. +1.4 KB 2026-10-11 (NextBench): the 640-wide pair frame (two
    # tilemap phases, the second mixer pass, the pair encode) and the Layer 2
    # column band: content 49 248 B. +0.9 KB the same day: the generalised
    # NextIdle note (noteNew), the row-major band loop, the span-limited second
    # mix: content 50 152 B, trace 50 072. Ceiling while .dmaovl must stay
    # inside .ftovl: .tsovl + .ftovl - .dmaovl = 51 328 B.
    # +0.5 KB 2026-10-11 (NextBench 640): core1 + core0 share the row queue —
    # rowClaim / rowRelease / renderJob, the per-core renderer context (NxCtx):
    # content 50 712 B. 128 B left under the ceiling: the next growth here has
    # to move something out (c0Help already lives in flash).
    # 2026-10-15 (STNICCC): nxBatch's memory-to-memory RUNS (+~300 B) paid for by
    # its rare per-byte cases going to flash (nxByteSlow); nextOtirBatch (300 B)
    # for the zxnDMA program OTIRs. Content 51 112 B — 88 B left.
    # 2026-10-20: the ULA screen-flip page per row + the border Gigascreen call
    # in the row renderer (Across the Edge / Insult) — +256 B.
    # 2026-10-21: the divMMC opcode trap filter takes only the off points of page
    # 0x1F (NextZXOS's SD driver loop lives on that page) and c1Drain marks
    # core0 waiting for the SD read-ahead — +128 B (content 51 488 B).
    # 2026-10-23: the ULA bitmap line captured at the beam (Shock's scroller):
    # two `bmpOvr` selects in the row renderer — +128 B.
    # 2026-10-27: ScanlineWork arms the next line inline when no writer races the
    # beam (one flash call less per raster line) — +128 B (content 51 744 B).
    # 2026-11-15: blank tilemap tiles skipped + the row flag + the Layer-2-alone
    # mix (Fluid) — +296 B, content 52 064 B (main, DVp2w): 51840 -> 52160.
    # Same day: the sprite row mask test in RenderSpritesLine + the veneer to its
    # flash builder — +168 B, content 52 232 B: 52160 -> 52288.
    # Same day: Layer 2 alone straight to the framebuffer (RenderL2Line's byte
    # span + RenderLayers' verdict, sprites rendered first) — +920 B, content
    # 53 152 B: 52288 -> 53248.
    # Same day: NextInt::reschedule (EI / RETI keep the slice running), the CTC
    # write fast path and NextPorts::ayWrite in SRAM — +784 B, content 53 936 B:
    # 53248 -> 54016.
    # Same day, the Z80 loop round (docs/z80-regcore-plan.md, stage A):
    # exec_nocheck_next 13 644 -> 9 566 B (reads without a time test, one shared
    # slow route instead of 17 inlined table calls) + 344 B of out-of-line
    # fallbacks — content 50 144 B: 54016 -> 50240.
    # Same day: NextPorts::ayWrite writes registers 0-13 inline (AySound.h,
    # no flash excursion per write) — +352 B, content 50 496 B: 50240 -> 50560.
    # 2026-11-21: LDI / LDD inline in the Next loop's ED switch, a run of them in
    # one go (Alien Neoplasma's LDI x16 room blitters) — +480 B, content 50 976 B
    # (DVp2w): 50560 -> 51072.
    # Same day: the raster tick's per-line path without flash calls (captureLine /
    # emitRow / ScanlineWork NX_NOLIB + nxStCopy, nxMapSnapPost + nxMapShadowAlloc in
    # RAM) and core0's SRAM mirrors of the PSRAM line queue — +1 024 B, content
    # 52 008 B (DVp2w): 51072 -> 52096.
    # Same day: the palette / sprite log positions per job (nx_seqOf) and nxAttrBeam in
    # RAM (the per-line nxRowFixups flash call only for flips / #FE / DMA shadows) —
    # +824 B, content 52 832 B: 52096 -> 52864.
    # Same day: CB, DD CB / FD CB and the hot DD / FD set in the Next loop
    # (xy_cb_loop.inc, shared with the eLeMeNt loop) — +2 024 B, content 54 856 B:
    # 52864 -> 54912.
    set(NXOVL_WIN_SIZE_EFFECTIVE 54912)
    # NEXT_TRACE adds timing forks inside NextVideo.cpp, i.e. inside this window
    # (NextReg.cpp's trace lives in .text), so a trace build needs its own term —
    # same rule as the .ngsovl one above.
    # PERF_TRACE adds its counters to the same code: 51 208 B measured 2026-10-16
    # (DVp2), 8 B over the plain term — it takes the trace term too.
    if (NEXT_TRACE OR PERF_TRACE)
        # trace content 51 296 B (2026-10-11): AT the ceiling, nothing left.
        # NEXTEST's one-walk pair text tilemap (+0.3 KB) was paid for by the
        # trace row probe moving to flash and 32-bit layer timer marks:
        # trace 51 216, normal 50 952. 2026-10-12: the Timex hi-res ULA path
        # (nxHiresInkPaper / nxHiresUlaRow / nxHiresPairRow) went to flash and
        # RenderSpritesLine to -O2 no-unroll (4308 -> 1208 B): content 47 248,
        # trace 47 608 — ~3.5 KB under the terms again. Terms unchanged.
        # 2026-10-23: +128 B with the plain term (the bitmap-line capture).
        # 2026-10-27: +128 B with the plain term (the inline line arm).
        # 2026-11-15: NEXT_TRACE content 52 632 B on DVp2w (the trace forks grew
        # with the code since — nobody had linked a trace build — plus the blank
        # tilemap rows and the sprite row mask of the plain term): content
        # 52 792 B — 51968 -> 52864; with the direct Layer 2 row 53 728 B -> 53824;
        # with reschedule / ctcWrite / ayWrite in SRAM 54 512 B -> 54528; the hot
        # pool's PC sample in NextInt::ack 54 560 B -> 54656.
        # The Z80 loop round of the plain term: NEXT_TRACE content 51 144 B
        # (DVp2w) -> 51264. A PERF_TRACE / PERF_HIST build was not linked.
        # The inline AY register write of the plain term: 51 488 B -> 51584.
        # The inline LDI / LDD (+480 B plain): 51584 -> 52096; PERF_TRACE + PERF_HIST
        # content 51 480 B (DVp2w-nxprof, 2026-11-21), NEXT_TRACE not linked.
        # The tick's RAM-only line path + SRAM mirrors (+1 024 B plain): 52096 -> 53120,
        # not linked. Per-job log positions + nxAttrBeam in RAM (+824 B): -> 53888.
        # The CB / DD / FD bodies (+2 024 B): -> 55936, not linked.
        set(NXOVL_WIN_SIZE_EFFECTIVE 55936)
    endif()
else()
    set(NXOVL_WIN_SIZE_EFFECTIVE ${NXOVL_WIN_SIZE})
endif()
if (NOT NEXT_CODE_OVERLAY)
    set(NXOVL_WIN_SIZE_EFFECTIVE 0)
endif()
# eLeMeNt Z80 loop window (.elmovl): Z80::exec_nocheck_elm + its four fallbacks
# (Z80_JLS.cpp, tools/gen_next_dispatch.py's elm flavour) + the FastDMA run and
# the chunky run writer (Element.cpp fdmaRun, ElmHgfx.cpp chunkyWriteRun, 2026-11-18).
# Sized for its content like .dmaovl. It aliases ZX pages 5/7 (rp2350-memmap.ld), not the Next
# region: every byte here comes out of the pages57 tail (Elm::tailAlloc), and a table that no
# longer fits there goes to the heap AFTER the early HGFX arena claim - the arena keeps its size.
set(ELMOVL_WIN_SIZE "AUTO" CACHE STRING "Size of the eLeMeNt Z80 loop overlay window, or AUTO (rp2350-memmap.ld)")
if (ELMOVL_WIN_SIZE STREQUAL "AUTO")
    set(ELMOVL_WIN_SIZE_EFFECTIVE 19136)   # 2026-12-30: +320 for the LCU2 store in the loop (elmLcu2Store + its gate in elmPoke8Slow / 16; PF2027). 2026-12-30: +128 for the chunky-window store in elmPoke8Slow (WOLF2026, owner approved): content 18 7xx. 2026-11-27: +512 for code below #4000 in the loop (elmLowOk, the JR idle tail, low plain stores; NETHER): content 18 472. 2026-11-19: CB + DD/FD (IX/IY) in the loop (+2 424), the LCU slot's stores and reads (+440), the HGFX register store and the plain-page store (+344) in the slow accessors: content 16 328; was 13 112. 2026-11-20: +1024 for the ED set in the loop (nx_ed, +848 B): content 17 176. 2026-11-22: Elm::splitRead (the OverClock ROM wait read, +156 B): content 17 344. 2026-11-22: +256 for hamCubeRowFast (HAM cube rows in RAM); +512 for runFlushHot + qRegApply moved out of .dmaovl (paired register queue entries)
    if (PERF_TRACE)
        set(ELMOVL_WIN_SIZE_EFFECTIVE 20544)   # 2026-12-30: +320 (the LCU2 store, as above). 2026-11-27: +512 (code below #4000, as above). 2026-11-22: + the HGFX queue depth/full counters inlined into the pushes (+512); + splitRead + hamCubeRowFast + runFlushHot/qRegApply; 2026-11-20 (content 17 960): + the PERF counters and the DD/FD histograms; the pages57 tail is short of the tables, they go to the heap
    endif()
else()
    set(ELMOVL_WIN_SIZE_EFFECTIVE ${ELMOVL_WIN_SIZE})
endif()
if (NOT ELEMENT_ZX)
    set(ELM_CODE_OVERLAY OFF)   # no eLeMeNt in this build (cmake/board.cmake): no window
endif()
if (NOT ELM_CODE_OVERLAY)
    set(ELMOVL_WIN_SIZE_EFFECTIVE 0)
endif()
# Two windows since 2026-10-11. The classic Z80-DMA byte loop (executeTransfer +
# transferOneByte, 3 272 B) is unreachable on the Next — doEnable() takes
# nxRunSync() — so it gets its own window, loaded only when the DMA card or an
# MB-02+ is present. The register file and the service path (handleDMA, the
# write/read/command decoders, captureAttrAfterTransfer, 2 560 B) are needed by
# BOTH, so they live in the window a Next boot does load.
# .dmaovl sits UNDER .nxovl, inside .ftovl's lower part (rp2350-memmap.ld), so
# a Next boot gets it back as base heap instead of a sub-4 KB island between two
# resident windows; TS-Conf + VDAC2 and the DMA card exclude each other for it.
if (DMAOVL_WIN_SIZE STREQUAL "AUTO")
    # classic loop 3 272 measured + eLeMeNt HGFX hot path. 5120 -> 6144 on 2026-11-13:
    # the HGFX path with its helpers forced inline (they were flash calls through
    # veneers, several per guest byte) + the packed byte runs: content 5 696 B,
    # PERF_TRACE ~5 870. +240 B the same day (the Z80 DMA loop hands eLeMeNt COPY
    # pieces to Elm::dmaCopy): content 5 936 B; the PERF counters no longer fit 6144.
    # 6144 -> 6400 the same day: Elm::memWrite's RAM front (chunky and VRAM windows) +
    # Hgfx::chunkyWrite, content 6 184 B (PERF_TRACE ~6 420).
    # 6400 -> 6656 on 2026-11-16: the Z80 DMA loop hands eLeMeNt #EB -> RAM pieces to
    # Elm::dmaFromCard (+56 B); the non-PERF build overflowed 6400 (PERF_TRACE content 6 664).
    # Same day, Hgfx::at() (buffer 1 in SRAM) inlined into the hot HGFX path: content 6 592,
    # PERF_TRACE 6 832 of 6 912 - the next growth needs both terms raised.
    # 6656/6912 -> 6912/7168 on 2026-11-16: core1Pump's Q_DRAW gate holds the draw for a
    # staged HAM palette (beamBelowPicture), PERF_TRACE content overflowed 6 912.
    # +1024 the same day: Hgfx::pairRowFast (the HRC / HRXC pair frame a cell at a time) in the
    # window - from flash it ran at 21 ms a frame on core1.
    # +256 the same day: Hgfx::pairSig (the pair frame's draw skipped while nothing it reads
    # changed) and rowPump's beam test; PERF_TRACE content was 8 136 of 8 192.
    # 2026-11-17: +1536 for the HGFX row renderers was REVERTED the same day. The window
    # already reaches 384 B below __ftovl_win_start (8448 against the 8064 that fit above
    # it), so every byte here lowers __ovl_low_start, the pre-apply heap ceiling of every
    # machine: +1.5 KB put a warm reboot's boot framebuffer into 8 chunks with 3 KB left
    # and Config::load panicked (hw, three reboots). More eLeMeNt RAM code wants its own
    # window at the .nxovl addresses, not this one.
    set(DMAOVL_WIN_SIZE_EFFECTIVE 8192)
    if (PERF_TRACE)
        set(DMAOVL_WIN_SIZE_EFFECTIVE 8448)
    endif()
else()
    set(DMAOVL_WIN_SIZE_EFFECTIVE ${DMAOVL_WIN_SIZE})
endif()
if (NOT DMA_CODE_OVERLAY)
    set(DMAOVL_WIN_SIZE_EFFECTIVE 0)
endif()
if (DMAROVL_WIN_SIZE STREQUAL "AUTO")
    set(DMAROVL_WIN_SIZE_EFFECTIVE 2688)  # register file + service: 2 560 measured + headroom
else()
    set(DMAROVL_WIN_SIZE_EFFECTIVE ${DMAROVL_WIN_SIZE})
endif()
if (NOT DMA_CODE_OVERLAY)
    set(DMAROVL_WIN_SIZE_EFFECTIVE 0)
endif()

# The objects whose .time_critical code moves into a window, and which .data must
# therefore stop collecting. Built from the options that are actually on.
set(OVL_EXCLUDE_OBJECTS "")
if (GS_CODE_OVERLAY)
    set(OVL_EXCLUDE_OBJECTS "${OVL_EXCLUDE_OBJECTS} *GS.cpp.o* *Z80_redcode.c.o* *NgsSd.cpp.o* *NgsMp3.cpp.o*")
endif()
if (DMA_CODE_OVERLAY)
    set(OVL_EXCLUDE_OBJECTS "${OVL_EXCLUDE_OBJECTS} *Z80DMA.cpp.o* *ElmHgfx.cpp.o*")
endif()
if (NEXT_CODE_OVERLAY)
    set(OVL_EXCLUDE_OBJECTS "${OVL_EXCLUDE_OBJECTS} *NextVideo.cpp.o* *NextInt.cpp.o* *NextPorts.cpp.o*")
endif()
# Universal image (docs/one-firmware-plan.md): hdmi.c is built twice, the PIO copy
# (hdmi.c.o) and the HSTX one (hdmi_hx.c.o, src/drivers/hdmi/hdmi_uni.h), and every
# RAM part of the two shares one address range, sized max(PIO, HSTX): the .hdmi_lut
# buffer, the time_critical code + .data (.dispovl_*, loaded from flash), the .bss
# (.dispbss_*, zeroed) and the line ISR in SCRATCH_X (.sxovl_*). hdmi_uni.c fills them
# for the copy the board runs, from hdmi_lut_clear() in main() before any HDMI call;
# crt0 copies and zeroes none of them. NOCROSSREFS: a copy may not reach the other.
if (UNIVERSAL)
    set(OVL_EXCLUDE_OBJECTS "${OVL_EXCLUDE_OBJECTS} *hdmi.c.o* *hdmi_hx.c.o*")
    set(DISP_EXCLUDE "EXCLUDE_FILE(*hdmi.c.o* *hdmi_hx.c.o*)")
    set(HDMI_LUT_SECTION "\
    /* .hdmi_lut of both hdmi.c copies at ORIGIN(RAM) (4 KB-aligned, see below). */\n\
    OVERLAY : NOCROSSREFS {\n\
        .hdmi_lut_p { . = ALIGN(4096); *hdmi.c.o*(.bss.conv_color) . = ALIGN(4); }\n\
        .hdmi_lut_x { . = ALIGN(4096); *hdmi_hx.c.o*(.bss.conv_color) . = ALIGN(4); }\n\
    } > RAM\n")
    set(DISPOVL_SECTION "\
    /* The two hdmi.c copies' RAM code + .data, one VMA (hdmi_uni.c loads one). */\n\
    OVERLAY : NOCROSSREFS {\n\
        .dispovl_p { *hdmi.c.o*(.time_critical* .data .data.*) . = ALIGN(4); }\n\
        .dispovl_x { *hdmi_hx.c.o*(.time_critical* .data .data.*) . = ALIGN(4); }\n\
    } > RAM AT > FLASH\n\
    __dispovl_slot  = ADDR(.dispovl_p);\n\
    __dispovl_p_lma = LOADADDR(.dispovl_p);\n\
    __dispovl_p_len = SIZEOF(.dispovl_p);\n\
    __dispovl_x_lma = LOADADDR(.dispovl_x);\n\
    __dispovl_x_len = SIZEOF(.dispovl_x);\n\
    /* ...and their .bss, zeroed by hdmi_uni.c for the copy loaded. */\n\
    OVERLAY : NOCROSSREFS {\n\
        .dispbss_p { *hdmi.c.o*(.bss .bss.* COMMON) . = ALIGN(4); }\n\
        .dispbss_x { *hdmi_hx.c.o*(.bss .bss.* COMMON) . = ALIGN(4); }\n\
    } > RAM\n\
    __dispbss_slot  = ADDR(.dispbss_p);\n\
    __dispbss_p_len = SIZEOF(.dispbss_p);\n\
    __dispbss_x_len = SIZEOF(.dispbss_x);\n")
    set(SXOVL_SECTION "\
    /* The two copies' line ISR (+ its pointers) in SCRATCH_X, one VMA. */\n\
    OVERLAY : NOCROSSREFS {\n\
        .sxovl_p { *hdmi.c.o*(.scratch_x.*) . = ALIGN(4); }\n\
        .sxovl_x { *hdmi_hx.c.o*(.scratch_x.*) . = ALIGN(4); }\n\
    } > SCRATCH_X AT > FLASH\n\
    __sxovl_slot  = ADDR(.sxovl_p);\n\
    __sxovl_p_lma = LOADADDR(.sxovl_p);\n\
    __sxovl_p_len = SIZEOF(.sxovl_p);\n\
    __sxovl_x_lma = LOADADDR(.sxovl_x);\n\
    __sxovl_x_len = SIZEOF(.sxovl_x);\n")
else()
    set(DISP_EXCLUDE "")
    set(HDMI_LUT_SECTION "\
    .hdmi_lut (NOLOAD): {\n\
        . = ALIGN(4096);\n\
        *hdmi.c.o*(.bss.conv_color)\n\
        . = ALIGN(4);\n\
    } > RAM\n")
    set(DISPOVL_SECTION "")
    set(SXOVL_SECTION "")
endif()
# Universal image with the ZERO2's PIO-USB host (PICOSPEC_PIO_USB, cmake/board.cmake):
# everything of Pico-PIO-USB and its TinyUSB glue that lives in SRAM - the
# time_critical code, .data and .bss - in ONE range right under the heap (.usbovl +
# .usbovl_bss, after .bss so that nothing else moves). crt0 neither copies nor zeroes
# it: main() loads it on a ZERO2 before the port's tuh_init(), and gives the range to
# malloc on every other board (pio_usb_window() in main.cpp). The rule of every
# window: UNREACHABLE where it is not loaded - each entry sits behind rhport 1, which
# only a ZERO2 initialises, or behind g_pio_usb_live.
# The z0p2 -PIOUSB image keeps all of it resident in .data/.bss as before.
set(USBOVL_SECTION "")
set(USBOVL_EXCLUDE "")
if (UNIVERSAL AND PICOSPEC_PIO_USB)
    set(USBOVL_OBJECTS "*pio_usb.c.o* *pio_usb_host.c.o* *pio_usb_device.c.o* *usb_crc.c.o* *usb_hcd_pio_wrap.c.o* *usb_pio_frame.c.o*")
    set(OVL_EXCLUDE_OBJECTS "${OVL_EXCLUDE_OBJECTS} ${USBOVL_OBJECTS}")
    string(REPLACE "EXCLUDE_FILE(" "EXCLUDE_FILE(${USBOVL_OBJECTS} " DISP_EXCLUDE "${DISP_EXCLUDE}")
    set(USBOVL_EXCLUDE "EXCLUDE_FILE(${USBOVL_OBJECTS})")
    string(REPLACE " " "(.time_critical* .data .data.*)\n        " USBOVL_LOAD_RULES "${USBOVL_OBJECTS}")
    string(REPLACE " " "(.bss .bss.* COMMON)\n        " USBOVL_BSS_RULES "${USBOVL_OBJECTS}")
    set(USBOVL_SECTION "\
    /* PIO-USB host: RAM code + .data, loaded by main() on a ZERO2 only. */\n\
    .usbovl : {\n\
        . = ALIGN(8);\n\
        __usbovl_start = .;\n\
        ${USBOVL_LOAD_RULES}(.time_critical* .data .data.*)\n\
        . = ALIGN(4);\n\
        __usbovl_end = .;\n\
    } > RAM AT > FLASH\n\
    __usbovl_source = LOADADDR(.usbovl);\n\
    /* ...and its .bss, zeroed there. */\n\
    .usbovl_bss (NOLOAD) : {\n\
        ${USBOVL_BSS_RULES}(.bss .bss.* COMMON)\n\
        . = ALIGN(8);\n\
        __usbovl_bss_end = .;\n\
    } > RAM\n")
    target_compile_definitions(${PROJECT_NAME} PRIVATE PIO_USB_OVERLAY=1)
endif()
string(STRIP "${OVL_EXCLUDE_OBJECTS}" OVL_EXCLUDE_OBJECTS)

if (TSCONF_CODE_OVERLAY)
    target_compile_definitions(${PROJECT_NAME} PRIVATE TSCONF_CODE_OVERLAY=1)
    set(TSOVL_SECTION "\
    .tsovl __tsovl_win_start : {\n\
        __tsovl_start = .;\n\
        *(.tsovl .tsovl.*)\n\
        . = ALIGN(4);\n\
        *(.tsovl_ro .tsovl_ro.*)\n\
        . = ALIGN(4);\n\
        *(.tsovl_data .tsovl_data.*)\n\
        . = ALIGN(4);\n\
        __tsovl_end = .;\n\
    } AT > FLASH\n\
    __tsovl_source = LOADADDR(.tsovl);\n\
    /* TS-Conf-only DATA (TS_OVL_BSS: the ts256 palette-bank tables) rides in the\n\
       same window behind the code: no load image, zeroed by CodeOverlay when the\n\
       window is claimed, heap on every other machine. */\n\
    .tsovl_bss __tsovl_end (NOLOAD) : {\n\
        __tsovl_bss_start = .;\n\
        *(.tsovl_bss .tsovl_bss.*)\n\
        . = ALIGN(4);\n\
        __tsovl_bss_end = .;\n\
    }\n")
else()
    target_compile_definitions(${PROJECT_NAME} PRIVATE TSCONF_CODE_OVERLAY=0)
    set(TSOVL_SECTION "\
    PROVIDE(__tsovl_start  = __tsovl_win_start);\n\
    PROVIDE(__tsovl_end    = __tsovl_win_start);\n\
    PROVIDE(__tsovl_source = __tsovl_win_start);\n\
    PROVIDE(__tsovl_bss_start = __tsovl_win_start);\n\
    PROVIDE(__tsovl_bss_end   = __tsovl_win_start);\n")
endif()

if (GS_CODE_OVERLAY)
    target_compile_definitions(${PROJECT_NAME} PRIVATE GS_CODE_OVERLAY=1)
    set(GSOVL_SECTION "\
    .gsovl __gsovl_win_start : {\n\
        __gsovl_start = .;\n\
        *GS.cpp.o*(.time_critical*)\n\
        *Z80_redcode.c.o*(.time_critical*)\n\
        . = ALIGN(4);\n\
        __gsovl_end = .;\n\
    } AT > FLASH\n\
    __gsovl_source = LOADADDR(.gsovl);\n\
    .gsovl_bss __gsovl_end (NOLOAD) : {\n\
        __gsovl_bss_start = .;\n\
        *(.gsovl_bss .gsovl_bss.*)\n\
        . = ALIGN(4);\n\
        __gsovl_bss_end = .;\n\
    }\n")
    set(NGSOVL_SECTION "\
    .ngsovl __ngsovl_win_start : {\n\
        __ngsovl_start = .;\n\
        *NgsSd.cpp.o*(.time_critical*)\n\
        *NgsMp3.cpp.o*(.time_critical*)\n\
        *(.ngsovl .ngsovl.*)\n\
        . = ALIGN(4);\n\
        __ngsovl_end = .;\n\
    } AT > FLASH\n\
    __ngsovl_source = LOADADDR(.ngsovl);\n\
    .ngsovl_bss __ngsovl_end (NOLOAD) : {\n\
        __ngsovl_bss_start = .;\n\
        *(.ngsovl_bss .ngsovl_bss.*)\n\
        . = ALIGN(4);\n\
        __ngsovl_bss_end = .;\n\
    }\n")
else()
    target_compile_definitions(${PROJECT_NAME} PRIVATE GS_CODE_OVERLAY=0)
    set(GSOVL_SECTION "\
    PROVIDE(__gsovl_start  = __gsovl_win_start);\n\
    PROVIDE(__gsovl_end    = __gsovl_win_start);\n\
    PROVIDE(__gsovl_source = __gsovl_win_start);\n\
    PROVIDE(__gsovl_bss_start = __gsovl_win_start);\n\
    PROVIDE(__gsovl_bss_end   = __gsovl_win_start);\n")
    set(NGSOVL_SECTION "\
    PROVIDE(__ngsovl_start  = __ngsovl_win_start);\n\
    PROVIDE(__ngsovl_end    = __ngsovl_win_start);\n\
    PROVIDE(__ngsovl_source = __ngsovl_win_start);\n\
    PROVIDE(__ngsovl_bss_start = __ngsovl_win_start);\n\
    PROVIDE(__ngsovl_bss_end   = __ngsovl_win_start);\n")
endif()

if (VDAC2_CODE_OVERLAY)
    target_compile_definitions(${PROJECT_NAME} PRIVATE VDAC2_CODE_OVERLAY=1)
    set(FTOVL_SECTION "\
    .ftovl __ftovl_win_start : {\n\
        __ftovl_start = .;\n\
        *FtInflate.c.o*(.text* .rodata*)\n\
        *(.ftovl .ftovl.*)\n\
        . = ALIGN(4);\n\
        *(.ftovl_ro .ftovl_ro.*)\n\
        . = ALIGN(4);\n\
        __ftovl_end = .;\n\
    } AT > FLASH\n\
    __ftovl_source = LOADADDR(.ftovl);\n\
    __psramrom_end = LOADADDR(.ftovl) + SIZEOF(.ftovl);\n")
else()
    target_compile_definitions(${PROJECT_NAME} PRIVATE VDAC2_CODE_OVERLAY=0)
    set(FTOVL_SECTION "\
    PROVIDE(__ftovl_start  = __ftovl_win_start);\n\
    PROVIDE(__ftovl_end    = __ftovl_win_start);\n\
    PROVIDE(__ftovl_source = __ftovl_win_start);\n\
    __psramrom_end = ADDR(.psramroms) + SIZEOF(.psramroms);\n")
endif()

if (NEXT_CODE_OVERLAY)
    target_compile_definitions(${PROJECT_NAME} PRIVATE NEXT_CODE_OVERLAY=1)
    set(NXOVL_SECTION "\
    .nxovl __nxovl_win_start : {\n\
        __nxovl_start = .;\n\
        *NextVideo.cpp.o*(.time_critical*)\n\
        *NextInt.cpp.o*(.time_critical*)\n\
        *NextPorts.cpp.o*(.time_critical*)\n\
        *(.nxovl_code .nxovl_code.*)\n\
        *Z80DMA.cpp.o*(.nxdma_hot*)\n\
        . = ALIGN(4);\n\
        __nxovl_end = .;\n\
    } AT > FLASH\n\
    __nxovl_source = LOADADDR(.nxovl);\n")
else()
    target_compile_definitions(${PROJECT_NAME} PRIVATE NEXT_CODE_OVERLAY=0)
    set(NXOVL_SECTION "\
    PROVIDE(__nxovl_start  = __nxovl_win_start);\n\
    PROVIDE(__nxovl_end    = __nxovl_win_start);\n\
    PROVIDE(__nxovl_source = __nxovl_win_start);\n")
endif()
if (ELM_CODE_OVERLAY)
    target_compile_definitions(${PROJECT_NAME} PRIVATE ELM_CODE_OVERLAY=1)
    set(ELMOVL_SECTION "\
    .elmovl __elmovl_win_start : {\n\
        __elmovl_start = .;\n\
        *(.elmovl_code .elmovl_code.*)\n\
        . = ALIGN(4);\n\
        __elmovl_end = .;\n\
    } AT > FLASH\n\
    __elmovl_source = LOADADDR(.elmovl);\n")
else()
    target_compile_definitions(${PROJECT_NAME} PRIVATE ELM_CODE_OVERLAY=0)
    set(ELMOVL_SECTION "\
    PROVIDE(__elmovl_start  = __elmovl_win_start);\n\
    PROVIDE(__elmovl_end    = __elmovl_win_start);\n\
    PROVIDE(__elmovl_source = __elmovl_win_start);\n")
endif()
if (DMA_CODE_OVERLAY)
    target_compile_definitions(${PROJECT_NAME} PRIVATE DMA_CODE_OVERLAY=1)
    set(DMAOVL_SECTION "\
    .dmarovl __dmarovl_win_start : {\n\
        __dmarovl_start = .;\n\
        *Z80DMA.cpp.o*(.time_critical.z80dma*)\n\
        . = ALIGN(4);\n\
        __dmarovl_end = .;\n\
    } AT > FLASH\n\
    __dmarovl_source = LOADADDR(.dmarovl);\n\
    .dmaovl __dmaovl_win_start : {\n\
        __dmaovl_start = .;\n\
        *Z80DMA.cpp.o*(.time_critical.dmaloop*)\n\
        *ElmHgfx.cpp.o*(.time_critical.dmaloop*)\n\
        . = ALIGN(4);\n\
        __dmaovl_end = .;\n\
    } AT > FLASH\n\
    __dmaovl_source = LOADADDR(.dmaovl);\n")
else()
    target_compile_definitions(${PROJECT_NAME} PRIVATE DMA_CODE_OVERLAY=0)
    set(DMAOVL_SECTION "\
    PROVIDE(__dmarovl_start  = __dmarovl_win_start);\n\
    PROVIDE(__dmarovl_end    = __dmarovl_win_start);\n\
    PROVIDE(__dmarovl_source = __dmarovl_win_start);\n\
    PROVIDE(__dmaovl_start  = __dmaovl_win_start);\n\
    PROVIDE(__dmaovl_end    = __dmaovl_win_start);\n\
    PROVIDE(__dmaovl_source = __dmaovl_win_start);\n")
endif()

if (ZX_CODE_OVERLAY)
    target_compile_definitions(${PROJECT_NAME} PRIVATE ZX_CODE_OVERLAY=1)
    set(ZXOVL_SECTION "\
    /* Classic ZX renderers (ZX_OVL_CODE, cmake/memory-layout.cmake): between .data and\n\
       .bss, loaded by CodeOverlay::apply on every boot but the Next's, which gives the\n\
       range to the framebuffer. crt0 does not copy it (outside __data_end__). */\n\
    .zxovl : {\n\
        . = ALIGN(4);\n\
        __zxovl_start = .;\n\
        *(.zxovl .zxovl.*)\n\
        . = ALIGN(4);\n\
        __zxovl_end = .;\n\
    } > RAM AT > FLASH\n\
    __zxovl_source = LOADADDR(.zxovl);\n")
else()
    target_compile_definitions(${PROJECT_NAME} PRIVATE ZX_CODE_OVERLAY=0)
    set(ZXOVL_SECTION "\
    PROVIDE(__zxovl_start  = __data_end__);\n\
    PROVIDE(__zxovl_end    = __data_end__);\n\
    PROVIDE(__zxovl_source = __data_end__);\n")
endif()

if (OVL_EXCLUDE_OBJECTS STREQUAL "")
    set(TIME_CRITICAL_RULE "*(.time_critical*)")
else()
    set(TIME_CRITICAL_RULE "*(EXCLUDE_FILE(${OVL_EXCLUDE_OBJECTS}) .time_critical*)")
endif()
if (AY_STEREO_SLOT)
    target_compile_definitions(${PROJECT_NAME} PRIVATE AY_STEREO_SLOT=1)
    set(AYOVL_SECTION "\
    /* AY stereo mixer slot: three bodies, one VMA, chosen at runtime by\n\
     * AySound::gen_sound (see aySlotLoad). NOCROSSREFS makes the linker refuse a\n\
     * reference from one body to another — they may only reach shared code and\n\
     * data OUTSIDE the block, which they do. Placed after __data_end__ so crt0\n\
     * does not copy it: the slot is filled by the first aySlotLoad() instead.\n\
     *\n\
     * KEEP is load-bearing: with the dispatch calling only ONE of the four names\n\
     * (they share the VMA, so any name reaches the resident body) the other three\n\
     * have no references left and --gc-sections drops them from the image — the\n\
     * slot then only ever holds ABC and the stereo setting silently stops working.\n\
     * __attribute__((used)) does not help: that stops the COMPILER discarding\n\
     * them, not the linker. */\n\
    OVERLAY : NOCROSSREFS {\n\
        .ayovl_abc  { KEEP(*(.ayovl_abc))  }\n\
        .ayovl_acb  { KEEP(*(.ayovl_acb))  }\n\
        .ayovl_bac  { KEEP(*(.ayovl_bac))  }\n\
        .ayovl_mono { KEEP(*(.ayovl_mono)) }\n\
    } > RAM AT > FLASH\n\
    __ay_slot      = ADDR(.ayovl_abc);\n\
    __ay_abc_lma   = LOADADDR(.ayovl_abc);\n\
    __ay_abc_len   = SIZEOF(.ayovl_abc);\n\
    __ay_acb_lma   = LOADADDR(.ayovl_acb);\n\
    __ay_acb_len   = SIZEOF(.ayovl_acb);\n\
    __ay_bac_lma   = LOADADDR(.ayovl_bac);\n\
    __ay_bac_len   = SIZEOF(.ayovl_bac);\n\
    __ay_mono_lma  = LOADADDR(.ayovl_mono);\n\
    __ay_mono_len  = SIZEOF(.ayovl_mono);\n")
else()
    target_compile_definitions(${PROJECT_NAME} PRIVATE AY_STEREO_SLOT=0)
    set(AYOVL_SECTION "")
endif()
message(STATUS "Code overlays: .nxovl ${NXOVL_WIN_SIZE_EFFECTIVE} B, .elmovl ${ELMOVL_WIN_SIZE_EFFECTIVE} B, .ftovl ${FTOVL_WIN_SIZE_EFFECTIVE} B, .tsovl ${TSOVL_WIN_SIZE_EFFECTIVE} B, .dmaovl ${DMAOVL_WIN_SIZE_EFFECTIVE} B, .dmarovl ${DMAROVL_WIN_SIZE_EFFECTIVE} B, .ngsovl ${NGSOVL_WIN_SIZE_EFFECTIVE} B, .gsovl ${GSOVL_WIN_SIZE_EFFECTIVE} B")


# The GM.DLS bank region above the firmware and its floors (GM_BANK_MIN_KB, the hard
# 1632 KB one in the linker script) are gone since 2026-11-27: no bank is written into
# flash any more, so the firmware may grow to the top of flash (rp2350-memmap.ld).
# PSRAMROMS_ABSENT: the 4 MB stock-W image (Raspberry Pi Pico 2 W, owner 2026-11-26).
# The CYW43 blob + lwIP + BTstack (~290 KB) do not fit 4 MB beside the rest (it
# overflowed by 229 KB on 2026-11-26, and the GM.DLS floor going away on 2026-11-27 left
# only ~88 KB on the other 4 MB images). So .psramroms (GMX/ATM/ProfROM/ScorpEvo/EP/
# SAM/TS-BIOS/NeoGS ROMs, esxDOS 0.8.9, the player, FT812 code: ~1.43 MB) is linked
# NOLOAD at a dummy address and is NOT in the UF2 (its CODE part — player, libxmp,
# FT812, ~210 KB — stays in FLASH as .psramcode: ld puts linker stubs into a code
# section, which turns NOLOAD back into PROGBITS, and a UF2 block at 0x104xxxxx would
# wrap onto the firmware on a 4 MB chip), and FlashRoms::intact() is false
# for good: the board boots in the "traded" state every no-PSRAM board can already be
# in (every consumer gates on FlashRoms::romsUsable()). Lost on a Pico 2 W versus a plain 4 MB board:
# nothing since 2026-11-27 (Enterprise, ProfROM/ScorpEvo, esxDOS 0.8.9 moved to ordinary
# flash there, FlashRoms::flashRomsUsable); the rest needs butter PSRAM, which a Pico 2 W
# does not have.
# The ROM objects .psramroms collects; EXCLUDE_FILEd from the ordinary .rodata rules
# (rp2350-memmap.ld). On the PSRAMROMS_ABSENT image the four that run without butter
# PSRAM — Enterprise, ProfROM, ScorpEvo, esxDOS 0.8.9 (~430 KB) — are left out of the
# list, so they land in ordinary flash .rodata (owner 2026-11-27: the Pico 2 W image
# had ~820 KB to spare); their KEEP lines in .psramroms then match nothing.
# ScorpEvo: in no 4 MB image since 2026-12-20 (SCORPEVO_ROM; CMakeLists drops its source).
# ProfROM: the same since 2026-12-22 (SCORPPROF_ROM), its room went to the Camputers Lynx.
set(PSRAMROM_DATA_OBJECTS "*scorpion_gmx_rom.c.o*" "*tsconf_roms.c.o*" "*atm_roms.c.o*" "*sam_roms.c.o*" "*NGS_ROM.c.o*")
set(PSRAMROM_FLASHABLE_OBJECTS "*scorpion_prof_rom.c.o*" "*ep_roms.c.o*" "*scorpion_evo_rom.c.o*" "*esxdos089_roms.c.o*")
set(PSRAMROMS_ABSENT 0)
set(PSRAMROMS_NOLOAD "")
set(PSRAMROMS_REGION "FLASH =0xaa")
set(PSRAMROMS_START_SYM "__psramrom_start = ADDR(.psramroms);")
set(PSRAMROMS_ABSENT_SYMS "")
set(PSRAMROMS_EXTRA_MEMORY "")
if(PICOSPECCY_WIFI AND NOT PICOSPECCY_WIFI_WS AND NOT FLASH_16MB)
    set(PSRAMROMS_ABSENT 1)
    set(PSRAMROMS_NOLOAD "(NOLOAD)")
    # In the CS0 XIP window above 4 MB: a 4 MB chip mirrors there, so a stray read
    # returns flash bytes instead of faulting — the same "garbage, never a fault" a
    # traded range gives. Nothing is ever programmed here.
    set(PSRAMROMS_REGION "PSRAMROM_VOID")
    set(PSRAMROMS_EXTRA_MEMORY "PSRAMROM_VOID(r)          : ORIGIN = 0x10400000, LENGTH = 12M")
    set(PSRAMROMS_START_SYM "")
    # .ftovl's load image (if any) is the last thing in FLASH; the "traded" window
    # starts on the next 4 KB boundary. 4 KB of nominal region keeps regionSize() >= 16.
    if(VDAC2_CODE_OVERLAY)
        string(REPLACE "__psramrom_end =" "__psramrom_lma_end =" FTOVL_SECTION "${FTOVL_SECTION}")
    else()
        set(FTOVL_SECTION "${FTOVL_SECTION}    __psramrom_lma_end = ADDR(.psramcode) + SIZEOF(.psramcode);\n")
        string(REPLACE "    __psramrom_end = ADDR(.psramroms) + SIZEOF(.psramroms);\n" "" FTOVL_SECTION "${FTOVL_SECTION}")
    endif()
    set(PSRAMROMS_ABSENT_SYMS "__psramrom_start = ALIGN(__psramrom_lma_end, 4096);\n    __psramrom_end = __psramrom_start + 4096;")
endif()
if(NOT PSRAMROMS_ABSENT)
    list(APPEND PSRAMROM_DATA_OBJECTS ${PSRAMROM_FLASHABLE_OBJECTS})
endif()
string(REPLACE ";" " " PSRAMROM_DATA_EXCLUDE "${PSRAMROM_DATA_OBJECTS}")
target_compile_definitions(${PROJECT_NAME} PRIVATE PSRAMROMS_ABSENT=${PSRAMROMS_ABSENT})
message(STATUS ".psramroms ${PSRAMROMS_REGION}")

# Pico-Zx-Player code (src/player/Player* + libxmp, ~177 KB) lives in .psramroms with the
# butter-only ROMs: the player needs butter PSRAM. The
# patterns match by path ('*' crosses '/' in ld file patterns); PicoPlayer.cpp, which the
# browser and menu call unconditionally, does NOT match "Player*".
#
# TS-Conf VDAC2 (Ft812.cpp, Ft812Render.cpp, Ft812Video.cpp, ~45 KB; 2026-11-25): reached
# only while Ft812::enabled, which needs butter PSRAM (ESPectrum::setup) and
# FlashRoms::romsUsable(); the one unconditional caller (the menu's VDAC2 smoothing hook)
# tests Ft812::enabled. Its .ftovl load image already sat in this range; FtInflate.c is
# .ftovl's own and keeps its own rule.
set(PSRAMROM_CODE_OBJECTS "*/src/player/Player*" "*/external/libxmp/*" "*/src/speccy/machines/TsConf/Ft812*")
string(REPLACE ";" " " PSRAMROM_CODE_EXCLUDE "${PSRAMROM_CODE_OBJECTS}")
set(PSRAMROM_CODE_KEEP "")
foreach(_pat IN LISTS PSRAMROM_CODE_OBJECTS)
    string(APPEND PSRAMROM_CODE_KEEP "${_pat}(.text* .rodata*) ")   # no KEEP: gc-sections must still drop dead libxmp code
endforeach()
# PSRAMROMS_ABSENT (above): the code goes to an ordinary FLASH section of its own.
set(PSRAMCODE_SECTION "")
if(PSRAMROMS_ABSENT)
    set(PSRAMCODE_SECTION ".psramcode : ALIGN(4) { ${PSRAMROM_CODE_KEEP} . = ALIGN(4); } > FLASH")
    set(PSRAMROM_CODE_KEEP "")
endif()

if (PICOSPECCY_WIFI)
    set(BT_FLASH_RESERVE 12288)   # BTstack flash bank: 2 x 4 KB + the RP2350 top sector
else()
    set(BT_FLASH_RESERVE 0)
endif()
configure_file("${CMAKE_SOURCE_DIR}/rp2350-memmap.ld" "${CMAKE_BINARY_DIR}/rp2350-memmap.ld" @ONLY)
pico_set_linker_script(${PROJECT_NAME} "${CMAKE_BINARY_DIR}/rp2350-memmap.ld")

target_link_options(${PROJECT_NAME} PRIVATE -Xlinker --print-memory-usage --data-sections)
target_compile_definitions(${PROJECT_NAME} PRIVATE FLASH_SIZE=${FLASH_SIZE})
