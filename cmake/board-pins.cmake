# Per-board GPIO map: every pin the firmware drives, as compile definitions.
# The RP2350B-Plus-W overrides come first, the carrier arms read them.

# ── W module pin overrides (cmake/options.cmake: *_W stock, *_WS Waveshare) ──
# Both modules' 40-pin headers are Pico-compatible for GPIO0..GPIO22, so keyboard,
# SD, display, MIDI/WAV and the carrier PSRAM keep their numbers. The carrier arms
# below take the rest from these variables.
#
# Waveshare RP2350B-Plus-W (*_WS):
#   * the three positions a Pico exposes as GP26/27/28 carry GPIO40/41/42 here.
#     That is MURM1's whole audio block, and MURM2's NESPAD data pair.
#   * the user LED is GPIO23 (LED2), not GPIO25.
#   * GP29 is not a header pin on any Pico, so MURM1/MURM2's CLK_AY_PIN2=29 never
#     reached the carrier anyway; here GPIO29 is a bottom pad and GPIO36-39 are
#     the radio's WL_ON/WL_D/WL_CS/WL_CLK (schematic), so the AY clock output is dropped
#     rather than pointed at a pin we do not own.
#   GPIO24-35 and 43-45 exist on bottom pads that a Murmulator socket cannot reach.
#
# Stock Pico 2 W / Pimoroni Pico Plus 2 W (*_W): GP26/27/28 stay put; GP23/24/25/29
# are the radio's (WL_REG_ON/WL_DATA/WL_CS/WL_CLK), so the LED (on the radio) and
# the AY clock (GP29 = WL_CLK) go to 255. No carrier uses GP23/24.
if(PICOSPECCY_WIFI_WS)
    set(W_HDR26 40)                 # what the Pico header position of GP26 carries
    set(W_HDR27 41)                 # ... GP27
    set(W_HDR28 42)                 # ... GP28
    set(W_LED_PIN 23)               # LED2
    # 255 = absent, the same sentinel PSRAM_PIN_* and ZERO2's LED use;
    # PinSerialData_595.c skips it exactly like a pin ZiFi has claimed.
    set(W_AY_CLK2 255)
elseif(PICOSPECCY_WIFI)
    set(W_HDR26 26)
    set(W_HDR27 27)
    set(W_HDR28 28)
    set(W_LED_PIN 255)              # LED is the radio's WL_GPIO0
    set(W_AY_CLK2 255)              # GP29 = WL_CLK: must never be driven by us
else()
    set(W_HDR26 26)
    set(W_HDR27 27)
    set(W_HDR28 28)
    set(W_LED_PIN 25)
    set(W_AY_CLK2 29)
endif()

# MURM_WS only: the carrier's own PIO SPI PSRAM comes off. pio0 is the only block
# that can reach both the radio (GPIO36-39) and MURM1's relocated audio
# (GPIO40/41/42) — RP2350 PIO sees 32 consecutive GPIOs from gpio_base, and pio1
# (keyboard GP0/1, NESPAD GP14-16) and pio2 (HDMI GP6-13) are pinned to base 0.
# pio0 then has to hold CYW43 (5-7 instructions) plus I2S (9, or 17 for CS4334),
# and the SPI PSRAM's two programs are another 18-20 — 34..44 of 32. Since the
# module carries QSPI PSRAM pads on GPIO47 (memory-mapped butter PSRAM, which is
# strictly faster than the PIO SPI part), dropping the carrier chip is the right
# half of the trade; it also frees 3 DMA channels and GP18-21.
if(MURM_WS)
    set(M1_PSRAM_DEFS
        PSRAM_SPINLOCK=255
        PSRAM_ASYNC=255
        PSRAM_PIN_CS=255
        PSRAM_PIN_SCK=255
        PSRAM_PIN_MOSI=255
        PSRAM_PIN_MISO=255)
else()
    set(M1_PSRAM_DEFS
        PSRAM
        PSRAM_SPINLOCK=1
        PSRAM_ASYNC=1
        PSRAM_MAX_SCK_MHZ=63
        PSRAM_PIN_CS=18
        PSRAM_PIN_SCK=19
        PSRAM_PIN_MOSI=20
        PSRAM_PIN_MISO=21)
endif()

IF(UNIVERSAL)
    # One image, five carriers (docs/one-firmware-plan.md). The pin macros read
    # g_board and live in src/drivers/board/BoardUniversal.h (CMake drops a -D value
    # with parentheses), force-included with BoardDesc.h into every C/C++ file
    # (CMakeLists.txt).
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        PORT_VERSION="${PORT_VERSION}" PORT_VERSION_LEN=${PORT_VERSION_LEN}
        CPU_MHZ=${CPU_MHZ}
        BOARD_UNIVERSAL=1
    )
    if(UNIVERSAL_W)
        # UVp2w: the LED code is compiled in (any value but 255 does that); the pin is
        # g_board.led at runtime: GPIO23 (LED2) on the Waveshare module, none on the
        # stock W, whose only LED is the radio's WL_GPIO0 (board_led_put skips it).
        target_compile_definitions(${PROJECT_NAME} PRIVATE
            BOARD_UNIVERSAL_W=1 PICO_DEFAULT_LED_PIN=23
            # the radio pins are the module's: stock (board header) or Waveshare,
            # set at boot (WifiNet.cpp, cyw43_set_pins_wl)
            CYW43_PIN_WL_DYNAMIC=1)
    else()
        # 25 on four of the five; ZERO2 has none (g_board.led = 255, board_has_led()).
        target_compile_definitions(${PROJECT_NAME} PRIVATE PICO_DEFAULT_LED_PIN=25)
    endif()
ELSEIF(MURM2)
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        PORT_VERSION="${PORT_VERSION}" PORT_VERSION_LEN=${PORT_VERSION_LEN}
        MURM2=1
        CPU_MHZ=${CPU_MHZ}

        KBD_CLOCK_PIN=2
        KBD_DATA_PIN=3

        LOAD_WAV_PIO=22

        # Debug > UART console: TX-only on GP0 (UART0, a FREE pin here). Collides only
        # with the ZiFi pair 0/1 (and with any other UART0 ZiFi pair) — the console
        # yields to ZiFi in that case.
        DBG_UART_TX_PIN=0

        CLK_AY_PIN1=21 # not in use
        LATCH_595_PIN=9
        CLK_595_PIN=10
        DATA_595_PIN=11
        CLK_AY_PIN2=${W_AY_CLK2}

        I2S_DATA_PIO=9 #
        I2S_BCK_PIO=10 #
        I2S_LCK_PIO=11

        BEEPER_PIN=9 #
        PWM_PIN0=10 #
        PWM_PIN1=11
        MIDI_TX_PIN=22

        # SDCARD
        SDCARD_PIN_SPI0_CS=5
        SDCARD_PIN_SPI0_SCK=6
        SDCARD_PIN_SPI0_MOSI=7
        SDCARD_PIN_SPI0_MISO=4

        #PSRAM
        # PSRAM_MUTEX=1
        PSRAM_SPINLOCK=255
        PSRAM_ASYNC=255

        PSRAM_PIN_CS=255
        PSRAM_PIN_SCK=255
        PSRAM_PIN_MOSI=255
        PSRAM_PIN_MISO=255

        # NES Gamepad
        USE_NESPAD
        NES_GPIO_CLK=20
        NES_GPIO_LAT=21
        NES_GPIO_DATA=${W_HDR26}     # +1 (joy2) is implicit: W_HDR27

        # VGA 8 pins starts from pin:
        VGA_BASE_PIN=12

        # HDMI 8 pins starts from pin:
        HDMI_BASE_PIN=12


        # TFT
        TFT_CS_PIN=12
        TFT_RST_PIN=14
        TFT_LED_PIN=15
        TFT_DC_PIN=16
        TFT_DATA_PIN=18
        TFT_CLK_PIN=19
        TFT_INV=${TFT_INV}

        PICO_DEFAULT_LED_PIN=${W_LED_PIN}
    )
ELSEIF(PICO_PC2)
    # Olimex RP2350pc (RP2350B, Rev.A1 netlist). HDMI-ONLY: the 8-pin block
    # GPIO12-19 is the HSTX TMDS output with an IRREGULAR lane order
    # (D0=12/13, CK=14/15, D2=16/17, D1=18/19 — the clock pair sits in the
    # MIDDLE, so only the HSTX back-end can drive it; see hdmi.h/hdmi_word.h).
    # No VGA, no NES pad: GPIO5/9/20/21 are UEXT/SD-CS/CEC/HPD.
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        PORT_VERSION="${PORT_VERSION}" PORT_VERSION_LEN=${PORT_VERSION_LEN}
        CPU_MHZ=${CPU_MHZ}

        PICO_PC2=1

        # Keyboard = USB (the board's internal hub, 4x USB-A) — KBDUSB (the
        # default). NO PS/2 port on this board, but the Ps2Kbd object still needs
        # a base pair to compile: GPIO40/41 (GPIO40 is the schematic's
        # "Free_GPIO/ADC"; GPIO41 carries only the SD card-detect switch, which
        # nothing in this firmware reads — pull-ups there are harmless).
        KBD_CLOCK_PIN=40

        # Debug > UART console: TX-only on GP0 (UART0 = UEXT1's TX pin). Yields
        # to ZiFi when the NIC is on the same pair (BoardPins::PICO_PC2 pairs).
        DBG_UART_TX_PIN=0

        # Audio: PWM on the PWM5 slice — GP27 (R) / GP26 (L), netlist labels
        # PWM_AUDIO-R / PWM_AUDIO-L (the DEFAULT driver). The on-board ES8311
        # codec is also selectable (Audio > Driver = I2S): host-master PIO I2S,
        # codec in slave mode, NO MCLK pin — the ES8311 derives its clock from
        # SCLK/BCLK (GPOUT1 on GP23 kills DVI rendering, hw-verified by the port's
        # author 2026-11-19).
        I2S_DATA_PIO=31      # DSDIN (host -> codec data)
        I2S_BCK_PIO=30       # SCLK / BCLK
        I2S_LCK_PIO=29       # LRCK — BELOW BCLK: side-set base must be 29
        I2S_LRCK_BELOW_BCK=1 # selects the swapped-side-set PIO program
        PICO_PC2_I2S_64FS=1  # standard 64-BCLK frame: PIO 4 MHz -> BCLK 2 MHz,
                             # LRCK 31250 Hz; ES8311 REG02 = 0x10 (hw-confirmed
                             # by the port's author, v0.2+)

        # ES8311 control (netlist RM1 / codec power tree):
        CODEC_PWR_PIN=22     # 1 = codec LDO ON (R38 pulls it up at boot)
        AMP_SHDN_PIN=35      # 0 = PAM8003 amp ON (/AMP-SHDN# tied high by R83)
        AMP_VOL_PIN=34       # 1 = analog volume max; Hi-Z = VOL ~0.24 V ~ -75 dB
        CODEC_I2C_SDA=32     # I2C0, addr 0x18. Shared with the HDMI DDC FETs —
        CODEC_I2C_SCL=33     # open-drain I2C only, no push-pull
        CODEC_MCLK_PIN=255   # absent on purpose (GP23 = GPOUT1 breaks DVI)

        # No 595/AY shift-register chain wired on this board: 255 = absent
        # (PinSerialData_595.c skips a 255 pin exactly like a claimed one).
        CLK_AY_PIN1=255 # not in use
        LATCH_595_PIN=255
        CLK_595_PIN=255
        DATA_595_PIN=255
        CLK_AY_PIN2=255

        PWM_PIN0=27 # R (netlist PWM_AUDIO-R)
        PWM_PIN1=26 # L (netlist PWM_AUDIO-L)
        BEEPER_PIN=26 # not implemented

        # SDCARD: SPI1 on the microSD slot (netlist: CS=9/SCK=10/MOSI(CMD)=11,
        # MISO(DAT0)=24, CD#=41 — CD not read by this firmware).
        SDCARD_SPI_BUS=spi1
        SDCARD_PIN_SPI0_CS=9
        SDCARD_PIN_SPI0_SCK=10
        SDCARD_PIN_SPI0_MOSI=11
        SDCARD_PIN_SPI0_MISO=24

        #PSRAM: butter QMI on CS1/GPIO8 (BUTTER_PSRAM_PINS in cmake/board.cmake).
        # PIO-SPI PSRAM off — no pins, no PIO programs.
        PSRAM_SPINLOCK=255
        PSRAM_ASYNC=255

        PSRAM_PIN_CS=255
        PSRAM_PIN_SCK=255
        PSRAM_PIN_MOSI=255
        PSRAM_PIN_MISO=255

        # NO NES gamepad on this board: USE_NESPAD deliberately absent.
        # GPIO5/9/20/21 are UEXT/SD-CS/CEC/HPD — NESPAD must never drive them.

        # HDMI (and nominally VGA, unused): 8 pins from GPIO12.
        VGA_BASE_PIN=12
        HDMI_BASE_PIN=12

        DEFAULT_THROTTLING=0
        PICO_DEFAULT_LED_PIN=25
    )
ELSEIF(FRUIT_JAM)
    # Adafruit Fruit Jam (RP2350B, 16 MB flash, 8 MB APS6404 PSRAM on QMI CS1/GP47).
    # HDMI-only via HSTX on GPIO 12-19: CKN=12, CKP=13, D0N=14, D0P=15, D1N=16,
    # D1P=17, D2N=18, D2P=19 — matches hdmi.h's default (#else) layout directly.
    # Dual USB-A host ports behind an onboard 2-port hub wired to PIO-USB (GP1=D+,
    # GP2=D-, GP11=5V enable, PIO2). Default audio is HDMI Data Island audio; the
    # onboard TLV320DAC3100 I2S codec (3.5 mm jack) is selectable via Audio > Driver = I2S.
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        PORT_VERSION="${PORT_VERSION}" PORT_VERSION_LEN=${PORT_VERSION_LEN}
        CPU_MHZ=${CPU_MHZ}

        FRUIT_JAM=1

        # No PS/2 port on Fruit Jam; park the idle Ps2Kbd SM on free header pins D6/D7 (<32).
        KBD_CLOCK_PIN=6
        KBD_DATA_PIN=7

        # Debug > UART console: TX-only on GP44 (UART0 TX, free A4 header pin).
        DBG_UART_TX_PIN=44

        # Onboard 2-port USB host hub 5V power switch enable (active high).
        USB_HOST_5V_POWER_PIN=11

        # Onboard TLV320DAC3100 I2S DAC (selectable via Audio > Driver = I2S; HDMI remains default).
        # Standard PIO1 audio_i2s (LRCK above BCLK, 32-BCLK frame); codec PLL clocks from BCLK
        # so GP25 (I2S_MCLK) is not driven. v1 drives the 3.5 mm headphone jack (HPL/HPR) only.
        I2S_DATA_PIO=24      # I2S_DIN (host -> codec data)
        I2S_BCK_PIO=26       # I2S_BCLK
        I2S_LCK_PIO=27       # I2S_WS / LRCK (BCLK + 1 -> standard audio_i2s program)
        TLV320_I2C_SDA=20    # I2C0, addr 0x18
        TLV320_I2C_SCL=21
        TLV320_RST_PIN=22    # PERIPH_RESET (active low, shared with ESP32-C6)

        # Onboard ESP32-C6 WiFi coprocessor (Adafruit nina-fw / AirLift over hardware SPI1).
        # GP22 (PERIPH_RESET) is shared with TLV320DAC3100 and pulsed once early in main().
        AIRLIFT_SPI_PORT=spi1
        AIRLIFT_MISO_PIN=28
        AIRLIFT_SCK_PIN=30
        AIRLIFT_MOSI_PIN=31
        AIRLIFT_CS_PIN=46
        AIRLIFT_BUSY_PIN=3
        AIRLIFT_RST_PIN=22

        # No 595/AY shift-register chain wired on this board.
        CLK_AY_PIN1=255
        LATCH_595_PIN=255
        CLK_595_PIN=255
        DATA_595_PIN=255
        CLK_AY_PIN2=255

        # Unused fallback PWM pins parked on free header pins A2/A3.
        PWM_PIN0=42
        PWM_PIN1=43
        BEEPER_PIN=42

        # MIDI OUT: UART1 TX on the free header pin D8 (the GP4 fallback is button 2 here).
        MIDI_TX_PIN=8

        # microSD slot on hardware SPI0 (default SDCARD_SPI_BUS=spi0).
        SDCARD_PIN_SPI0_SCK=34
        SDCARD_PIN_SPI0_MOSI=35
        SDCARD_PIN_SPI0_MISO=36
        SDCARD_PIN_SPI0_CS=39

        # Butter QMI PSRAM on CS1/GPIO47 (BUTTER_PSRAM_PINS in cmake/board.cmake); PIO PSRAM off.
        PSRAM_SPINLOCK=255
        PSRAM_ASYNC=255
        PSRAM_PIN_CS=255
        PSRAM_PIN_SCK=255
        PSRAM_PIN_MOSI=255
        PSRAM_PIN_MISO=255

        # HDMI via HSTX on GPIO 12-19 (HDMI-only; VGA_BASE_PIN unused).
        VGA_BASE_PIN=12
        HDMI_BASE_PIN=12

        DEFAULT_THROTTLING=0
        PICO_DEFAULT_LED_PIN=255
    )
ELSEIF(PICO_PC)
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        PORT_VERSION="${PORT_VERSION}" PORT_VERSION_LEN=${PORT_VERSION_LEN}
        CPU_MHZ=${CPU_MHZ}

        PICO_PC=1

        # GP-5  UXT1-10
        # GP-8  UXT1-6
        # GP-9  UXT1-5
        # GP-21 UXT1-4
        # GP-20 UXT1-3

        # QWST1 3/4 - GP2/3

        # DBG1 1/2  (GP0=UART0_TX, GP1=UART0_RX) — the on-board Debug header.
        KBD_CLOCK_PIN=0
        KBD_DATA_PIN=1
        # Debug > UART console: TX on the DBG1 header (UART0). GP0 is the PS/2 clock,
        # so the keyboard moves to the FREE pair GP10/GP11 while the console is on.
        DBG_UART_TX_PIN=0
        DBG_UART_KBD_CLOCK_PIN=10

        LOAD_WAV_PIO=5 # UXT1-10

        CLK_AY_PIN1=21 # not in use
        LATCH_595_PIN=${W_HDR26}
        CLK_595_PIN=${W_HDR27}
        DATA_595_PIN=${W_HDR28}
        CLK_AY_PIN2=${W_AY_CLK2}

        I2S_DATA_PIO=${W_HDR26} # not implemented
        I2S_BCK_PIO=${W_HDR26}  # I2S_BCK_PIO == I2S_LCK_PIO == I2S_DATA_PIO - unsupported mark
        I2S_LCK_PIO=${W_HDR26}

        BEEPER_PIN=${W_HDR26} # not implemented
        PWM_PIN0=${W_HDR27} # R
        PWM_PIN1=${W_HDR28} # L
        MIDI_TX_PIN=${W_HDR26}

        # SDCARD
        SDCARD_PIN_SPI0_MISO=4
        SDCARD_PIN_SPI0_SCK=6
        SDCARD_PIN_SPI0_MOSI=7
        SDCARD_PIN_SPI0_CS=22

        #PSRAM             # not implemented
        PSRAM_SPINLOCK=255 # not implemented
        PSRAM_ASYNC=255    # not implemented

        PSRAM_PIN_CS=255   # not implemented
        PSRAM_PIN_SCK=255  # not implemented
        PSRAM_PIN_MOSI=255 # not implemented
        PSRAM_PIN_MISO=255 # not implemented

        # NES Gamepad
        USE_NESPAD
        NES_GPIO_CLK=5    # UXT1-10
        NES_GPIO_LAT=9    # UXT1-5
        NES_GPIO_DATA=20  # UXT1-3
        NES_GPIO_DATA2=21 # UXT1-4

        # VGA 8 pins starts from pin:
        VGA_BASE_PIN=12

        # HDMI 8 pins starts from pin:
        HDMI_BASE_PIN=12

        PICO_DEFAULT_LED_PIN=${W_LED_PIN}
    )
ELSEIF(PICO_DV)
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        PORT_VERSION="${PORT_VERSION}" PORT_VERSION_LEN=${PORT_VERSION_LEN}
        CPU_MHZ=${CPU_MHZ}

        PICO_DV=1

        # PS/2 keyboard (moved from GP0/1 → GP14/15; GP0/1 freed for ZiFi UART0)
        KBD_CLOCK_PIN=14
        KBD_DATA_PIN=15

        LOAD_WAV_PIO=20
        # Debug > UART console: TX-only on GP20 (UART1). The board header (pico2.h)
        # ALWAYS defines PICO_DEFAULT_UART=0 on GP0/GP1 — which is the ZiFi UART on
        # PICO_DV — so the console must never use uart_default/stdio_init_all.
        # GP20 is also the WAV loader input, which yields at boot while the console is on.
        DBG_UART_TX_PIN=20

        CLK_AY_PIN1=21 # not in use
        LATCH_595_PIN=${W_HDR26}
        CLK_595_PIN=${W_HDR27}
        DATA_595_PIN=${W_HDR28}
        CLK_AY_PIN2=${W_AY_CLK2}

        I2S_DATA_PIO=${W_HDR26} #
        I2S_BCK_PIO=${W_HDR27} #
        I2S_LCK_PIO=${W_HDR28}

        PWM_PIN0=${W_HDR26} # R
        PWM_PIN1=${W_HDR27} # L
        BEEPER_PIN=${W_HDR28} # not implemented
        MIDI_TX_PIN=20

        # SDCARD
        SDCARD_SPI_BUS=spi1
        SDCARD_PIN_SPI0_MISO=19
        SDCARD_PIN_SPI0_SCK=5
        SDCARD_PIN_SPI0_MOSI=18
        SDCARD_PIN_SPI0_CS=22

        # The PIO SPI driver, on the bare Pico DV — and the reason the radio's
        # block is pio0/pio2 and never this one. The module moves nothing here.
        SDCARD_PIO=pio1
        SDCARD_PIO_SM=0

        #PSRAM             # not implemented
        PSRAM_SPINLOCK=255 # not implemented
        PSRAM_ASYNC=255    # not implemented

        PSRAM_PIN_CS=255   # not implemented
        PSRAM_PIN_SCK=255  # not implemented
        PSRAM_PIN_MOSI=255 # not implemented
        PSRAM_PIN_MISO=255 # not implemented

        # NES Gamepad
        NES_GPIO_CLK=8    # UXT1-6
        NES_GPIO_LAT=9    # UXT1-5
        NES_GPIO_DATA=20  # UXT1-3
        NES_GPIO_DATA2=21 # UXT1-4

        # VGA 8 pins starts from pin:
        VGA_BASE_PIN=6

        # HDMI 8 pins starts from pin:
        HDMI_BASE_PIN=6

        PICO_DEFAULT_LED_PIN=${W_LED_PIN}
)
ELSEIF(ZERO2)
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        PORT_VERSION="${PORT_VERSION}" PORT_VERSION_LEN=${PORT_VERSION_LEN}
        CPU_MHZ=${CPU_MHZ}
        ZERO2=1

        # Debug > UART console: TX on GP20 (UART1), the pair 20/21 the owner's adapter
        # is wired to. GP21 is PCM5122_I2S_DATA, so while the console is on the DAC
        # board yields (init_sound falls back to the standard audio path); UART1 is
        # also the default ZiFi pair's (24/25) and MIDI's (GP22) instance — the console
        # steps aside for ZiFi (dbgUartBlockedByZifi), UART MIDI steps aside for the
        # console (Midi::init).
        DBG_UART_TX_PIN=20
        DBG_UART_RX_PIN=21

        # PS/2 keyboard. GP2/3 is the default pair and is shared with the PCM5122
        # DAC board's control I2C — when that board is detected at boot (or picked
        # in Audio > Driver) the keyboard is moved to the ALT pair at runtime; see
        # board_kbd_set_alt_pins() in main.cpp.
        KBD_CLOCK_PIN=2
        KBD_DATA_PIN=3
        KBD_ALT_CLOCK_PIN=14
        KBD_ALT_DATA_PIN=15

        LOAD_WAV_PIO=17

        # PCM5122 Audio Board (I2S)
       PCM5122_I2S_DATA=21
       PCM5122_I2S_BCK=18
       PCM5122_I2S_LCK=19
        # PCM5122 Audio Board (I2C control)
       PCM5122_I2C_SDA=2
       PCM5122_I2C_SCL=3

        CLK_AY_PIN1=8 # not in use
        LATCH_595_PIN=10
        CLK_595_PIN=11
        DATA_595_PIN=12
        CLK_AY_PIN2=7

        I2S_DATA_PIO=10 # DIN
        I2S_BCK_PIO=11 # BCK
        I2S_LCK_PIO=12 # LRCK

        PWM_PIN0=10
        PWM_PIN1=11
        BEEPER_PIN=12
        MIDI_TX_PIN=22

        # SDCARD
        SDCARD_SPI_BUS=spi1
        SDCARD_PIN_SPI0_SCK=30
        SDCARD_PIN_SPI0_MOSI=31
        SDCARD_PIN_SPI0_MISO=40
        SDCARD_PIN_SPI0_CS=43

        #PSRAM             # not implemented
        PSRAM_SPINLOCK=255 # not implemented
        PSRAM_ASYNC=255    # not implemented

        PSRAM_PIN_CS=255   # not implemented
        PSRAM_PIN_SCK=255  # not implemented
        PSRAM_PIN_MOSI=255 # not implemented
        PSRAM_PIN_MISO=255 # not implemented

        # NES Gamepad
        USE_NESPAD
        NES_GPIO_CLK=4
        NES_GPIO_LAT=5
        NES_GPIO_DATA=7
        NES_GPIO_DATA2=8

        # VGA 8 pins starts from pin:
        VGA_BASE_PIN=32

        # HDMI 8 pins starts from pin:
        HDMI_BASE_PIN=32

        PICO_DEFAULT_LED_PIN=255
    )
ELSE()
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        PORT_VERSION="${PORT_VERSION}" PORT_VERSION_LEN=${PORT_VERSION_LEN}
        CPU_MHZ=${CPU_MHZ}

        KBD_CLOCK_PIN=0
        KBD_DATA_PIN=1
        # Debug > UART console: TX-only on GP0 (UART0, the J6 Debug header). GP0 is the
        # PS/2 clock, so the keyboard moves to GP16/GP17 while the console is on — which
        # is NES_GPIO_DATA, so the NESPAD yields at boot (see nespad_begin in main.cpp).
        DBG_UART_TX_PIN=0
        DBG_UART_KBD_CLOCK_PIN=16

        LOAD_WAV_PIO=22

        # Audio: GP26/27/28 on a Pi Pico 2, GPIO40/41/42 on the RP2350B-Plus-W —
        # same three header positions, different GPIO numbers (see W_HDR* above).
        I2S_DATA_PIO=${W_HDR26} #
        I2S_BCK_PIO=${W_HDR27} #
        I2S_LCK_PIO=${W_HDR28}

        CLK_AY_PIN1=21 # not in use
        LATCH_595_PIN=${W_HDR26}
        CLK_595_PIN=${W_HDR27}
        DATA_595_PIN=${W_HDR28}
        CLK_AY_PIN2=${W_AY_CLK2}

        PWM_PIN0=${W_HDR26} #
        PWM_PIN1=${W_HDR27} #
        BEEPER_PIN=${W_HDR28}
        MIDI_TX_PIN=22

        # SDCARD
        SDCARD_PIN_SPI0_CS=5
        SDCARD_PIN_SPI0_SCK=2
        SDCARD_PIN_SPI0_MOSI=3
        SDCARD_PIN_SPI0_MISO=4

        # PSRAM_MUTEX=1
        # The carrier's PIO SPI PSRAM on GP18-21 — present on MURM, dropped on
        # MURM_WS to keep pio0 inside 32 instructions (see M1_PSRAM_DEFS above).
        # PSRAM_MAX_SCK_MHZ, when it is set: at 126 MHz (default) sys_clk=378 gives
        # clkdiv=1.5 — a fractional divider that makes SCK jitter and corrupts this
        # board's APS6404 8 MB chip (~930 KB/1 MB bad at boot, size probe flaps
        # 8M↔1M). 94 MHz targets clkdiv=2.0 at 378 MHz (round(378/188)=2 →
        # SCK=94.5 MHz, still an integer divider with a clean waveform — same reason
        # 63 MHz / clkdiv=3.0 was safe, one step faster: +50% bandwidth).
        # init_psram() runs an at-speed write/verify memtest and drops the target
        # back to PSRAM_FALLBACK_SCK_MHZ (63) if this chip fails at 94.5 MHz;
        # psram_update_clkdiv() keeps the chosen target after CPU overclock too.
        ${M1_PSRAM_DEFS}

        # NES Gamepad — yields at RUNTIME while the UART console is on (KBD moves to
        # GP16/GP17, which is NES_GPIO_DATA); see the nespad_begin() guard in main.cpp.
        USE_NESPAD
        NES_GPIO_CLK=14
        NES_GPIO_DATA=16
        NES_GPIO_LAT=15

        # VGA 8 pins starts from pin:
        VGA_BASE_PIN=6

        # HDMI 8 pins starts from pin:
        HDMI_BASE_PIN=6

        # TFT
        TFT_CS_PIN=6
        TFT_RST_PIN=8
        TFT_LED_PIN=9
        TFT_DC_PIN=10
        TFT_DATA_PIN=12
        TFT_CLK_PIN=13
        TFT_INV=${TFT_INV}

        PICO_DEFAULT_LED_PIN=${W_LED_PIN}
    )
ENDIF()
