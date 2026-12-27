# Board selection: the W modules, the default board, PICO_BOARD / platform,
# FLASH_SIZE and BOARD_TAG. Must run before pico_sdk_import.cmake.

# A W target IS its carrier, plus a different plugged-in module: turn the carrier
# on so every pin arm, display matrix and runtime `#if MURM2` (cmake/board-pins.cmake) keeps working,
# and raise PICOSPECCY_WIFI as the single "this image has a radio" switch. Must run
# BEFORE the default-board guard, or -DMURM_W=ON alone would also default MURM2 on.
# Two module layouts (cmake/options.cmake): *_W = stock Pico 2 W / Pimoroni Pico
# Plus 2 W (radio GP23/24/25/29), *_WS = Waveshare RP2350B-Plus-W (radio GPIO36-39);
# PICOSPECCY_WIFI_WS tells them apart everywhere below.
if(UNIVERSAL_W)
    # UVp2w: the universal image with the stock W module's radio (cmake/options.cmake).
    set(UNIVERSAL ON)
    set(PICOSPECCY_WIFI ON)
endif()
if(MURM_W OR MURM_WS)
    set(MURM ON)
endif()
if(MURM2_W OR MURM2_WS)
    set(MURM2 ON)
endif()
if(PICO_DV_W OR PICO_DV_WS)
    set(PICO_DV ON)
endif()
if(PICO_PC_W OR PICO_PC_WS)
    set(PICO_PC ON)
endif()
set(PICOSPECCY_WIFI_WS OFF)
if(MURM_WS OR MURM2_WS OR PICO_DV_WS OR PICO_PC_WS)
    set(PICOSPECCY_WIFI_WS ON)
endif()
if((MURM_W OR MURM2_W OR PICO_DV_W OR PICO_PC_W) AND PICOSPECCY_WIFI_WS)
    message(FATAL_ERROR "Pick ONE W module: the *_W (Pico 2 W / Pico Plus 2 W) and "
        "*_WS (Waveshare RP2350B-Plus-W) options cannot be combined.")
endif()
if(MURM_W OR MURM2_W OR PICO_DV_W OR PICO_PC_W OR PICOSPECCY_WIFI_WS)
    set(PICOSPECCY_WIFI ON)
    # The radio needs a PIO block of its own: on the Waveshare module its pins are
    # above GPIO31 (gpio_base 16), on the stock layout below it (base 0). pio1 is the
    # keyboard's, so it takes the block the DISPLAY is not using: pio0 with HDMI on
    # pio2, pio2 with VGA on pio0 — a VGA_HDMI image works either way
    # (BoardPins::auxPio decides at boot, and I2S / NESPAD follow it). The
    # single-output SOFTTV/TV/TFT drivers take pio0 at base 0 and their images never
    # build hdmi.c, so pio2 would be free there too — but that combination has not
    # been wired or tested, so refuse it rather than ship a WiFi board with a
    # silently dead radio.
    if(SOFTTV OR TV OR TFT OR ILI9341 OR ST7789)
        message(FATAL_ERROR
            "The W/WS boards are built VGA_HDMI only for now: the "
            "SOFTTV/TV/TFT drivers have not been paired with the CYW43's PIO "
            "block. Build these boards with -DVGA_HDMI=ON (the default).")
    endif()
endif()

if(UNIVERSAL)
    if(MURM OR MURM2 OR PICO_PC OR PICO_DV OR ZERO2 OR PICO_PC2 OR FRUIT_JAM OR PICOSPECCY_WIFI_WS
       OR (PICOSPECCY_WIFI AND NOT UNIVERSAL_W))
        message(FATAL_ERROR "UNIVERSAL is a board of its own: drop the other board options.")
    endif()
    if(TFT OR ILI9341 OR TV OR SOFTTV)
        message(FATAL_ERROR "UNIVERSAL is built VGA_HDMI only.")
    endif()
    if(ZERO2_PIO_USB)
        message(FATAL_ERROR "UNIVERSAL: ZERO2_PIO_USB is the z0p2 image's option; UVp2 16 MB has the PIO-USB port by itself.")
    endif()
    # PIO TMDS on every board of the set: HSTX needs the display on GPIO 12-19.
    set(HDMI_HSTX OFF CACHE STRING "HDMI back-end: AUTO / OFF / RAW / TMDS (ON = RAW)" FORCE)
endif()

# PIO-USB host (the ZERO2's second Type-C, GP28/GP29): the z0p2 -PIOUSB image, and
# UVp2 16 MB, where it runs on a ZERO2 only and its SRAM (code + data, the .usbovl
# window of cmake/memory-layout.cmake) is heap on every other board. Not UVp2w (no
# ZERO2 there) and not the 4 MB UVp2 (no flash left for its ~16 KB).
set(PICOSPEC_PIO_USB OFF)
if((ZERO2 AND ZERO2_PIO_USB) OR FRUIT_JAM OR (UNIVERSAL AND NOT UNIVERSAL_W AND FLASH_16MB))
    set(PICOSPEC_PIO_USB ON)
endif()

# Target board (default: MURM2; override with -D flags, e.g. cmake -DPICO_DV=ON)
if(NOT UNIVERSAL AND NOT MURM AND NOT MURM2 AND NOT PICO_PC AND NOT PICO_DV AND NOT ZERO2 AND NOT PICO_PC2 AND NOT FRUIT_JAM)
    set(MURM2 ON)
endif()

# Pull in Raspberry Pi Pico SDK (must be before project).
# RP2350 only — RP2040 support was dropped, every board below is an RP2350 target.
IF(ZERO2)
    # For Board RP2350-PiZero
    set(PICO_BOARD_HEADER_DIRS ${CMAKE_SOURCE_DIR}/src/drivers/board/boards)
    set(PICO_BOARD waveshare_rp2350_pizero CACHE STRING "Board type" FORCE)
    set(PICO_PLATFORM rp2350-arm-s)
ELSEIF(PICOSPECCY_WIFI_WS)
    # Waveshare RP2350B-Plus-W: same RP2350B package as the header below, plus the
    # on-board CYW43439, 16 MB of flash and PSRAM pads on GPIO47.
    set(PICO_BOARD_HEADER_DIRS ${CMAKE_SOURCE_DIR}/src/drivers/board/boards)
    set(PICO_BOARD picospeccy_rp2350b_ws CACHE STRING "Board type" FORCE)
    set(PICO_PLATFORM rp2350-arm-s)
ELSEIF(PICOSPECCY_WIFI)
    # Pico 2 W / Pimoroni Pico Plus 2 W: the stock W layout (radio GP23/24/25/29).
    set(PICO_BOARD_HEADER_DIRS ${CMAKE_SOURCE_DIR}/src/drivers/board/boards)
    set(PICO_BOARD picospeccy_rp2350_w CACHE STRING "Board type" FORCE)
    set(PICO_PLATFORM rp2350-arm-s)
else()
    # All remaining boards (MURM2, PICO_PC, PICO_DV, MURM1/default) build for the
    # RP2350B (48-GPIO) package so GPIO 30..47 are valid for any peripheral.
    # pico2 forces PICO_RP2350A=1, so we use a local B-variant header
    # (a CMake `set(PICO_RP2350A 0)` is ignored by the SDK — it must be the header).
    set(PICO_BOARD_HEADER_DIRS ${CMAKE_SOURCE_DIR}/src/drivers/board/boards)
    set(PICO_BOARD picospeccy_rp2350b CACHE STRING "Board type" FORCE)
    set(PICO_PLATFORM rp2350-arm-s)
endif()

message(STATUS "PICO_BOARD: ${PICO_BOARD}")

# The Waveshare W module (*_WS) is 16 MB only. The stock-layout *_W boards build in
# both flash types like a plain board (2026-11-26): 16 MB (-DFLASH_16MB=ON) for the
# Pimoroni Pico Plus 2 W, 4 MB for the Raspberry Pi Pico 2 W. The 4 MB *_W image does
# not carry .psramroms (PSRAMROMS_ABSENT, cmake/memory-layout.cmake): the CYW43 blob +
# lwIP + BTstack (~290 KB) do not fit beside it, and a Pico 2 W has no PSRAM to run most
# of those machines anyway. No GM.DLS there either (no PSRAM, no built-in bank).
# Any other board builds in two types, 4 MB (default) and 16 MB (-DFLASH_16MB=ON);
# the board header's own 4 MB default is overridden here, before the SDK reads it
# (the SDK then defines PICO_FLASH_SIZE_BYTES for the C code from this value too).
if(PICOSPECCY_WIFI_WS)
    set(FLASH_16MB ON)
endif()
# The PICO_PC2 carries 16 MB flash on the board itself (netlist: W25Q128 on CS0)
# and its images embed the YRW801 ROM + GM.DLS bank like every other 16 MB target.
# Escape hatch: -DFLASH_16MB=OFF alone cannot win against this board default
# (option() makes OFF and "not given" indistinguishable), so pass
# -DFLASH_16MB_FORCED=OFF to build the 4 MB footprint explicitly (the YRW801
# ROM and the GM bank are then read from the SD card at runtime — the same
# behaviour the other boards' 4 MB images have).
if((PICO_PC2 OR FRUIT_JAM) AND NOT DEFINED FLASH_16MB_FORCED)
    set(FLASH_16MB ON)
endif()
if(FLASH_16MB)
    set(FLASH_SIZE 16384)
    set(PICO_FLASH_SIZE_BYTES "16 * 1024 * 1024")
    set(YRW801_BUILTIN 1)
    set(GM_BANK_BUILTIN 1)
else()
    set(FLASH_SIZE 4096)
    # Explicit: picospeccy_rp2350_w.h defaults to 16 MB (Pico Plus 2 W), and the
    # 4 MB stock-W image (Pico 2 W) would otherwise link for 16 MB.
    set(PICO_FLASH_SIZE_BYTES "4 * 1024 * 1024")
    set(YRW801_BUILTIN 0)
    set(GM_BANK_BUILTIN 0)
endif()
# MOONSOUND: the ZXM-MoonSound card (YMF278B wave half), on every image.
# YRW801_BUILTIN: its 2 MB YRW801 ROM embedded in flash (16 MB only); the 4 MB image
# reads it from the SD card (src/speccy/devices/sound/MoonRom.h).
set(MOONSOUND 1)
add_compile_definitions(MOONSOUND=${MOONSOUND} YRW801_BUILTIN=${YRW801_BUILTIN})
# HOBBIT_ALL_ROMS: the PK Hobbit V2.9 dump (13 KB) beside V4.4 LOGO and FORTH. Was
# 16 MB only until the GM.DLS flash floor went away (2026-11-27); now every image.
add_compile_definitions(HOBBIT_ALL_ROMS=1)
# ELEMENT_ZX (C define, 1/0): the eLeMeNt ZX machine (src/speccy/machines/Element, ~88 KB
# of flash with its .elmovl load image + 24 KB SetUp/esxDOS ROMs). 16 MB only from
# 2026-11-25 (it pushed the 4 MB images under the hard GM.DLS floor) to 2026-11-27, when
# the floor went away; ON for every image now. -DELEMENT_ZX=OFF drops it again (sources
# out of the glob in CMakeLists.txt, `#if ELEMENT_ZX` around its callers; a saved A_ELM
# then boots as Pentagon, Config.cpp). It needs 4 MB of butter PSRAM at runtime anyway.
option(ELEMENT_ZX "eLeMeNt ZX machine" ON)
if(ELEMENT_ZX)
    add_compile_definitions(ELEMENT_ZX=1)
else()
    add_compile_definitions(ELEMENT_ZX=0)
endif()
# FLASH_16MB (C define, 1/0): code that ships on 16 MB images only (nothing at the moment;
# YRW801_BUILTIN / GM_BANK_BUILTIN above are the 16 MB-only data).
if(FLASH_16MB)
    add_compile_definitions(FLASH_16MB=1)
else()
    add_compile_definitions(FLASH_16MB=0)
endif()
# GM_BANK_BUILTIN: the GM.DLS bank embedded in flash (src/speccy/roms/gmbank).
add_compile_definitions(GM_BANK_BUILTIN=${GM_BANK_BUILTIN})

# Board tag: prefix of the firmware file name and the per-board NVS config dir.
# No chip suffix anymore — every target is RP2350.
#
# BUTTER_PSRAM_PINS: the QMI CS1 pins main() probes for a butter PSRAM, in order; the
# first that answers the Read ID wins (src/main.cpp butter_psram_autodetect). XIP_CS1n
# exists on GPIO 0, 8, 19 and 47 only; 47 is skipped at runtime on an RP2350A. A pin
# goes on a board's list only if nothing on the board drives it at power-up: GPIO0 is
# the PS/2 clock on MURM1 (never probed there); elsewhere it is the ZiFi / UART-console
# pair, which yield it when a chip answers there (BoardPins::butterOwnsPin). PICO_PC's
# keyboard is USB only: the idle PS/2 SM on its GP0/1 moves to GP10/11 then.
# 8 is TFT/NESPAD/TMDS on DV and ZERO2, 19 is SD MISO / PCM LRCK there: not listed.
IF(MURM2_WS)
    set(BOARD_TAG "m2p2ws")
    set (BUTTER_PSRAM_PINS 47 8 0)  # module pads; none until a chip is soldered on
ELSEIF(PICO_PC2)
    # Olimex RP2350pc (Rev.A1): 8 MB APS6404L on QMI CS1 = GPIO8 — the SAME QMI
    # bus as the 16 MB flash on CS0 (netlist: GPIO8/QMI_CS1n). 47 is not probed: it
    # is not the Pico-Plus-2 pads here.
    set(BOARD_TAG "PC2p2")
    set (BUTTER_PSRAM_PINS 8)
ELSEIF(FRUIT_JAM)
    # Adafruit Fruit Jam (RP2350B): 16 MB flash on CS0, 8 MB APS6404 PSRAM on QMI CS1 = GPIO47.
    set(BOARD_TAG "FJp2")
    set (BUTTER_PSRAM_PINS 47)
ELSEIF(MURM_WS)
    set(BOARD_TAG "m1p2ws")
    set (BUTTER_PSRAM_PINS 47 19)
# Before the plain carrier arms on purpose: a W/WS option turns its carrier on, so
# the carrier arm would otherwise claim the tag. (The board header is not a risk
# here — that is picked by PICOSPECCY_WIFI(_WS), further up.)
ELSEIF(PICO_DV_WS)
    set(BOARD_TAG "DVp2ws")
    set (BUTTER_PSRAM_PINS 47 0)
ELSEIF(PICO_PC_WS)
    set(BOARD_TAG "PCp2ws")
    set (BUTTER_PSRAM_PINS 47 8 0)
# Pimoroni Pico Plus 2 W (RP2350B): its 8 MB chip is on GPIO47, probed first; a
# Pico 2 W (RP2350A) never sees 47 and goes on to the carrier's pins.
ELSEIF(MURM2_W)
    set(BOARD_TAG "m2p2w")
    set (BUTTER_PSRAM_PINS 47 8 0)
ELSEIF(MURM_W)
    set(BOARD_TAG "m1p2w")
    set (BUTTER_PSRAM_PINS 47 19)
ELSEIF(PICO_DV_W)
    set(BOARD_TAG "DVp2w")
    set (BUTTER_PSRAM_PINS 47 0)
ELSEIF(PICO_PC_W)
    set(BOARD_TAG "PCp2w")
    set (BUTTER_PSRAM_PINS 47 8 0)
ELSEIF(MURM2)
    set(BOARD_TAG "m2p2")
    set (BUTTER_PSRAM_PINS 47 8 0)
ELSEIF(PICO_PC)
    set(BOARD_TAG "PCp2")
    set (BUTTER_PSRAM_PINS 47 8 0)
ELSEIF(PICO_DV)
    set(BOARD_TAG "DVp2")
    set (BUTTER_PSRAM_PINS 47 0)
ELSEIF(ZERO2)
    set(BOARD_TAG "z0p2")
    set (BUTTER_PSRAM_PINS 47 0)
ELSEIF(UNIVERSAL)
    # The image's name. Settings stay in the BOARD's own dir (m2p2, DVp2, ...): the
    # sources use board_config_tag() (BoardDesc.h), not CONFIG_BOARD_TAG, for paths.
    # BUTTER_PSRAM_PINS here only switches BUTTER_PSRAM on; the probe list itself
    # comes from the board table (BoardDesc.c).
    if(UNIVERSAL_W)
        set(BOARD_TAG "UVp2w")
    else()
        set(BOARD_TAG "UVp2")
    endif()
    set (BUTTER_PSRAM_PINS 47)
ELSE()
    set(BOARD_TAG "m1p2")
    set (BUTTER_PSRAM_PINS 47 19)
ENDIF()
SET(BUILD_NAME "${BOARD_TAG}-${PROJECT_NAME}")
set(CONFIG_BOARD_TAG "${BOARD_TAG}")
