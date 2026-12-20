#!/bin/bash
# A private card root for the host bench: the owner's card folder as symlinks, the config
# as a copy (the live root may be on another machine, and a run rewrites storage.nvs).
#   tools/bench/mkroot.sh <new-root> [card-folder=~/pico-speccy]
# Then edit <new-root>/.config/pico-speccy/<PORT_VERSION>-host/host/storage.nvs.
SRC=${2:-$HOME/pico-speccy}; DST=$1
mkdir -p "$DST"
for f in "$SRC"/* "$SRC"/.[!.]*; do
    n=$(basename "$f")
    [ "$n" = .config ] && continue
    ln -sfn "$f" "$DST/$n"
done
# Snapshots are private too: through the links a quick save (Alt+F4) in a run overwrote the
# owner's persist1.pss (2026-12-20).
if [ -d "$SRC/pico-speccy" ]; then
    rm -f "$DST/pico-speccy"; mkdir -p "$DST/pico-speccy/snapshots"
    for f in "$SRC"/pico-speccy/*; do
        n=$(basename "$f"); [ "$n" = snapshots ] || ln -sfn "$f" "$DST/pico-speccy/$n"
    done
fi
rm -rf "$DST/.config"; cp -r "$SRC/.config" "$DST/.config"
ls -d "$DST"/.config/pico-speccy/*-host/host/storage.nvs
