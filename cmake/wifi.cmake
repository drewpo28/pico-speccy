# On-chip WiFi (the *_W and *_WS boards) and the W boards' PIO block assignment.

# On-chip WiFi (*_W: Pico 2 W / Pimoroni Pico Plus 2 W; *_WS: Waveshare RP2350B-Plus-W with a
# Raspberry Pi Radio Module 2 — a CYW43439 either way).
# This replaces a hook that had been dormant since it was written: it keyed off
# PICO_CYW43_SUPPORTED, which no board header here defined, and it used the
# keyword-less target_link_libraries() signature that CMake refuses to mix with
# the PRIVATE form used everywhere else on this target — so it would have failed
# the configure the first time it ever fired.
#
# Phase 1 links the bus driver only (pico_cyw43_arch_none): that brings up the
# radio and its PIO/DMA claims for ~0 heap, with no lwIP and no ~30 KB working
# set, which is what makes the pin/gpio_base bring-up cheap to test. lwIP arrives
# with WifiNet/WifiSock (pico_cyw43_arch_lwip_poll + pico_lwip_dns/sntp).
if (PICOSPECCY_WIFI)
    target_compile_definitions(${PROJECT_NAME} PRIVATE PICOSPECCY_WIFI=1
        # The SDK's fixed divider assumes 150 MHz; WifiNet::init() computes one
        # for the real clk_sys (378/504 MHz) — see the gSPI note there.
        CYW43_PIO_CLOCK_DIV_DYNAMIC=1
        CYW43_HOST_NAME="pico-speccy")
    # lwIP in POLL mode (NO_SYS, src/drivers/board/lwipopts.h): every stack callback runs inside
    # cyw43_arch_poll() from core0 — WifiNet::poll() once per frame plus the waits in
    # WifiNet/WifiSock — so the emulator, not a background IRQ context, decides when
    # the network runs. All lwIP memory is heap/net-arena via Buffer::palloc (see
    # lwipopts.h); the static footprint is a few hundred bytes.
    target_link_libraries(${PROJECT_NAME} PRIVATE pico_cyw43_arch_lwip_poll)
    # The gSPI bus driver is OUR copy, src/net/cyw43_bus_pio_spi_speccy.c (picked up
    # by the src/ glob; a no-op TU on the non-W boards): the SDK's busy-waits in
    # cyw43_spi_transfer() hammer the FASTPERI bridge and starve the HDMI feeder
    # DMA — see the PICO-SPEC PATCH header in that file. Strip the SDK's source so
    # the two do not both define cyw43_spi_transfer & co.
    get_target_property(_cyw43_bus_srcs cyw43_driver_picow INTERFACE_SOURCES)
    list(FILTER _cyw43_bus_srcs EXCLUDE REGEX "cyw43_bus_pio_spi\\.c$")
    set_target_properties(cyw43_driver_picow PROPERTIES INTERFACE_SOURCES "${_cyw43_bus_srcs}")
    # Bluetooth on the same radio, always built with WiFi: it is one CYW43439
    # (BTstack, HCI over the same gSPI bus — our vendored bus driver
    # serves it unchanged: the BT half talks to the chip through cyw43_ll's
    # backplane calls, not through cyw43_spi_*). Linking pico_btstack_cyw43 raises
    # CYW43_ENABLE_BLUETOOTH, which (a) swaps in the combined WiFi+BT firmware blob and
    # (b) makes cyw43_arch_init() call btstack_cyw43_init() itself (poll arch: the
    # BTstack run loop is an async_context worker serviced by cyw43_arch_poll, i.e. by
    # WifiNet::poll on core0 like lwIP). Config: src/net/bt/btstack_config.h.
    target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_SOURCE_DIR}/src/net/bt)
    # Our copy of cybt_shared_bus_driver.c (src/net/cybt_shared_bus_driver_speccy.c):
    # it validates the BT ring indices read from the radio — see its header.
    get_target_property(_cybt_srcs cybt_shared_bus INTERFACE_SOURCES)
    list(FILTER _cybt_srcs EXCLUDE REGEX "cybt_shared_bus_driver\\.c$")
    set_target_properties(cybt_shared_bus PROPERTIES INTERFACE_SOURCES "${_cybt_srcs}")
    target_link_libraries(${PROJECT_NAME} PRIVATE
        pico_btstack_cyw43 pico_btstack_classic pico_btstack_ble pico_btstack_sbc_encoder
        pico_btstack_sbc_decoder)
    # HAVE_MALLOC (btstack_config.h): the per-object allocator must not panic on a thin
    # heap — tryMalloc returns NULL and BTstack refuses that connection, as a full
    # static pool did. Only btstack_memory.c: hci.c's one hci_stack malloc runs at boot.
    set_source_files_properties("${PICO_BTSTACK_PATH}/src/btstack_memory.c"
        PROPERTIES COMPILE_DEFINITIONS "malloc=tryMalloc")
    # Three BTstack file statics that only matter once Bluetooth is up (2026-11-21):
    # sdp_server.c's response buffer (1 KB), a2dp.c's SEP discovery table (920 B), sm.c's
    # pairing setup context (524 B). Each file is copied at configure time with that one
    # declaration turned into a pointer plus a btcold_*_alloc() appended; BtHost fills
    # them from Buffer::pcold (butter PSRAM, else heap) before servicesInit(). A changed
    # SDK file stops the configure instead of compiling the original silently.
    set(_btcold_dir "${CMAKE_BINARY_DIR}/btcold")
    function(btcold_patch _src _out _from _to _tail)
        file(READ "${PICO_BTSTACK_PATH}/src/${_src}" _txt)
        string(FIND "${_txt}" "${_from}" _at)
        if (_at EQUAL -1)
            message(FATAL_ERROR "btcold: '${_from}' not found in ${_src} - BTstack changed, update cmake/wifi.cmake")
        endif()
        string(REPLACE "${_from}" "${_to}" _txt "${_txt}")
        # same-directory includes no longer resolve from the copy's folder
        string(REPLACE "#include \"a2dp.h\"" "#include \"classic/a2dp.h\"" _txt "${_txt}")
        file(WRITE "${_btcold_dir}/${_out}.tmp" "/* GENERATED by cmake/wifi.cmake from ${_src} - do not edit */\n${_txt}\n${_tail}\n")
        configure_file("${_btcold_dir}/${_out}.tmp" "${_btcold_dir}/${_out}" COPYONLY)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PICO_BTSTACK_PATH}/src/${_src}")
    endfunction()
    btcold_patch(classic/sdp_server.c btcold_sdp_server.c
        "static uint8_t sdp_response_buffer[SDP_RESPONSE_BUFFER_SIZE];"
        "static uint8_t* sdp_response_buffer;   /* SDP_RESPONSE_BUFFER_SIZE, btcold_sdp_alloc */"
        "int btcold_sdp_alloc(void* (*al)(size_t)) {\n    if (!sdp_response_buffer) sdp_response_buffer = (uint8_t*)al(SDP_RESPONSE_BUFFER_SIZE);\n    return sdp_response_buffer != NULL;\n}")
    btcold_patch(classic/a2dp.c btcold_a2dp.c
        "static avdtp_sep_t              a2dp_config_process_sep_discovery_seps[AVDTP_MAX_SEP_NUM];"
        "static avdtp_sep_t*             a2dp_config_process_sep_discovery_seps;   /* [AVDTP_MAX_SEP_NUM], btcold_a2dp_alloc */"
        "int btcold_a2dp_alloc(void* (*al)(size_t)) {\n    if (!a2dp_config_process_sep_discovery_seps)\n        a2dp_config_process_sep_discovery_seps = (avdtp_sep_t*)al(sizeof(avdtp_sep_t) * AVDTP_MAX_SEP_NUM);\n    return a2dp_config_process_sep_discovery_seps != NULL;\n}")
    btcold_patch(ble/sm.c btcold_sm.c
        "static sm_setup_context_t the_setup;\nstatic sm_setup_context_t * setup = &the_setup;"
        "static sm_setup_context_t * setup;   /* btcold_sm_alloc, before sm_init */"
        "int btcold_sm_alloc(void* (*al)(size_t)) {\n    if (!setup) setup = (sm_setup_context_t*)al(sizeof(sm_setup_context_t));\n    return setup != NULL;\n}")
    get_target_property(_btc_srcs pico_btstack_classic INTERFACE_SOURCES)
    list(FILTER _btc_srcs EXCLUDE REGEX "/src/classic/(sdp_server|a2dp)\\.c$")
    set_target_properties(pico_btstack_classic PROPERTIES INTERFACE_SOURCES "${_btc_srcs}")
    get_target_property(_btb_srcs pico_btstack_ble INTERFACE_SOURCES)
    list(FILTER _btb_srcs EXCLUDE REGEX "/src/ble/sm\\.c$")
    set_target_properties(pico_btstack_ble PROPERTIES INTERFACE_SOURCES "${_btb_srcs}")
    set(_btcold_srcs "${_btcold_dir}/btcold_sdp_server.c" "${_btcold_dir}/btcold_a2dp.c" "${_btcold_dir}/btcold_sm.c")
    target_sources(${PROJECT_NAME} PRIVATE ${_btcold_srcs})
    set_source_files_properties(${_btcold_srcs} PROPERTIES COMPILE_OPTIONS "-Wno-cast-qual;-Wno-unused-parameter")
    # BTstack's link-key bank writes flash through flash_safe_execute from code that
    # lives in flash; the wrappers (end of BtHost.cpp) restore the overclocked QMI
    # timing before returning into it. Pairing hung the board at 504 MHz without them.
    target_link_options(${PROJECT_NAME} PRIVATE
        "LINKER:--wrap=flash_range_erase"
        "LINKER:--wrap=flash_range_program"
        "LINKER:--wrap=flash_safe_execute")
    # The SBC encoder runs on core0 for every 128 samples of the A2DP stream: -O2
    # (the project default is -Os) — it is a few KB of flash.
    file(GLOB _sbc_enc_srcs "${PICO_BTSTACK_PATH}/3rd-party/bluedroid/encoder/srce/*.c")
    set_source_files_properties(${_sbc_enc_srcs}
        "${PICO_BTSTACK_PATH}/src/classic/btstack_sbc_encoder_bluedroid.c"
        PROPERTIES COMPILE_OPTIONS "-O2")
    # The SBC decoder of the tape-from-a-phone sink (BtHost, docs/bt-tape-plan.md):
    # ~350 frames a second on core0 while a phone streams, -O2 likewise. BtHost calls
    # the OI_CODEC_SBC_* API directly with a context allocated per stream; BTstack's
    # wrapper (btstack_sbc_decoder_bluedroid.c, a ~4 KB static singleton + PLC that
    # would invent audio over a lost packet) is never referenced, so gc drops it.
    file(GLOB _sbc_dec_srcs "${PICO_BTSTACK_PATH}/3rd-party/bluedroid/decoder/srce/*.c")
    set_source_files_properties(${_sbc_dec_srcs} PROPERTIES COMPILE_OPTIONS "-O2")
else()
    target_compile_definitions(${PROJECT_NAME} PRIVATE PICOSPECCY_WIFI=0)
endif()
# Board identity for the sources. MURM2 already defines MURM2=1 in its pin arm;
# MURM1 defines nothing and is the `#else` fallback everywhere, so the Murmulator W
# boards need their own macros for src/drivers/board/BoardPins.cpp to tell the
# modules apart. The PICO_DV/PICO_PC ones only label the image. PICOSPECCY_WIFI_WS
# is the module layout: radio above GPIO31 (Waveshare) vs on GP23-25/29 (stock).
foreach(_wb MURM_W MURM2_W PICO_DV_W PICO_PC_W MURM_WS MURM2_WS PICO_DV_WS PICO_PC_WS)
    if (${_wb})
        target_compile_definitions(${PROJECT_NAME} PRIVATE ${_wb}=1)
    endif()
endforeach()
if (PICOSPECCY_WIFI_WS)
    target_compile_definitions(${PROJECT_NAME} PRIVATE PICOSPECCY_WIFI_WS=1)
else()
    target_compile_definitions(${PROJECT_NAME} PRIVATE PICOSPECCY_WIFI_WS=0)
endif()

# Adafruit Fruit Jam onboard ESP32-C6 WiFi coprocessor (nina-fw / AirLift over SPI1).
# Compiled into standalone FRUIT_JAM and UVp2 16 MB (never UVp2w or other targets).
if (FRUIT_JAM OR (UNIVERSAL AND NOT UNIVERSAL_W AND FLASH_16MB))
    target_compile_definitions(${PROJECT_NAME} PRIVATE PICOSPECCY_AIRLIFT=1)
else()
    target_compile_definitions(${PROJECT_NAME} PRIVATE PICOSPECCY_AIRLIFT=0)
endif()

# PIO block assignment on the Waveshare (*_WS) boards. The stock *_W layout needs
# none of this: its radio is on GP23-25/29, below GPIO32, so it takes whatever
# block has room at gpio_base 0 and every carrier peripheral stays where it is on
# the plain board. On the Waveshare module: an RP2350 PIO reaches 32 CONSECUTIVE
# GPIOs from its gpio_base (0 or 16), and the radio sits above GPIO31 — so CYW43
# needs a block at base 16, which pio1 (keyboard on GP0-3) and pio2 (HDMI on
# GP6-19) cannot be. That leaves pio0, and whatever else has moved above GPIO31
# has to join it there:
#
#   MURM_WS  — audio is on GPIO40/41/42, so I2S moves pio1 -> pio0.
#              pio0: CYW43 (5-7) + I2S (9, or 17 for CS4334)   = 14..24 / 32
#              pio1: PS/2 (7) + NESPAD (7)                     = 14 / 32
#   MURM2_WS — audio stays on GP9/10/11 (below GP23, so unmoved), but the pad's
#              data pair is on GPIO40/41, so NESPAD moves pio1 -> pio0.
#              pio0: CYW43 (5-7) + NESPAD (7)                  = 12..14 / 32
#              pio1: PS/2 (7) + I2S (9, or 17)                 = 16..24 / 32
#   PICO_DV_WS — audio is on the GP26/27/28 header positions, i.e. GPIO40/41/42
#              here, so I2S moves pio1 -> pio0 as on MURM_WS; the pad is not used
#              on this carrier at all. pio1 keeps the PS/2 keyboard and — the one
#              thing unique to a Pico DV base — the SD card (SDCARD_PIO=pio1).
#              pio0: CYW43 (5-7) + I2S (9, or 17 for CS4334)   = 14..24 / 32
#              pio1: PS/2 (7) + SD SPI (4)                     = 11 / 32
#   PICO_PC_WS — nothing PIO moves: the audio block that goes to GPIO40/41/42 is
#              PWM / beeper / MIDI UART (this carrier has no I2S), the pad (GP5/9/
#              20/21) and keyboard stay on pio1 at base 0. pio0 (or pio2 under
#              VGA) holds the radio alone. With HSTX — the AUTO default here, as
#              on PICO_PC/MURM2_WS — the display claims NO PIO at all (TMDS
#              expander; VGA on HSTX likewise), and RAW keeps only the address
#              converter on pio2, so auxPio's pick stays free in every case.
#
# pio2 keeps HDMI (18 / 32) on all three. cyw43_arch_init() must therefore run
# AFTER graphics_init() and the keyboard have fixed their blocks at base 0, or the
# SDK's pio_claim_free_sm_and_add_program_for_gpio_range() can take the wrong one.
# (Only ONE display driver is initialised — graphics_init() picks VGA or HDMI —
# so under VGA the radio and I2S move to pio2 instead; BoardPins::auxPio is that
# decision and every one of them reads it.)
if (MURM_WS OR PICO_DV_WS)
    target_compile_definitions(${PROJECT_NAME} PRIVATE I2S_PIO=pio0)
endif()
if (MURM2_WS)
    target_compile_definitions(${PROJECT_NAME} PRIVATE NESPAD_PIO=pio0)
endif()
