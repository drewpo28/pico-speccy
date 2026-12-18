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
rm -rf "$DST/.config"; cp -r "$SRC/.config" "$DST/.config"
ls -d "$DST"/.config/pico-speccy/*-host/host/storage.nvs
