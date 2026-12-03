#!/bin/bash
# tools/opnbench — OpnFm (TurboSound FM, YM2203) on a Cortex-M33 under QEMU (mps2-an505),
# compiled the way the firmware compiles it (-O2), with z80bench's instruction-count
# plugin. Every run prints a CRC of all generated samples: an optimisation must not
# move it. Pass a second source root (e.g. a `git show HEAD:...` copy of
# src/speccy/devices/sound/OpnFm.{cpp,h}) to compare against the old core.
#
#   opnbench.sh <srcroot> synth  [frames] [mode]   2 chips x 3 ch keyed, all 8 algorithms,
#                                                   retriggers; mode 1 adds SSG-EG, CSM, ch3 3-slot
#   opnbench.sh <srcroot> replay [frames] [chip]   TheLink dragon register files ([OPNDUMP],
#                                                   hw 2026-12-03), chip0 ch3 held in ATT with AR=0
#
# Not a cycle count (no SRAM/XIP waits, no core1 traffic): compare two cores, then
# take the firmware to hardware with -DMIX_PROBE=1 ([MIXT] per-chip us/frame).
# Needs: arm-none-eabi-gcc 14.2 on PATH, qemu-system-arm, and the plugins built
# once with `tools/z80bench/z80bench.sh plugins` (Z80BENCH_WORK, default /tmp/z80bench).
set -e
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
WORK="${Z80BENCH_WORK:-/tmp/z80bench}"
S="$(cd "$1" && pwd)"; WHAT="$2"
F="-mcpu=cortex-m33 -mthumb -mfloat-abi=softfp -O2 -I$S/src -I$REPO/src -I$HERE -fno-exceptions -fno-rtti"
SRC=bench.cpp; [ "$WHAT" = replay ] && SRC=replay.cpp
O="$WORK/opnbench"; mkdir -p "$O"
arm-none-eabi-g++ $F -c "$S/src/speccy/devices/sound/OpnFm.cpp" -o "$O/opn.o"
arm-none-eabi-g++ $F -c "$REPO/src/speccy/devices/sound/FmTables.cpp" -o "$O/fmt.o"
arm-none-eabi-g++ $F -c "$HERE/$SRC" -o "$O/main.o"
arm-none-eabi-g++ $F -c "$HERE/start.cpp" -o "$O/start.o"
arm-none-eabi-g++ -mcpu=cortex-m33 -mthumb -mfloat-abi=softfp --specs=rdimon.specs -nostartfiles \
    -T "$REPO/tools/z80bench/link.ld" "$O/start.o" "$O/main.o" "$O/opn.o" "$O/fmt.o" -o "$O/opnbench.elf" \
    -Wl,--start-group -lc -lrdimon -lstdc++ -lgcc -lm -Wl,--end-group 2>&1 | grep -v warning || true
DEF=0; [ "$WHAT" = replay ] && DEF=-1
qemu-system-arm -M mps2-an505 -nographic \
    -semihosting-config enable=on,target=native,arg=bench,arg="${3:-150}",arg="${4:-$DEF}" \
    -kernel "$O/opnbench.elf" -plugin "$WORK/libinsn.so" 2>&1 | grep -E "OPNBENCH|OPNREPLAY|INSNS|FAULT"
