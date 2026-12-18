#!/bin/bash
# Headless run of the host bench. docs/recipes/README.md
#   tools/bench/run.sh <root> <outdir> [seconds=110] [shot-every=250] [keys]
# keys default: LOAD "" + Enter from frame 900 (a fresh esxDOS root is not up before that).
# Extra PICOSPECCY_* variables pass through the environment (SHOTS_FROM / _TO, ELMLOG ...).
BIN="$(dirname "$0")/../../build-all/host/pico-speccy"
ROOT=$1; OUT=$2
mkdir -p "$OUT"; rm -f "$OUT"/*.bmp
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy PICOSPECCY_NO_RT=1 \
PICOSPECCY_SHOTS="$OUT/f:${4:-250}" \
PICOSPECCY_KEYS="${5:-900:J,920:Left Ctrl,920:P,940:Left Ctrl,940:P,960:Return}" \
timeout "${3:-110}" "$BIN" --root "$ROOT" > "$OUT/log.txt" 2>&1
echo "$(ls "$OUT" | grep -c bmp) frames in $OUT, log $OUT/log.txt"
