# Per-file optimisation flags for the hot code (set_source_files_properties).

# КРИТИЧНАЯ ОПТИМИЗАЦИЯ: принудительно -O3 для горячего кода независимо от CMAKE_BUILD_TYPE
# Это важно для MinSizeRel (где по умолчанию -Os), чтобы не терять FPS
# Pico-Zx-Player: libxmp-lite (S3M/XM/IT/MOD), vendored under external/libxmp.
# Its allocations go to butter PSRAM through the forced pp_xmp_alloc.h; -w
# because third-party warnings are not ours to fix.
file(GLOB PP_XMP_SRC CONFIGURE_DEPENDS "external/libxmp/*.c" "external/libxmp/loaders/*.c")
set_source_files_properties(${PP_XMP_SRC} PROPERTIES COMPILE_FLAGS
    "-O2 -w -DLIBXMP_CORE_PLAYER -DLIBXMP_STATIC -I${CMAKE_SOURCE_DIR}/external/libxmp -include ${CMAKE_SOURCE_DIR}/src/player/pp_xmp_alloc.h")
set_source_files_properties(src/speccy/devices/sound/AySound.cpp PROPERTIES
    COMPILE_FLAGS "-O3 -ffast-math -funroll-loops")
# SAA1099 (Karabas #FF, CMS): -O2, not -O3 -funroll-loops (2026-11-21). gen_sound is
# SRAM-resident on every build, SAA on or off, and the unroll made it 1904 B against
# 772 at -O2 (arm-none-eabi-gcc 13.2, DVp2 MinSizeRel) — the FM cores' lesson again.
# Host bench (6 tone channels + noise + both envelopes): 26.85 vs 26.83 ns/sample,
# output bit-identical.
set_source_files_properties(src/speccy/devices/sound/SAASound.cpp PROPERTIES
    COMPILE_FLAGS "-O2 -ffast-math")
# YM2203 FM (TurboSound FM): 24 operators at the AY sample rate is the whole cost.
# -O2, not -O3 -funroll-loops, for all three FM cores: -O3+unroll doubles the
# hot code (17.3->8.1 KB at -O2, measured 2026-09-02) for ~14% worst-case speed
# (host bench 226->258 ns/sample all-channels-loud; output bit-identical). The
# code is flash-resident since 2026-09-06 (was __not_in_flash "audio"), so the
# size now costs flash, not SRAM. EG-skip and half-rate are the levers that
# made dense scores affordable, not -O3.
set_source_files_properties(src/speccy/devices/sound/OpnFm.cpp PROPERTIES
    COMPILE_FLAGS "-O2")
# YMF262 (OPL3, VGM-player card): 36 operators at the AY sample rate.
set_source_files_properties(src/speccy/devices/sound/OplFm.cpp PROPERTIES
    COMPILE_FLAGS "-O2")
# YMF278B wave half (ZXM-MoonSound): 24 sample channels per output sample. At
# -Os the per-channel helpers were out-of-line calls into flash (2026-10-22).
set_source_files_properties(src/speccy/devices/sound/MoonPcm.cpp PROPERTIES
    COMPILE_FLAGS "-O2 -fno-unroll-loops")
# 2x SN76489 (VGM-player card): ~7 chip ticks per output sample.
set_source_files_properties(src/speccy/devices/sound/SnSound.cpp PROPERTIES
    COMPILE_FLAGS "-O3 -funroll-loops")
# YM2413 (OPLL, VGM-player card): 18 operators at the AY sample rate.
set_source_files_properties(src/speccy/devices/sound/OpllFm.cpp PROPERTIES
    COMPILE_FLAGS "-O2")
set_source_files_properties(src/speccy/devices/sound/MidiSynth.cpp PROPERTIES
    COMPILE_FLAGS "-O3 -ffast-math -funroll-loops")
# Wavetable MIDI engine wrapper (external/embeded-midi-synth) — hot audio path.
set_source_files_properties(src/speccy/devices/sound/midi_wt.c PROPERTIES
    COMPILE_FLAGS "-O3 -ffast-math -funroll-loops")
set_source_files_properties(src/speccy/video/Video.cpp PROPERTIES
    COMPILE_FLAGS "-O3 -funroll-loops")
# Spec256: the plane executor runs after every guest instruction, the cell painter per pixel;
# at -Os add8 / cell / plainSlot stayed calls into flash. -mlong-calls: their .s256hot section
# runs from a heap copy (Spec256Int.h), so nothing in it may branch out relatively; a table of
# absolute case labels would lead back into flash (tools/check_s256hot.sh).
set_source_files_properties(src/speccy/machines/Spec256/Spec256Cpu.cpp src/speccy/machines/Spec256/Spec256.cpp PROPERTIES
    COMPILE_FLAGS "-O2 -mlong-calls -fno-jump-tables")
# Clash fix (Declash): frameEnd once a frame and line() per paper line, both flash-
# resident. At -Os bmpAt/fgAt/bits32 stayed out-of-line calls in every inner loop
# (2026-12-02, declash6 -> 15 FPS in Manic Miner with the sprite-shape search).
set_source_files_properties(src/speccy/video/Declash.cpp PROPERTIES
    COMPILE_FLAGS "-O2")
# Video > Remaster tones: Remaster::line is 256 pixels x 4 neighbour lookups per paper
# line; at -Os its neighbour helper stayed a call per lookup.
set_source_files_properties(src/speccy/video/Remaster.cpp PROPERTIES
    COMPILE_FLAGS "-O2")
# Z80 эмулятор — самый горячий код, критично для производительности.
# Since 2026-09-06 the whole core is SRAM-resident (Z80_CORE_IN_RAM, cmake/memory-layout.cmake) and
# therefore compiled -Os: 24.5 KB of SRAM against 44 KB at -O3 (15.4 KB + 1 KB dispatch
# table since the 2026-09-07 generic-decoder rewrite, see CLAUDE.md). Measured on TS-Conf
# TMNT: the -Os core in SRAM beats the -O3 core in flash by a third of the Z80
# time — code fetches from flash queue behind butter-PSRAM line fills on the single
# XIP port. See the TS-Conf performance notes in CLAUDE.md before changing either.
set(Z80_CORE_OPT "-Os" CACHE STRING "Compiler optimisation flags for src/speccy/z80/Z80_JLS.cpp (-Os: the core lives in SRAM, see Z80_CORE_IN_RAM)")
set_source_files_properties(src/speccy/z80/Z80_JLS.cpp PROPERTIES
    COMPILE_FLAGS "${Z80_CORE_OPT} -fno-data-sections -fsection-anchors")
set_source_files_properties(src/speccy/z80/CPU.cpp PROPERTIES
    COMPILE_FLAGS "-O3 -fno-data-sections -fsection-anchors")
set_source_files_properties(src/speccy/core/Ports.cpp PROPERTIES
    COMPILE_FLAGS "-O3")
set_source_files_properties(src/speccy/devices/disk/wd1793.cpp PROPERTIES
    COMPILE_FLAGS "-O3")
set_source_files_properties(src/app/ESPectrum.cpp PROPERTIES
    COMPILE_FLAGS "-O3 -funroll-loops")
set_source_files_properties(src/drivers/sound/pwm_audio.cpp PROPERTIES
    COMPILE_FLAGS "-O3")

# redcode/Z80 build configuration for GS (LGPLv3 library vendored in external/redcode/, with its Z80_compat.h)
# GS_Z80_SWITCH (2026-11-20): z80_run's switch loop with inlined, opcode-specialised bodies and
# cycles / R / PC in locals (Z80_redcode.c, tools/gen_gs_switch.py; numbers in docs/notes/neogs-gs.md).
# +8.2 KB of .gsovl (SRAM on GS boots, and flash): AUTO = every image (was 16 MB only while
# the 4 MB ones sat at the GM.DLS floor, 2026-11-20..27).
set(GS_Z80_SWITCH "AUTO" CACHE STRING "GS-Z80 switch loop: AUTO (every image), ON, OFF")
if(GS_Z80_SWITCH STREQUAL "AUTO")
    set(GS_Z80_SWITCH_EFFECTIVE ON)
else()
    set(GS_Z80_SWITCH_EFFECTIVE ${GS_Z80_SWITCH})
endif()
if(GS_Z80_SWITCH_EFFECTIVE)
    set(_GS_SW_FLAG "-DGS_Z80_SWITCH")
else()
    set(_GS_SW_FLAG "")
endif()
set_source_files_properties(external/redcode/Z80_redcode.c PROPERTIES
    COMPILE_FLAGS "-O3 -funroll-loops -DZ80_STATIC -DGS_Z80_INSN_IN_SRAM -DGS_Z80_DIRECT_CALLBACKS -DGS_Z80_INLINE_MEM ${_GS_SW_FLAG} -DZ80_EXTERNAL_HEADER=\\\"Z80_compat.h\\\"")
set_source_files_properties(src/speccy/devices/gs/GS.cpp PROPERTIES
    COMPILE_FLAGS "-O3 -funroll-loops -DZ80_STATIC -DZ80_EXTERNAL_HEADER=\\\"Z80_compat.h\\\"")
# minimp3 decode (NeoGS MP3 path): -O3 buys ~2x over the default -Os — one MP3
# frame must fit comfortably inside a frame-pacing idle slot on core0.
set_source_files_properties(src/speccy/devices/gs/NgsMp3.cpp PROPERTIES COMPILE_FLAGS "-O3")

# TJpgDec (FT812 CMD_PLAYVIDEO): a whole 512x384 MJPEG frame every 41 ms on core1.
# The project default is -Os; the IDCT and the huffman loop want -O2.
# -fno-tree-loop-distribute-patterns: or GCC turns the per-block clear loops back
# into libc memset calls, i.e. a flash call per 8x8 block from RAM-resident code.
set_source_files_properties(external/tjpgd/tjpgd.c PROPERTIES COMPILE_OPTIONS "-O2;-fno-tree-loop-distribute-patterns")

# The VDAC2 copy of tinfl (CMD_INFLATE, runs from the .ftovl SRAM window): -O2 is the
# point of the copy; no loop-distribute so its copy loops do not become flash memcpy.
set_source_files_properties(src/speccy/machines/TsConf/FtInflate.c PROPERTIES COMPILE_OPTIONS "-O2;-fno-tree-loop-distribute-patterns")

# ZXM-MoonSound's YRW801 ROM, .incbin'd by yrw801.S (16 MB images only): pass the
# absolute path and make the object depend on the binary so a new ROM rebuilds it.
set_source_files_properties(src/speccy/roms/moonsound/yrw801.S PROPERTIES
    COMPILE_DEFINITIONS "YRW801_ROM_PATH=\"${CMAKE_SOURCE_DIR}/src/speccy/roms/moonsound/yrw801.rom\""
    OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/src/speccy/roms/moonsound/yrw801.rom")
# The built-in GM.DLS bank, .incbin'd by gm_bank.S (16 MB images only). gm_bank.bin is
# not in git (gm.dls is not redistributable), so a 4 MB build must not depend on it.
if(GM_BANK_BUILTIN)
    set(GM_BANK_BIN "${CMAKE_SOURCE_DIR}/src/speccy/roms/gmbank/gm_bank.bin")
    if(NOT EXISTS "${GM_BANK_BIN}")
        message(FATAL_ERROR "16 MB build needs ${GM_BANK_BIN} (not in git): "
            "python3 tools/dls_pack.py <gm.dls> ${GM_BANK_BIN}")
    endif()
    set_source_files_properties(src/speccy/roms/gmbank/gm_bank.S PROPERTIES
        COMPILE_DEFINITIONS "GM_BANK_PATH=\"${GM_BANK_BIN}\""
        OBJECT_DEPENDS "${GM_BANK_BIN}")
endif()
