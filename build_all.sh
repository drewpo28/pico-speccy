#!/bin/bash
set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_TYPE="${BUILD_TYPE:-MinSizeRel}"
NPROC="$(nproc)"

# Parallelism: MAX_PARALLEL targets build concurrently, each with JOBS_PER_BUILD threads.
# Total threads ≈ MAX_PARALLEL * JOBS_PER_BUILD; aim near nproc.
MAX_PARALLEL="${MAX_PARALLEL:-3}"
JOBS_PER_BUILD="${JOBS_PER_BUILD:-$(( (NPROC + MAX_PARALLEL - 1) / MAX_PARALLEL ))}"

# Clean behavior: by default keep build dirs for incremental rebuilds.
# Pass --clean to wipe them first. CMake cache invalidation for generator/platform
# changes still runs per-target below.
CLEAN=false

# Parse flags then positional targets
POSITIONAL=()
while [ $# -gt 0 ]; do
    case "$1" in
        --clean) CLEAN=true; shift ;;
        -j)       JOBS_PER_BUILD="$2"; shift 2 ;;
        -p)       MAX_PARALLEL="$2"; shift 2 ;;
        --)       shift; while [ $# -gt 0 ]; do POSITIONAL+=("$1"); shift; done ;;
        -h|--help)
            cat <<EOF
Usage: $0 [--clean] [-j JOBS_PER_BUILD] [-p MAX_PARALLEL] [TARGETS...]

Env vars: BUILD_TYPE, MAX_PARALLEL, JOBS_PER_BUILD, CMAKE_GENERATOR,
          FLASH_TYPES ("4 16" = both flash types, the default; "4" or "16" = one)
Targets:  MURM MURM2 PICO_PC PICO_DV ZERO2 PICO_PC2 FRUIT_JAM MURM_W MURM2_W PICO_DV_W PICO_PC_W MURM_WS MURM2_WS PICO_DV_WS PICO_PC_WS (default: all)
          HOST = the SDL2 PC build in build-all/host (not part of "all"), packed into
                      firmware/pico-speccy-host-linux-<arch>-<ver>.tar.gz
          HOST_WIN = the same cross-built for Windows with mingw-w64 in build-all/host-win,
                      packed with SDL2.dll into firmware/pico-speccy-host-win-x86_64-<ver>.zip
                      (MINGW_BIN / SDL2_DIR, defaults under ~/opt; host/README.md)
          UNIVERSAL = one image for MURM/MURM2/PICO_PC/PICO_DV/ZERO2, board picked at
                      boot (UVp2-speccy-*, not part of "all")
          UNIVERSAL_W = the same for the W / WS modules on MURM/MURM2/PICO_PC/PICO_DV
                      (UVp2w-speccy-*, not part of "all")
          UNI = both universal targets, every flash type: $0 UNI
          UNI_TFT_TV = the pre-release set: UNI plus the MURM/MURM2 TFT (ILI9341,
                      ST7789) and SOFTTV images, without their VGA/HDMI ones, plus
                      HOST and HOST_WIN
EOF
            exit 0 ;;
        *) POSITIONAL+=("$1"); shift ;;
    esac
done
set -- "${POSITIONAL[@]}"

# --- Pico SDK tools bootstrap (same as draft-release.sh) ---
# The VS Code Pico extension injects cmake/toolchain into its own terminals only;
# plain shells (the "Configure and Build -> ALL" shell task, cron, CI) don't have
# them on PATH and every cmake call below would die with "command not found".
if ! command -v cmake >/dev/null 2>&1; then
    CMAKE_BIN=$(ls -d "$HOME/.pico-sdk/cmake"/*/bin 2>/dev/null | sort -V | tail -1)
    [ -n "$CMAKE_BIN" ] && export PATH="$CMAKE_BIN:$PATH"
fi
if [ -z "$PICO_TOOLCHAIN_PATH" ]; then
    TC_VER=$(grep -oP 'set\(toolchainVersion \K[^)]+' "$SCRIPT_DIR/CMakeLists.txt")
    TC_DIR="$HOME/.pico-sdk/toolchain/$TC_VER"
    if [ -d "$TC_DIR" ]; then
        export PICO_TOOLCHAIN_PATH="$TC_DIR"
        export PATH="$TC_DIR/bin:$PATH"
    fi
fi

# Auto-detect Ninja from Pico SDK (newest installed version — no hardcoded pin, so
# this can't drift from what .vscode/tasks.json uses) or system PATH
if [ -z "$CMAKE_GENERATOR" ]; then
    PICO_NINJA=$(ls -d "$HOME/.pico-sdk/ninja"/*/ninja 2>/dev/null | sort -V | tail -1)
    if [ -n "$PICO_NINJA" ] && [ -x "$PICO_NINJA" ]; then
        CMAKE_GENERATOR="Ninja"
        CMAKE_MAKE_PROGRAM="$PICO_NINJA"
    elif command -v ninja &>/dev/null; then
        CMAKE_GENERATOR="Ninja"
    elif command -v make &>/dev/null; then
        CMAKE_GENERATOR="Unix Makefiles"
    else
        echo "Error: no build tool found (ninja or make)"
        exit 1
    fi
fi

# ccache: use if available, shared across all per-target build dirs
CCACHE_ARGS=()
if command -v ccache &>/dev/null; then
    CCACHE_ARGS=(
        -DCMAKE_C_COMPILER_LAUNCHER=ccache
        -DCMAKE_CXX_COMPILER_LAUNCHER=ccache
        -DCMAKE_ASM_COMPILER_LAUNCHER=ccache
    )
    export CCACHE_DIR="${CCACHE_DIR:-$HOME/.ccache}"
    # ~40 build dirs x ~800 objects: 5G thrashed (a full run evicted the previous
    # one). CCACHE_MAXSIZE overrides.
    ccache --max-size="${CCACHE_MAXSIZE:-20G}" >/dev/null 2>&1 || true
    # Every build dir is a sibling under build-all/, so with paths made relative to
    # the repo and the CWD left out of the hash, one SDK / external / src object
    # serves every dir that compiles it with the same flags (direct-mode hits, no
    # preprocessor run). Debug info then says ../../src/x.c with the comp_dir of
    # whichever dir compiled it first -- the same depth, so gdb still finds it.
    export CCACHE_BASEDIR="${CCACHE_BASEDIR:-$SCRIPT_DIR}"
    export CCACHE_NOHASHDIR="${CCACHE_NOHASHDIR:-1}"
    HAVE_CCACHE=1
else
    HAVE_CCACHE=0
fi

# All available targets (RP2350 only — RP2040 boards were dropped)
ALL_TARGETS="MURM MURM2 PICO_PC PICO_DV ZERO2 PICO_PC2 FRUIT_JAM MURM_W MURM2_W PICO_DV_W PICO_PC_W MURM_WS MURM2_WS PICO_DV_WS PICO_PC_WS"

# Targets that support TFT+ILI9341 display variant
TFT_TARGETS="MURM MURM2"

# Targets that support TFT+ST7789 display variant
# (was MURM2_P1 only — that RP2040 target is gone; -DTFT=ON -DST7789=ON still works
#  manually on MURM2, it is just not part of the default build matrix.)
TFT_ST_TARGETS="MURM MURM2"

# Targets that support SOFTTV display variant
SOFTTV_TARGETS="MURM MURM2"

# Targets that also ship a PIO-USB variant (second Type-C as a USB host). Not a
# display mode — the same VGA_HDMI firmware with -DZERO2_PIO_USB=ON, which costs
# ~18 KB of SRAM, hence two separate images instead of a runtime toggle.
PIOUSB_TARGETS="ZERO2"

# Boards whose display sits on GPIO 12-19, where the RP2350's HSTX serializer lives.
# Base names only: a _W / _WS module on the same carrier counts as its base board.
# They ship ONLY the HSTX image (-DHDMI_HSTX=TMDS, named ...-VGA-HDMI-HSTX-*), which
# drives VGA as well as HDMI, so a PIO VGA_HDMI image would be redundant (owner
# 2026-11-26); for PICO_PC2 (HDMI-only, HSTX-mandatory lane order) it is impossible.
# Every other board's VGA_HDMI image is pinned to PIO (-DHDMI_HSTX=OFF).
HSTX_TARGETS="PICO_PC MURM2 PICO_PC2 FRUIT_JAM"

# Flash types: every board ships a 4 MB image and a 16 MB one (-DFLASH_16MB=ON,
# "-16MB" in the file name, adds ZXM-MoonSound with its embedded ROM). The WS
# boards exist as 16 MB modules only, so they get the 16 MB image alone (named
# with -16MB like every other 16 MB image; their build dir keeps the plain name).
# The stock-layout W boards get both since 2026-11-26: 16 MB = Pimoroni Pico Plus 2 W
# (plain build dir, as before), 4 MB = Raspberry Pi Pico 2 W (build dir "-4MB").
FLASH_TYPES="${FLASH_TYPES:-4 16}"
W_TARGETS="MURM_W MURM2_W PICO_DV_W PICO_PC_W MURM_WS MURM2_WS PICO_DV_WS PICO_PC_WS"
WS_TARGETS="MURM_WS MURM2_WS PICO_DV_WS PICO_PC_WS"
# Other boards that exist with 16 MB flash only: no 4 MB image either, but they
# keep the -16MB build dir like any non-W 16 MB image.
ONLY16_TARGETS="PICO_PC2 FRUIT_JAM"   # ZERO2 left 2026-11-11: some owners swap its flash for 4 MB

# Targets whose VGA_HDMI / HSTX pair is skipped (only their TFT / SOFTTV / PIOUSB
# pairs build): UNI_TFT_TV puts MURM and MURM2 here, the universal images cover
# their VGA/HDMI output.
NO_MAIN_TARGETS=""

# Parse arguments: pass target names to build specific ones, or nothing for all
if [ $# -gt 0 ]; then
    TARGETS="$*"
else
    TARGETS="$ALL_TARGETS"
fi

# HOST / HOST_WIN are not boards: they are the SDL2 PC build (host/CMakeLists.txt,
# host/README.md) for Linux in build-all/host and for Windows in build-all/host-win,
# built here before the firmware pairs and never part of "all".
# Any other name must be a known board — an unknown one used to fall through to the
# default board in cmake/board.cmake and silently build (and copy) m2p2 images.
BUILD_HOST=false
BUILD_HOST_WIN=false
FW_TARGETS=""
for T in $TARGETS; do
    if [ "$T" = "HOST" ]; then
        BUILD_HOST=true
    elif [ "$T" = "HOST_WIN" ]; then
        BUILD_HOST_WIN=true
    elif [ "$T" = "UNI" ]; then
        FW_TARGETS="$FW_TARGETS UNIVERSAL UNIVERSAL_W"
    elif [ "$T" = "UNI_TFT_TV" ]; then
        FW_TARGETS="$FW_TARGETS UNIVERSAL UNIVERSAL_W MURM MURM2"
        NO_MAIN_TARGETS="$NO_MAIN_TARGETS MURM MURM2"
        BUILD_HOST=true
        BUILD_HOST_WIN=true
    elif [[ " $ALL_TARGETS UNIVERSAL UNIVERSAL_W " == *" $T "* ]]; then
        FW_TARGETS="$FW_TARGETS $T"
    else
        echo "Error: unknown target '$T' (known: $ALL_TARGETS UNIVERSAL UNIVERSAL_W UNI UNI_TFT_TV HOST HOST_WIN)"
        exit 1
    fi
done
TARGETS="${FW_TARGETS# }"

# One PC build: build_host KIND, KIND = linux (build-all/host, the PC's own compiler)
# or win (build-all/host-win, cross-built with mingw-w64). A good build is packed for
# a release into firmware/pico-speccy-host-<os>-<arch>-<version>.tar.gz / .zip: the
# binary without its debug info (the build dir keeps the full one) + LICENSE, and
# SDL2.dll with SDL's README on Windows.
HOST_VER=$(grep -oP 'set \(PORT_VERSION "\K[0-9.]+' "$SCRIPT_DIR/CMakeLists.txt")
HOST_FAILED=""
build_host() {
    local kind="$1" dir log label exe strip_cmd=strip start=$SECONDS ok
    local extra=()
    if [ "$kind" = "win" ]; then
        dir="$SCRIPT_DIR/build-all/host-win"; label="HOST_WIN"; exe="pico-speccy.exe"
        # mingw-w64 (posix threads): PATH, MINGW_BIN, or the unpacked copy in ~/opt.
        if ! command -v x86_64-w64-mingw32-g++-posix >/dev/null 2>&1 \
           && ! command -v x86_64-w64-mingw32-g++ >/dev/null 2>&1; then
            local mb="${MINGW_BIN:-$HOME/opt/mingw/usr/bin}"
            [ -d "$mb" ] && export PATH="$mb:$PATH"
        fi
        strip_cmd=x86_64-w64-mingw32-strip
        # The SDL2 mingw development package: SDL2_DIR, or the newest ~/opt/SDL2-*.
        local sdl="$SDL2_DIR"
        [ -z "$sdl" ] && sdl=$(ls -d "$HOME"/opt/SDL2-*/x86_64-w64-mingw32/lib/cmake/SDL2 2>/dev/null | sort -V | tail -1)
        extra=(-DCMAKE_TOOLCHAIN_FILE="$SCRIPT_DIR/host/mingw-w64-x86_64.cmake")
        [ -n "$sdl" ] && extra+=(-DSDL2_DIR="$sdl")
    else
        dir="$SCRIPT_DIR/build-all/host"; label="HOST"; exe="pico-speccy"
    fi
    log="$SCRIPT_DIR/build-all/logs/$label.log"
    mkdir -p "$dir" "$(dirname "$log")" "$SCRIPT_DIR/firmware"
    $CLEAN && rm -rf "$dir" && mkdir -p "$dir"
    echo "=== pico-speccy host (PC, $kind) build -> ${dir#"$SCRIPT_DIR"/} ==="
    (
        exec 9>"$dir.lock"
        command -v flock >/dev/null 2>&1 && flock -x 9 || true
        # A cache from another generator makes cmake refuse to configure.
        if [ -f "$dir/CMakeCache.txt" ]; then
            cached_gen=$(grep -m1 'CMAKE_GENERATOR:INTERNAL=' "$dir/CMakeCache.txt" | cut -d= -f2)
            if [ -n "$cached_gen" ] && [ "$cached_gen" != "$CMAKE_GENERATOR" ]; then
                rm -rf "$dir/CMakeCache.txt" "$dir/CMakeFiles"
            fi
        fi
        # No CMAKE_BUILD_TYPE: host/CMakeLists.txt picks RelWithDebInfo itself, and
        # the firmware's MinSizeRel is not what a debuggable PC build wants.
        host_args=(-S "$SCRIPT_DIR/host" -B "$dir" -G "$CMAKE_GENERATOR" "${extra[@]}")
        [ -n "$CMAKE_MAKE_PROGRAM" ] && host_args+=(-DCMAKE_MAKE_PROGRAM="$CMAKE_MAKE_PROGRAM")
        [ $HAVE_CCACHE = 1 ] && host_args+=(-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache)
        cmake "${host_args[@]}" && cmake --build "$dir" --parallel "$NPROC" || exit 1

        # The release archive. This platform's older ones go first, whatever their version.
        if [ "$kind" = "win" ]; then
            name="pico-speccy-host-win-x86_64-$HOST_VER"
        else
            name="pico-speccy-host-linux-$(uname -m)-$HOST_VER"
        fi
        stage="$dir/package"
        rm -rf "$stage" && mkdir -p "$stage/$name" || exit 1
        "$strip_cmd" -o "$stage/$name/$exe" "$dir/$exe" || exit 1
        cp "$SCRIPT_DIR/LICENSE" "$stage/$name/" || exit 1
        if [ "$kind" = "win" ]; then
            cp "$dir/SDL2.dll" "$stage/$name/" || exit 1
            sdl_readme=$(grep -m1 '^SDL2_DIR:' "$dir/CMakeCache.txt" | cut -d= -f2)
            sdl_readme="${sdl_readme%/x86_64-w64-mingw32/*}/README-SDL.txt"
            [ -f "$sdl_readme" ] && cp "$sdl_readme" "$stage/$name/"
            rm -f "$SCRIPT_DIR"/firmware/pico-speccy-host-win-*
            (cd "$stage" && zip -q -r -9 "$SCRIPT_DIR/firmware/$name.zip" "$name") || exit 1
            echo "PACKAGE: $name.zip"
        else
            rm -f "$SCRIPT_DIR"/firmware/pico-speccy-host-linux-*
            tar -C "$stage" -czf "$SCRIPT_DIR/firmware/$name.tar.gz" "$name" || exit 1
            echo "PACKAGE: $name.tar.gz"
        fi
        rm -rf "$stage"
    ) >"$log" 2>&1 && ok=true || ok=false
    if $ok; then
        echo "[OK]   $label ($((SECONDS - start))s) -> ${dir#"$SCRIPT_DIR"/}/$exe"
        echo "       firmware/$(grep -a -m1 '^PACKAGE: ' "$log" | cut -d' ' -f2)"
    else
        echo "[FAIL] $label ($((SECONDS - start))s)    (see $log)"
        tail -n 20 "$log"
        HOST_FAILED="$HOST_FAILED $label"
    fi
    echo ""
}
$BUILD_HOST && build_host linux
$BUILD_HOST_WIN && build_host win
if ( $BUILD_HOST || $BUILD_HOST_WIN ) && [ -z "$TARGETS" ]; then
    [ -n "$HOST_FAILED" ] && exit 1
    exit 0
fi

# Build list of (target, display) pairs, then expand each into its flash types
# ("target:display:4" / "target:display:16").
BASE_PAIRS=()
for TARGET in $TARGETS; do
    BASE_BOARD="${TARGET%_WS}"; BASE_BOARD="${BASE_BOARD%_W}"
    IS_HSTX=false
    for HX_T in $HSTX_TARGETS; do [ "$BASE_BOARD" = "$HX_T" ] && IS_HSTX=true; done
    if [[ " $NO_MAIN_TARGETS " == *" $TARGET "* ]]; then
        :
    elif $IS_HSTX; then
        BASE_PAIRS+=("${TARGET}:HSTX")
    else
        BASE_PAIRS+=("${TARGET}:VGA_HDMI")
    fi
    for TFT_T in $TFT_TARGETS; do
        if [ "$TARGET" = "$TFT_T" ]; then
            BASE_PAIRS+=("${TARGET}:TFT_ILI9341")
            break
        fi
    done
    for TFT_ST_T in $TFT_ST_TARGETS; do
        if [ "$TARGET" = "$TFT_ST_T" ]; then
            BASE_PAIRS+=("${TARGET}:TFT_ST7789")
            break
        fi
    done
    for STV_T in $SOFTTV_TARGETS; do
        if [ "$TARGET" = "$STV_T" ]; then
            BASE_PAIRS+=("${TARGET}:SOFTTV")
            break
        fi
    done
    for PU_T in $PIOUSB_TARGETS; do
        if [ "$TARGET" = "$PU_T" ]; then
            BASE_PAIRS+=("${TARGET}:PIOUSB")
            break
        fi
    done
done
BUILD_PAIRS=()
for PAIR in "${BASE_PAIRS[@]}"; do
    IS_W=false
    for W_T in $WS_TARGETS $ONLY16_TARGETS; do [ "${PAIR%%:*}" = "$W_T" ] && IS_W=true; done
    for FT in $FLASH_TYPES; do
        if $IS_W && [ "$FT" != "16" ]; then continue; fi
        BUILD_PAIRS+=("${PAIR}:${FT}")
    done
done

echo "=== pico-speccy multi-target build ==="
echo "Targets:          $TARGETS"
echo "Pairs:            ${#BUILD_PAIRS[@]}"
echo "Build type:       $BUILD_TYPE"
echo "Generator:        $CMAKE_GENERATOR"
echo "Parallel targets: $MAX_PARALLEL  (jobs per target: $JOBS_PER_BUILD, nproc=$NPROC)"
echo "ccache:           $( [ $HAVE_CCACHE = 1 ] && echo enabled || echo "not installed (apt install ccache → ~2-5x faster rebuilds)" )"
echo "Clean first:      $CLEAN"
echo ""

OUTPUT_DIR="$SCRIPT_DIR/firmware"
BUILD_ROOT="$SCRIPT_DIR/build-all"
LOG_DIR="$BUILD_ROOT/logs"
mkdir -p "$OUTPUT_DIR" "$LOG_DIR"

# 4 MB images keep the historic dir names; a 16 MB one appends -16MB (the W/WS
# boards keep their plain DIR names for 16 MB — the file name carries -16MB — so the
# 4 MB stock-W image is the one that takes a suffix there: -4MB).
build_dir_for() {
    local target="$1" display="$2" flash="$3" suffix=""
    if [ "$flash" = "16" ]; then
        case " $W_TARGETS " in *" $target "*) ;; *) suffix="-16MB" ;; esac
    else
        case " $W_TARGETS " in *" $target "*) suffix="-4MB" ;; esac
    fi
    if [ "$display" = "VGA_HDMI" ]; then
        echo "$BUILD_ROOT/${target}${suffix}"
    else
        echo "$BUILD_ROOT/${target}-${display}${suffix}"
    fi
}
log_name_for() {
    local target="$1" display="$2" flash="$3"
    if [ "$flash" = "16" ]; then echo "${target}-${display}-16MB"; else echo "${target}-${display}"; fi
}

# Optional clean
if $CLEAN; then
    for PAIR in "${BUILD_PAIRS[@]}"; do
        IFS=':' read -r TARGET DISPLAY FLASH <<<"$PAIR"
        BUILD_DIR="$(build_dir_for "$TARGET" "$DISPLAY" "$FLASH")"
        if [ -d "$BUILD_DIR" ]; then
            echo "Cleaning $BUILD_DIR ..."
            rm -rf "$BUILD_DIR"
        fi
    done
    echo ""
fi

# Build one (target, display) pair. Writes log to $LOG_DIR/<label>.log.
# Exits 0 on success, non-zero on failure.
build_one() {
    local pair="$1"
    local target display flash
    IFS=':' read -r target display flash <<<"$pair"
    local build_dir label log
    build_dir="$(build_dir_for "$target" "$display" "$flash")"
    label="$target ($display, ${flash} MB)"
    log="$LOG_DIR/$(log_name_for "$target" "$display" "$flash").log"

    # Serialize against a second build_all (or a VS Code build task) working on the
    # SAME build dir: two ninjas in one dir clobber each other's objects, and the
    # `>` on the log below truncates it under the other writer, leaving a
    # NUL-padded log whose BUILD_NAME line is unreadable (seen 2026-07-25). The
    # lock covers the log redirect too, so it must wrap the whole block.
    exec 9>"$build_dir.lock"
    command -v flock >/dev/null 2>&1 && flock -x 9 || true

    {
        echo "========================================"
        echo " Building: $label"
        echo " Build dir: $build_dir"
        echo "========================================"

        # Clean stale CMake cache if generator or platform changed
        if [ -f "$build_dir/CMakeCache.txt" ]; then
            local cached_gen cached_platform need_clean=false expected_platform
            cached_gen=$(grep -m1 'CMAKE_GENERATOR:INTERNAL=' "$build_dir/CMakeCache.txt" 2>/dev/null | cut -d= -f2)
            cached_platform=$(grep -m1 'PICO_PLATFORM:' "$build_dir/CMakeCache.txt" 2>/dev/null | cut -d= -f2)
            if [ -n "$cached_gen" ] && [ "$cached_gen" != "$CMAKE_GENERATOR" ]; then
                echo "  Generator changed ($cached_gen -> $CMAKE_GENERATOR), cleaning cache..."
                need_clean=true
            fi
            if [ -n "$cached_platform" ]; then
                expected_platform="rp2350-arm-s"
                if [ "$cached_platform" != "$expected_platform" ]; then
                    echo "  Platform changed ($cached_platform -> $expected_platform), cleaning cache..."
                    need_clean=true
                fi
            fi
            if $need_clean; then
                rm -rf "$build_dir/CMakeCache.txt" "$build_dir/CMakeFiles"
            fi
        fi

        mkdir -p "$build_dir"

        local target_flags=(-D"${target}"=ON)
        if [ "$display" = "TFT_ILI9341" ]; then
            target_flags+=(-DTFT=ON -DILI9341=ON -DVGA_HDMI=OFF)
        elif [ "$display" = "TFT_ST7789" ]; then
            target_flags+=(-DTFT=ON -DST7789=ON -DVGA_HDMI=OFF)
        elif [ "$display" = "SOFTTV" ]; then
            target_flags+=(-DSOFTTV=ON -DVGA_HDMI=OFF)
        fi
        # Always pass ZERO2_PIO_USB explicitly: the option's default only applies to a
        # FRESH cache, so a build dir configured while it was still ON would otherwise
        # keep producing the PIOUSB image under the plain name.
        if [ "$display" = "PIOUSB" ]; then
            target_flags+=(-DZERO2_PIO_USB=ON)
        else
            target_flags+=(-DZERO2_PIO_USB=OFF)
        fi
        # HDMI back-end, passed explicitly for the same reason (the cache keeps it).
        # Only the VGA_HDMI branch of CMakeLists reads it; for other displays OFF
        # is a no-op. HSTX-capable boards: HSTX pair = TMDS, everything else = PIO.
        if [ "$display" = "HSTX" ]; then
            target_flags+=(-DHDMI_HSTX=TMDS)
        else
            target_flags+=(-DHDMI_HSTX=OFF)
        fi
        # Same rule for the framebuffer-chunking debug knob: a build dir configured
        # while it was set would keep forcing the split into every image built from
        # it, release ones included.
        target_flags+=(-DFB_FORCE_CHUNKS=0)
        # Flash type, explicit for the same reason.
        if [ "$flash" = "16" ]; then
            target_flags+=(-DFLASH_16MB=ON)
        else
            target_flags+=(-DFLASH_16MB=OFF)
        fi

        local cmake_args=(
            -B "$build_dir" -S "$SCRIPT_DIR"
            -G "$CMAKE_GENERATOR"
            "${target_flags[@]}"
            "${CCACHE_ARGS[@]}"
            -DCMAKE_BUILD_TYPE="$BUILD_TYPE"
        )
        if [ -n "$CMAKE_MAKE_PROGRAM" ]; then
            cmake_args+=(-DCMAKE_MAKE_PROGRAM="$CMAKE_MAKE_PROGRAM")
        fi

        cmake "${cmake_args[@]}" \
          && cmake --build "$build_dir" --parallel "$JOBS_PER_BUILD"
    } >"$log" 2>&1
}

# Run builds with bounded concurrency via xargs -P.
# xargs spawns one subshell per pair, at most MAX_PARALLEL concurrently.
export -f build_one build_dir_for log_name_for
export W_TARGETS SCRIPT_DIR BUILD_ROOT BUILD_TYPE CMAKE_GENERATOR CMAKE_MAKE_PROGRAM LOG_DIR JOBS_PER_BUILD
export CCACHE_ARGS_STR="${CCACHE_ARGS[*]}"
# Re-export CCACHE_ARGS as a string and reconstruct in subshell (arrays don't export cleanly).
build_one_wrapper() {
    local pair="$1"
    IFS=' ' read -r -a CCACHE_ARGS <<<"$CCACHE_ARGS_STR"
    local start=$SECONDS
    if build_one "$pair"; then
        echo "[OK]   $pair ($((SECONDS - start))s)"
    else
        echo "[FAIL] $pair ($((SECONDS - start))s)"
        return 1
    fi
}
export -f build_one_wrapper

START_TIME=$SECONDS
RESULTS_FILE="$(mktemp)"
trap 'rm -f "$RESULTS_FILE"' EXIT

printf '%s\n' "${BUILD_PAIRS[@]}" \
    | xargs -I{} -P "$MAX_PARALLEL" -n 1 \
        bash -c 'build_one_wrapper "$@"' _ {} \
    | tee "$RESULTS_FILE" || true

TOTAL_TIME=$((SECONDS - START_TIME))

echo ""
echo "========================================"
echo " Build summary (${TOTAL_TIME}s total)"
echo "========================================"

SUCCEEDED=()
FAILED=()
while IFS= read -r line; do
    case "$line" in
        "[OK]"*)   SUCCEEDED+=("${line#\[OK\]   }") ;;
        "[FAIL]"*) FAILED+=("${line#\[FAIL\] }") ;;
    esac
done <"$RESULTS_FILE"

if [ ${#SUCCEEDED[@]} -gt 0 ]; then
    # Start from a clean firmware dir so it only holds this run's current-version
    # uf2s (no stale files from earlier PORT_VERSION/clock builds).
    rm -f "$OUTPUT_DIR"/*.uf2
    echo "Succeeded (${#SUCCEEDED[@]}):"
    for ENTRY in "${SUCCEEDED[@]}"; do
        PAIR="${ENTRY%% (*}"
        IFS=':' read -r TARGET DISPLAY FLASH <<<"$PAIR"
        BUILD_DIR="$(build_dir_for "$TARGET" "$DISPLAY" "$FLASH")"
        LOG="$LOG_DIR/$(log_name_for "$TARGET" "$DISPLAY" "$FLASH").log"
        echo "  $ENTRY"
        # Copy only the uf2 from THIS run's CMake config (BUILD_NAME embeds the
        # current PORT_VERSION), not every stale *.uf2 left in the bin dir from
        # earlier builds with different versions/clocks.
        # grep -a: a log clobbered by a concurrent writer can contain NUL padding,
        # which makes grep treat it as binary and print nothing.
        BUILD_NAME="$(grep -a -m1 -- '-- BUILD_NAME:' "$LOG" 2>/dev/null | sed 's/.*-- BUILD_NAME: *//')"
        if [ -n "$BUILD_NAME" ]; then
            FW="$BUILD_DIR/bin/$BUILD_TYPE/$BUILD_NAME.uf2"
        else
            # No BUILD_NAME line: cmake didn't re-run (fully incremental build), so
            # the log only has ninja output. The newest uf2 in the build dir is this
            # config's — an older PORT_VERSION's leftover is necessarily older.
            FW="$(ls -t "$BUILD_DIR/bin/$BUILD_TYPE"/*.uf2 2>/dev/null | head -1)"
            [ -n "$FW" ] && echo "    (no BUILD_NAME in log — using newest uf2 in build dir)" || true
        fi
        if [ -z "$FW" ]; then
            echo "    !! no uf2 found in $BUILD_DIR/bin/$BUILD_TYPE — skipping"
            continue
        fi
        if [ -f "$FW" ]; then
            cp "$FW" "$OUTPUT_DIR/"
            echo "    -> $(basename "$FW")"
        else
            echo "    !! expected $FW not found"
        fi
    done
    echo ""
    echo "All firmware files copied to: $OUTPUT_DIR/"
fi

if [ ${#FAILED[@]} -gt 0 ]; then
    echo ""
    echo "Failed (${#FAILED[@]}):"
    for ENTRY in "${FAILED[@]}"; do
        PAIR="${ENTRY%% (*}"
        IFS=':' read -r TARGET DISPLAY FLASH <<<"$PAIR"
        echo "  $ENTRY    (see $LOG_DIR/$(log_name_for "$TARGET" "$DISPLAY" "$FLASH").log)"
    done
    exit 1
fi
if [ -n "$HOST_FAILED" ]; then
    echo ""
    echo "Failed:$HOST_FAILED    (see $LOG_DIR/HOST*.log)"
    exit 1
fi

if [ $HAVE_CCACHE = 1 ]; then
    echo ""
    # ccache 4.x prints "Hits:/Misses:/Cache size", 3.x "cache hit/miss/size"
    ccache -s 2>/dev/null | grep -E -i 'hits:|direct:|misses:|cache size|cache hit|cache miss' || true
fi

echo ""
echo "All builds completed successfully!"
