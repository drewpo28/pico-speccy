/*
ESPectrum, a Sinclair ZX Spectrum emulator for Espressif ESP32 SoC

Copyright (c) 2023, 2024 Víctor Iborra [Eremus] and 2023 David Crespo
[dcrespo3d] https://github.com/EremusOne/ZX-ESPectrum-IDF

Based on ZX-ESPectrum-Wiimote
Copyright (c) 2020, 2022 David Crespo [dcrespo3d]
https://github.com/dcrespo3d/ZX-ESPectrum-Wiimote

Based on previous work by Ramón Martinez and Jorge Fuertes
https://github.com/rampa069/ZX-ESPectrum

Original project by Pete Todd
https://github.com/retrogubbins/paseVGA

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <https://www.gnu.org/licenses/>.

To Contact the dev team you can write to zxespectrum@gmail.com or
visit https://zxespectrum.speccy.org/contacto
*/

#include "speccy/machines/Profi/Profi.h"
#include "drivers/board/BoardDesc.h"
#include "speccy/machines/Quorum.h"
#include "speccy/machines/Hobbit.h"
#include "speccy/machines/Sam/Sam.h"
#include "speccy/machines/Enterprise/Ep.h"
#include "speccy/machines/Lynx/Lynx.h"
#include "speccy/machines/Lynx/LynxTape.h"
#include "speccy/machines/Lynx/LynxFdc.h"
#include "speccy/machines/Sam/SamClock.h"
#include "speccy/machines/Sam/SamFdc.h"
#include "speccy/machines/Enterprise/EpFdc.h"
#include "app/DramPattern.h"
#include "speccy/core/Pss.h"
#include "app/PerfFdc.h"
#include <hardware/watchdog.h>
#include <stdio.h>
#include <string>

#include "speccy/devices/sound/AySound.h"
#include "speccy/devices/sound/SAASound.h"
#include "speccy/devices/sound/OpnFm.h"
#include "speccy/devices/sound/OplFm.h"
#include "speccy/devices/sound/OpllFm.h"
#include "speccy/devices/sound/MoonPcm.h"
#include "speccy/devices/sound/MoonRom.h"
#include "speccy/devices/sound/MoonSplit.h"
#include "speccy/devices/sound/PiMusica.h"
#include "speccy/devices/sound/SnSound.h"
#include "hardware/clocks.h"
#include "Subsystem.h"
#include "FlashRoms.h"
#include "speccy/z80/CPU.h"
#include "Config.h"
#include "app/input/PadBits.h"
#include "speccy/machines/TsConf/ZxEvoAvr.h"
#include "ESPectrum.h"
#include "MachineSwitch.h"
#include "WarmBoot.h"
#include "NxFrameProf.h"
#include "LastRun.h"
#include "fs/FileUtils.h"
#include "fs/SdVolumes.h"
#include "drivers/usbhost/UsbMsc.h"
#include "drivers/sdcard/sdcard.h"
#include "speccy/core/MemESP.h"
#include "Buffer.h"
#include "fatfs/ff.h"          // ff_lfn_to_cold
#include "TryAlloc.h"
#include "ui/LEDIndicators.h"
#include "ui/OSDMain.h"
#include "ui/OSDNewMenu.h"
#include "ui/UiDialog.h"
#include "ui/UiGfx.h"
#include "ui/UiJoy.h"           // nm::joySetupShow (Joystick > Setup mode)
#include "speccy/machines/Alf.h"
#include "speccy/machines/If2.h"
#include "speccy/machines/Atm.h"
#include "speccy/core/Ports.h"
#include "speccy/core/Snapshot.h"
#include "speccy/machines/Next/NexLaunch.h"
#include "speccy/machines/Element/Element.h"
#include "speccy/machines/Element/ElmSdma.h"
#include "speccy/machines/Element/ElmSid.h"
#include "speccy/devices/tape/Tape.h"
#include "speccy/machines/Element/ElmHgfx.h"
#include "speccy/video/Video.h"
#if HDMI_LIVE_AUDIO_DIAG && defined(VGA_HDMI)
#include "drivers/hdmi/hdmi.h"
extern "C" volatile uint32_t hdmi_au_late_write_ct;
#endif
#include "speccy/z80/z80.h"
#include "messages.h"
#include "drivers/sound/pwm_audio.h"
#include "speccy/devices/disk/wd1793.h"

#include "drivers/psram/psram_spi.h"

#ifdef KBDUSB
#include "drivers/ps2kbd/ps2kbd_mrmltr.h"
#else
#include "drivers/ps2/ps2.h"
#endif

#include "drivers/sound/PinSerialData_595.h"
#include "Debug.h"
#include "speccy/devices/storage/DivMMC.h"
#include "speccy/devices/storage/IDE.h"
#include "speccy/devices/disk/MB02.h"
#include "speccy/devices/disk/PlusD.h"
#include "speccy/devices/disk/Opus.h"
#include "speccy/devices/disk/If1.h"
#include "speccy/devices/Multiface.h"
#include "speccy/machines/Plus3/Plus3Fdc.h"
#include "speccy/devices/sound/Midi.h"
#include "speccy/devices/sound/MidiSynth.h"
#include "speccy/devices/zifi/ZiFi.h"
#include "net/ZiFiAT.h"
#include "net/WifiNet.h"
#include "net/BtHost.h"
#include "drivers/board/BoardPins.h"
#include "speccy/devices/storage/RTC.h"
#include "speccy/devices/storage/Nvram24.h"
#include "speccy/devices/Z80DMA.h"
#include "speccy/devices/gs/GS.h"
#include "speccy/machines/TsConf/Ft812.h"
#include "speccy/roms/48k/romSinclair48K.h"   // the ZX character set: the FT812 ROM fonts are scaled from it
#include "speccy/machines/TsConf/TsConf.h"
#include "speccy/machines/Timex.h"
#include "speccy/machines/EvoBase.h"
#include "speccy/machines/Next/NextReg.h"
#include "speccy/machines/Next/NextVideo.h"
#include "speccy/machines/Next/NextPorts.h"
#include "speccy/core/roms.h"      // gb_rom_tbblue_loader (Next TBBLUE boot chain)
#include "CodeOverlay.h"
#include "app/input/InputLogic.h"
#include "app/input/InputPhys.h"
#include "speccy/devices/gs/NgsSd.h"
#include "speccy/devices/gs/NgsMp3.h"
#include "speccy/core/Rzx.h"
#include "speccy/machines/Spec256/Spec256.h"

// +3 disk auto-start (plus3AutoBoot*, below ESPectrum::reset). Guest frames.
#define P3BOOT_DELAY_FRAMES  150
#define P3BOOT_HOLD_FRAMES   4
// watchdog scratch[1]: [0] is free too; [2] = MIDI reflash, [3] = uptime, 4..7 SDK.
#define P3BOOT_SCRATCH  1
#define P3BOOT_TAG      0x50334254u   // 'P3BT'

using namespace std;

extern size_t getFreeHeap(void);
extern "C" size_t getLargestAllocatable(void);  // defined in OSDMain.cpp

extern "C" void hdmi_set_profi_ds80_mode(bool active, const uint32_t *palette16, const uint8_t *pair_lut);
extern "C" volatile bool profi_ds80_active;
#ifdef KBDUSB
// C-linkage query from hid_app.cpp; declared at file scope because a linkage
// specification ("C") is not permitted at block scope. ALL platforms — the
// factory-reset probe uses it on KBDUSB builds too.
extern "C" bool usb_keyboard_mounted(void);
// GET_REPORT snapshot of the boot keyboard for the same probe: 0 pending, 1 out
// filled, -1 the device refused (hid_app.cpp).
extern "C" int usb_kbd_boot_snapshot(uint8_t out[8]);
#endif
// watchdog scratch[0] (free, see P3BOOT_SCRATCH): "the factory reset just wiped the
// settings". The boot it reboots into skips the probe, so a key still held across
// the reboot does not wipe and reboot again in a loop.
#define FRESET_SCRATCH  0
#define FRESET_TAG      0x46525354u   // 'FRST'

//=======================================================================================
// KEYBOARD
//=======================================================================================
fabgl::PS2Controller ESPectrum::PS2Controller;

bool g_ui_text_entry = false;   // see ESPectrum.h

volatile uint8_t g_joySrc = JSRC_NONE;

// The old push helpers, for the few callers that are not an input device (the
// consumer-page volume keys): a synthetic held key (InputLogic::synth). Keyboards and
// pads go through InputPhys (app/input).
void joyPushData(fabgl::VirtualKey virtualKey, bool down) {
  InputLogic::synth(virtualKey, down);
}

// Last pwm_audio_write() duration — [NEG2] attribution (it can block waiting
// for DMA-ring space, which shows up as el−cpu time).
volatile uint32_t g_aud_write_us = 0;
volatile uint32_t g_kbd_us = 0;        // processKeyboard() per frame ([NEG2])
volatile uint32_t g_mix_us = 0;        // audio synth+mix block per frame ([NEG2])
namespace NextNeg { void frame(int32_t idle, uint32_t el, uint32_t aud, uint32_t mix, uint32_t kbd); }   // machines/Next/NextNeg.cpp
volatile uint32_t g_aud_flat_frames = 0; // frames whose mixed L buffer was one constant (silence/DC) — [PERF] aud:

// Software typematic (repeat_handler below). PC standard: 250..1000 ms delay
// (Interface > Key repeat delay, default 500), then ~30 characters/s (the
// Windows/PS-2 "fastest" default the OSes set at boot).
#define KBD_REP_DELAY_US  ((Config::kbd_rep_delay + 1u) * 250000u)
#define KBD_REP_PERIOD_US  33333u
volatile static uint32_t tickKbdRep = 0;   // time_us_32() of the next repeat
volatile static fabgl::VirtualKey last_key_pressed = fabgl::VirtualKey::VK_NONE;

fabgl::VirtualKey get_last_key_pressed(void) { return last_key_pressed; }

void close_all(void) {
#ifdef BUTTER_PSRAM
  if (butter_psram_size()) {
    memset((void *)PSRAM_DATA, 0, butter_psram_size());
  }
  if (butter_psram_size()) {
    gpio_init(psram_pin);
    gpio_set_dir(psram_pin, GPIO_OUT);
    gpio_put(psram_pin, true);
  }
#endif
}

void kbdPushData(fabgl::VirtualKey virtualKey, bool down) {
  InputLogic::synth(virtualKey, down);
  kbdTypematic(virtualKey, down);
}

// The key that auto-repeats (InputLogic: a held keyboard key, a pad's extra button).
// The newest key pressed is the one that repeats (PC typematic); any release stops it.
// The VK_MENU_* twins are not keys of their own: repeat_handler derives them.
void kbdTypematic(fabgl::VirtualKey virtualKey, bool down) {
  if (down) {
    if (last_key_pressed != virtualKey &&
        !(virtualKey >= fabgl::VirtualKey::VK_MENU_UP &&
          virtualKey <= fabgl::VirtualKey::VK_MENU_BS)) {
      last_key_pressed = virtualKey;
      tickKbdRep = time_us_32() + KBD_REP_DELAY_US;
    }
  } else {
    last_key_pressed = fabgl::VirtualKey::VK_NONE;
    tickKbdRep = 0;
  }
}

// Software typematic, polled from repeat_me_for_input() on every input pump (not
// from its 150 ms housekeeping tick: that quantised the delay to 600-750 ms and the
// rate to 6.7/s). Before 2026-11-04 it was slower still for Up/Down: the repeat
// went through kbdPushData(VK_MENU_UP), which made the twin the "last key" and
// re-armed the 500 ms delay, so the 2nd step came only after ~1.3 s.
void repeat_handler(void) {
  const fabgl::VirtualKey v = last_key_pressed;
  if (v == fabgl::VirtualKey::VK_NONE) return;
  // Never auto-repeat the OSD hotkeys. Auto-repeat is for cursor/character keys; on
  // F1..F12 it turns ONE lost key-up into an endless re-trigger, because
  // last_key_pressed is only cleared by a key-up. A USB keyboard behind a hub that
  // drops its release report made F1 reopen the menu forever (hw 2026-07-31: one
  // runInternal per tick until reset).
  if (v >= fabgl::VirtualKey::VK_F1 && v <= fabgl::VirtualKey::VK_F12) return;
  const uint32_t now = time_us_32();
  if ((int32_t)(now - tickKbdRep) < 0) return;
  // Next step one period after the due time, but never a burst to catch up after
  // a stall (a slow redraw, an SD access): re-anchor on now instead.
  uint32_t next = tickKbdRep + KBD_REP_PERIOD_US;
  if ((int32_t)(now - next) >= 0) next = now + KBD_REP_PERIOD_US;
  tickKbdRep = next;
  fabgl::Keyboard *kbd = ESPectrum::PS2Controller.keyboard();
  if (!kbd) return;
  // The previous repeat is still unread: skip this one rather than queue it, so a
  // consumer slower than the rate stops the moment the key is let go instead of
  // replaying the backlog (what PC typematic + an OS input queue also avoid).
  if (kbd->virtualKeyPending()) return;
  // The twin goes first, as the keyboard rule queues it on a real press (UiGame
  // collapses the pair). Injected directly, not via kbdPushData: a repeat must not
  // change last_key_pressed / the deadline, nor re-run the press-edge hotkeys
  // (Ctrl+J would toggle the cursor joystick 30 times a second).
  // Events only: the key is held already (InputLogic), a repeat changes no state.
  if (v == fabgl::VirtualKey::VK_UP)
    InputLogic::synthEvent(fabgl::VirtualKey::VK_MENU_UP, true);
  else if (v == fabgl::VirtualKey::VK_DOWN)
    InputLogic::synthEvent(fabgl::VirtualKey::VK_MENU_DOWN, true);
  InputLogic::synthEvent(v, true);
}

//=======================================================================================
// AUDIO
//=======================================================================================
uint8_t ESPectrum::audioBuffer_L[ESP_AUDIO_SAMPLES_PENTAGON] = {0};
uint8_t ESPectrum::audioBuffer_R[ESP_AUDIO_SAMPLES_PENTAGON] = {0};
uint8_t ESPectrum::overSamplebuf[ESP_AUDIO_SAMPLES_PENTAGON] = {0};
signed char ESPectrum::aud_volume = ESP_VOLUME_DEFAULT;
bool ESPectrum::vol_changed = false;
// signed char ESPectrum::aud_volume = ESP_VOLUME_MAX; // For .tap player test

uint32_t ESPectrum::audbufcnt = 0;
uint32_t ESPectrum::audbufcntover = 0;
uint32_t ESPectrum::faudbufcnt = 0;
uint32_t ESPectrum::audbufcntAY = 0;
uint32_t ESPectrum::faudbufcntAY = 0;
uint32_t ESPectrum::audbufcntCovox = 0;
uint32_t ESPectrum::faudbufcntCovox = 0;

int16_t* ESPectrum::audioBufferFM = nullptr;
int16_t* ESPectrum::audioBufferOPL_L = nullptr;
int16_t* ESPectrum::audioBufferOPL_R = nullptr;
uint32_t ESPectrum::audbufcntOPL = 0;
uint32_t ESPectrum::faudbufcntOPL = 0;
uint32_t* ESPectrum::oplWriteQueue = nullptr;
uint16_t  ESPectrum::oplQHead = 0;
uint16_t  ESPectrum::oplQTail = 0;
int16_t* ESPectrum::audioBufferOPLL = nullptr;
uint32_t ESPectrum::audbufcntOPLL = 0;
uint32_t ESPectrum::faudbufcntOPLL = 0;
uint32_t* ESPectrum::opllWriteQueue = nullptr;
uint16_t  ESPectrum::opllQHead = 0;
uint16_t  ESPectrum::opllQTail = 0;
uint32_t ESPectrum::audbufcntSN = 0;
uint32_t ESPectrum::faudbufcntSN = 0;
uint32_t ESPectrum::audbufcntCMS = 0;
uint32_t ESPectrum::faudbufcntCMS = 0;
uint32_t ESPectrum::audbufcntPIT = 0;
uint32_t ESPectrum::faudbufcntPIT = 0;
uint32_t ESPectrum::audbufcntSAA = 0;
uint32_t ESPectrum::faudbufcntSAA = 0;
bool ESPectrum::SAA_emu = false;

ESPectrum::FDDSound ESPectrum::fddSound = {{}, 0xACE1, 0, false, 0, 12};
const uint8_t ESPectrum::fdd_click_decay[12] = {48,36,27,20,15,11,8,6,4,3,2,1};
int ESPectrum::lastaudioBit = 0;
int ESPectrum::lastCovoxVal = 0;
int ESPectrum::lastCovoxValR = 0;
int ESPectrum::faudioBit = 0;
int ESPectrum::samplesPerFrame;
bool ESPectrum::AY_emu = false;
int ESPectrum::Audio_freq = 44000;
unsigned char ESPectrum::audioSampleDivider;
unsigned char ESPectrum::audioAYDivider;
unsigned char ESPectrum::audioCOVOXDivider;
unsigned char ESPectrum::audioOverSampleDivider;
/// QueueHandle_t audioTaskQueue;
/// TaskHandle_t ESPectrum::audioTaskHandle;
uint8_t *param;

//=======================================================================================
// TAPE OSD
//=======================================================================================

int ESPectrum::TapeNameScroller = 0;

//=======================================================================================
// BETADISK
//=======================================================================================

bool ESPectrum::trdos = false;
rvmWD1793 ESPectrum::fdd;
rvmWD1793 ESPectrum::mb02_fdd;

/// @brief  Mouse support
int32_t ESPectrum::mouseX = 0;
int32_t ESPectrum::mouseY = 0;
bool ESPectrum::mouseButtonL = 0;
bool ESPectrum::mouseButtonR = 0;
bool ESPectrum::mouseButtonM = 0;
// Powers up at 0x0F so an untouched wheel mouse answers #FADF with exactly the
// 0xFF a two-button Kempston mouse idles at — the value classic software tests
// for (see Ports::input). The counter is free-running and every driver reads
// deltas, so its start value is ours to choose.
uint8_t ESPectrum::mouseWheel = 0x0F;
bool ESPectrum::mouseSeen = false;
int32_t ESPectrum::mouseDX = 0;
int32_t ESPectrum::mouseDY = 0;

bool ESPectrum::maxSpeed = false;

//=======================================================================================
// ARDUINO FUNCTIONS
//=======================================================================================
/**
#ifndef ESP32_SDL2_WRAPPER
#define NOP() asm volatile ("nop")
#else
#define NOP() {for(int i=0;i<1000;i++){}}
#endif

IRAM_ATTR unsigned long millis()
{
    return (unsigned long) (esp_timer_get_time() / 1000ULL);
}

IRAM_ATTR void delayMicroseconds(int64_t us)
{
    int64_t m = esp_timer_get_time();
    if(us){
        int64_t e = (m + us);
        if(m > e){ //overflow
            while(esp_timer_get_time() > e){
                NOP();
            }
        }
        while(esp_timer_get_time() < e){
            NOP();
        }
    }
}
*/
//=======================================================================================
// TIMING / SYNC
//=======================================================================================

double ESPectrum::totalseconds = 0;
double ESPectrum::totalsecondsnodelay = 0;
int64_t ESPectrum::target;
int ESPectrum::sync_cnt = 0;
volatile bool ESPectrum::v_sync = false;
extern "C" volatile bool g_ts_c1_live;   // Video.cpp: TS-Conf core1 line queue live (guards the overlay call)
int64_t ESPectrum::ts_start;
extern "C" { volatile uint32_t g_frame_ovh_us = 0; }   // last frame's time outside CPU::loop (us)
int64_t ESPectrum::elapsed;
int64_t ESPectrum::idle;
// F8 "IDL": the frame's own slack, target - elapsed, taken before anything spends it.
// ESPectrum::idle goes on shrinking after that point on some paths only - the Next's
// core0 row help (c0Help) and the overrun payback run there with V-Sync OFF but inside
// the V-Sync wait with it ON, and the deferred disk I/O - so the old figure read ~5 ms
// lower without V-Sync for the same work (ANP2 on the Next: 12 000 vs 17 000, owner
// 2026-12-01). One sampling point, the same for every machine and both modes.
// The box is redrawn every 10 frames and showed the last frame alone. A program with a
// two-frame cycle (WOWDEMO: unpack a picture, then wait; 4 and 14 ms of slack) then read
// as a steady 4000 or a steady 14000 depending on which half the redraw fell on - "starts
// at random with IDL 14000 or 4000" (owner 2026-12-18), same load both times. Shown now:
// the mean of the frames since the last redraw. The late frames are the [NEG2] lines' job.
static int32_t s_idleShown, s_idleSum;
static uint8_t s_idleN;
static __attribute__((noinline)) int idleShownTake() {
    if (s_idleN) { s_idleShown = s_idleSum / s_idleN; s_idleSum = 0; s_idleN = 0; }
    return s_idleShown;
}
uint8_t ESPectrum::multiplicator = 0;
uint8_t ESPectrum::multUser = 0;
uint32_t ESPectrum::lastBeeperTstates = 0;
uint32_t ESPectrum::accumulatorFP = 0;
uint32_t ESPectrum::tstatesPerSampleFP = 0;
uint32_t ESPectrum::beeperSampleAccum = 0;
uint32_t ESPectrum::beeperTstatesInSample = 0;

// Reciprocal LUT: recip[n] = (uint16_t)((1<<16)/n) for fast division in BeeperGetSample
static const uint16_t beeper_recip[256] = {
        0,    0,32768,21845,16384,13107,10922, 9362, 8192, 7281, 6553, 5957, 5461, 5041, 4681, 4369,
     4096, 3855, 3640, 3449, 3276, 3120, 2978, 2849, 2730, 2621, 2520, 2427, 2340, 2259, 2184, 2114,
     2048, 1985, 1927, 1872, 1820, 1771, 1724, 1680, 1638, 1598, 1560, 1524, 1489, 1456, 1424, 1394,
     1365, 1337, 1310, 1285, 1260, 1236, 1213, 1191, 1170, 1149, 1129, 1110, 1092, 1074, 1057, 1040,
     1024, 1008,  992,  978,  963,  949,  936,  923,  910,  897,  885,  873,  862,  851,  840,  829,
      819,  809,  799,  789,  780,  771,  762,  753,  744,  736,  728,  720,  712,  704,  697,  689,
      682,  675,  668,  661,  655,  648,  642,  636,  630,  624,  618,  612,  606,  601,  595,  590,
      585,  579,  574,  569,  564,  560,  555,  550,  546,  541,  537,  532,  528,  524,  520,  516,
      512,  508,  504,  500,  496,  492,  489,  485,  481,  478,  474,  471,  468,  464,  461,  458,
      455,  451,  448,  445,  442,  439,  436,  434,  431,  428,  425,  422,  420,  417,  414,  412,
      409,  407,  404,  402,  399,  397,  394,  392,  390,  387,  385,  383,  381,  378,  376,  374,
      372,  370,  368,  366,  364,  362,  360,  358,  356,  354,  352,  350,  348,  346,  344,  343,
      341,  339,  337,  336,  334,  332,  330,  329,  327,  326,  324,  322,  321,  319,  318,  316,
      315,  313,  312,  310,  309,  307,  306,  304,  303,  302,  300,  299,  297,  296,  295,  293,
      292,  291,  289,  288,  287,  286,  284,  283,  282,  281,  280,  278,  277,  276,  275,  274,
      273,  271,  270,  269,  268,  267,  266,  265,  264,  263,  262,  261,  260,  259,  258,  257
};

//=======================================================================================
// LOGGING / TESTING
//=======================================================================================

int ESPectrum::ESPtestvar = 0;
int ESPectrum::ESPtestvar1 = 0;
int ESPectrum::ESPtestvar2 = 0;

/**
void showMemInfo(const char* caption = "ZX-ESPectrum-IDF") {

#ifndef ESP32_SDL2_WRAPPER

multi_heap_info_t info;

heap_caps_get_info(&info, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); // internal
RAM, memory capable to store data or to create new task
printf("=========================================================================\n");
printf(" %s - Mem info:\n",caption);
printf("-------------------------------------------------------------------------\n");
printf("Total currently free in all non-continues blocks: %d\n",
info.total_free_bytes); printf("Minimum free ever: %d\n",
info.minimum_free_bytes); printf("Largest continues block to allocate big array:
%d\n", info.largest_free_block); printf("Heap caps get free size
(MALLOC_CAP_8BIT): %d\n", heap_caps_get_free_size(MALLOC_CAP_8BIT));
printf("Heap caps get free size (MALLOC_CAP_32BIT): %d\n",
heap_caps_get_free_size(MALLOC_CAP_32BIT)); printf("Heap caps get free size
(MALLOC_CAP_INTERNAL): %d\n", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
printf("=========================================================================\n\n");

// heap_caps_print_heap_info(MALLOC_CAP_INTERNAL);

//
printf("=========================================================================\n");
// heap_caps_print_heap_info(MALLOC_CAP_8BIT);

//
printf("=========================================================================\n");
// heap_caps_print_heap_info(MALLOC_CAP_32BIT);

//
printf("=========================================================================\n");
// heap_caps_print_heap_info(MALLOC_CAP_DEFAULT);

//
printf("=========================================================================\n");
// heap_caps_print_heap_info(MALLOC_CAP_DMA);

//
printf("=========================================================================\n");
// heap_caps_print_heap_info(MALLOC_CAP_EXEC);

//
printf("=========================================================================\n");
// heap_caps_print_heap_info(MALLOC_CAP_IRAM_8BIT);

//
printf("=========================================================================\n");
// heap_caps_dump_all();

//
printf("=========================================================================\n");

// UBaseType_t wm;
// wm = uxTaskGetStackHighWaterMark(audioTaskHandle);
// printf("Audio Task Stack HWM: %u\n", wm);
// // wm = uxTaskGetStackHighWaterMark(loopTaskHandle);
// // printf("Loop Task Stack HWM: %u\n", wm);
// wm = uxTaskGetStackHighWaterMark(VIDEO::videoTaskHandle);
// printf("Video Task Stack HWM: %u\n", wm);

#endif

}
*/
//=======================================================================================
// BOOT KEYBOARD
//=======================================================================================
void ESPectrum::bootKeyboard() {
  /***
      auto Kbd = PS2Controller.keyboard();
      fabgl::VirtualKeyItem NextKey;
      int i = 0;
      string s = "00";

      // printf("Boot kbd!\n");

      for (; i < 200; i++) {

          if (ZXKeyb::Exists) {

              // Process physical keyboard
              ZXKeyb::process();

              // Detect and process physical kbd menu key combinations
              if (!bitRead(ZXKeyb::ZXcols[3], 0)) { // 1
                  s[0]='1';
              } else
              if (!bitRead(ZXKeyb::ZXcols[3], 1)) { // 2
                  s[0]='2';
              } else
              if (!bitRead(ZXKeyb::ZXcols[3], 2)) { // 3
                  s[0]='3';
              }

              if (!bitRead(ZXKeyb::ZXcols[2], 0)) { // Q
                  s[1]='Q';
              } else
              if (!bitRead(ZXKeyb::ZXcols[2], 1)) { // W
                  s[1]='W';
              }

          }

          while (Kbd->virtualKeyAvailable()) {

              bool r = Kbd->getNextVirtualKey(&NextKey);

              if (r && NextKey.down) {

                  // Check keyboard status
                  switch (NextKey.vk) {
                      case fabgl::VK_1:
                          s[0] = '1';
                          break;
                      case fabgl::VK_2:
                          s[0] = '2';
                          break;
                      case fabgl::VK_3:
                          s[0] = '3';
                          break;
                      case fabgl::VK_Q:
                      case fabgl::VK_q:
                          s[1] = 'Q';
                          break;
                      case fabgl::VK_W:
                      case fabgl::VK_w:
                          s[1] = 'W';
                          break;
                  }

              }

          }

          if (s.find('0') == std::string::npos) break;

          delayMicroseconds(1000);

      }

      // printf("Boot kbd end!\n");

      if (i < 200) {
  ///        Config::videomode = (s[0] == '1') ? 0 : (s[0] == '2') ? 1 : 2;
          Config::ram_file="none";
          Config::save();
          // printf("%s\n", s.c_str());
      }
  */
}

//=======================================================================================
// SETUP
//=======================================================================================
extern int ram_pages, butter_pages, psram_pages, swap_pages;

// `butterOnly`: the page is placed in butter PSRAM whatever the heap holds — for a
// ZX page 0-7 whose SRAM was handed to the framebuffer (donateZxPagesToFb below),
// where the heap branch would silently buy it a NEW 16 KB of SRAM and undo the
// trade. Such a page is also LOCKED (never in the LRU pool): a pooled butter page
// can be picked as the victim for a swap page's materialize (Murmuzavr past the
// chip), and the eviction write-back of a butter page goes to its page_idx offset,
// not its butter_idx one — a latent hazard for pages 8+ that pages 0-7 must not join.
static void assign_ram(int i, bool butterOnly = false) {
  // Not the raw chip size: Buffer::pageBudget* holds back what GS, DivMMC and the
  // Buffer arena need above the pages. Without that a large Murmuzavr page count ate
  // the whole chip and everything that belongs in PSRAM landed on the heap instead
  // (see the note in Buffer.h). Pages past the budget go to SD swap.
  static size_t butter_remains = Buffer::pageBudgetButter();
  static size_t spi_budget     = Buffer::pageBudgetSpi();
  static size_t butter_idx = 0;
  // A butter (XIP) page is a plain pointer; the only thing the LRU pool
  // (`mem_desc_t::pages`, one 16 B heap node per unlocked page) ever does with a
  // POINTER page is hand its SRAM to a NON-pointer page being banked in
  // (`_sync`, SPI/swap tiers) — and `revoke_1_ram_page` wants an SRAM page, which
  // pages 1-3 supply first. So when every page fits in butter (no SPI, no swap
  // page can exist) a butter page in the pool is a node nobody will ever visit:
  // 242 of them on TS-Conf's 250 pages = 3.9 KB of heap, 50 on Pentagon. Pass
  // locked=true (= not pooled) for them in that case; Murmuzavr past the chip
  // still pools everything, as before. hw 2026-09-14 ledger, "ext_ram: pages".
  static const bool butter_holds_all =
      Buffer::pageBudgetButter() >= (size_t)MEM_PG_CNT * MEM_PG_SZ && Buffer::pageBudgetSpi() == 0;
  // Profi DS80 hires color attr pages (56/58) + CP/M's hot working page (61):
  // on SPI-PSRAM boards the Profi BIOS selects bankLatch=56..63 (portDFFD[2:0]=7)
  // causing sync()/swaps 50-100×/frame → ~1 FPS.  Fix: allocate as SRAM-backed
  // (POINTER) so sync() returns the SRAM pointer instantly without any SPI DMA.
  // Page 61 left UNPINNED so it stays in the evictable pool ({56,58,61}).
  // 1024K BIOS test stays correct (the earlier 160K was the buggy 32-bit
  // write_page truncating writes, not force_sram).
  // butter/QSPI-XIP boards are excluded: direct XIP pointers serve all pages
  // there, and per the 2026-07-07 A/B ([NEG2] cpu, HC idle + CP/M disk) the
  // pool/accessor layout brought no cpu gain once the platform-independent
  // costs were fixed — the real killers were AY/SAA synth, WD flash path and
  // per-poll FDC stepping, all fixed separately.
  //
  // +1 extra LRU pool buffer (60 = 16KB): HC's CP/M bank-switch trampoline
  // (OUT 0x7FFD/0xDFFD) ping-pongs read-only code banks; historically that
  // needed +2..3 forced SRAM buffers here (40/41, ~70 SPI reloads/frame with
  // fewer).  The ACCESSOR-MODE bank window (mem_desc_t::sync/MemESP::accessor*)
  // now serves those short bank visits per-byte over SPI without any 16KB
  // load — hw showed 85-100% of trampoline visits touch <128 bytes — so pages
  // 40/41 went back to the heap (+32KB).  Every page's data is preserved in
  // PSRAM on evict → no loss of the 1024K capacity.  Page indices must be
  // MID-range: forcing the TOP pages (62/63) corrupts Profi-1024K boot
  // (system data lives there); 60 is safe.  The initial index is otherwise
  // irrelevant — the LRU repurposes the buffer for whatever working set is hot.
  //
  // Pages 56 and 58 are the DS80 color-attribute pages (videoLatch=0 → 56,
  // videoLatch=1 → 58).  They must be permanently SRAM-resident (locked=true,
  // never in the evictable pool) so profi_clrmem is always a valid direct()
  // pointer regardless of what the Z80 banks into the 56-63 range via DFFD
  // group 7.  The previous approach (pin one, leave the other in the pool)
  // let the LRU evict the unpinned color page when the game (e.g. SINGLEWAR)
  // used DFFD group 7 for banking → profi_clrmem → null → mono/garbage frame.
  // With locked=true: no pin/unpin/preload needed in the render path → the
  // HDMI/VGA renderer never stalls on SPI DMA → no sync loss.
  //
  // Profi CP/M pool layout (SPI-PSRAM only):
  //   Locked SRAM (never evicted): pages 56, 58 — DS80 colour-attribute data
  //   LRU pool (evictable):        pages 1, 2, 3, 60, 61 — CP/M working set
  //   All other pages:             SPI PSRAM, on demand via accessor window
  //
  // butter/QSPI boards keep the direct-XIP-pointer scheme for ALL Profi pages
  // (56/58 included — the DS80 renderer reads them via the ds80_clr_sram
  // vblank snapshot, see Video.cpp).  An A/B test (2026-07-07, [NEG2] cpu on
  // HC idle + CP/M disk activity) showed the pool/accessor layout gave no cpu
  // gain on butter once the platform-independent costs were fixed (AY/SAA
  // silent paths, WD step path in SRAM, FDDStep fast exit, strcmp removal,
  // idle-window track loads) — the forced-SRAM pages only spent ~64 KB heap.
  bool force_sram_locked = !butterOnly && (Config::arch == A_PROFI)
                           && (i == 56 || i == 58)
                           && (butter_psram_size() == 0);
  bool force_sram = !butterOnly && (Config::arch == A_PROFI)
                    && (i == 61 || i == 60)
                    && (butter_psram_size() == 0);
  if (force_sram_locked) {
    MemESP::ram[i].assign_ram(new unsigned char[MEM_PG_SZ], i, true); // LOCKED: permanent SRAM
    ++ram_pages;
  } else if (force_sram) {
    MemESP::ram[i].assign_ram(new unsigned char[MEM_PG_SZ], i, false); // unlocked → in pool
    ++ram_pages;
  } else if (!butterOnly && getFreeHeap() >= MEM_PG_SZ + MEM_REMAIN) {
    MemESP::ram[i].assign_ram(new unsigned char[MEM_PG_SZ], i, false);
    ++ram_pages;
  } else {
    if (butter_remains >= MEM_PG_SZ) {
      MemESP::ram[i].assign_ram(
          (uint8_t *)PSRAM_DATA + (butter_idx++) * MEM_PG_SZ, i, /*locked=*/butterOnly || butter_holds_all);
      butter_remains -= MEM_PG_SZ;
      ++butter_pages;
    } else if (spi_budget >= ((size_t)MEM_PG_SZ * (i + 1))) {
      MemESP::ram[i].assign_vram(i, mem_type_t::PSRAM_SPI);
      ++psram_pages;
    } else {
      MemESP::ram[i].assign_vram(i, mem_type_t::SWAP);
      ++swap_pages;
    }
  }
}

// ZX pages 0-7 live in butter PSRAM on every board that has it, and the 128 KB
// `.ram_128k` strip behind them carries the FRAMEBUFFER (2026-10-13, owner's
// call: "128K in SRAM only makes sense on boards without PSRAM"). Measured before
// it was made the rule — all eight pages in PSRAM, 576p + NeoGS + VDAC2, PERF build:
// fishbone cpu 18.5 ms / 1.01M XIP miss/s / 48.9 FPS against 18.2 / 0.98M with pages
// 0/2/5 in SRAM, TMNT 48.5-49.8, every other TS demo tried at 48.4-49.1 — i.e. inside
// the noise, while the heap at `setup: COMPLETE` went from ~3.6 KB (cold) to 83 KB.
// (The first cut, keyed on VDAC2 and donating pages 1/3/4/6 only, is superseded.)
// The whole FB fits the strip (103 680 B at 360x288 against 131 072), so the heap
// pays nothing for it; at 640x480 the FB takes 240 of the strip's rows and the
// donors it does not reach keep their pages in SRAM (see fbDonorsUsed below).
// Boards without butter PSRAM (MURM1 SPI, no chip, the Debug > PSRAM kill-switch)
// keep the static SRAM pages and are byte-for-byte unchanged.
// PAGES 0-4 AND 6 ARE DONATED, 5/7 stay in SRAM (hw 2026-10-13). All eight in butter
// cost TheLink's 16col dragon (P1024, 7 MHz) 6 ms a frame: cpu 20.9 ms / 41 FPS against
// 15.2 with 4-7 in SRAM. COL16_TRACE showed why and what can go: the dragon double-
// buffers (#7FFD D3 flips every frame), WRITES ~1460 bytes a frame to each of 4/5/6/7,
// never reads 4/6/7, and runs its code in page 5; BALLQ the same shape at 1/5 the load.
// With 4/6 in butter the dragon measures 16.1 ms (+0.9), 48.8 FPS. Pages 5/7 are also
// every ZX machine's screen.
// Two halves that must agree: the donation (here, before reserveFrameBuffer()) and
// the re-binding (MEMORY SETUP below). Only pages whose donor the FB map actually
// took leave SRAM — VIDEO::fbDonorsUsed() is the one source of that fact.
#ifndef ZX_PSRAM_PAGES
#define ZX_PSRAM_PAGES 0x5F
#endif
#ifndef ZX_SRAM46_MIN_FREE_KB
#define ZX_SRAM46_MIN_FREE_KB 0
#endif
#ifndef NEXT_SRAM46_MIN_FREE_KB
#define NEXT_SRAM46_MIN_FREE_KB 0
#endif
#ifndef ELM_SRAM46_MIN_FREE_KB
#define ELM_SRAM46_MIN_FREE_KB 0
#endif
static uint32_t s_fbPages = 0;   // bit i = ZX page i's SRAM belongs to the framebuffer
// eLeMeNt ZX: the .elmovl code window aliases the SRAM of ZX pages 5/7 (rp2350-memmap.ld),
// so an eLeMeNt boot sends those two pages to butter like the pages the framebuffer
// takes. Decided ONCE (CodeOverlay::apply asks before resolveVideoOutput / the FB, the
// donor after, and the two must agree: hw 2026-11-18 15:12 had the window loaded and
// pages 5/7 still in SRAM - the guest's screen writes landed on the loop, UNDEFINSTR at
// exec_nocheck_elm+0xf44). A board without the butter budget loads no window.
static bool s_elmPages57;
static bool elmCodeInPages57() {
#if ELM_CODE_OVERLAY
  static int8_t decided = -1;
  if (decided < 0) {
    const bool elm = Config::isElm() || (Config::ram_file == NO_RAM_FILE && Config::pref_arch == A_ELM);
    const size_t wanted = Config::wantedPages(Config::arch);
    decided = elm && butter_psram_size() && Buffer::pageBudgetButter() >= (wanted + 2) * (size_t)MEM_PG_SZ;
    Debug::log("setup: eLeMeNt code window on pages 5/7: %s", decided ? "yes" : "no");
  }
  return decided > 0;
#else
  return false;
#endif
}
// The strip takes pages 8..wanted+1 out of the butter budget (assign_ram); pages
// 0-7 come on top. A short budget would push the tail onto SD swap — the "degraded"
// TS-Conf, or a Murmuzavr count past the chip — which is worse than 128 KB of heap,
// so donateZxPagesToFb refuses instead and keeps the SRAM pages. 0 = the budget
// holds; otherwise how many KB it is short. The VDAC2 guard in setup() asks the
// same question before it loads its code window (see there).
static unsigned zxDonationShortKB() {
  const size_t need   = (Config::wantedPages(Config::arch) + 2) * (size_t)MEM_PG_SZ;
  const size_t budget = Buffer::pageBudgetButter();
  return budget >= need ? 0u : (unsigned)((need - budget + 1023) >> 10);
}

static void donateZxPagesToFb() {
  s_elmPages57 = elmCodeInPages57();   // whatever happens below, the window's pages leave SRAM
#if HOST_BUILD
  // Bench: PICOSPECCY_ELM_TAIL=<window bytes> lays out the hw strip without the .elmovl
  // window, so Elm::tailAlloc runs on the pages57 tail as on the board (elm-sram-plan).
  const char* tailEnv = getenv("PICOSPECCY_ELM_TAIL");
  const size_t hostWin = tailEnv ? (size_t)atoi(tailEnv) : 0;
  if (hostWin && Config::isElm()) s_elmPages57 = true;
#endif
  if (!butter_psram_size()) return;
  if (zxDonationShortKB()) {
    Debug::log("setup: ZX pages stay in SRAM: butter budget %uKB short", zxDonationShortKB());
    Debug::log2SD("setup: ZX pages stay in SRAM: butter budget %uKB short", zxDonationShortKB());
    return;
  }
  // The three static arrays behind the pages (MemESP.cpp): pages0123, pages46,
  // pages57 — one donor each, so a 360-wide row that straddles a page boundary
  // inside an array is not lost to a split. The tag is the page bits.
  uint8_t* p0 = MemESP::ram[0].direct();
  uint8_t* p4 = MemESP::ram[4].direct();
  uint8_t* p5 = MemESP::ram[5].direct();
  const bool c0123 = MemESP::ram[1].direct() == p0 + MEM_PG_SZ && MemESP::ram[2].direct() == p0 + 2 * MEM_PG_SZ
                  && MemESP::ram[3].direct() == p0 + 3 * MEM_PG_SZ;
  const bool c46 = MemESP::ram[6].direct() == p4 + MEM_PG_SZ;
  const bool c57 = MemESP::ram[7].direct() == p5 + MEM_PG_SZ;
  if (!c0123 || !c46 || !c57) {           // not the layout MemESP.cpp declares — leave it alone
    Debug::log2SD("setup: ZX pages stay in SRAM: unexpected page layout");
    return;
  }
  // ZX_PSRAM_PAGES (CMake): which blocks go — an A/B switch for the guest-RAM-in-XIP
  // cost (2026-10-13 FPS regression report at 576p). A block left out keeps its pages
  // in SRAM and the framebuffer takes those rows from the heap instead.
  // Spectrum Next: banks 0/1 are MMU slots 6/7 (0xC000-0xFFFF) in NextZXOS's
  // default map — the top 16K every .nex / 48K-mapped program keeps its code in
  // (NXModPlayer: main loop at #E004, CTC ISR at #FA00, the mixer). With them in
  // butter the player's ~66k instructions a frame fetch through the XIP port
  // core1's Layer 2 reads already saturate: nxmod8 49-50 FPS / IDL +2200 on
  // 2026-10-11 became 48 / IDL -1000 after the 10-13 move (owner, 2026-10-14).
  // So on Next only pages 2/3 of the pages0123 block go (plus 4/6): 204 rows of
  // the 240 at 480p from the strip, 11.5 KB off the heap — the same budget shape
  // the ZX machines had before pages 0-3 were added to the donation.
  const bool next = Config::arch == A_NEXT ||
                    (Config::ram_file == NO_RAM_FILE && Config::pref_arch == A_NEXT);
  // Enterprise: its whole 128 KB IS these eight pages, and Nick's video RAM is
  // segments FC-FF = pages 4-7, read two bytes a slot (~14k slots a frame, a 16-byte
  // XIP line per 8 slots). Pages 4/6 were kept in SRAM for one day (2026-10-30: the
  // Turbo Esprit title spent 8 ms a frame on Nick lines with the per-byte renderer);
  // with the word renderer the owner put them back in butter like every machine's —
  // 32 KB of heap an EP session had lost. Only 5/7 stay in SRAM.
  // Next: the classic ZX renderers' window (.zxovl, released on a Next boot) holds FB
  // rows first. Tag 0x100 is not a ZX page (s_fbPages masks it off). Whole, for good:
  // ensureMainFB re-lays every donor on a rebuild, so no part of it may go to malloc.
  {
    uint8_t* zp = nullptr;
    if (const size_t zn = CodeOverlay::zxSpare(&zp)) VIDEO::fbDonate(zp, zn, 0x100u);
  }
  if ((ZX_PSRAM_PAGES & 0x0F) == 0x0F) {
    if (next) VIDEO::fbDonate(p0 + 2u * MEM_PG_SZ, 2u * MEM_PG_SZ, 0x0Cu);   // pages 2/3 only
    else      VIDEO::fbDonate(p0, 4u * MEM_PG_SZ, 0x0Fu);
  }
  // Pages 4/6 stay in SRAM when the heap can afford it (owner, 2026-11-04): without
  // their donor the FB takes those rows (~32 KB at 360 wide) off the heap instead, so
  // ask what the heap holds after THAT rebuild. At least ZX_SRAM46_MIN_FREE_KB left
  // → keep 4/6 (all of 4-7 in SRAM, the pre-2026-10-13 layout for those pages);
  // less → donate them as before and only 5/7 stay. 0 = always donate.
  // Measured here, before audio/tape/GS/MIDI/TS-Conf ring take their share — the
  // `setup: COMPLETE` heap comes out ~25 KB+ lower than this figure.
  // Next has its own threshold (NEXT_SRAM46_MIN_FREE_KB): NEXTVID::Reset takes ~70 KB
  // of SRAM after this point, and at the ZX figure a Next boot ended with 9 KB free.
  if ((ZX_PSRAM_PAGES & 0x50) == 0x50) {
    bool keep46 = false;
    // eLeMeNt ZX has its own threshold too (ELM_SRAM46_MIN_FREE_KB): its HGFX buffer takes
    // 48 KB (+16 KB reserve) of heap lazily when core1 lags (ElmHgfx sramPromote); at the
    // ZX figure HGFXAGON lost it and ran at the all-PSRAM speed (2026-11-05).
    const bool elm = Config::isElm() ||
                     (Config::ram_file == NO_RAM_FILE && Config::pref_arch == A_ELM);
    const unsigned minKB = next ? NEXT_SRAM46_MIN_FREE_KB : elm ? ELM_SRAM46_MIN_FREE_KB : ZX_SRAM46_MIN_FREE_KB;
    if (minKB) {
      size_t held = 0, after = 0;
      VIDEO::fbHeapPlan(&held, &after);          // donors so far: pages 0-3 (2/3 on Next)
      const long freeAfter = (long)getFreeHeap() + (long)held - (long)after;
      keep46 = freeAfter >= (long)minKB * 1024;
      Debug::log("setup: pages 4/6 %s: free heap after FB %ldKB (threshold %uKB%s)",
                 keep46 ? "stay in SRAM" : "-> butter", freeAfter / 1024, minKB, next ? ", Next" : elm ? ", eLeMeNt" : "");
      Debug::log2SD("setup: pages 4/6 %s: free heap after FB %ldKB (threshold %uKB%s)",
                    keep46 ? "stay in SRAM" : "-> butter", freeAfter / 1024, minKB, next ? ", Next" : elm ? ", eLeMeNt" : "");
    }
    if (!keep46) VIDEO::fbDonate(p4, 2u * MEM_PG_SZ, 0x50u);   // pages 4/6; pages57 is NOT donated (see above)
  }
#if ELM_CODE_OVERLAY
  // eLeMeNt: what the .elmovl window leaves of pages57 is the last donor, so the FB's
  // last rows come from there instead of the heap (~5 KB at 360 wide).
  if (s_elmPages57) {
    extern char __elmovl_win_size[];
    const size_t win = (size_t)(uintptr_t)__elmovl_win_size;
    if (win < 2u * MEM_PG_SZ) VIDEO::fbDonate(p5 + win, 2u * MEM_PG_SZ - win, 0xA0u);
  }
#elif HOST_BUILD
  if (s_elmPages57 && hostWin < 2u * MEM_PG_SZ) VIDEO::fbDonate(p5 + hostWin, 2u * MEM_PG_SZ - hostWin, 0xA0u);
#endif
}

// One line with everything a machine-switch bug hides in: the paging latches that
// survive a LIVE MachineSwitch (no setup(), no re-laid strip) and the flags
// CPU::reset derives from the arch. Added 2026-10-13 after "Pentagon 1024 is not
// detected (by NEO8) until the machine has been switched a few times" — a
// sequence-dependent state that the `[reset] arch=` line alone could not show.
// Goes to the SD log too, so a report without a UART still carries it.
void ESPectrum::logMachineState(const char* tag) {
  char line[240];
  snprintf(line, sizeof(line),
           "[MACH %s] arch=%s romSet=%s romInUse=%u pagingLock=%u notMore128=%u newSRAM=%u page0ram=%u "
           "bankLatch=%u videoLatch=%u romLatch=%u MEM_PG_CNT=%u mb02=%u dma=%u is48=%d is128=%d pent=%d is512=%d "
           "is1024=%d trdos=%d mult=%u",
           tag, archToStr(Config::arch), romsetToStr(Config::romSet), (unsigned)MemESP::romInUse,
           (unsigned)MemESP::pagingLock, (unsigned)MemESP::notMore128, (unsigned)MemESP::newSRAM,
           (unsigned)MemESP::page0ram, (unsigned)MemESP::bankLatch, (unsigned)MemESP::videoLatch,
           (unsigned)MemESP::romLatch, (unsigned)MEM_PG_CNT, (unsigned)Config::mb02, (unsigned)Config::dma_mode,
           (int)Z80Ops::is48, (int)Z80Ops::is128, (int)Z80Ops::isPentagon, (int)Z80Ops::is512,
           (int)Z80Ops::is1024, (int)ESPectrum::trdos, (unsigned)ESPectrum::multiplicator);
  Debug::log("%s", line);      // UART: log2SD alone never reaches a serial capture
  Debug::log2SD("%s", line);
}

// Which output the board drives this boot: the config override (video_driver) or,
// on "auto", the board's link pins sampled in main(). Both are final the moment
// Config::load() returns, which is why this can — and must — run there: the video
// MODE hangs off it (VIDEO::activeVideoMode picks vga_ or hdmi_video_mode), and
// the framebuffer is claimed from that mode before anything else touches the heap.
// graphics_init() re-derives the same thing on core1 from the same two inputs.
static void resolveVideoOutput() {
#ifdef VGA_HDMI
  extern bool SELECT_VGA;
  extern uint8_t linkVGA01;
  extern uint8_t video_driver;
  #if defined(PICO_PC2) || defined(FRUIT_JAM)
  // Olimex RP2350pc: HDMI-only. The pin block is the HSTX TMDS lanes (clock pair
  // in the middle), there is no VGA connector path behind them, and the boot
  // autodetect never ran (testPins skipped in main) — so whatever Config::video_
  // driver says, the output is HDMI. See graphics_init() for the same rule on
  // core1.
  SELECT_VGA = false;
  #else
  // W boards (RP2350B-Plus-W) take either output: the block the display does not
  // use — pio0 on HDMI, pio2 on VGA — is where the radio, I2S and NESPAD go at
  // gpio_base 16 (BoardPins::auxPio). Everything below therefore also runs there.
  if (BOARD_IS(PICO_PC2) || BOARD_IS(FRUIT_JAM)) {   // the universal image on HDMI-only HSTX boards
      SELECT_VGA = false;
  } else if (video_driver == 0) {
      #if BOARD_UNIVERSAL
          SELECT_VGA = (BOARD_IS(ZERO2) || BOARD_IS(PICO_DV)) ? linkVGA01 == 0x1F
                     : (linkVGA01 == 0) || (linkVGA01 == 0x1F);
      #elif defined(ZERO2) || defined(PICO_DV)
          SELECT_VGA = linkVGA01 == 0x1F;
      #else
          SELECT_VGA = (linkVGA01 == 0) || (linkVGA01 == 0x1F);
      #endif
  } else {
      SELECT_VGA = video_driver == 1;
  }
  #endif
#endif
}

// Fill one 16 KB ZX RAM page with the power-on state of real DRAM.
// A cold КР565РУ5/4164 array does not wake up zeroed: cells come up in a
// topology-dependent stripe pattern — bytes alternate 0xFF/0x00 every 8 bytes,
// with the phase inverting every 64 bytes. In the attribute file (32 bytes per
// row) that reads as the classic checkerboard of 8x2-character black and
// flashing-bright-white squares (attr 0x00 / 0xFF), visible until the ROM's
// RAM test/CLS overwrites it; the bitmap area carries the same 0x00/0xFF
// pattern, invisible under ink==paper attributes. A small fraction of cells
// wakes in the opposite state — those are the lone coloured squares and pixel
// specks a real screen shows. The deviations come from a fixed-seed xorshift
// (seeded per page), so the whole power-on state is bit-identical on every
// boot and every build — the property the memset(0) this replaces existed for
// (halt2int's floating-bus verdict must not flip from build to build).
static void powerOnDramFill(uint8_t *p, uint32_t page) {
  DramPattern g(page);   // src/app/DramPattern.h
  g.next(p, MEM_PG_SZ);
}

// Put every POINTER-backed ZX RAM page into the state a power-on leaves. Called at
// cold setup and by MachineSwitch::commit — a MENU MACHINE SWITCH is a new machine,
// not the reset button, and the two are not the same thing to a firmware that keeps
// state in guest RAM across resets. The GMX/ProfROM Shadow monitor does exactly that
// (its settings page #78 and its RAM thunks), and v5 and v6 lay their variables out
// at DIFFERENT addresses, so a live v5<->v6 switch left v6 reading v5's initialised
// page: the key ring pointers came back as 0x0015, outside their own buffer, and the
// boot went wrong in ways that only F12 cleared (hw 2026-09-20 — F12 works precisely
// because setup() runs this). Flash-backed pointers are skipped; the pattern is
// deterministic per page, which is what halt2int's floating-bus verdict needs.
void ESPectrum::powerOnRamFill(int arch, int romset) {
  // ZX Evolution BaseConf: zeros, as UnrealSpeccy powers up. EvoProfROM's Shadow
  // monitor saves the old #BF in #8001 of the CALLER's window-2 page (page 15
  // #00B7, before it maps its work page #FB there) and restores it from #8001 of
  // page #FB (#050C) — a cell nothing ever writes (its cold init clears from #8069
  // up). With the DRAM pattern that byte was #FE: #BF got D3 = 1, and the next
  // ordinary #BF write made the falling edge — an NMI into the monitor whenever
  // TR-DOS was picked from the 128 menu (hw 2026-10-03). Zero = harmless #BF = 0.
  const RomsetIdx rs = romset < 0 ? (RomsetIdx)Config::romSet : (RomsetIdx)romset;
  const bool evo = arch < 0 ? Config::isEvoBase() : (arch == A_ATM && isEvoBaseRomset(rs));
  // ZX Spectrum Next: zeros as well (owner's call, 2026-10-07). esxDOS's NMI
  // browser (ESXMMC.BIN as the divMMC ROM, a 48K/128K/Pentagon personality)
  // shows bank 7's screen (7FFD=#6A) and crashed to #0000 over the wake-up
  // checkerboard; NextZXOS is unaffected either way.
  const bool next = arch < 0 ? (Config::arch == A_NEXT) : (arch == A_NEXT);
  const bool dramPattern = !isKarabasRomset(rs) && !evo && !next;
  MemESP::nextHotFlush();   // Next hot-page pool: frames back home before the fill
  size_t n = 0;
  for (size_t i = 0; i < MEM_PG_CNT; ++i) {
    if (MemESP::ram[i].memType() == mem_type_t::POINTER) {
      uint8_t *p = MemESP::ram[i].direct();
      if (!p || p < (uint8_t *)0x11000000) continue;
      if (dramPattern) powerOnDramFill(p, i);
      else             memset(p, 0, MEM_PG_SZ);
      n++;
    }
  }
  Debug::log("ZX RAM: %u pages %s, freeHeap=%u", (unsigned)n,
             dramPattern ? "set to DRAM power-on pattern" : "cleared (Karabas / ZX-Evo / Next)",
             getFreeHeap());
}

// ZXM-MoonSound wavetable half: the YRW801 ROM is embedded in flash on the 16 MB
// firmware and read in place; the 4 MB firmware reads it from the SD card into
// 2 MB of butter PSRAM (MoonRom.h). The card's 1 MB SRAM comes from butter PSRAM.
// Runs once, in setup(): the blocks are kept for the session.
#if MOONSOUND
static void moonSoundInit() {
  if (!butter_psram_size()) {
    OSD::bootNotice("MoonSound off: needs QSPI PSRAM");
    return;
  }
  uint8_t* ram = (uint8_t*)Buffer::palloc(MoonPcm::RAM_SIZE, Buffer::NEED_POINTER | Buffer::PREFER_PSRAM);
  if (!ram || (uintptr_t)ram < (uintptr_t)PSRAM_DATA) {
    if (ram) Buffer::pfree(ram);
    OSD::bootNotice("MoonSound off: no 1 MB of PSRAM left");
    Debug::log("[MOON] no 1 MB PSRAM block (GS/pages took it)");
    return;
  }
  const char* why = nullptr;
  if (!MoonRom::loadForCard(&why)) {
    Buffer::pfree(ram);
    static char msg[64];
    snprintf(msg, sizeof(msg), "MoonSound off: %s", why ? why : "no ROM");
    OSD::bootNotice(msg);
    Debug::log("[MOON] %s", msg);
    return;
  }
  memset(ram, 0, MoonPcm::RAM_SIZE);
  moonpcm = new (std::nothrow) MoonPcm(MoonRom::get(), ram);
  if (!moonpcm) { Buffer::pfree(ram); return; }
  moonpcm->setRate(ESPectrum::Audio_freq);   // full rate: half-rate aliases samples (see the policy in loop)
  Debug::log("[MOON] ZXM-MoonSound up: ROM @%08X (%s), 1 MB SRAM @%08X",
             (unsigned)(uintptr_t)MoonRom::get(), MoonRom::builtin() ? "flash" : "SD",
             (unsigned)(uintptr_t)ram);
  MoonSplit::init();   // the wave half on core1; no block = the inline path
}
#endif

// A boot that freed the classic ZX renderers' window (.zxovl, a certain Next boot) and
// then fell back to another machine: those renderers are now heap. Reboot with the
// window requested (CodeOverlay::forceZxNextBoot): the fallback runs again on that
// boot with the window in, so this cannot loop.
static void zxWindowOrReboot(const char* why) {
  if (CodeOverlay::zxResident()) return;
  Debug::log2SD("setup: %s - the classic ZX renderers were given to malloc, rebooting with them", why);
  CodeOverlay::forceZxNextBoot();
  OSD::esp_settings_reboot();   // never returns
}

void ESPectrum::setup() {
  LastRun::mute(true);   // remounts of remembered media are not "started"; unmuted below
  //=======================================================================================
  // INIT FILESYSTEM
  //=======================================================================================
  // Build stamp — distinguishes freshly-flashed images during debug sessions
  // (the version string alone doesn't change between local rebuilds).
  Debug::log("build: " __DATE__ " " __TIME__);
  // The framebuffer is claimed BEFORE the filesystem, not just before the
  // file-touching calls further down. On a card-less boot initFileSystem() spends
  // up to 3 s inside UsbMsc::waitReady() pumping tuh_task(), and USB enumeration
  // leaves its own ~10 KB in the MIDDLE of the heap: the free TOTAL stays large
  // while the largest HOLE drops below the one contiguous block the framebuffer
  // needs, and there is no second chance for it (hw 2026-09-10, PCp2 with no SD:
  // "VIDEO::Init begin, freeHeap=132560 largest=75228" — 132 KB free, 75 228 below
  // the USB block, 57 332 above it, 77 120 wanted — then *** PANIC *** Out of
  // memory, because Init's fallback goes through pico_malloc, which panics instead
  // of returning NULL). Config is not loaded yet, so this claims the mode the
  // compiled defaults plus the link pins give; the reserveFrameBuffer() call after
  // Config::load() re-sizes the block if the user picked a different mode, and is
  // a no-op when the size already matches.
  resolveVideoOutput();
  // ...but only while the heap can give it ONE block. A WARM reboot (esp_hard_reset
  // from the menu, the USB keyboard attached) arrives here with the heap already split
  // - `freeHeap=82920 largest=49908` against the 76 800 B framebuffer (hw 2026-11-17)
  // - and the claim then went into whole-row chunks that left ~4.9 KB: Config::load had
  // nowhere to put storage.nvs (4.6-7 KB; first a PANIC, then "defaults for this
  // session"). A chunked early claim buys nothing that the claim after Config::load
  // (the donated .ram_128k strip on butter boards, the same chunker elsewhere) does
  // not, so on a split heap the early one is skipped and Config keeps the room.
  {
      const size_t fbNeed = VIDEO::mainFbBytes();
      const size_t big = getLargestAllocatable();
      if (big >= fbNeed) VIDEO::reserveFrameBuffer(/*configKnown=*/false);
      else Debug::log("setup: early FB claim skipped: largest %u < %u (split heap), the claim after Config::load takes it",
                      (unsigned)big, (unsigned)fbNeed);
  }
  Debug::log("setup: initFileSystem begin");
  FileUtils::initFileSystem();
  Debug::log("setup: initFileSystem done, fsMount=%d, freeHeap=%u largest=%u", FileUtils::fsMount, (unsigned)getFreeHeap(), (unsigned)getLargestAllocatable());
  Debug::log2SD("setup: initFileSystem done, fsMount=%d", FileUtils::fsMount);
  if (!FileUtils::fsMount) OSD::bootNotice(MSG_NO_SD);   // shown once the screen is up

  mem_desc_t::reset();
  Ports::portAFF7 = 0;
  Ports::portDFFD = 0;
  Ports::port1FFD = 0;
  Ports::kay7FFDd7 = 0;
  Ports::gmxPort00 = 0;
  Ports::gmxPort78FD = 0;
  Ports::gmxPort7EFD = 0;
  Ports::gmxScrollLo = 0;
  Ports::gmxScrollHi = 0;
  Ports::gmxPlane = 0;
  Ports::gmxMagicShift = 0;
  Ports::portDFFDgmx = 0;
  Ports::smucReset();
  Ports::serialMouseReset();
  //=======================================================================================
  // LOAD CONFIG
  //=======================================================================================
  Config::initHotkeys(); // fill hotkey defaults even without SD
  if (FileUtils::fsMount) {
    Config::load();
#if !HOST_BUILD
    // Video-mode rollback for a boot that dies before loop()'s confirm dialog.
    if (Config::armPendingVideoMode()) OSD::bootNotice("Video mode reverted: last boot failed");
#endif
    SdVolumes::restore();   // the remembered SD2: partition, before any "SD2:/..." path is opened
  }
  // Runtime PSRAM kill-switch (Debug > PSRAM = Off). Applied HERE, in the window
  // between load() and the first consumer: the boot probe has run (so the menu knows
  // the chip is there) and nothing has placed a page or a pool in PSRAM yet — every
  // one of those decisions is taken below, from butter_psram_size()/psram_size().
  if (!Config::psram_enabled) {
    board_psram_disable();
    Debug::log("setup: PSRAM disabled by config (Debug > PSRAM)");
  }
  // TS-Conf code overlay (src/app/CodeOverlay.h): hand the ~14 KB window to the heap
  // unless this boot comes up as TS-Conf. Same window as the PSRAM kill-switch
  // above and for the same reason — the machine for this boot is final and no
  // consumer has taken heap near the top of RAM yet (the framebuffer was claimed
  // at the bottom, from a pristine heap, before Config::load()). It must precede
  // the reserveFrameBuffer() re-check below, which is the first allocation that
  // can want the extra room.
  // The Spectrum Next always has its zxnDMA (port 0x6B, CPU::loop calls
  // Z80DMA::handleDMA unconditionally there), so a Next boot needs the Z80 DMA
  // window whatever Config::dma_mode says. The arch is not final yet (the
  // pref_arch override below can still pick the Next), so the preferred arch
  // counts too — keeping a 5 KB window on a boot that turns out not to need it
  // costs heap, missing it is a jump into heap data (UNDEFINSTR in
  // Z80DMA::executeTransfer, hw 2026-09-25). The backstop after the arch is
  // final covers anything this misses.
  // Config::mb02 too: MB02::init() turns dma_mode on only LATER in setup, after
  // this decision — without it an MB-02+ boot with dma_mode 0 in NVS would leave
  // Z80DMA::writePort in a released window.
  // eLeMeNt ZX: its Z80 DMA is part of the board.
  if (!Config::dma_mode && (Config::isElm() ||
                            (Config::ram_file == NO_RAM_FILE && Config::pref_arch == A_ELM)))
    Config::dma_mode = 1;
  const bool dmaWin = Config::dma_mode != 0 || Config::mb02 != 0 || Config::arch == A_NEXT ||
                      (Config::ram_file == NO_RAM_FILE && Config::pref_arch == A_NEXT);
  // The CLASSIC byte loop (a second window since 2026-10-11) is the one part of
  // the DMA the Next never runs: doEnable() takes nxRunSync() there. So the Next
  // alone gets the register file, everything with the card or an MB-02+ gets
  // both — and the MB-02+ half has to be in this test, because its deferred
  // transfer calls Z80DMA::executeTransfer() from the FDC port write.
  bool dmaClassic = Config::dma_mode != 0 || Config::mb02 != 0;
  // VDAC2 budget guard. With the VDAC2 code window resident the heap ceiling is ~30 KB
  // lower, and the framebuffer then fits only on the ZX pages' SRAM - which
  // donateZxPagesToFb gives up when the butter budget is short. Both together were an
  // "Out of memory" panic at MEMORY SETUP (hw 2026-11-25: TS-Conf + NeoGS + VDAC2,
  // 8 KB short after the esxDOS 0.9.0 ROM page). The board's own 1.4 MB reserve is
  // part of that budget, so switching it off for this boot fixes both halves.
  // Config::vdac2BootOff keeps the user's choice in NVS (Config::save).
  if (Config::tsconf_vdac2 && Config::arch == A_TSCONF && butter_psram_size()) {
    if (const unsigned shortKB = zxDonationShortKB()) {
      Config::tsconf_vdac2 = false;
      Config::vdac2BootOff = true;
      Debug::log("setup: VDAC2 off for this boot - butter budget %uKB short", shortKB);
      Debug::log2SD("setup: VDAC2 off for this boot - butter budget %uKB short", shortKB);
      OSD::bootNotice("VDAC2 off: not enough PSRAM (GS / MoonSound RAM)");
    }
  }
  const bool vdac2Win = Config::tsconf_vdac2   // VDAC2 window (with TS-Conf only); its load
                        && FlashRoms::intact(); // image is in .psramroms, gone once traded
  // .dmaovl shares its addresses with .ftovl (rp2350-memmap.ld: it sits under
  // .nxovl so a Next boot gets it back as base heap). TS-Conf + VDAC2 + the DMA
  // card is the one combination that wants both: the machine wins, the DMA card
  // goes off for this boot (MB-02+ is not offered on TS-Conf).
  if (dmaClassic && Config::arch == A_TSCONF && vdac2Win &&
      CodeOverlay::windowsOverlap(CodeOverlay::WIN_DMAL, CodeOverlay::WIN_FT)) {
    Config::dma_mode = 0;
    Config::mb02 = 0;
    dmaClassic = false;
    Debug::log2SD("setup: Z80 DMA off - its code window is VDAC2's on this boot");
    OSD::bootNotice("Z80 DMA off: VDAC2 needs its code window");
  }
  // .zxovl (the classic ZX renderers) goes to malloc only on a boot CERTAIN to come up
  // as the Next: the arch pick setup makes below (pref_arch over arch when no snapshot is
  // pending), the 2 MB butter rule it applies after it, and no reload request from a
  // path that left a Next session without the menu's reboot (zxWindowOrReboot,
  // Config::requestMachine). A pending snapshot keeps it: its arch is not known yet.
  const ArchIdx zxBootArch = (Config::ram_file == NO_RAM_FILE && Config::pref_arch != A_LAST)
                             ? Config::pref_arch : Config::arch;
  const bool zxForced = CodeOverlay::zxForcedThisBoot();
  const bool zxWin = zxForced || Config::ram_file != NO_RAM_FILE || zxBootArch != A_NEXT ||
                     butter_psram_size() < (2u << 20);
  CodeOverlay::apply(Config::arch == A_TSCONF, Config::gs_enabled != 0, dmaWin, dmaClassic,
                     Config::gs_enabled == 2,    // NeoGS-only code/data window
                     vdac2Win,
                     // Next renderer window: same rule as the zxnDMA half of dmaWin
                     Config::arch == A_NEXT ||
                       (Config::ram_file == NO_RAM_FILE && Config::pref_arch == A_NEXT),
                     elmCodeInPages57(), zxWin);
  if (zxForced) Debug::log2SD("setup: classic ZX renderers loaded on request (a Next session was left without a reboot)");
#if ELM_CODE_OVERLAY
  // The HGFX SRAM arena NOW, before anything else grows the heap: the sbrk cursor sits
  // in the Next region after apply() (region 0 is the USB / lwIP hole), so every
  // allocation from here on would come out of it - after the framebuffer the largest
  // piece was 49 132 B, 20 B short of HGFXAGON's six 8 KB row blocks (hw 2026-11-18).
  if (elmCodeInPages57()) Hgfx::arenaClaimEarly();
#endif
  // Framebuffer re-check: the block was already claimed at the top of setup(), from
  // a pristine heap and for the DEFAULT mode. This is where the mode the user
  // actually picked is honoured — a no-op when it matches, a resize when it does
  // not. Claiming it early costs the later consumers nothing they were entitled to:
  // each of them (ZX RAM pages, Buffer::initPools, GS/NeoGS, the GM.DLS bank) has a
  // PSRAM/SD-swap tier to fall back on, the framebuffer does not. Everything further down (ZX RAM
  // pages, Buffer::initPools, GS/NeoGS, the GM.DLS bank) draws on this same heap,
  // and the FB is the one block that is both large and un-negotiable: at 720x576 it
  // is 104 040 CONTIGUOUS bytes, and by VIDEO::Init time the heap no longer holds a
  // hole that big (hw 2026-08-13, 576p + NeoGS + MIDI: "*** PANIC *** Out of
  // memory" with 149 KB free). Claiming it here costs the later consumers nothing
  // they were entitled to — each of them has a PSRAM/SD-swap tier to fall back on,
  // the framebuffer does not.
  resolveVideoOutput();
  donateZxPagesToFb();
  VIDEO::reserveFrameBuffer();
  s_fbPages = VIDEO::fbDonorsUsed() & 0xFFu;   // bit 8 = the .zxovl donor, not a ZX page
  if (s_elmPages57) s_fbPages |= 0xA0u;   // pages 5/7 to butter even when the FB took none of their tail
  if (s_fbPages) {
    char pg[24]; int n = 0;
    for (int i = 0; i < 8; ++i) if (s_fbPages & (1u << i)) n += snprintf(pg + n, sizeof(pg) - n, "%d ", i);
    Debug::log2SD("setup: ZX pages %s-> butter, their SRAM holds framebuffer rows, freeHeap=%u",
                  pg, (unsigned)getFreeHeap());
  }
  // core1's TS-Conf line-render block (job ring + TSU/SFILE snapshots, ~10.5 KB),
  // claimed HERE and not on first use. Same reason the framebuffer is claimed
  // early: it needs one contiguous SRAM block plus HOT_SRAM's 8 KB of spare, and
  // by the time a whole-line mode first goes live the heap is fragmented far below
  // that — hw 2026-09-10 on a TS-Conf + NeoGS boot, `largest` was 28 492 right
  // here against 15 420 by VIDEO::Init, so the lazy claim landed in BUTTER PSRAM
  // and core1 read every job, TSU state and 512-byte SFILE snapshot through XIP,
  // per line, while already being the frame's critical path. Unlike the
  // framebuffer this one CAN degrade (butter, then core0 rendering), so a failure
  // here is not fatal — the lazy path in tsVideoApplyPending still runs.
  if (Config::arch == A_TSCONF) VIDEO::tsC1RingAlloc();
  // Debug > UART console: start/stop per Config now that the framebuffer is safe
  // (its 4 KB ring comes off the heap) and BEFORE any peripheral that yields a pin
  // to it (PS/2 pair, NESPAD, WAV input, MIDI) initialises. A warm reboot may
  // already have it running from main() entry via the scratch tag — this is where
  // that early decision is reconciled with Config (and with ZiFi, which wins).
  // No SD → no Config → nothing to reconcile: a tag-started console stays up, which
  // is precisely the tool for debugging "the SD does not mount".
  if (FileUtils::fsMount) board_dbg_uart_apply();
  // The stamp above went out before the console existed on a cold boot: repeat
  // it here so a capture says which firmware it came from (test builds share a
  // file name in debug/, and 2026-10-06 lost a round to that).
  Debug::log("build: " __DATE__ " " __TIME__);
  // Mount the ALF cartridge from SD (served lazily on demand like a wd1793 disk),
  // per Config::alfCartPath. Empty drive if none is set or the SD file is missing —
  // there is no built-in cart. Must run before ALF banking can read it.
  Alf::bindCart();
  // ...and the Timex DOCK cartridge, for the same reason: the machine can only find
  // and start it if it is in the slot before the first reset.
  { extern void timexBindCart(); timexBindCart(); }
  // ...and the Interface 2 cartridge: requestMachine below points rom[0] at it.
  If2::bindBoot();
  // NOTE: the GM.DLS bank (MidiSynth::provisionAtBoot) is set up later — after
  // Buffer::initPools(), so the butter PSRAM arena exists.
  sdcard_set_led_blink(Config::sdLedBlink); // onboard LED blink on SD access
  // The card was mounted (and switched to high speed, the default) before this
  // config could be read: an Off here takes it back to 25 MHz now.
  sdcard_set_high_speed(Config::sdHighSpeed);
  VIDEO::loadCustomPalettes();
  Debug::log("setup: Config loaded");
  Debug::log2SD("setup: Config loaded, arch=%s romSet=%s", archToStr(Config::arch), romsetToStr(Config::romSet));
  // Restore the user's CPU turbo pick (NVS "turbo"). The live multiplicator is
  // derived from it; CPU::reset()/updateStatesInFrame below pick it up.
  ESPectrum::multUser = Config::turbo;
  ESPectrum::multiplicator = ESPectrum::multUser;
  bool ext_ram_exist = butter_psram_size() >= (16 << 10) ||
                       psram_size() >= (16 << 10) || FileUtils::fsMount;
  Debug::log("setup: ext_ram_exist=%d, freeHeap=%u", ext_ram_exist, getFreeHeap());
  Debug::log2SD("setup: ext_ram_exist=%d, butter=%u spi=%u freeHeap=%u",
                ext_ram_exist, (unsigned)butter_psram_size(),
                (unsigned)psram_size(), (unsigned)getFreeHeap());

  // Set arch if there's no snapshot to load
  if (Config::ram_file == NO_RAM_FILE) {
    {
      if (Config::pref_arch != A_LAST)
        Config::arch = Config::pref_arch;

      if (Config::arch == A_48K) {
        if (Config::pref_romSet_48 != R_LAST)
          Config::romSet = Config::pref_romSet_48;
        else
          Config::romSet = Config::romSet48;
      }
      else if (Config::arch == A_ALF) {
        Config::romSet = R_ALF1;
      }
      else if (Config::arch == A_128K) {
        if (Config::pref_romSet_128 != R_LAST)
          Config::romSet = Config::pref_romSet_128;
        else
          Config::romSet = Config::romSet128;
      } else if (Config::arch == A_P512) {
        if (Config::pref_romSetP512 != R_LAST)
          Config::romSet = Config::pref_romSetP512;
        else
          Config::romSet = Config::romSetP512;
      } else if (Config::arch == A_P1024) {
        if (Config::pref_romSetP1M != R_LAST)
          Config::romSet = Config::pref_romSetP1M;
        else
          Config::romSet = Config::romSetP1M;
      } else if (Config::arch == A_PROFI) {
        if (Config::pref_romSetProfi != R_LAST)
          Config::romSet = Config::pref_romSetProfi;
        else
          Config::romSet = Config::romSetProfi;
      } else if (Config::arch == A_SCORP) {
        if (Config::pref_romSetScorp != R_LAST)
          Config::romSet = Config::pref_romSetScorp;
        else
          Config::romSet = Config::romSetScorp;
      } else if (Config::arch == A_TSCONF) {
        if (Config::pref_romSetTsconf != R_LAST)
          Config::romSet = Config::pref_romSetTsconf;
        else
          Config::romSet = Config::romSetTsconf;
      } else if (Config::arch == A_ATM) {
        if (Config::pref_romSetAtm != R_LAST)
          Config::romSet = Config::pref_romSetAtm;
        else
          Config::romSet = Config::romSetAtm;
      } else if (Config::arch == A_NEXT) {
        Config::romSet = R_NEXT;
      } else if (Config::arch == A_SAM) {
        Config::romSet = Config::romSetSam;
      } else if (Config::arch == A_ENT) {
        Config::romSet = Config::romSetEp;
      } else if (Config::arch == A_LYNX) {
        Config::romSet = Config::romSetLynx;
      } else if (Config::isElm()) {
        Config::romSet = R_ELM;
      } else {
        if (Config::pref_romSetPent != R_LAST)
          Config::romSet = Config::pref_romSetPent;
        else
          Config::romSet = Config::romSetPent;
      }
    }
  }

  // The +3 has no room for the other storage interfaces: Beta and MB-02+ collide on the
  // port map, and DivMMC / Z-Controller automap on ROM addresses (0x0000/0x0008/0x0038/
  // 0x0066) that on a +3 belong to its own four ROMs — the trap would page their RAM
  // over the +3 ROM and the machine would never boot. MachineSwitch shows a toast and
  // does the teardown when the user switches live; this is the boot-time twin, and it
  // has to run BEFORE DivMMC::init() below reads the flags. Not persisted: coming back
  // to another machine restores the user's pick.
  if (Config::isPlus3()) {
    Config::betadisk = false;
    Config::mb02 = false;
    Config::timex_video = false;
    // The +3e's interface is a card the user may not want (its ports are ZiFi's), so
    // an explicit Off is left alone here — only a scheme the +3e ROM cannot reach is
    // rewritten. IDE::init() runs later in setup(), so setting the value here is enough.
    if (Config::isPlus3e()) {
      // NEMO/PROFI/SMUC are cards the +3e cannot reach; only an explicit Off stays.
      // (SMUC, 3, is also what a pre-merge +3e build persisted for IDEDOS — the
      // +3e branch numbered it 3 before SMUC took that slot; this heals such a NVS.)
      if (Config::ide_scheme != IDE::OFF && Config::ide_scheme != IDE::PLUS3E)
        Config::ide_scheme = IDE::PLUS3E;
      if (Config::ide_scheme == IDE::PLUS3E && Config::zifi_enabled) {
        Debug::log("setup: +3e — ZiFi NIC off (it shares #xxEF with the +3e IDE)");
        Config::zifi_enabled = 0;
      }
    } else if (Config::ide_scheme == IDE::PLUS3E) {
      Config::ide_scheme = IDE::OFF;   // the +3e interface without the +3e ROM
    }
    // SAM Coupe: only the Atom Lite (its card); the Atom Lite only on the SAM.
    if (Config::arch == A_SAM) {
      if (Config::ide_scheme != IDE::OFF && Config::ide_scheme != IDE::ATOMLITE) Config::ide_scheme = IDE::ATOMLITE;
    } else if (Config::ide_scheme == IDE::ATOMLITE) {
      Config::ide_scheme = IDE::OFF;
    }
    // The +3 (divIDE) romset's own interface, same rule. No ZiFi clause: divIDE lives
    // on #A3..#BF, nowhere near the NIC's #xxEF — what it does share is General Sound's
    // #B3/#BB, and that is settled by the decode order in Ports.cpp.
    if (Config::isPlus3Div()) {
      if (Config::ide_scheme != IDE::OFF && Config::ide_scheme != IDE::DIVIDE)
        Config::ide_scheme = IDE::DIVIDE;
    } else if (Config::ide_scheme == IDE::DIVIDE) {
      Config::ide_scheme = IDE::OFF;
    }
    if (Config::esxdos || Config::zcontroller) {
      Debug::log("setup: +3 — DivMMC/Z-Controller off (they automap over the +3 ROMs)");
      Config::esxdos = 0;
      Config::zcontroller = false;
    }
  }

  // The PROFI IDE decode exists on Profi hardware only (a stale pick from another machine).
  if (Config::arch != A_PROFI && Config::ide_scheme == IDE::PROFI) {
    Debug::log("setup: PROFI IDE scheme off (not a Profi)");
    Config::ide_scheme = IDE::OFF;
  }
  // Profi / Karabas: boot-time twin of the MachineSwitch rule. A persisted esxDOS came up
  // here and DivMMC's automap took the machine down at the boot ROM (and its #EB decode
  // sits ahead of the Profi IDE high-byte port); the Devices menu hides the row on Profi.
  if (Config::arch == A_PROFI && Config::esxdos) {
    Debug::log("setup: Profi - DivMMC off");
    Config::esxdos = 0;
  }
  // Quorum / Navigator / Hobbit: the same, a persisted esxDOS gave a dead boot
  // (isNoEsxdosRomset, ArchRom.h).
  if (isNoEsxdosRomset(Config::romSet) && Config::esxdos) {
    Debug::log("setup: Quorum/Hobbit - DivMMC off");
    Config::esxdos = 0;
  }

  // ATM-Turbo: boot-time twin of the MachineSwitch / CPU::reset rules — DivMMC and MB-02+
  // would page over a BIOS that runs from all four windows, and the IDE scheme follows
  // the board (the 2+ has its own interface, the ATM1 none). Before DivMMC::init reads
  // the flags and IDE::init opens images.
  if (Config::arch == A_ATM) {
    if (Config::esxdos || Config::mb02) {
      Debug::log("setup: ATM-Turbo — DivMMC/MB-02+ off");
      Config::esxdos = 0;
      Config::mb02 = false;
    }
    const bool atm2 = atmHasIde(Config::romSet);
    if (!atm2 && Config::ide_scheme == IDE::ATM) Config::ide_scheme = IDE::OFF;
    else if (atm2 && Config::ide_scheme != IDE::OFF && Config::ide_scheme != IDE::ATM &&
             !(isAtm3Romset(Config::romSet) && Config::ide_scheme == IDE::NEMO))
      Config::ide_scheme = IDE::ATM;   // (ATM3 also takes a NEMO card — NedoOS)
  } else if (Config::ide_scheme == IDE::ATM) {
    Config::ide_scheme = IDE::OFF;
  }

  // MGT Plus D: it owns page 0 (ROM + RAM over 0x0000-0x3FFF, the M1 traps at 0x0008 /
  // 0x003A / 0x0066 / 0x028E) and the ports #E3/#EB, so the other page-0 interfaces stay
  // off for this boot. Not persisted: turning the Plus D off brings the user's picks back.
  // ZX Interface 1: the same window and the late traps.
  if (Config::if1 && If1::machineOk(Config::arch, Config::romSet)) {
    if (Config::esxdos || Config::mb02 || Config::betadisk || Config::plusd || Config::opus)
      Debug::log("setup: Interface 1 on - the other disk interfaces off");
    Config::esxdos = 0;
    Config::mb02 = false;
    Config::betadisk = false;
    Config::plusd = 0;
    Config::opus = 0;
  }
  // Opus Discovery: the same page-0 window and the late M1 traps; one of the two.
  if (Config::opus && Opus::machineOk(Config::arch, Config::romSet)) {
    if (Config::esxdos || Config::mb02 || Config::betadisk || Config::plusd)
      Debug::log("setup: Opus on - esxDOS / MB-02+ / Betadisk / Plus D off");
    Config::esxdos = 0;
    Config::mb02 = false;
    Config::betadisk = false;
    Config::plusd = 0;
  }
  if (Config::plusd && PlusD::machineOk(Config::arch, Config::romSet) &&
      (Config::esxdos || Config::mb02 || Config::betadisk)) {
    Debug::log("setup: Plus D on - esxDOS / MB-02+ / Betadisk off");
    Config::esxdos = 0;
    Config::mb02 = false;
    Config::betadisk = false;
  }

  // The live page count is derived from the persisted pick HERE and nowhere else: the arch
  // for this boot is final and nothing has sized a page strip yet. Murmuzavr extended RAM
  // is Pentagon-only hardware (the #AFF7 plane latch), and it is expensive — 2048 pages
  // cost ~32 KB of SRAM bookkeeping plus their share of the PSRAM page budget. Without
  // this clamp a "Profi + MZ 32 MB" config OOM-panicked in setup() (hw 2026-07-29: Profi
  // spends another 80 KB of its own, incl. the 16 KB DS80 colour SRAM, so the WD1793 track
  // buffer no longer fit) — with no way to reach the menu and undo it. Config::mem_pg_cnt
  // keeps the pick, so coming back to Pentagon does not need it re-entered; the menu's
  // resolveConstraints() clears it for real — with a note and the reboot prompt — at the
  // first commit made on another machine.
  // TS-Conf's RAM is a fixed 4 MB (Config::TSCONF_PAGES), NOT the
  // Murmuzavr field — so a user's Murmuzavr setting survives a trip through
  // TS-Conf. Config::wantedPages() is the single source of this decision;
  // the requestMachine/MachineSwitch reboot boundary compares against it.
  MEM_PG_CNT = Config::wantedPages(Config::arch);
  if (Config::arch != A_TSCONF && Config::mem_pg_cnt > 64 && MEM_PG_CNT == 64 &&
      Config::mem_pg_cnt != MEM_PG_CNT) {
    Debug::log("setup: Murmuzavr %u pages dropped — %s is not Pentagon",
               (unsigned)Config::mem_pg_cnt, archToStr(Config::arch));
    Debug::log2SD("setup: MEM_PG_CNT %u -> 64 (arch=%s, Murmuzavr is Pentagon-only)",
                  (unsigned)Config::mem_pg_cnt, archToStr(Config::arch));
  }
  // Scorpion GMX is a 2 MB machine (7-bit page: DFFD<<4 | 1FFD.D4<<3 | 7FFD 0-2)
  // AND its 640x200 mode reads attributes from bitmap-page+64 (pages 121/123) —
  // both need the full 128-page strip regardless of the Murmuzavr pick. GMX
  // requires live QSPI (butter) PSRAM (requestMachine falls the pick back to
  // Yellow otherwise), so don't grow the strip without it.
  if (Config::arch == A_SCORP && isScorpGmxRomset(Config::romSetScorp) && MEM_PG_CNT < 128 &&
      butter_psram_size() > 0)
    MEM_PG_CNT = 128;

  // Spectrum Next needs its 1.75MB RAM (plus the 72K ROM region) in butter
  // PSRAM. The ROMs assigned for A_NEXT are the 128K pair, so the fallback
  // only has to relabel the machine.
  if (Config::arch == A_NEXT && butter_psram_size() < (2u << 20)) {
    Debug::log2SD("setup: Next requires 2MB+ butter PSRAM, falling back to 128K");
    Config::arch = A_128K;
    Config::romSet = R_128K;
    Config::romSet128 = R_128K;
    zxWindowOrReboot("Next -> 128K (butter)");   // never fires: zxWin tests the same rule
  }
  // Backstop for the overlay decision above: the Next cannot run without the
  // zxnDMA code. The heap has barely grown by now, so the claim normally
  // succeeds; if it does not, fall back rather than jump into heap data.
  // claimDmaRegs, NOT claimForDma: the classic byte loop's window is the one the
  // Next never runs, so it must not gate the machine (2026-10-11).
  if (Config::arch == A_NEXT && (!CodeOverlay::claimDmaRegs() || !CodeOverlay::claimForNext())) {
    Debug::log2SD("setup: Next needs the Z80 DMA / renderer code windows, heap took one - falling back to 128K");
    Config::arch = A_128K;
    Config::romSet = R_128K;
    Config::romSet128 = R_128K;
    zxWindowOrReboot("Next -> 128K (code windows)");
  }
  // Next / eLeMeNt ZX: esxDOS is whatever Devices > esxDOS holds. MachineSwitch sets
  // DivSD (raw card) on ENTRY, the mode NextZXOS boots from; a later Off / DivMMC /
  // DivIDE is the user's pick and survives the reboot (owner, 2026-11-02).
  // eLeMeNt ZX: no Beta; MB-02+ is the SetUp's call (e_zxi_001 = 02, Elm::bootSettings).
  if (Config::isElm()) {
    Config::betadisk = false;
  }
  // ZX Next: no Beta Disk and no Z-Controller (neither is in its menus). A pick left on
  // by the machine before the switch still armed the TR-DOS traps / the #77/#57 decode
  // and mounted the drives (hw 2026-12-01: ANP2 ran with both). Not persisted as the
  // user's choice on other machines: MachineSwitch re-enables them where they are
  // mandatory, and Config keeps the drive paths (s_betaDiskFile).
  if (Config::arch == A_NEXT && (Config::betadisk || Config::zcontroller)) {
    Debug::log("setup: Next - Beta Disk / Z-Controller off (betadisk=%d zc=%d)",
               (int)Config::betadisk, (int)Config::zcontroller);
    Debug::log2SD("setup: Next - Beta Disk / Z-Controller off (betadisk=%d zc=%d)",
                  (int)Config::betadisk, (int)Config::zcontroller);
    Config::betadisk = false;
    Config::zcontroller = false;
  }

  //=======================================================================================
  // INIT PS/2 KEYBOARD
  //=======================================================================================

  // Scroll Lock LED = keyboard game mode
  PS2Controller.keyboard()->setLEDs(false, false, Config::kbdJoy);

  // Set TAB and GRAVEACCENT behaviour
  if (Config::TABasfire1) {
    ESPectrum::VK_ESPECTRUM_FIRE1 = fabgl::VK_TAB;
    ESPectrum::VK_ESPECTRUM_FIRE2 = fabgl::VK_GRAVEACCENT;
    ESPectrum::VK_ESPECTRUM_TAB = fabgl::VK_NONE;
    ESPectrum::VK_ESPECTRUM_GRAVEACCENT = fabgl::VK_NONE;
  } else {
    ESPectrum::VK_ESPECTRUM_FIRE1 = fabgl::VK_NONE;
    ESPectrum::VK_ESPECTRUM_FIRE2 = fabgl::VK_NONE;
    ESPectrum::VK_ESPECTRUM_TAB = fabgl::VK_TAB;
    ESPectrum::VK_ESPECTRUM_GRAVEACCENT = fabgl::VK_GRAVEACCENT;
  }

  //=======================================================================================
  // BOOTKEYS: Read keyboard for 200 ms. checking boot keys
  //=======================================================================================

  // printf("Waiting boot keys\n");
  bootKeyboard();
  // printf("End Waiting boot keys\n");

  //=======================================================================================
  // MEMORY SETUP
  //=======================================================================================
  Debug::log("setup: MEMORY SETUP begin, freeHeap=%u", getFreeHeap());
  Debug::log2SD("setup: MEMORY SETUP begin, freeHeap=%u", (unsigned)getFreeHeap());
  if (ext_ram_exist) {
    mem_desc_t *temp = MemESP::ram;
    MemESP::ram = new mem_desc_t[MEM_PG_CNT + 2];
    memcpy(MemESP::ram, temp, sizeof(mem_desc_t) * 8);
    Debug::log("setup: after memcpy: ram5=%p ram7=%p", MemESP::ram[5].direct(), MemESP::ram[7].direct());
    // RP2350: pages 0-3 pre-bound to static `pages0123`, pages 4,6 to
    // `pages46`, pages 5,7 to `pages57` (MemESP.cpp). Skip assign_ram so we
    // don't overwrite the static buffers. Pages 5,7 historically not
    // counted in ram_pages — keep that behaviour.
    ram_pages += 4;
    ram_pages += 2;
    // Pages whose SRAM the framebuffer took (donateZxPagesToFb): re-bind them to
    // butter FIRST, before anything below can hand their old pointer around. From
    // here on nothing may read the static array behind them as ZX RAM. The order
    // keeps 5/7 (and 4/6) ADJACENT in butter, as the static arrays were: ZipExtract's
    // tightest-board fallback borrows ram[5] as a 32 KB inflate dictionary.
    static const uint8_t kOrder[8] = { 0, 1, 2, 3, 4, 6, 5, 7 };
#if ELM_CODE_OVERLAY
    if (CodeOverlay::elmResident()) s_fbPages |= 0xA0u;   // the .elmovl window sits in pages57: never ZX RAM then
#endif
    Debug::log("setup: pages to butter: %02X", (unsigned)s_fbPages);
    for (int k = 0; k < 8; ++k) {
      const int i = kOrder[k];
      if (!(s_fbPages & (1u << i))) continue;
      assign_ram(i, /*butterOnly=*/true);
      --ram_pages;
    }
    // Add pages 1,2,3 to the LRU pool using their existing static SRAM buffers.
    // Without this the pool is empty on SPI-PSRAM and SWAP-only boards (pages 8+
    // are assign_vram/PSRAM_SPI, never pooled), so _sync() can never find an
    // eviction victim → MB-02 SRAM sync(0) returns NULL → applyMapping() falls
    // back to ROM → BS-DOS crashes on every page switch. A page re-bound to
    // butter above is already locked out of the pool.
    if (!(s_fbPages & (1u << 1))) MemESP::ram[1].assign_ram(MemESP::ram[1].direct(), 1, false);
    if (!(s_fbPages & (1u << 2))) MemESP::ram[2].assign_ram(MemESP::ram[2].direct(), 2, false);
    if (!(s_fbPages & (1u << 3))) MemESP::ram[3].assign_ram(MemESP::ram[3].direct(), 3, false);
    Debug::log("setup: ext_ram: pages 0-7 done, freeHeap=%u", getFreeHeap());
    if (Config::arch == A_NEXT) {
      // Next mode: 8K page table over static SRAM (banks 0-7) + butter PSRAM
      // carve-out (banks 8-111 + the 72K ROM region). Legacy extended pages
      // are not allocated; Murmuzavr stays clamped to 64 above.
      // (esxDOS is not forced here any more: see the Next / eLeMeNt note above.)
      if (MemESP::buildNextRam()) {
        bool roms = MemESP::loadNextRoms();
        Debug::log("setup: Next RAM carved, ROMs %s",
                   roms ? "loaded from SD" : "not found - 128K fallback ROM");
        Debug::log2SD("setup: Next RAM carved, ROMs %s",
                      roms ? "loaded from SD" : "not found - 128K fallback ROM");
        // TBBLUE boot chain: with the firmware on the card, power on through
        // the genuine sequence — embedded 8K FPGA bootrom → TBBLUE.FW →
        // config.ini → NextZXOS. Needs the divMMC SD ports (Config::esxdos).
        // Without TBBLUE.FW the direct enNextZX.rom boot above stays in force.
        if (Config::esxdos) {
            FILINFO fi;
            if (f_stat("/TBBLUE.FW", &fi) == FR_OK ||
                f_stat("/machines/next/TBBLUE.FW", &fi) == FR_OK)
                MemESP::nextBootRom = gb_rom_tbblue_loader;
        }
        Debug::log2SD("setup: Next boot chain: %s",
                      MemESP::nextBootRom ? "TBBLUE.FW (bootrom armed)"
                                          : "direct ROM");
      } else {
        Debug::log2SD("setup: Next RAM carve failed, falling back to 128K");
        Config::arch = A_128K;
        Config::romSet = R_128K;
        Config::romSet128 = R_128K;
        zxWindowOrReboot("Next -> 128K (RAM carve)");
        for (size_t i = 8; i < (MEM_PG_CNT + 2); ++i)
          assign_ram(i);
      }
    } else
    for (size_t i = 8; i < (MEM_PG_CNT + 2); ++i) {
      assign_ram(i);
    }
    Debug::log("setup: ext_ram: all pages done, freeHeap=%u", getFreeHeap());
    // Where MEM_PG_CNT pages actually landed + what the bookkeeping cost. Both matter
    // on a large Murmuzavr count: each page is a 12-byte descriptor plus its 4-byte slot
    // in ram[] (hence 16 B/page), and the butter/SPI split is what the Buffer arena and
    // GS get to divide up afterwards.
    Debug::log2SD("setup: pages ram=%d butter=%d spi=%d swap=%d (MEM_PG_CNT=%u, desc~%uKB)",
                  ram_pages, butter_pages, psram_pages, swap_pages, (unsigned)MEM_PG_CNT,
                  (unsigned)(((MEM_PG_CNT + 2) * 16u) >> 10));
    Debug::log("setup: ram5=%p ram7=%p diff=%d", MemESP::ram[5].direct(), MemESP::ram[7].direct(),
               (int)((uint8_t*)MemESP::ram[7].direct() - (uint8_t*)MemESP::ram[5].direct()));
    // TS-Conf residency check (the framebuffer-first pattern): every page should
    // be POINTER-backed — the render/DMA phases read arbitrary pages via
    // TsConf::pagePtr(), and an accessor/SD-swap page there is a null pointer.
    // The strip is a fixed 4 MB (Config::TSCONF_PAGES — the only size a ZX-Evo
    // has), so nothing can be halved: a short butter budget (a 4 MB NeoGS takes
    // its RAM off the top of the same chip) runs degraded — pagePtr answers
    // nullptr for the non-resident tail, ZX video falls back to page 5 — and the
    // user is told once.
    if (Config::arch == A_TSCONF && (psram_pages || swap_pages)) {
      Debug::log2SD("setup: TS-Conf %d of %u pages not pointer-backed (spi=%d swap=%d) - running degraded",
                    psram_pages + swap_pages, (unsigned)MEM_PG_CNT, psram_pages, swap_pages);
      OSD::bootNotice("TS-Conf: not enough PSRAM for 4 MB - RAM incomplete");
    }
  } else {
    Debug::log("setup: no ext_ram path, freeHeap=%u", getFreeHeap());
    // RP2350: pages 0-3 pre-bound to static `pages0123`, pages 4,6 to
    // `pages46` (MemESP.cpp). Pages 5,7 historically not counted.
    ram_pages += 4;
    ram_pages += 2;
    // The descriptor table still has to span MEM_PG_CNT + 2 entries: the static
    // `temp[8]` is only the first 8, and plenty of code walks or probes the whole
    // strip — powerOnRamFill(), the snapshot paths, and the Profi-layout marker
    // ram[56].memType() in requestMachine()/MachineSwitch::commit(). Reading those
    // past temp[8] was garbage: a POINTER there faked "Profi SRAM layout" and every
    // menu machine switch hard-reset, which on a card-less board also drops the
    // RAM-only config and lands back on 48K (owner 2026-11-18, Pentagon 128 on a
    // board with neither PSRAM nor SD). Pages 8+ get no backing: SWAP, served by
    // the swap file once a card appears; the menu offers no machine that needs them
    // until then (p_extRam).
    {
      mem_desc_t *temp = MemESP::ram;
      MemESP::ram = new mem_desc_t[MEM_PG_CNT + 2];
      for (size_t i = 0; i < 8; ++i) MemESP::ram[i] = temp[i];
      for (size_t i = 8; i < (MEM_PG_CNT + 2); ++i) {
        MemESP::ram[i].assign_vram(i, mem_type_t::SWAP);
        ++swap_pages;
      }
    }
    Debug::log("setup: no ext_ram: pages done, freeHeap=%u", getFreeHeap());
  }
  // Initialise every SRAM/butter-backed ZX RAM page to a DEFINED power-on
  // state. Without this the emulated RAM starts with build-dependent garbage:
  //  - RP2350 pages 0-7 live in the .ram_128k linker section, declared (NOLOAD),
  //    so the C runtime never zeroes them.
  //  - heap pages from `new unsigned char[]` are not zero-initialised either.
  // The leftover content is stable across power cycles for a given binary but
  // differs between builds (layout/boot writes change), which made halt2int's
  // floating-bus probe return a flaky Early/Unknown verdict that flipped from
  // build to build with no source change.  The defined state used to be all
  // zeros; it is now the DRAM wake-up pattern (powerOnDramFill above) so a cold
  // boot shows the real machine's checkerboard garbage until the ROM clears the
  // screen — still fully deterministic, which is all halt2int needs.  A warm
  // reset (F11 → ESPectrum::reset) keeps RAM contents, matching hardware.
  // PSRAM_SPI/SWAP pages are skipped (extended pages, not used by 48K; butter is
  // already cleared at boot).  Runs once at cold setup, before romset/snapshot load.
  // ...except on Karabas-Pro, whose ROMain draws its OWN boot screen instead of
  // clearing to BASIC: the wake-up checkerboard survives underneath it as visible
  // junk, so those romsets get the plain zero fill (equally deterministic).
  ESPectrum::powerOnRamFill();
  // Load romset
  Debug::log("setup: requestMachine begin, freeHeap=%u", getFreeHeap());
  Debug::log2SD("setup: requestMachine begin arch=%s romSet=%s freeHeap=%u",
                archToStr(Config::arch), romsetToStr(Config::romSet), (unsigned)getFreeHeap());
  Config::requestMachine(Config::arch, Config::romSet);
  Debug::log("setup: requestMachine done, freeHeap=%u", getFreeHeap());
  Debug::log2SD("setup: requestMachine done, freeHeap=%u", (unsigned)getFreeHeap());

  MemESP::page0ram = 0;
  MemESP::p3special = 0;
  Ports::port1FFD = 0;          // +3: normal paging, ROM 0, motors off
  ESPectrum::trdos = false;
  // Pentagon+Gluk: boot with Gluk ROM to install service monitor at 0xDB00
  // Profi: boot with SYS ROM (bank0), SYSEN=true — per ZXMAK2 BusReset() spec
  if (Config::romSet == R_PENT_GLUK || Config::romSet == R_128K_BY_GLUK)
      MemESP::romInUse = 3;
  else
      MemESP::romInUse = 0;
  if (Config::arch == A_PROFI) ESPectrum::trdos = true; // SYSEN
  // Profi CP/M: clear physical page 1 (ram[1]) so BDOS.BIN loading via the INI
  // driver lands in a known-zero state. The BOOTFDD self-install clears ram[5/6/58]
  // but deliberately skips ram[1] (it holds BOOTFDD.COM from TR-DOS). On butter-PSRAM
  // systems, stale data from a previous corrupted INI overflow (which can overwrite
  // page 1 if INTRQ never fires) causes page 1 code to be garbage on the next boot,
  // breaking the BDOS loading. Zeroing on every reset costs ~10ms but guarantees
  // that page 1 starts clean — the BIOS BDOS load then populates it correctly.
  if (Config::arch == A_PROFI) {
    uint8_t *p1 = MemESP::ram[1].direct();
    if (p1 && p1 >= (uint8_t*)0x11000000) {
      memset(p1, 0, 16384);
      Debug::log("[setup] Profi: cleared ram[1] (page1 for CP/M BDOS)");
    }
  }
  MemESP::bankLatch = 0;
  MemESP::videoLatch = 0;
  MemESP::romLatch = 0;
  MemESP::newSRAM = false;
  Debug::log("[setup] arch=%s romInUse=%d", archToStr(Config::arch), MemESP::romInUse);

  MemESP::plug16(0, MemESP::rom[MemESP::romInUse].direct(), false);
  MemESP::plug16(1, MemESP::ram[5].direct(),
                 !(Config::arch == A_P1024 || Config::arch == A_P512 || Config::isElmPentRaster() ||
                   Config::arch == A_PENT || Config::arch == A_PROFI ||
                   Config::arch == A_SCORP || Config::arch == A_ATM ||
                   Config::isLeningrad() || Config::isQuorum64() || Config::isHobbit()));   // no ULA: CPU and video share slots, no wait
  MemESP::plug16(2, MemESP::ram[2].sync(2), false);
  MemESP::plug16(3, MemESP::ram[MemESP::bankLatch].sync(3), false);

  if (Config::arch == A_NEXT && MemESP::nextRamReady) {
    NextReg::reset(true);
    // Match NR 07's reset value, just as ESPectrum::reset() does. Restoring
    // the generic NVS turbo above otherwise boots Next at up to 28 MHz
    // while NR 07 says 3.5 MHz (93 ms for the first frame on hardware).
    // CPU::reset() and VIDEO::Reset() below derive timing from this value.
    ESPectrum::multiplicator = 0;
    NextReg::contendRecalc();   // NextReg::reset ran at the OLD clock (TBBLUE turbo)
    MemESP::resetNextMapping();
  }

  // Pre-load STS 7.5 into RAM bank 7 at offset 0x1B00 (= 0xDB00 - 0xC000)
  // Gluk ROM writes 0x47 to port 0x7FFD selecting bank 7 for page 3, then
  // installs its service monitor there. We pre-populate it so STS is ready.
  // ALASM (0x8000) is loaded by Gluk after boot — ram[2] must stay clean.
  if (Config::romSet == R_PENT_GLUK || Config::romSet == R_128K_BY_GLUK) {
      uint8_t* page3 = MemESP::ram[7].direct();
      if (page3) memcpy(page3 + 0x1B00, gb_rom_sts75, sizeof(gb_rom_sts75));
  }

  // if (Config::arch == A_48K) MemESP::pagingLock = 1; else MemESP::pagingLock
  // = 0;
  MemESP::pagingLock = Config::arch == A_48K ? 1 : 0;

  ///    if (Config::slog_on) showMemInfo("RAM Initialized");

  // Always init DivMMC (load ROM) so it's ready if user enables from OSD later
  Debug::log2SD("setup: DivMMC::init begin, freeHeap=%u", (unsigned)getFreeHeap());
  DivMMC::init();
  Debug::log2SD("setup: DivMMC::init done, freeHeap=%u", (unsigned)getFreeHeap());
  // IDE/HDD (NEMO/PROFI schemes) — independent of DivMMC.
  IDE::init();
  // MC146818 RTC (Pentagon/Profi Mr Gluk TimeKeeper) — set register defaults.
  RTC::init();
  // MB-02+ disk interface (allocates SRAM in butter PSRAM after DivMMC)
  Debug::log2SD("setup: MB02::init begin");
  MB02::init();
  Debug::log2SD("setup: MB02::init done, enabled=%d freeHeap=%u",
                (int)MB02::enabled, (unsigned)getFreeHeap());
  // Z-Controller raw SD on ports 0x77/0x57: its own card (a window of the SD card or
  // an image) on DivMMC's SPI machine, beside esxDOS and MB-02+ (DivMMC.h)
  if (Config::zcontroller) {
    Debug::log2SD("setup: DivMMC::zc_init");
    DivMMC::zc_init();
  }
  // Booting a Karabas romset: ROMain's "Loading boot from SD" runs
  // karabas_boot.$c from the card root (read by the guest through the
  // Z-Controller, not by us) — put the bundled FATALL 0.26 there if the card
  // has none, so SD boot works on a fresh card without a manual copy.
  if (Config::arch == A_PROFI && isKarabasRomset(Config::romSet))
    FileUtils::ensureKarabasBoot();
  // Tiered buffer pools: carve PSRAM/SD-swap arenas from whatever the existing
  // consumers above (MemESP/Profi pages, DivMMC) have NOT claimed, reserving GS's
  // sample-RAM region via GS::configuredRamBytes(). Must run after those so the
  // boundaries are final, and BEFORE GS::init so GS's work/ring buffers can draw
  // from the butter arena. See Buffer.cpp.
  Buffer::initPools();
  {                             // FatFs LFN scratch (1.1 KB) from the boot heap to butter PSRAM
    const void* was = ff_lfn_buf();
    const int r = ff_lfn_to_cold();
    Debug::log("setup: FatFs LFN scratch %p -> %p (%d), freeHeap=%u", was, ff_lfn_buf(), r,
               (unsigned)getFreeHeap());
  }
  Elm::bootSettings();          // eLeMeNt ZX: the SetUp's FRAM settings (butter PSRAM holds the FRAM) before the video / audio come up

  // AFTER initPools: GS::init allocates its work RAM + DAC rings from the butter
  // arena (NEED_POINTER|PREFER_PSRAM), freeing ~32 KB SRAM on PSRAM boards. The
  // sample-RAM region it claims at the PSRAM top was already excluded from the arena.
  if (Config::gs_enabled) {
    uint32_t gs_ram = GS::configuredRamBytes();
    Debug::log2SD("setup: GS::init ram=%u", (unsigned)gs_ram);
    GS::init(gs_ram);
    Debug::log2SD("setup: GS::init done, freeHeap=%u", (unsigned)getFreeHeap());
  }

  // ATM / ZX-Evo ROM pages: the overlay pages are flattened into the butter arena.
  // Claimed HERE, before the GM.DLS bank: with NeoGS on a ZX-Evo (4 MB strip) the
  // arena is ~2.2 MB and a 1.6 MB bank loaded first left no room for them, so the
  // machine ran its ROMs unpatched (hw 2026-10-05). Atm::reset() re-runs it.
  if (Config::arch == A_ATM) Atm::resolveRoms();

  // TS-Conf VDAC2 (FT812): 1 MB RAM_G + the synthesized ROM fonts + the chip state
  // out of the butter arena (Buffer::pageBudget reserved them). A board without
  // QSPI PSRAM cannot hold it — the option is under the TS-Conf page, which is
  // only offered on such boards, but a persisted pick can arrive from elsewhere.
  if (Config::arch == A_TSCONF && Config::tsconf_vdac2) {
    Ft812::clockUs = []() -> uint64_t { return time_us_64(); };
    Ft812::intHook = TsConf::ftIntRaise;
    Ft812::swapPollHook = TsConf::ftSwapPoll;
    // FlashRoms::romsUsable(): the FT812 code lives in .psramroms (cmake/memory-layout.cmake).
    const bool ok = butter_psram_size() != 0 && FlashRoms::romsUsable() &&
      Ft812::init(gb_rom_0_sinclair_48k + 0x3D00,
                  [](size_t n, bool psram) -> void* { return Buffer::palloc(n, Buffer::NEED_POINTER | (psram ? Buffer::PREFER_PSRAM : 0)); },
                  [](void* p) { Buffer::pfree(p); });
    if (!ok) OSD::bootNotice("VDAC2 (FT812) off: no PSRAM for its 1 MB RAM_G");
    Debug::log2SD("setup: Ft812::init %s, freeHeap=%u", ok ? "ok" : "FAILED", (unsigned)getFreeHeap());
  }

  // ZXM-MoonSound: the YMF278B's 2 MB ROM + 1 MB SRAM out of the butter arena
  // (Buffer::pageBudget reserved them), before the GM.DLS bank takes its share.
#if MOONSOUND
  if (Config::moonsound) moonSoundInit();
#endif
  // PI-CARD MUSICA: its ring (SRAM) and lock; the file buffers come per session.
  if (Config::pimusica) {
    if (const char* why = PiMusica::init()) {
      Debug::log("[PIMUS] off: %s", why);
      OSD::bootNotice("PI-CARD MUSICA off: needs QSPI PSRAM");
    }
  }

  // GM.DLS MIDI bank: load into butter PSRAM (preferred) or provision the flash
  // partition from SD. MUST be here — AFTER initPools() (the PSRAM arena is now
  // final) and BEFORE VIDEO::Init(): a flash erase disables XIP for the whole QMI
  // (flash CS0 + PSRAM CS1), so once the HDMI engine streams the framebuffer out of
  // XIP-PSRAM it would stall the bus and hang. Still single core (core1 launches
  // later in main()). No-op unless GM.DLS mode (Config::midi==4) is selected.
  // Called even with no card: a 16 MB image then binds its built-in bank.
  MidiSynth::provisionAtBoot();

  //=======================================================================================
  // VIDEO
  //=======================================================================================
  // SELECT_VGA is already resolved (resolveVideoOutput(), right after Config::load)
  // and the framebuffer is normally already claimed — see VIDEO::reserveFrameBuffer.
  Debug::log("setup: VIDEO::Init begin, freeHeap=%u largest=%u",
             (unsigned)getFreeHeap(), (unsigned)getLargestAllocatable());
  Debug::log2SD("setup: VIDEO::Init begin, freeHeap=%u largest=%u",
                (unsigned)getFreeHeap(), (unsigned)getLargestAllocatable());
  VIDEO::Init();
  Debug::log("setup: VIDEO::Init done, freeHeap=%u", getFreeHeap());
  Debug::log2SD("setup: VIDEO::Init done, freeHeap=%u", getFreeHeap());
  VIDEO::Reset();
  Debug::log2SD("setup: VIDEO::Reset done");

  Debug::log("setup: AUDIO section begin, freeHeap=%u", getFreeHeap());
  Debug::log2SD("setup: AUDIO section begin, freeHeap=%u", (unsigned)getFreeHeap());
  //=======================================================================================
  // AUDIO
  //=======================================================================================
  // Set samples per frame and AY_emu flag depending on arch
    // The TC2068 has an AY-3-8912 SOLDERED IN, on its own ports #F5/#F6 — it is
    // the machine, not the "AY on 48K" card Config::AY48 offers, so the setting
    // cannot switch it off (the user's AY48 pick is left alone for other 48Ks).
    AY_emu = Config::AY48 || Config::isTc2068();
    if (Config::arch == A_SAM) Config::SAA1099 = true;   // the SAM's SAA1099 is on the board
    SAA_emu = Config::SAA1099 || Config::isElm();
    Midi::enabled = Config::midi;
    BoardPins::bootNoticeConflict();
#if defined(MIDI_TX_PIN)
    // Yield the MIDI TX pin to ZiFi when it owns it (boot-time, after Config).
    if (BoardPins::zifiOwnsPin(g_board.midi_tx) || BoardPins::dbgUartOwnsPin(g_board.midi_tx)) Midi::enabled = 0;
#endif
    if (Midi::enabled) {
        Debug::log2SD("setup: Midi::init mode=%d", (int)Midi::enabled);
        Midi::init();
    }
    if (Config::dma_mode || Config::arch == A_NEXT) {   // the Next's zxnDMA is always on
        Debug::log2SD("setup: Z80DMA::reset");
        Z80DMA::reset();
    }
    // Profi on a board WITHOUT butter PSRAM forces ~80 KB of SRAM pages and OOMs at
    // VIDEO::Init if the NIC's rings are also up — so ZiFi stays down there. With
    // butter PSRAM the pages live in PSRAM and the rings are 2-4 KB (2026-10-01), so
    // Profi/Karabas keep the NIC (owner, 2026-10-14).
    // WiFi is deliberately NOT a condition: the NIC is the guest's serial port, and
    // with WiFi off it is a plain UART nobody but the guest writes to (see
    // Config::zifi_enabled). Requiring WiFi here was what made the ports read 0xFF
    // in that configuration.
    ZiFi::enabled = Config::zifi_enabled && !(Config::arch == A_PROFI && !butter_psram_size());
    if (ZiFi::enabled)
        ZiFi::init();

  // Scorpion Yellow: 69888 T/frame — numerically the 48K frame, so the 48K audio
  // branch is exact (the Pentagon branch would over-feed the DAC, see the reset()
  // twin). Scorpion Green (316-line frame) gets its own exact set below.
  if (Config::arch == A_NEXT) {
    nextAudioSet();   // the machine timing's set (48K / 128K / Pentagon / 60 Hz)
  } else if (Config::arch == A_SAM || (Config::arch == A_LYNX && Config::romSet == R_LYNX128)) {
    // SAM Coupe (and the Lynx 128K): 119808 T / 624 samples = 192 T a sample, 31250 Hz at 50.08 fps.
    samplesPerFrame = ESP_AUDIO_SAMPLES_48;
    audioOverSampleDivider = 32;
    audioAYDivider = 192;
    audioSampleDivider = 6;
    Audio_freq = ESP_AUDIO_FREQ_48;
    tstatesPerSampleFP = (TSTATES_PER_FRAME_SAM << 8) / ESP_AUDIO_SAMPLES_48;
  } else if (Config::arch == A_ENT || Config::arch == A_LYNX) {
    // Enterprise, Lynx 48K / 96K: 79872 T / 624 samples = 128 T a sample, 31250 Hz at 50.08 fps.
    samplesPerFrame = ESP_AUDIO_SAMPLES_48;
    audioOverSampleDivider = 32;
    audioAYDivider = 128;
    audioSampleDivider = 4;
    Audio_freq = ESP_AUDIO_FREQ_48;
    tstatesPerSampleFP = (TSTATES_PER_FRAME_EP << 8) / ESP_AUDIO_SAMPLES_48;
  } else if (Config::arch == A_48K || Config::arch == A_PROFI ||
      (Config::arch == A_SCORP && isScorpYellowTiming(Config::romSetScorp)) ||
      (Config::arch == A_ATM && !atmFrame316(Config::romSetAtm) && !Config::isEvoBase()) ||
      Config::isEvo48Raster() || Config::isElm48Raster() || Config::isQuorumKvRaster()) {
    samplesPerFrame = ESP_AUDIO_SAMPLES_48;
    audioOverSampleDivider = ESP_AUDIO_OVERSAMPLES_DIV_48;
    audioAYDivider = ESP_AUDIO_AY_DIV_48;
    audioSampleDivider = ESP_AUDIO_SAMPLES_DIV_48;

    Audio_freq = ESP_AUDIO_FREQ_48;
    tstatesPerSampleFP = (((Config::arch == A_SCORP && isKayRomset(Config::romSetScorp))
                               ? TSTATES_PER_FRAME_KAY : TSTATES_PER_FRAME_48) << 8)
                         / ESP_AUDIO_SAMPLES_48;   // (KAY: Unreal's 69887 T frame)
  } else if ((Config::arch == A_SCORP && !Config::isScorpEvo()) || (Config::arch == A_ATM && !Config::isEvoBase())) {   // (ATM: the 316-line ATM2; ScorpEvo falls to the Pentagon set)
    // Green PCB: 70784 T / 632 samples = exactly 31250 Hz at 49.4462 fps.
    samplesPerFrame = ESP_AUDIO_SAMPLES_SCORP_GR;
    audioOverSampleDivider = ESP_AUDIO_OVERSAMPLES_DIV_SCORP_GR;
    audioAYDivider = ESP_AUDIO_AY_DIV_SCORP_GR;
    audioSampleDivider = ESP_AUDIO_SAMPLES_DIV_SCORP_GR;

    Audio_freq = ESP_AUDIO_FREQ_SCORP_GR;
    tstatesPerSampleFP = (TSTATES_PER_FRAME_SCORPION_GR << 8) / ESP_AUDIO_SAMPLES_SCORP_GR;
  } else if (Config::isEvo60Raster()) {
    samplesPerFrame = ESP_AUDIO_SAMPLES_EVO60;
    audioOverSampleDivider = ESP_AUDIO_OVERSAMPLES_DIV_EVO60;
    audioAYDivider = ESP_AUDIO_AY_DIV_EVO60;
    audioSampleDivider = ESP_AUDIO_SAMPLES_DIV_EVO60;
    Audio_freq = ESP_AUDIO_FREQ_EVO60;
    tstatesPerSampleFP = (TSTATES_PER_FRAME_EVO60 << 8) / ESP_AUDIO_SAMPLES_EVO60;
  } else if (Config::arch == A_128K || Config::arch == A_ALF || Config::isEvo128Raster() || Config::isElm128Raster()) {
    samplesPerFrame = ESP_AUDIO_SAMPLES_128;
    audioOverSampleDivider = ESP_AUDIO_OVERSAMPLES_DIV_128;
    audioAYDivider = ESP_AUDIO_AY_DIV_128;
    audioSampleDivider = ESP_AUDIO_SAMPLES_DIV_128;
    Audio_freq = ESP_AUDIO_FREQ_128;
    tstatesPerSampleFP = (TSTATES_PER_FRAME_128 << 8) / ESP_AUDIO_SAMPLES_128;
  } else { /// if (Config::arch == A_P512 || Config::arch == A_PENT) {
    samplesPerFrame = ESP_AUDIO_SAMPLES_PENTAGON;
    audioOverSampleDivider = ESP_AUDIO_OVERSAMPLES_DIV_PENTAGON;
    audioAYDivider = ESP_AUDIO_AY_DIV_PENTAGON;
    audioSampleDivider = ESP_AUDIO_SAMPLES_DIV_PENTAGON;
    Audio_freq = ESP_AUDIO_FREQ_PENTAGON;
    tstatesPerSampleFP = (TSTATES_PER_FRAME_PENTAGON << 8) / ESP_AUDIO_SAMPLES_PENTAGON;
  }

  audioCOVOXDivider = audioAYDivider;

  Debug::log("setup: init_sound begin");
  Debug::log2SD("setup: init_sound begin arch=%s freq=%d", archToStr(Config::arch), (int)Audio_freq);
  init_sound();
  pcm_setup(Audio_freq);
  Debug::log("setup: audio init done, freeHeap=%u", getFreeHeap());
  Debug::log2SD("setup: audio init done, freeHeap=%u", (unsigned)getFreeHeap());

  if (Config::tape_player) {
    AY_emu = false; // Disable AY emulation if tape player mode is set
    SAA_emu = false;
    ESPectrum::aud_volume = ESP_VOLUME_MAX;
  } else
    ESPectrum::aud_volume = Config::aud_volume;

  pwm_audio_set_volume(aud_volume);

  // AY Sound — chip0 is always-on (required by 128K/Pentagon).
  // chip1 (TurboSound second AY) is allocated on demand by TurboSubsys.
  Debug::log("setup: AY init begin, freeHeap=%u", getFreeHeap());
  Debug::log2SD("setup: AY init begin");
  chip0.init();
  chip0.set_sound_format(Audio_freq, 1, 8);
  chip0.set_stereo(AYEMU_MONO, NULL);
  chip0.reset();
  nextChip2Init();
  if (Config::arch == A_PROFI) Profi::clockAudio();   // DS80 3.0 MHz: dividers + AY 1.5 MHz
  Debug::log("setup: AY init done, freeHeap=%u", getFreeHeap());
  Debug::log2SD("setup: AY init done");

  // Optional audio subsystems: alloc memory only if their Config flag is set.
  // MB02 / DivMMC were already initialized above (they need MemESP ready) —
  // sync our subsystem flags to reflect that state.
  // tape_player mode disables AY/SAA emulation regardless of Config (see below).
  Debug::log2SD("setup: Subsystems::request begin tape_player=%d turbo=%d covox=%d SAA=%d midi=%d freeHeap=%u",
                (int)Config::tape_player, (int)Config::turbosound, (int)Config::covox,
                (int)Config::SAA1099, (int)Config::midi,
                (unsigned)getFreeHeap());
  TurboSubsys::request(!Config::tape_player &&
                       (Config::twoAyChips() || Config::arch == A_NEXT));
  CovoxSubsys::request(Config::covox != 0 || Config::soundriveEnabled() ||
                       Config::arch == A_NEXT || Config::isElm());   // Next, Element DAC ports
  PitSubsys::request(Z80Ops::isByte);
  SaaSubsys::request(!Config::tape_player && (Config::SAA1099 || Config::isElm()));
  // Not on the Next: its three AYs have no FM half and NextPorts::ayWrite never
  // reaches one, but an enabled TSFM still ran both YM2203s (flash code) at every
  // AY catch-up — ~13 us per AY data write under a CTC "SID" player (Fluid, hw
  // 2026-11-15) — and held their objects + buffer on a heap with no room left.
  TsfmSubsys::request(!Config::tape_player && Config::tsfm != 0 && Config::arch != A_NEXT);
  // Backstop for the menu/MachineSwitch rule: on TS-Conf the VGM player (Wild
  // Commander's) drives OPL3 + AY + SAA only — OPLL and SN never allocate there.
  if (Config::arch == A_TSCONF) { Config::ym2413 = 0; Config::sn76489 = 0; }
  OplSubsys::request(!Config::tape_player && (Config::opl3 != 0 || Config::moonsound));
  OpllSubsys::request(!Config::tape_player && Config::ym2413 != 0);
  CmsSubsys::request(!Config::tape_player && Config::cms != 0);
  SnSubsys::request(!Config::tape_player && Config::sn76489 != 0);
  MidiSubsys::request(Config::midi != 0);
  DmaSubsys::request(Config::dma_mode != 0);
  Mb02Subsys::syncFromState();
  DivMmcSubsys::syncFromState();
  IdeSubsys::syncFromState();   // IDE::init() already ran above
  Debug::log2SD("setup: Subsystems::applyPending begin, freeHeap=%u", (unsigned)getFreeHeap());
  Subsystems::applyPending();
  Debug::log2SD("setup: Subsystems::applyPending done, freeHeap=%u", (unsigned)getFreeHeap());
  // MGT Plus D: after the page-0 interfaces settled (MB02::init / DivMMC drop the
  // page-0 window when off); paged in, so the machine starts in G+DOS as on hardware.
  PlusD::init();
  PlusD::reset();
  Opus::init();
  Opus::reset();
  If1::init();
  If1::reset();
  Multiface::init();
  Multiface::reset();

  // Init tape
  Debug::log("setup: Tape init begin, freeHeap=%u", getFreeHeap());
  Debug::log2SD("setup: Tape init begin");
  Tape::Init();
  Tape::tapeFileName = "none";
  Tape::tapeStatus = TAPE_STOPPED;
  Tape::SaveStatus = SAVE_STOPPED;
  Tape::romLoading = false;
  Debug::log("setup: Tape init done, freeHeap=%u", getFreeHeap());
  Debug::log2SD("setup: Tape init done");

  // Init CPU
  Debug::log("setup: Z80 create begin, freeHeap=%u", getFreeHeap());
  Debug::log2SD("setup: Z80 create begin");
  Z80::create();

  // Set Ports starting values
  for (int i = 0; i < 128; i++)
    Ports::port[i] = 0xBF;
  if (Config::joyLive() == JOY_KEMPSTON)
    Ports::port[Config::kempPortLive()] = 0; // Kempston
  if (Config::joystick == JOY_FULLER)
    Ports::port[0x7f] = 0xff; // Fuller

  // Init disk controller
  Debug::log("setup: WD1793 reset begin, freeHeap=%u", getFreeHeap());
  Debug::log2SD("setup: WD1793 reset begin");
  // Primary Betadisk drive always needs its track buffer. The MB-02 drive's
  // buffer is allocated/freed on demand via Mb02Subsys (saves ~12.5 KB SRAM
  // while MB-02 is disabled, which is the default). Runs AFTER
  // Buffer::initPools, so on butter-PSRAM boards the buffer lands in the
  // butter arena instead of the SRAM heap (rvmWD1793AllocTrackBuf).
  rvmWD1793AllocTrackBuf(&fdd);
  rvmWD1793Reset(&fdd);
  // The +3's uPD765. Allocates nothing until a .dsk is mounted, so a session on any
  // other machine pays only the controller struct.
  Plus3Fdc::init();
  Debug::log("setup: WD1793 reset done, freeHeap=%u", getFreeHeap());
  Debug::log2SD("setup: WD1793 reset done");

  // Reset cpu
  Debug::log("setup: CPU reset begin, freeHeap=%u", getFreeHeap());
  Debug::log2SD("setup: CPU reset begin");
  CPU::reset();
  VIDEO::Reset(); // Re-run after CPU::reset() so Z80Ops flags are correct

  // KR580VI53 (8253 PIT) — reset to silent state
  if (Z80Ops::isByte && PitSubsys::enabled) {
    memset(Ports::pitChannels, 0, sizeof(Ports::pitChannels));
  }

  Debug::log("setup: CPU reset done, freeHeap=%u", getFreeHeap());
  Debug::log2SD("setup: CPU reset done");
  Debug::log("setup: Config::loadDiskMounts begin, freeHeap=%u", getFreeHeap());
  Debug::log2SD("setup: Config::loadDiskMounts begin, freeHeap=%u", (unsigned)getFreeHeap());
  if (FileUtils::fsMount) {
    Config::loadDiskMounts();
    // MB-02+ beside esxDOS: its boot EPROM takes page 0 only with a disk in drive A
    // (MB02::applyMapping), and the drives were loaded AFTER the reset above.
    if (MB02::enabled) MB02::applyMapping();
  }
  Debug::log("setup: Config::loadDiskMounts done, freeHeap=%u", getFreeHeap());
  Debug::log2SD("setup: Config::loadDiskMounts done, freeHeap=%u", (unsigned)getFreeHeap());

  // A Web-catalog .dsk launch that had to reboot to reach the +3 (MachineSwitch::commit
  // across the Profi SRAM boundary) left its auto-Enter request in scratch[1]; the disk
  // itself came back through loadDiskMounts above. Cleared unconditionally so a stale
  // tag can never fire on a later boot.
  if (watchdog_hw->scratch[P3BOOT_SCRATCH] == P3BOOT_TAG) {
    watchdog_hw->scratch[P3BOOT_SCRATCH] = 0;
    if (board_soft_boot() && Config::isPlus3() && Plus3Fdc::mounted(0)) {
      Debug::log("setup: +3 disk auto-start armed after reboot");
      plus3AutoBootArm();
    }
  }

  if (Config::arch == A_SAM) Sam::bootResume();
#if LYNX_ROM
  if (Config::arch == A_LYNX) LynxTape::launchResume();
#endif
  if (Config::arch == A_ENT) {
    Ep::launchResume();                     // a .COM launch that rebooted
    // The EXDOS ROM joins the bus at a reset while a disk is in a drive, and the
    // drives were loaded AFTER the machine reset above: reset again so EXOS finds it.
    if (EpFdc::anyMounted() && !Ep::exdosOn()) {
      Debug::log("setup: Enterprise disk mounted, reset into EXDOS");
      CPU::reset();
      VIDEO::Reset();
    }
  }

  // Re-reset MB-02 after disk mounts so boot EPROM starts with disks already inserted
  if (MB02::enabled && mb02_fdd.disk[0]) {
    Debug::log2SD("setup: MB02::reset (post-mount)");
    MB02::reset();
    Z80::reset();
  }

  // Profi first boot: run the full reset(0) path so the machine starts in the
  // SYS ROM (bank0) Service menu — identical to the F11 hard-reset / Alt-F11
  // "Service ROM" behaviour. The inline paging above sets the right banks but
  // not all the per-reset state, which left first boot dropping into 48K.
  // Skip when a snapshot is queued (LoadSnapshot below sets up its own state).
  if (Config::arch == A_PROFI && Config::ram_file == NO_RAM_FILE) {
    ESPectrum::reset(0);
  }

  LastRun::mute(false);  // a resumed snapshot names itself
  // Load snapshot if present in Config::
  Debug::log("setup: ram_file='%s'", Config::ram_file.c_str());
  Debug::log2SD("setup: ram_file='%s'", Config::ram_file.c_str());
  if (Config::ram_file != NO_RAM_FILE) {
    if (FileUtils::fsMount) {
      Debug::log2SD("setup: LoadSnapshot begin");
      Pss::bootResume = true;   // a .pss that rebooted to apply its settings must not loop
      LoadSnapshot(Config::ram_file, A_NONE, R_NONE);
      Pss::bootResume = false;
      Debug::log2SD("setup: LoadSnapshot done");
    }
    Config::last_ram_file = Config::ram_file;
    Config::ram_file = NO_RAM_FILE;
    if (FileUtils::fsMount)
      Config::save();
  }

  // Re-mount the tape remembered from a previous session (NVS) so it is present
  // at cold boot, the same way disk mounts are restored by loadDiskMounts above.
  LastRun::mute(true);
  Tape::LoadRemembered();
  LastRun::mute(false);

  // From here on a stick turning up is a hotplug, not the state we booted in.
  // The anchor has to be HERE and not in FileUtils::initFileSystem(): with a
  // card present nothing waits for USB there, and tuh_task() is pumped only
  // from the emulator loop (main.cpp) — so a stick already in the port cannot
  // even begin enumerating until this function has returned, and a window
  // measured from the mount would expire before the event it exists to
  // swallow (hw 2026-09-11: it announced itself on every boot and every F12).
  UsbMsc::armHotplug();

  // What a settings reboot compares against to pick the warm restart (OSD::esp_settings_reboot).
  Config::hwKeysSnapshot();

  // Last SRAM decision of the boot: everything else has taken its share, so the
  // Gigascreen prev-FB may now move from butter to the heap if there is room.
  VIDEO::gigascreenPreferSram();

  Debug::log("setup: COMPLETE, freeHeap=%u (LFN scratch @%p)", getFreeHeap(), ff_lfn_buf());
  CodeOverlay::logHeapRegions();
#if PERF_TRACE && PERF_HIST
  { extern void pcprof_start(); pcprof_start(); }   // PcProf.cpp: core0 PC sampling
#endif
  Debug::log2SD("setup: COMPLETE, freeHeap=%u", (unsigned)getFreeHeap());

  // Create loop function as task: it doesn't seem better than calling from
  // main.cpp and increases RAM consumption (4096 bytes for stack).
  // xTaskCreatePinnedToCore(&ESPectrum::loop, "loopTask", 4096, NULL, 1,
  // &loopTaskHandle, 0);
}

//=======================================================================================
// RESET
//=======================================================================================
// ── +3 disk auto-start (see ESPectrum.h) ────────────────────────────────────────
// Frame countdown in GUEST frames, so it lands at the same point of the +3 ROM's
// boot regardless of turbo / max speed. The 128 menu is up well before ~1.5 s on
// a real +3 (RAM test + copyright screen); 3 s leaves margin for the slower boot
// of a disk image that was just mounted. Enter is held for 4 frames — the ROM's
// key scanner needs to see it in two consecutive interrupts.
static int16_t s_p3boot_frames = 0;

void ESPectrum::plus3AutoBootArm() {
    watchdog_hw->scratch[P3BOOT_SCRATCH] = 0;       // a reboot request that never rebooted
    s_p3boot_frames = P3BOOT_DELAY_FRAMES + P3BOOT_HOLD_FRAMES;
}

void ESPectrum::plus3AutoBootArmAcrossReboot() {
    watchdog_hw->scratch[P3BOOT_SCRATCH] = P3BOOT_TAG;
}

void ESPectrum::plus3AutoBootTick() {
    if (s_p3boot_frames <= 0) return;
    // A user reset / machine switch while the countdown runs would otherwise press
    // Enter into whatever came up instead of the Loader menu.
    if (!Z80Ops::isP3 || !Plus3Fdc::mounted(0)) { s_p3boot_frames = 0; return; }
    --s_p3boot_frames;
    fabgl::Keyboard* kbd = PS2Controller.keyboard();
    if (!kbd) { s_p3boot_frames = 0; return; }
    if (s_p3boot_frames == P3BOOT_HOLD_FRAMES) kbd->injectVirtualKey(fabgl::VK_RETURN, true);
    else if (s_p3boot_frames == 0)             kbd->injectVirtualKey(fabgl::VK_RETURN, false);
}

// TS-Conf boot key: injected as held on EVERY frame of the window rather than
// once, because a reset's hotkey path empties the VK queue and the PS2cols ->
// Ports::port copy in processKeyboard is event-gated — a single "down" could be
// consumed before the matrix ever saw it. Re-injecting a held key is idempotent
// in m_VKMap and simply produces another event, i.e. another copy. TS-BIOS
// samples the key within its first frame; a 12-frame hold (~240 ms) gives it
// margin and is released long before Setup's own key scanner cares.
#define TSBOOT_HOLD_FRAMES 12
static int16_t s_tsboot_frames = 0;
static fabgl::VirtualKey s_tsboot_vk = fabgl::VK_NONE;

void ESPectrum::tsBootKeyArm(fabgl::VirtualKey vk) {
    s_tsboot_vk = vk;
    s_tsboot_frames = TSBOOT_HOLD_FRAMES;
    fabgl::Keyboard* kbd = PS2Controller.keyboard();
    if (kbd) kbd->injectVirtualKey(vk, true);
    // Press the ZX key in the matrix NOW as well: the injected VK reaches
    // Ports::port[] only on the next processKeyboard copy, a frame away, and a
    // WARM TS-BIOS START samples the key ~2 ms after reset (READ_NVRAM + CRC,
    // then `IN (#7FFE)`). Only the cold path — FDV_RES + the SD init that
    // pwr_up enables — was slow enough for the copy to land first (hw
    // 2026-09-06: Setup reachable after F12, never after F11). reset() keeps
    // rows 0-7, and the frame-by-frame re-injection keeps the copy consistent
    // until the release.
    if (vk == fabgl::VK_LCTRL || vk == fabgl::VK_RCTRL)        Ports::port[7] &= ~0x02;  // Symbol Shift
    else if (vk == fabgl::VK_LSHIFT || vk == fabgl::VK_RSHIFT) Ports::port[0] &= ~0x01;  // Caps Shift
}

void ESPectrum::tsBootKeyTick() {
    if (s_tsboot_frames <= 0) return;
    fabgl::Keyboard* kbd = PS2Controller.keyboard();
    if (!kbd || !Z80Ops::isTsconf) { s_tsboot_frames = 0; return; }
    if (--s_tsboot_frames > 0) kbd->injectVirtualKey(s_tsboot_vk, true);
    else                       kbd->injectVirtualKey(s_tsboot_vk, false);
}

// See resetForLoad() in the header: true only for the duration of a loader's
// reset, read by the GS block inside reset(uint8_t).
static bool s_reset_keeps_card = false;
void ESPectrum::resetForLoad()            { s_reset_keeps_card = true; reset();  s_reset_keeps_card = false; }
void ESPectrum::resetForLoad(uint8_t rom) { s_reset_keeps_card = true; reset(rom); s_reset_keeps_card = false; }

// Spectrum Next: the audio set of the frame NextReg::raster() describes. The
// sets are the classic machines' own (48K 624, 128K 625, Pentagon 640 samples;
// 60 Hz 524) — the Next used to fall into the Pentagon branch whatever its
// frame was (640 samples on a 70908 T frame).
// TurboSound Next third AY: allocated at Next boot only (the Next boundary
// reboots, so no teardown path is needed). Called by setup() AND reset(): it
// used to live in reset() alone, so after a cold boot (power-on, the RUN
// button) chips[2] stayed null until the first F11 and NextPorts::ayWrite sent
// every write for the third AY to chips[0] — TurboSound music came out garbled
// until F11 (hw 2026-10-21).
void ESPectrum::nextChip2Init() {
  if (Config::arch == A_NEXT && !chip2) {
    chip2 = new (std::nothrow) AySound(2);
    chips[2] = chip2;
  }
  if (chip2) {
    chip2->init();
    chip2->set_sound_format(Audio_freq, 1, 8);
    chip2->set_stereo(AYEMU_MONO, NULL);
    chip2->reset();
    ay_next_pan[0] = ay_next_pan[1] = ay_next_pan[2] = 3;
  }
  if (Config::arch == A_NEXT) NextPorts::psgModeApply();   // YM / AY tables (NR 0x06)
}

void ESPectrum::nextAudioSet() {
    const NextReg::Raster r = NextReg::raster();
    const uint32_t sif = (uint32_t)r.tpl * r.lines;
    if (r.hz60) {
        samplesPerFrame = ESP_AUDIO_SAMPLES_EVO60;
        audioOverSampleDivider = ESP_AUDIO_OVERSAMPLES_DIV_EVO60;
        audioSampleDivider = ESP_AUDIO_SAMPLES_DIV_EVO60;
        // The AY/Covox divider must not give MORE samples than samplesPerFrame:
        // the frame-end catch-up is gen_sound(samplesPerFrame - done) and a
        // negative count reached AySound's silent path as memset((size_t)-3),
        // wiping RAM (hw 2026-10-08, Pogie: 128K/+3 timing at 60 Hz = 228 x 261
        // = 59508 T, divider 113 -> 527 samples for 524; HDMI, USB and the
        // monitor all died on the switch to 60 Hz). ceil(frame / samples): 114
        // here, 112 for the 48K 60 Hz frame (224 x 262 = 58688, as EVO60).
        audioAYDivider = (unsigned char)((sif + ESP_AUDIO_SAMPLES_EVO60 - 1) / ESP_AUDIO_SAMPLES_EVO60);
        Audio_freq = ESP_AUDIO_FREQ_EVO60;
    } else if (r.kind == 0) {
        samplesPerFrame = ESP_AUDIO_SAMPLES_48;
        audioOverSampleDivider = ESP_AUDIO_OVERSAMPLES_DIV_48;
        audioAYDivider = ESP_AUDIO_AY_DIV_48;
        audioSampleDivider = ESP_AUDIO_SAMPLES_DIV_48;
        Audio_freq = ESP_AUDIO_FREQ_48;
    } else if (r.kind == 2) {
        samplesPerFrame = ESP_AUDIO_SAMPLES_PENTAGON;
        audioOverSampleDivider = ESP_AUDIO_OVERSAMPLES_DIV_PENTAGON;
        audioAYDivider = ESP_AUDIO_AY_DIV_PENTAGON;
        audioSampleDivider = ESP_AUDIO_SAMPLES_DIV_PENTAGON;
        Audio_freq = ESP_AUDIO_FREQ_PENTAGON;
    } else {
        samplesPerFrame = ESP_AUDIO_SAMPLES_128;
        audioOverSampleDivider = ESP_AUDIO_OVERSAMPLES_DIV_128;
        audioAYDivider = ESP_AUDIO_AY_DIV_128;
        audioSampleDivider = ESP_AUDIO_SAMPLES_DIV_128;
        Audio_freq = ESP_AUDIO_FREQ_128;
    }
    tstatesPerSampleFP = (sif << 8) / samplesPerFrame;
    audioCOVOXDivider = audioAYDivider;
    target = r.micros;
}

// Called from NEXTVID::EndFrame — inside CPU::loop, before the end-of-frame
// `tstates -= statesInFrame` — when the raster changed. The new frame length
// is folded into tstates so that subtraction leaves the same overshoot.
void ESPectrum::nextRasterApply() {
    VIDEO::nextRasterSet();
    const uint32_t old = CPU::statesInFrame;
    CPU::updateStatesInFrame();
    CPU::tstates = (uint32_t)((int32_t)CPU::tstates + (int32_t)(CPU::statesInFrame - old));
    nextAudioSet();
    VIDEO::pickMachineVideoMode();   // the display frame follows the raster (V-Sync pacing)
    NextReg::contendRecalc();        // contention window anchor + bank rule
    const NextReg::Raster r = NextReg::raster();
    Debug::log("NEXT raster: %s %u T x %u lines%s, %u us",
               r.kind == 0 ? "48K" : r.kind == 2 ? "Pentagon" : "128K/+3",
               (unsigned)r.tpl, (unsigned)r.lines, r.hz60 ? " (60 Hz)" : "", (unsigned)r.micros);
    nextRefreshCheckPending = true;
}

// Quorum 256..1024: the guest flipped #00 D2 (Pentagon / "Quorum" raster — the V5.0
// menu's "A - PENTAGON MODE"). Called from loop() right after CPU::loop, i.e. after the
// frame wrap: tstates is the small overshoot, so the frame length can change under it.
void ESPectrum::quorumRasterApply() {
    Quorum::rasterPending = false;
    if (!g_quorum) return;
    const bool kv = Config::isQuorumKvRaster();
    CPU::updateStatesInFrame();
    target = kv ? MICROS_PER_FRAME_48 : MICROS_PER_FRAME_PENTAGON;
    if (kv) {
        samplesPerFrame = ESP_AUDIO_SAMPLES_48;
        audioOverSampleDivider = ESP_AUDIO_OVERSAMPLES_DIV_48;
        audioAYDivider = ESP_AUDIO_AY_DIV_48;
        audioSampleDivider = ESP_AUDIO_SAMPLES_DIV_48;
        Audio_freq = ESP_AUDIO_FREQ_48;
        tstatesPerSampleFP = (TSTATES_PER_FRAME_48 << 8) / ESP_AUDIO_SAMPLES_48;
    } else {
        samplesPerFrame = ESP_AUDIO_SAMPLES_PENTAGON;
        audioOverSampleDivider = ESP_AUDIO_OVERSAMPLES_DIV_PENTAGON;
        audioAYDivider = ESP_AUDIO_AY_DIV_PENTAGON;
        audioSampleDivider = ESP_AUDIO_SAMPLES_DIV_PENTAGON;
        Audio_freq = ESP_AUDIO_FREQ_PENTAGON;
        tstatesPerSampleFP = (TSTATES_PER_FRAME_PENTAGON << 8) / ESP_AUDIO_SAMPLES_PENTAGON;
    }
    audioCOVOXDivider = audioAYDivider;
    VIDEO::quorumRasterSet();
    VIDEO::pickMachineVideoMode();   // the display frame follows the raster (V-Sync pacing)
    Debug::log("[QUORUM] raster %s", kv ? "Quorum 312 lines" : "Pentagon 320 lines");
}

bool ESPectrum::nextRefreshCheckPending = false;

// With V-Sync the display refresh paces the emulation, and a 50 Hz machine on a
// 60 Hz mode (or the reverse) runs at the wrong speed. The video mode is the
// user's pick — say so instead of switching it under them. Three things move
// the comparison: the Next's own 50/60 Hz (BIOS / NR 0x05), our video mode
// (reboot-class, so the first frame after boot re-checks) and V-Sync itself.
void ESPectrum::nextRefreshCheck() {
#ifdef VGA_HDMI
    if (Config::arch != A_NEXT || !Config::loopVsync()) return;
    extern bool SELECT_VGA;
    const uint8_t vm = Config::baseVideoMode(SELECT_VGA ? Config::vga_video_mode
                                                        : Config::hdmi_video_mode);
    const bool disp60 = vm == Config::VM_640x480_60 || vm == Config::VM_720x480_60;
    const bool next60 = NextReg::raster().hz60;
    if (disp60 != next60)
        OSD::notify(next60 ? " Next runs 60 Hz: pick a 60 Hz video mode "
                           : " Next runs 50 Hz: pick a 50 Hz video mode ",
                    LEVEL_WARN, 5000);
#endif
}

void ESPectrum::reset() {
  // Pentagon+Gluk: boot with Gluk ROM so it installs service monitor at 0xDB00
  // This matches real Pentagon hardware where Gluk always boots first
  uint8_t romInUse = 0;
  if (Config::romSet == R_PENT_GLUK || Config::romSet == R_128K_BY_GLUK)
      romInUse = 3;
  ESPectrum::reset(romInUse);
}

void ESPectrum::reset(uint8_t romInUse) {
  NexLaunch::cancel();
  MemESP::nextHotFlush();   // Next hot-page pool: write back, restart from what is mapped
#if PERF_TRACE
  PerfFdc::reset();
#endif
  Spec256::stop();
  Rzx::onReset();   // a reset ends an RZX playback (not the one its own snapshot load does)
  // esxDOS: the TC2068 runs its own build of the ROM; a machine switch ends here.
  DivMMC::romSync();
  // Ports. Keyboard rows 0-7 are deliberately NOT wiped: the matrix is
  // physical on real hardware, so keys held THROUGH a reset stay pressed —
  // the Byte's built-in ROM test is entered exactly that way (Ы+В+А = S+D+F
  // held while resetting; the dispatch reads #FDFE ~150 T-states after
  // reset). Wiping them here made that impossible: the PS2cols→port copy in
  // processKeyboard is event-gated, and the hotkey path returns (after
  // emptying the VK queue) before that copy runs, so held keys only
  // reappeared on the NEXT key event — long after the ROM had already
  // sampled the half-rows.
  for (int i = 8; i < 128; i++)
    Ports::port[i] = 0xBF;
  if (Config::joyLive() == JOY_KEMPSTON)
    Ports::port[Config::kempPortLive()] = 0; // Kempston
  else if (Config::joystick == JOY_FULLER)
    Ports::port[0x7f] = 0xff; // Fuller
  Ports::portAFF7 = 0;
  // Kempston wheel counter back to its power-up 0x0F, i.e. #FADF idles at 0xFF
  // again — the way out for software that reads any other value as a pressed
  // button, and the same way out the DIY interface's RESET line gives (DonNews
  // #19). X/Y are left alone: they are position, and no reset re-centres a mouse.
  mouseWheel = 0x0F;
  // The #FE latch: a machine reset must leave the machine as a cold boot does, and
  // at cold boot this is 0. It is not just the border colour — on Scorpion GMX its
  // low three bits are read BACK as BRD0/1/2 in bit 7 of the #7AFD / #78FD / #7EFD
  // register images, so a game's last border value leaked into the firmware's view
  // of its own paging state: the first #78FD read of the F11 boot came back 0x80
  // after one session and 0x00 after another (hw log 2026-08-31). Whatever else
  // differs between an F11 and a cold boot, it must not be this.
  Ports::resetBorderLatch();
  // If DS80 packed-pair HDMI mode was active before reset, disable it before
  // clearing DFFD — otherwise HDMI ISR keeps expanding bytes as pairs and the
  // normal-mode framebuffer renders as vertical scanline garbage.
  if (Ports::portDFFD & 0x80) {
    hdmi_set_profi_ds80_mode(false, nullptr, nullptr);
    Graphics8BitPalette::ds80_active = false; // leaving DS80 → raw ZX indices again
    // Clear framebuffer immediately after switching HDMI back to standard mode.
    // DS80 packed-pair slot values (0..254) in the framebuffer look like garbage
    // when re-read through the restored standard conv_color table.
    // VIDEO::Reset() won't clear it (profi_ds80_active is now false), so we
    // must do it here.  Fill with 0 = palette index BLACK in both standard and
    // DS80 modes.
    if (VIDEO::vga.frameBuffer) {
      for (int _y = 0; _y < (int)VIDEO::vga.yres; _y++)
        if (VIDEO::vga.frameBuffer[_y]) memset(VIDEO::vga.frameBuffer[_y], 0, VIDEO::vga.xres);
    }
    Debug::log("[RESET] DS80 off + FB cleared");
  }
  // GMX 640x200: same rule — tear down BEFORE the latches are cleared, or the
  // deferred EndFrame path never sees the off edge (see VIDEO::gmxForceOff).
  VIDEO::gmxForceOff();
  VIDEO::tsVideoForceOff();   // TS-Conf TEXT/16c: same rule (TsConf::reset clears VConfig below)
  // ...and the PS/2-keys override with it: a reset starts a new program, so the
  // keyboard goes back to the automatic verdict (and that is one more way out
  // for a user who forced the keys to the guest and wants the menu back).
  ZxEvoAvr::clearKeysOverride();
  Sam::clearKeysOverride();
  Ep::clearKeysOverride();
  Ep::launchAbort();          // a typed LOAD in progress dies with the BASIC it was for
#if LYNX_ROM
  LynxTape::launchAbort();
#endif
  VIDEO::timexHiresForceOff();// Timex hi-res 512x192: ditto (VIDEO::Reset zeroes timex_mode)
  VIDEO::blPairForceOff();    // borderless pair scaler: blRecalc re-arms it
  // Timex TC2068 SCLD: HSR = 0 and DEC bit 7 = 0, i.e. the whole 64 KB is HOME
  // again. A plugged-in DOCK cartridge deliberately SURVIVES a machine reset —
  // that is what a cartridge does, and it is how the HOME ROM finds and starts
  // it on the boot that follows.
  Timex::reset();
  Ports::portDFFD = 0;
  Ports::port1FFD = 0;   // Scorpion: reset clears the 1FFD latch (RAM0/service off)
  Ports::kay7FFDd7 = 0;  // (Nemo KAY 1 MB bit lives with it)
  // GMX: warm reset clears the whole register file (MAME machine_reset), the
  // ProfROM plane included; the 640x200 mode is torn down below with DS80's.
  Ports::gmxPort00 = 0;
  Ports::gmxPort78FD = 0;
  Ports::gmxPort7EFD = 0;
  Ports::gmxScrollLo = 0;
  Ports::gmxScrollHi = 0;
  Ports::gmxPlane = 0;
  Ports::gmxMagicShift = 0;
  Ports::portDFFDgmx = 0;
  // SMUC: the card sits on the ZX reset line — its SYS/FDD latches and the
  // NVRAM's I2C state machine go back to idle. The 2 KB image itself is the
  // battery-backed part and survives (as does the RTC's CMOS).
  Ports::smucReset();
  g_gmx_tap = false;
  // GMX deliberately does NOT clear guest RAM here — F11 is a RESET, not a power
  // cycle, and a real Scorpion's reset button leaves RAM alone. 2026-08-31 to
  // 2026-09-19 it DID (a `cleanup()` over every page, ~2 MB of memset), to force
  // the GMX firmware down its cold path after the game HQ had destroyed the
  // warm-boot state its monitor trusts in the 0xC000 window; that made F11
  // behave like F12 and was reverted on the owner's call. If the HQ hang comes
  // back, fix it at the cause, not by wiping the machine.
  Ports::serialMouseReset();
  // Profi SYSEN: boot into SYS ROM (bank0) with trdos=true to protect page0.
  // TS-Conf is deliberately NOT in this list: the ZX-Evo comes out of reset with
  // `dos_r = 0` (zmem.v) and MEMCONFIG = 0x04, i.e. window 0 shows ROM page[0]
  // LINEARLY, so TS-BIOS needs no DOS signal to be mapped. Forcing one here (as
  // this did until 2026-09-17) put the machine in the mapped Service-ROM state
  // instead, which looks identical until the BIOS runs code from RAM.
  ESPectrum::trdos = (Config::arch == A_PROFI && romInUse == 0);

  Debug::log("[reset] arch=%s romInUse=%d trdos=%d", archToStr(Config::arch), romInUse, (int)ESPectrum::trdos);
  // The [MACH reset] line is printed at the END of this function — here it would
  // show the state the reset is about to clear (hw 2026-10-13: "pagingLock=1
  // notMore128=1" on a line that claimed to describe the reset machine).
#if FDD_PORT_TRACE
  // g_fdcCmdCount gates the [WR→DIR]/[WR→RSTVEC]/[WR→CBIOS] write-count caps
  // in MemESP.h (only trace once real disk activity starts, skipping the
  // SYS-ROM self-test's memtest/buffer-clear noise). It's a plain static, so
  // without this it carries over across a soft reset within the same power
  // session — on a SECOND boot attempt it's already >0 from the FIRST one,
  // so the gate does nothing and the caps burn on self-test again. Reset it
  // here so every [RESET] gets a fresh budget for its own disk activity.
  extern uint32_t g_fdcCmdCount;
  g_fdcCmdCount = 0;
#endif
#if GMX_TRACE
  // Same reasoning as g_fdcCmdCount above: the 600-line budget is per SESSION, so
  // after a game has been loaded and run there is nothing left for the boot that
  // F11 starts — which is exactly the boot worth tracing. Re-arm it here.
  gmxTraceReset();
#endif
  // Memory
  MemESP::page0ram = 0;
  MemESP::p3special = 0;
  Ports::port1FFD = 0;          // +3: normal paging, ROM 0, motors off
  MemESP::romInUse = romInUse;
  MemESP::bankLatch = 0;
  MemESP::videoLatch = 0;
  MemESP::romLatch = 0;
  MemESP::newSRAM = false;
  // A reset clears #EFF7 on a Pentagon-1024SL, and D2 (notMore128 = "behave as a
  // 128K": the #7FFD D6/D7 page bits ignored, D5 a real lock) lives in it — yet
  // nothing here ever cleared it, so a session that had set it (Mr Gluk's
  // service ROM writes #EFF7 for its CMOS bit, D2 included) handed it to every
  // later reset AND every later machine switch: a Pentagon 1024 came up seeing
  // 128K and the lock then kept Pentagon::eff7Paging from ever clearing it
  // (hw 2026-10-13, P1024 + Gluk: "видно только 128"; the [MACH] line showed
  // notMore128=1 carried across machines). The register image follows it.
  MemESP::notMore128 = 0;
  Ports::portEFF7 = 0;
  // Reset clears #EFF7, so a guest-held CPU-speed override (EFF7 D4 on
  // Pentagon-1024SL, #028B on Profi) dies with it — back to the user's pick.
  if (ESPectrum::multiplicator != ESPectrum::multUser) {
    ESPectrum::multiplicator = ESPectrum::multUser;
    CPU::updateStatesInFrame();
  }

  MemESP::plug16(0, MemESP::rom[romInUse].direct(), false);
  MemESP::plug16(1, MemESP::ram[5].direct(),
                 !(Config::arch == A_P1024 || Config::arch == A_P512 || Config::isElmPentRaster() ||
                   Config::arch == A_PENT || Config::arch == A_PROFI ||
                   Config::arch == A_SCORP || Config::arch == A_ATM ||
                   Config::isLeningrad() || Config::isQuorum64() || Config::isHobbit()));   // no ULA: CPU and video share slots, no wait
  MemESP::plug16(2, MemESP::ram[2].sync(2), false);
  MemESP::plug16(3, MemESP::ram[0].sync(3), false);

  if (Config::arch == A_NEXT && MemESP::nextRamReady) {
    // Reset boots ROM0: romInUse survived the machine reset (hw: after a
    // NextZXOS soft reset the machine came up in ROM2, whose entry code
    // immediately requested another reset — 630ms restart loop)
    MemESP::romInUse = 0;
    MemESP::romLatch = 0;
    // A machine reset (F11) taken while TBBLUE.FW runs (config mode) is a
    // POWER-ON of the boot chain: the soft reset keeps config mode but not the
    // bootrom, so the firmware restarted at 0 over the config window with
    // nothing to boot from and hung (hw 2026-10-19). Re-arm it the way a cold
    // boot does; reset(false) below keeps the flags the hard reset sets.
    const bool cfgBoot = MemESP::nextConfigMode;
    if (cfgBoot) NextReg::reset(true);
    NextReg::reset(false);
    MemESP::resetNextMapping();
    // applyMMU only latches slots 0/1 while the bootrom is live; plug it (the
    // cold boot does this from MB02::init, which F11 does not run).
    if (cfgBoot) MemESP::applyNextConfigWindow();
    // divMMC restarts with the machine: automap off, $0000 boot trap
    // disarmed until the CPU leaves the reset vector (divMMC RAM survives —
    // NextZXOS keeps boot-stage state there across its soft resets)
    DivMMC::reset();
    // reg 0x07 resets to 3.5MHz — keep the live clock in step (CPU::reset
    // below re-derives the frame timings from this)
    multiplicator = 0;
    NextReg::contendRecalc();   // NextReg::reset ran at the OLD clock (TBBLUE turbo)
  }

  // Re-load STS 7.5 into RAM bank 7 at offset 0x1B00 (= 0xDB00 - 0xC000)
  if (Config::romSet == R_PENT_GLUK || Config::romSet == R_128K_BY_GLUK) {
      uint8_t* page3 = MemESP::ram[7].direct();
      if (page3) memcpy(page3 + 0x1B00, gb_rom_sts75, sizeof(gb_rom_sts75));
  }

  MemESP::pagingLock = Config::arch == A_48K ? 1 : 0;

  // Init disk controller
  rvmWD1793Reset(&fdd);
  if (MB02::enabled) MB02::reset();
  // Plus D: controller reset, G+DOS paged in on the 48K (PlusD::reset). Not for a
  // loader's reset (snapshot / tape / disk launch): what it loads runs in the
  // Spectrum ROM, and a .pss puts the interface's own paging back afterwards.
  Multiface::reset();   // first: it gives page 0 back to the disk interfaces below
  PlusD::reset();
  if (s_reset_keeps_card) PlusD::pageOut();
  Opus::reset();    // Opus Discovery: paged out, PIA + controller reset
  If1::reset();
  // A machine reset resets the controller but not the drives — the disks stay in,
  // exactly as they do when the reset button on a real +3 is pressed.
  Plus3Fdc::reset();
  // Without this, GS-Z80 keeps running (still streaming previous module's
  // samples from PSRAM) when ZX side reboots — leftover state collides with
  // the new player's load, producing random garbled audio.
  //
  // NeoGS is reset too, but through the card's own C_GRST path (GSCTR #33
  // bit7) rather than GS::reset(): registers and the GS-Z80 restart from ROM
  // while sample RAM survives, and the request is latched for core1 instead of
  // mutating s_cpu from here.
  //
  // This deviates from real hardware on purpose — a Spectrum reset does not
  // touch a real card, whose autonomous playback surviving a ZX reboot is an
  // advertised feature. It was also skipped here for a second, practical
  // reason: rebooting re-ran the fw's SD boot walk, and detection software
  // starting right after a ZX reset landed inside that window and reported
  // "GS not found" (hw log 2026-08-04). That window is gone as of 2026-08-06
  // (turbo-boot in pump(), the NgsSd read-ahead cache and the step() deadlock
  // fix between them made the boot no longer observable), and having F11 leave
  // the card running was the more confusing behaviour in practice — so the
  // authenticity is traded away deliberately. If "GS not found right after
  // F11" ever comes back, THIS is the first thing to undo.
  //
  // The host FIFOs are flushed immediately as well: ngs_warm_reset() clears
  // them too, but only once core1 picks the request up, and they emulate
  // single-byte latches whose leftovers must not reach the next ZX session.
  //
  // The MP3 decoder's memory goes back here too (~24 KB of SRAM + 33 KB of butter,
  // allocated on the first MD_SEND byte). Only NPL and the Z-Players ever stream
  // MP3, and whatever was streaming is exactly what this reset just killed — so
  // there is nothing left to hold it for, and the next session gets a fresh (and
  // possibly better-placed) allocation when it asks. The idle timer would get there
  // in ~30 s anyway; this makes it immediate.
  //
  // A LOADER's reset (resetForLoad: snapshot / .spg / disk launch) flushes the
  // host FIFOs but leaves the NeoGS running — that is what real hardware does
  // when a program is loaded, and the card's reboot cost the first ~6 s of
  // every TS-Conf demo (see the header). The MP3 decoder stays with it: the
  // card may still be streaming. Classic GS is reset on every path: its reset
  // is instant (ROM restart, no boot walk) and the leftover-state garbage that
  // motivated it shows up exactly when a new player LOADS.
  if (GS::enabled) {
    if (GS::neogs) {
      GS::hostIfaceFlush();
      if (!s_reset_keeps_card) { GS::ngsReset(); NgsMp3::releaseNow(); }
      else GS::launchStop();   // F5 launch: stop the old playback, no reboot (owner 2026-12-01)
    }
    else GS::reset();
  }
  // PI-CARD MUSICA: the plugin driving it is gone with the reset.
  if (g_pimus_on) PiMusica::reset();
  // The ATA device: only IDE::init() used to reset it, so a COLD boot handed the
  // guest a clean register file and F11 handed it whatever the last session had
  // left — a half-consumed sector transfer with DRQ still up, most of the time.
  // That asymmetry is exactly the difference between the +3e ROM finding its disk
  // at boot and not finding it after a reset. The images stay open (a reset is not
  // an eject); this is the device reset the interface's own RESET line would do.
  // NB until 2026-09-09 this line sat INSIDE the GS block, between `if (neogs)`
  // and its `else GS::reset()`: the classic GS was never reset while an IDE
  // scheme was selected, and the IDE was never reset while the GS was off.
  if (IDE::scheme != IDE::OFF) IDE::reset();

  Tape::tapeFileName = "none";
  if (Tape::tape.obj.fs != NULL) {
    f_close(&Tape::tape);
  }
  Tape::CSW_Close();   // a .csw decoder (~45 KB) goes with the file; LoadRemembered re-opens it
  Tape::EPTE_Close();
  Tape::tapeStatus = TAPE_STOPPED;
  Tape::tapePhase = TAPE_PHASE_STOPPED;
  // A JJ screen animation cut by F11 kept its flag for good: no ROM fast load and
  // no auto-start until F12 (hw 2026-10-24, La Formica). Same for the two
  // continuation flags — they describe the tape this reset just closed.
  Tape::jjScreenAnimating = false;
  Tape::pzxFlashCont = false;
  Tape::tapFlashCont = false;
  Tape::SaveStatus = SAVE_STOPPED;
  Tape::romLoading = false;

  // Empty audio buffers
  memset(overSamplebuf, 0, sizeof(overSamplebuf));
  memset(audioBuffer_L, 0, sizeof(audioBuffer_L));
  memset(audioBuffer_R, 0, sizeof(audioBuffer_R));
  lastCovoxVal = lastCovoxValR = lastaudioBit = 0;
  memset(Ports::sndriveLatch, 0, sizeof(Ports::sndriveLatch));
  Ports::sndriveUsed = 0;

  AY_emu = Config::AY48 || Config::isTc2068();   // built in on a TC2068 — see setup()
    if (Config::arch == A_SAM) Config::SAA1099 = true;   // the SAM's SAA1099 is on the board
    SAA_emu = Config::SAA1099 || Config::isElm();
    Midi::enabled = Config::midi;
    if (Midi::enabled) Midi::init();
    // dma.vhd: the DMA resets with the machine — on the Next even with
    // Config::dma_mode off (a paced transfer must not survive F11 / NR 02).
    if (Config::dma_mode || Config::arch == A_NEXT) Z80DMA::reset();

  // Set samples per frame and AY_emu flag depending on arch
  // Profi shares the 48K frame timing (69888 T / 624 samples) — it MUST take the
  // 48K branch here, exactly like setup() does. Otherwise it falls through to the
  // Pentagon branch (640 samples/frame) and over-feeds the 31250 Hz DAC by ~2.6%
  // (640*50.08fps = 32051 > 31250), causing ring overrun → periodic clicks/buzz.
  // Scorpion Yellow is the same 69888 T frame — same rule; Green (70784 T) gets
  // its own exact 632-sample set below.
  if (Config::arch == A_NEXT) {
    nextAudioSet();   // the machine timing's set (48K / 128K / Pentagon / 60 Hz)
  } else if (Config::arch == A_SAM || (Config::arch == A_LYNX && Config::romSet == R_LYNX128)) {
    // SAM Coupe (and the Lynx 128K): 119808 T / 624 samples = 192 T a sample, 31250 Hz at 50.08 fps.
    samplesPerFrame = ESP_AUDIO_SAMPLES_48;
    audioOverSampleDivider = 32;
    audioAYDivider = 192;
    audioSampleDivider = 6;
    Audio_freq = ESP_AUDIO_FREQ_48;
    tstatesPerSampleFP = (TSTATES_PER_FRAME_SAM << 8) / ESP_AUDIO_SAMPLES_48;
  } else if (Config::arch == A_ENT || Config::arch == A_LYNX) {
    // Enterprise, Lynx 48K / 96K: 79872 T / 624 samples = 128 T a sample, 31250 Hz at 50.08 fps.
    samplesPerFrame = ESP_AUDIO_SAMPLES_48;
    audioOverSampleDivider = 32;
    audioAYDivider = 128;
    audioSampleDivider = 4;
    Audio_freq = ESP_AUDIO_FREQ_48;
    tstatesPerSampleFP = (TSTATES_PER_FRAME_EP << 8) / ESP_AUDIO_SAMPLES_48;
  } else if (Config::arch == A_48K || Config::arch == A_PROFI ||
      (Config::arch == A_SCORP && isScorpYellowTiming(Config::romSetScorp)) ||
      (Config::arch == A_ATM && !atmFrame316(Config::romSetAtm) && !Config::isEvoBase()) ||
      Config::isEvo48Raster() || Config::isElm48Raster() || Config::isQuorumKvRaster()) {
    samplesPerFrame = ESP_AUDIO_SAMPLES_48;
    audioOverSampleDivider = ESP_AUDIO_OVERSAMPLES_DIV_48;
    audioAYDivider = ESP_AUDIO_AY_DIV_48;
    audioSampleDivider = ESP_AUDIO_SAMPLES_DIV_48;
    Audio_freq = ESP_AUDIO_FREQ_48;
    tstatesPerSampleFP = (((Config::arch == A_SCORP && isKayRomset(Config::romSetScorp))
                               ? TSTATES_PER_FRAME_KAY : TSTATES_PER_FRAME_48) << 8)
                         / ESP_AUDIO_SAMPLES_48;   // (KAY: Unreal's 69887 T frame)
  } else if ((Config::arch == A_SCORP && !Config::isScorpEvo()) || (Config::arch == A_ATM && !Config::isEvoBase())) {   // (ATM: the 316-line ATM2; ScorpEvo falls to the Pentagon set)
    samplesPerFrame = ESP_AUDIO_SAMPLES_SCORP_GR;
    audioOverSampleDivider = ESP_AUDIO_OVERSAMPLES_DIV_SCORP_GR;
    audioAYDivider = ESP_AUDIO_AY_DIV_SCORP_GR;
    audioSampleDivider = ESP_AUDIO_SAMPLES_DIV_SCORP_GR;
    Audio_freq = ESP_AUDIO_FREQ_SCORP_GR;
    tstatesPerSampleFP = (TSTATES_PER_FRAME_SCORPION_GR << 8) / ESP_AUDIO_SAMPLES_SCORP_GR;
  } else if (Config::isEvo60Raster()) {
    samplesPerFrame = ESP_AUDIO_SAMPLES_EVO60;
    audioOverSampleDivider = ESP_AUDIO_OVERSAMPLES_DIV_EVO60;
    audioAYDivider = ESP_AUDIO_AY_DIV_EVO60;
    audioSampleDivider = ESP_AUDIO_SAMPLES_DIV_EVO60;
    Audio_freq = ESP_AUDIO_FREQ_EVO60;
    tstatesPerSampleFP = (TSTATES_PER_FRAME_EVO60 << 8) / ESP_AUDIO_SAMPLES_EVO60;
  } else if (Config::arch == A_128K || Config::arch == A_ALF || Config::isEvo128Raster() || Config::isElm128Raster()) {
    samplesPerFrame = ESP_AUDIO_SAMPLES_128;
    audioOverSampleDivider = ESP_AUDIO_OVERSAMPLES_DIV_128;
    audioAYDivider = ESP_AUDIO_AY_DIV_128;
    audioSampleDivider = ESP_AUDIO_SAMPLES_DIV_128;
    Audio_freq = ESP_AUDIO_FREQ_128;
    tstatesPerSampleFP = (TSTATES_PER_FRAME_128 << 8) / ESP_AUDIO_SAMPLES_128;
  } else { /// if (Config::arch == A_P512 || Config::arch == A_PENT) {
    samplesPerFrame = ESP_AUDIO_SAMPLES_PENTAGON;
    audioOverSampleDivider = ESP_AUDIO_OVERSAMPLES_DIV_PENTAGON;
    audioAYDivider = ESP_AUDIO_AY_DIV_PENTAGON;
    audioSampleDivider = ESP_AUDIO_SAMPLES_DIV_PENTAGON;
    Audio_freq = ESP_AUDIO_FREQ_PENTAGON;
    tstatesPerSampleFP = (TSTATES_PER_FRAME_PENTAGON << 8) / ESP_AUDIO_SAMPLES_PENTAGON;
  }

  audioCOVOXDivider = audioAYDivider;

  init_sound();
  pcm_setup(Audio_freq);
  // A reset re-runs init_sound()/pcm_setup(), which can re-claim the shared audio
  // output pins (GP26/27 on MURM1_P2). If a live ESP/WiFi link is using them for
  // its UART, re-assert ownership so WiFi survives a machine reset (F11) instead of
  // dying until a full reboot.
  if (ZiFi::linkUp()) ZiFi::reclaimPins();

  if (Config::tape_player) {
    AY_emu = false; // Disable AY emulation if tape player mode is set
    SAA_emu = false;
  }

  // Reconfigure optional subsystems against current Config and apply
  // synchronously here (we're outside the main loop's frame boundary).
  TurboSubsys::request(!Config::tape_player &&
                       (Config::twoAyChips() || Config::arch == A_NEXT));
  CovoxSubsys::request(Config::covox != 0 || Config::soundriveEnabled() ||
                       Config::arch == A_NEXT || Config::isElm());   // Next, Element DAC ports
  PitSubsys::request(Z80Ops::isByte);
  SaaSubsys::request(!Config::tape_player && (Config::SAA1099 || Config::isElm()));
  // Not on the Next: its three AYs have no FM half and NextPorts::ayWrite never
  // reaches one, but an enabled TSFM still ran both YM2203s (flash code) at every
  // AY catch-up — ~13 us per AY data write under a CTC "SID" player (Fluid, hw
  // 2026-11-15) — and held their objects + buffer on a heap with no room left.
  TsfmSubsys::request(!Config::tape_player && Config::tsfm != 0 && Config::arch != A_NEXT);
  // Backstop for the menu/MachineSwitch rule: on TS-Conf the VGM player (Wild
  // Commander's) drives OPL3 + AY + SAA only — OPLL and SN never allocate there.
  if (Config::arch == A_TSCONF) { Config::ym2413 = 0; Config::sn76489 = 0; }
  OplSubsys::request(!Config::tape_player && (Config::opl3 != 0 || Config::moonsound));
  OpllSubsys::request(!Config::tape_player && Config::ym2413 != 0);
  CmsSubsys::request(!Config::tape_player && Config::cms != 0);
  SnSubsys::request(!Config::tape_player && Config::sn76489 != 0);
  MidiSubsys::request(Config::midi != 0);
  DmaSubsys::request(Config::dma_mode != 0);
  Subsystems::applyPending();

  // Reset AY emulation
  chip0.init();
  chip0.set_sound_format(Audio_freq, 1, 8);
  chip0.set_stereo(AYEMU_MONO, NULL);
  chip0.reset();
  if (chip1) {
    chip1->init();
    chip1->set_sound_format(Audio_freq, 1, 8);
    chip1->set_stereo(AYEMU_MONO, NULL);
    chip1->reset();
  }
  nextChip2Init();
  if (Config::arch == A_PROFI) Profi::clockAudio();   // DS80 3.0 MHz: dividers + AY 1.5 MHz

  // Reset the TurboSound FM halves. The sample rate can have changed with the
  // arch (48K/Profi run at 30469 Hz, Pentagon at 31250), and every phase and
  // envelope constant in an OPN core is derived from it.
  for (int i = 0; i < 2; i++) {
    if (opnfm[i]) { opnfm[i]->setRates(TSFM_YM2203_CLOCK, Audio_freq); opnfm[i]->reset(); }
  }
  AySound::ts_fm_enabled = false;

  // Reset the OPL3 the same way (the VGM-player card sits on the ZX reset
  // line); rate can have changed with the arch, so re-derive it too.
  if (oplfm) {
#if MOONSOUND
    if (g_moon_c1_live) MoonSplit::hold();   // core1 may be inside gen()
#endif
    oplfm->setRates(OPL3_YMF262_CLOCK, Audio_freq, clock_get_hz(clk_sys) < 450000000u);
    oplfm->reset();
#if MOONSOUND
    if (g_moon_c1_live) MoonSplit::release();
#endif
  }
#if MOONSOUND
  if (moonpcm) {   // same reset line (under the core1 lock when the chip runs there)
    if (g_moon_c1_live) MoonSplit::resetChip(Audio_freq);
    else { moonpcm->reset(); moonpcm->setRate(Audio_freq); }
  }
#endif
  if (opllfm) {
    opllfm->setRates(OPLL_YM2413_CLOCK, Audio_freq, clock_get_hz(clk_sys) < 450000000u);
    opllfm->reset();
  }

  // Same for the card's CMS pair and the SN76489 pair. init() does not touch
  // the SAA clock scale, so the CMS chips keep their 7.159 MHz.
  for (int i = 0; i < 2; i++) {
    if (cmsChip[i]) { cmsChip[i]->init(); cmsChip[i]->set_sound_format(Audio_freq, 1, 8); cmsChip[i]->reset(); }
  }
  if (snChip) { snChip->setRates(sn_clock_hz(), Audio_freq); snChip->reset(); }

  // Reset SAA1099 emulation
  if (saaChip) {
    saaChip->init();
    saaChip->set_sound_format(Audio_freq, 1, 8);
    saaChip->reset();
  }

  // Silence the MIDI synth on machine reset — otherwise notes that were sounding
  // when F11 is pressed keep ringing. reset() = all-notes-off for the active engine.
  if (Midi::enabled == 4) MidiSynth::reset();

  CPU::reset();

  VIDEO::Reset();

  // KR580VI53 (8253 PIT) — reset to silent state
  if (Z80Ops::isByte && PitSubsys::enabled) {
    memset(Ports::pitChannels, 0, sizeof(Ports::pitChannels));
  }

  // Re-mount the remembered tape (reset() wiped it above) so a tape survives an
  // F11 reset like a mounted disk does. No-op if no tape is remembered.
  LastRun::mute(true);   // re-mounting is not starting it
  Tape::LoadRemembered();
  LastRun::mute(false);

  // Last: the one line that describes the machine the guest is about to run on.
  ESPectrum::logMachineState("reset");
}

//=======================================================================================
// KEYBOARD / KEMPSTON
//=======================================================================================
#if NEXT_TRACE
volatile uint32_t g_vk_read = 0;   // keys processKeyboard took (NEXT int: trace line)
#endif
IRAM_ATTR bool ESPectrum::readKbd(fabgl::VirtualKeyItem *Nextkey) {

  bool r = PS2Controller.keyboard()->getNextVirtualKey(Nextkey);
#if NEXT_TRACE
  if (r) g_vk_read++;
#endif
  // Global keys
  if (Nextkey->down) {
    if (Nextkey->vk ==
        fabgl::VK_PRINTSCREEN) { // Capture framebuffer to BMP file in SD Card
                                 // (thx @dcrespo3d!)
      // On Profi plain PrtScr is the Karabas-Pro XT-keyboard toggle and on
      // TS-Conf the PS/2-keys toggle (both handled in do_OSD) — there the BMP
      // capture moves to Alt+PrtScr; other archs keep the plain-PrtScr capture.
      bool xtToggle = (Z80Ops::isProfi || Z80Ops::isTsconf) &&
                      !PS2Controller.keyboard()->isVKDown(fabgl::VK_LALT) &&
                      !PS2Controller.keyboard()->isVKDown(fabgl::VK_RALT);
      if (!xtToggle) {
        CaptureToBmp();
        r = false;
      }
    } else if (Nextkey->vk ==
               fabgl::VK_SCROLLLOCK) { // keyboard game mode on / off
      // ZX Evolution BaseConf: Scroll Lock is the AVR's raster switch (zx.c, MODES_RASTER).
      if (Config::isEvoBase()) { EvoBase::scrollLockRaster(); return false; }
      InputRules::setKbdJoy(!Config::kbdJoy);
      r = false;
    }
  }

  return r;
}

fabgl::VirtualKey ESPectrum::VK_ESPECTRUM_FIRE1 = fabgl::VK_NONE;
fabgl::VirtualKey ESPectrum::VK_ESPECTRUM_FIRE2 = fabgl::VK_NONE;
fabgl::VirtualKey ESPectrum::VK_ESPECTRUM_TAB = fabgl::VK_TAB;
fabgl::VirtualKey ESPectrum::VK_ESPECTRUM_GRAVEACCENT = fabgl::VK_GRAVEACCENT;

// Map a fabgl VirtualKey to a PQ-DOS serial-keyboard scancode. Table verified
// against the 0.41h1 BIOS translate routine (ROM 0x2363: `LD HL,0x2429` —
// 0x2429 holds 'B'): base layout is "BHY65TGVNJU74RFCMKI83EDX?LO92WSZ <cr>P01QA?./"
// — scan 0='B', 1='H', 2='Y'… The Ctrl layer at ROM 0x2401 confirms the base:
// index 0 = 0x02 (Ctrl+B/STX), 1 = 0x08 (Ctrl+H/BS), 2 = 0x19 (Ctrl+Y). The
// same "BH"-prefixed table exists in every build (h1/h2 bank0+bank3, the old
// profi64k.rom, and QDOS.SYS on pqdos1.fdi) — an earlier extraction matched
// the table from its 'Y' byte, which shifted every code by -2 and left B/H
// "missing". Slots 0x18/0x27 are genuinely NUL. Returns 0xFF for unmapped.
// PQDOS reads keys ONLY via ports #F3/#D3 (Ports::pushKey), never the #FE matrix.
static uint8_t pqdosScancode(fabgl::VirtualKey vk) {
  switch (vk) {
    case fabgl::VK_A: case fabgl::VK_a: return 0x26;
    case fabgl::VK_B: case fabgl::VK_b: return 0x00;
    case fabgl::VK_C: case fabgl::VK_c: return 0x0F;
    case fabgl::VK_D: case fabgl::VK_d: return 0x16;
    case fabgl::VK_E: case fabgl::VK_e: return 0x15;
    case fabgl::VK_F: case fabgl::VK_f: return 0x0E;
    case fabgl::VK_G: case fabgl::VK_g: return 0x06;
    case fabgl::VK_H: case fabgl::VK_h: return 0x01;
    case fabgl::VK_I: case fabgl::VK_i: return 0x12;
    case fabgl::VK_J: case fabgl::VK_j: return 0x09;
    case fabgl::VK_K: case fabgl::VK_k: return 0x11;
    case fabgl::VK_L: case fabgl::VK_l: return 0x19;
    case fabgl::VK_M: case fabgl::VK_m: return 0x10;
    case fabgl::VK_N: case fabgl::VK_n: return 0x08;
    case fabgl::VK_O: case fabgl::VK_o: return 0x1A;
    case fabgl::VK_P: case fabgl::VK_p: return 0x22;
    case fabgl::VK_Q: case fabgl::VK_q: return 0x25;
    case fabgl::VK_R: case fabgl::VK_r: return 0x0D;
    case fabgl::VK_S: case fabgl::VK_s: return 0x1E;
    case fabgl::VK_T: case fabgl::VK_t: return 0x05;
    case fabgl::VK_U: case fabgl::VK_u: return 0x0A;
    case fabgl::VK_V: case fabgl::VK_v: return 0x07;
    case fabgl::VK_W: case fabgl::VK_w: return 0x1D;
    case fabgl::VK_X: case fabgl::VK_x: return 0x17;
    case fabgl::VK_Y: case fabgl::VK_y: return 0x02;
    case fabgl::VK_Z: case fabgl::VK_z: return 0x1F;
    case fabgl::VK_0: case fabgl::VK_KP_0: return 0x23;
    case fabgl::VK_1: case fabgl::VK_KP_1: return 0x24;
    case fabgl::VK_2: case fabgl::VK_KP_2: return 0x1C;
    case fabgl::VK_3: case fabgl::VK_KP_3: return 0x14;
    case fabgl::VK_4: case fabgl::VK_KP_4: return 0x0C;
    case fabgl::VK_5: case fabgl::VK_KP_5: return 0x04;
    case fabgl::VK_6: case fabgl::VK_KP_6: return 0x03;
    case fabgl::VK_7: case fabgl::VK_KP_7: return 0x0B;
    case fabgl::VK_8: case fabgl::VK_KP_8: return 0x13;
    case fabgl::VK_9: case fabgl::VK_KP_9: return 0x1B;
    case fabgl::VK_SPACE: return 0x20;
    case fabgl::VK_RETURN: case fabgl::VK_KP_ENTER: return 0x21;
    case fabgl::VK_PERIOD: return 0x28;
    case fabgl::VK_SLASH: return 0x29;
    default: return 0xFF;
  }
}

IRAM_ATTR // Spectrum Next extended keys (membrane.vhd, keymaps.vhd 83-94). The 16 keys a
// Next keyboard has beyond the 40-key matrix: they press their Spectrum combo
// in the matrix AND show in NR 0xB0/0xB1 (NextReg::extKeys, bit = 2*row +
// col-5 of membrane.vhd's extra columns). With Config::next_ext_keys (Alt+~)
// the PS/2 layout is the board's: Left Alt EXTEND, Right Alt GRAPH, Tab TRUE
// VIDEO, \ INV VIDEO; off, our usual one (Tab = Extend, Alt free for hot keys).
// Not modelled: NR 0x68 bit 4 (cancel the matrix combos) — stored only.
static void nextExtKeys(fabgl::Keyboard* Kbd, uint8_t* cols) {
    const bool on = Config::next_ext_keys;
    auto dn = [Kbd](fabgl::VirtualKey vk) { return vk != fabgl::VK_NONE && Kbd->isVKDown(vk); };
    const bool lalt = on && dn(fabgl::VK_LALT), ralt = on && dn(fabgl::VK_RALT);
    const bool tab = dn(fabgl::VK_TAB), bsl = on && dn(fabgl::VK_BACKSLASH);
    uint16_t e = 0;
    if (on ? lalt : dn(ESPectrum::VK_ESPECTRUM_TAB)) e |= 1u << 0;      // EXTEND
    if (dn(fabgl::VK_UP))                             e |= 1u << 1;
    if (dn(fabgl::VK_CAPSLOCK))                       e |= 1u << 2;
    if (ralt)                                         e |= 1u << 3;      // GRAPH
    if (on && tab)                                    e |= 1u << 4;      // TRUE VIDEO
    if (bsl)                                          e |= 1u << 5;      // INV VIDEO
    if (dn(fabgl::VK_ESCAPE))                         e |= 1u << 6;      // BREAK
    if (dn(ESPectrum::VK_ESPECTRUM_GRAVEACCENT))      e |= 1u << 7;      // EDIT
    if (dn(fabgl::VK_SEMICOLON))                      e |= 1u << 8;
    if (dn(fabgl::VK_QUOTE))                          e |= 1u << 9;
    if (dn(fabgl::VK_COMMA))                          e |= 1u << 10;
    if (dn(fabgl::VK_PERIOD))                         e |= 1u << 11;
    if (dn(fabgl::VK_BACKSPACE))                      e |= 1u << 12;     // DELETE
    if (dn(fabgl::VK_RIGHT))                          e |= 1u << 13;
    if (dn(fabgl::VK_LEFT))                           e |= 1u << 14;
    if (dn(fabgl::VK_DOWN))                           e |= 1u << 15;
    NextReg::extKeys = e;
    if (!on) return;
    // the board-layout combos our usual matrix code does not make
    if (lalt) { cols[0] &= ~1; cols[7] &= ~2; }        // EXTEND = CS + SS
    if (ralt) { cols[0] &= ~1; cols[4] &= ~2; }        // GRAPH  = CS + 9
    if (tab)  { cols[0] &= ~1; cols[3] &= ~4; }        // TRUE VIDEO = CS + 3
    if (bsl)  { cols[0] &= ~1; cols[3] &= ~8; }        // INV VIDEO  = CS + 4
}

// SAM Coupe keyboard (Sam::keys, read by Sam::portIn). Built from scratch, not
// from the Spectrum PS2cols: those press SYMBOL/CAPS combos for punctuation and
// cursors, while the SAM has its own keys for both (rows 0-7 bits 5-7, row 8 =
// CNTRL + cursors; SimCoupe Keyboard.cpp). Left Ctrl = SYMBOL, Right Ctrl = CNTRL,
// numpad = F0-F9.
// Enterprise keyboard (Ep::keys, read through Dave #B5). Built from scratch by key
// POSITION, like the SAM's: shifted host keys press the same EP key and the guest's
// own SHIFT does the rest. Rows/bits = ep128emu config/ep_keys.cfg. STOP = End,
// HOLD = Home, ERASE = Backspace, ALT = right Alt (left Alt is our hotkey modifier).
// Host F1-F8 = EP F1-F8 (row 4) while the guest owns them (Ep::keysToGuest).
static void epKeys(fabgl::Keyboard* Kbd) {
    using namespace fabgl;
    struct K { VirtualKey a, b; uint8_t row, bit; };
    static const K map[] = {
        {VK_N, VK_n, 0, 0}, {VK_BACKSLASH, VK_VERTICALBAR, 0, 1}, {VK_B, VK_b, 0, 2}, {VK_C, VK_c, 0, 3},
        {VK_V, VK_v, 0, 4}, {VK_X, VK_x, 0, 5}, {VK_Z, VK_z, 0, 6}, {VK_LSHIFT, VK_NONE, 0, 7},
        {VK_H, VK_h, 1, 0}, {VK_CAPSLOCK, VK_NONE, 1, 1}, {VK_G, VK_g, 1, 2}, {VK_D, VK_d, 1, 3},
        {VK_F, VK_f, 1, 4}, {VK_S, VK_s, 1, 5}, {VK_A, VK_a, 1, 6}, {VK_LCTRL, VK_RCTRL, 1, 7},
        {VK_U, VK_u, 2, 0}, {VK_Q, VK_q, 2, 1}, {VK_Y, VK_y, 2, 2}, {VK_R, VK_r, 2, 3},
        {VK_T, VK_t, 2, 4}, {VK_E, VK_e, 2, 5}, {VK_W, VK_w, 2, 6}, {VK_TAB, VK_NONE, 2, 7},
        {VK_7, VK_AMPERSAND, 3, 0}, {VK_1, VK_EXCLAIM, 3, 1}, {VK_6, VK_CARET, 3, 2}, {VK_4, VK_DOLLAR, 3, 3},
        {VK_5, VK_PERCENT, 3, 4}, {VK_3, VK_HASH, 3, 5}, {VK_2, VK_AT, 3, 6}, {VK_ESCAPE, VK_NONE, 3, 7},
        {VK_8, VK_ASTERISK, 5, 0}, {VK_9, VK_LEFTPAREN, 5, 2}, {VK_MINUS, VK_UNDERSCORE, 5, 3},
        {VK_0, VK_RIGHTPAREN, 5, 4}, {VK_EQUALS, VK_PLUS, 5, 5}, {VK_BACKSPACE, VK_NONE, 5, 6},
        {VK_J, VK_j, 6, 0}, {VK_K, VK_k, 6, 2}, {VK_SEMICOLON, VK_COLON, 6, 3}, {VK_L, VK_l, 6, 4},
        {VK_QUOTE, VK_QUOTEDBL, 6, 5}, {VK_RIGHTBRACKET, VK_RIGHTBRACE, 6, 6},
        {VK_END, VK_NONE, 7, 0}, {VK_DOWN, VK_NONE, 7, 1}, {VK_RIGHT, VK_NONE, 7, 2}, {VK_UP, VK_NONE, 7, 3},
        {VK_HOME, VK_NONE, 7, 4}, {VK_LEFT, VK_NONE, 7, 5}, {VK_RETURN, VK_KP_ENTER, 7, 6}, {VK_RALT, VK_NONE, 7, 7},
        {VK_M, VK_m, 8, 0}, {VK_DELETE, VK_NONE, 8, 1}, {VK_COMMA, VK_LESS, 8, 2}, {VK_SLASH, VK_QUESTION, 8, 3},
        {VK_PERIOD, VK_GREATER, 8, 4}, {VK_RSHIFT, VK_NONE, 8, 5}, {VK_SPACE, VK_NONE, 8, 6}, {VK_INSERT, VK_NONE, 8, 7},
        {VK_I, VK_i, 9, 0}, {VK_O, VK_o, 9, 2}, {VK_GRAVEACCENT, VK_TILDE, 9, 3}, {VK_P, VK_p, 9, 4},
        {VK_LEFTBRACKET, VK_LEFTBRACE, 9, 5},
    };
    uint8_t k[10];
    memset(k, 0xFF, sizeof(k));
    for (const K& e : map)
        if (Kbd->isVKDown(e.a) || (e.b != VK_NONE && Kbd->isVKDown(e.b)))
            k[e.row] &= (uint8_t)~(1u << e.bit);
    if (Ep::keysToGuest()) {
        // row 4, bits 0..7 = F4 F8 F3 F6 F5 F7 F2 F1
        static const VirtualKey fk[8] = {VK_F4, VK_F8, VK_F3, VK_F6, VK_F5, VK_F7, VK_F2, VK_F1};
        for (int b = 0; b < 8; b++) if (Kbd->isVKDown(fk[b])) k[4] &= (uint8_t)~(1u << b);
    }
    memcpy(Ep::keys, k, sizeof(k));
    // EXT1 joystick = the host pad while its type is Kempston (the Cursor type
    // already drives the internal joystick through the arrows); same bit layout,
    // active low. EXT2 idle.
    uint8_t j = 0xFF;
    if (Config::joyLive() == JOY_KEMPSTON) j = (uint8_t)(~Ports::port[Config::kempPortLive()] | 0xE0);
    Ep::joy[0] = j;
    Ep::joy[1] = 0xFF;
}

#if LYNX_ROM
// Camputers Lynx keyboard (Lynx::keys, port #0n80), by key POSITION like the two above.
// BREAK = Pause: it is not in the matrix, it pulls /INT. The host's = is the Lynx's @,
// the quote key its colon.
static void lynxKeys(fabgl::Keyboard* Kbd) {
    using namespace fabgl;
    struct K { VirtualKey a, b; uint8_t row, bit; };
    static const K map[] = {
        {VK_1, VK_EXCLAIM, 0, 0}, {VK_CAPSLOCK, VK_NONE, 0, 3}, {VK_UP, VK_NONE, 0, 4}, {VK_DOWN, VK_NONE, 0, 5},
        {VK_ESCAPE, VK_NONE, 0, 6}, {VK_LSHIFT, VK_RSHIFT, 0, 7},
        {VK_3, VK_HASH, 1, 0}, {VK_4, VK_DOLLAR, 1, 1}, {VK_E, VK_e, 1, 2}, {VK_X, VK_x, 1, 3}, {VK_D, VK_d, 1, 4}, {VK_C, VK_c, 1, 5},
        {VK_2, VK_AT, 2, 0}, {VK_Q, VK_q, 2, 1}, {VK_W, VK_w, 2, 2}, {VK_Z, VK_z, 2, 3}, {VK_S, VK_s, 2, 4}, {VK_A, VK_a, 2, 5},
        {VK_LCTRL, VK_RCTRL, 2, 6},
        {VK_5, VK_PERCENT, 3, 0}, {VK_R, VK_r, 3, 1}, {VK_T, VK_t, 3, 2}, {VK_V, VK_v, 3, 3}, {VK_G, VK_g, 3, 4}, {VK_F, VK_f, 3, 5},
        {VK_6, VK_CARET, 4, 0}, {VK_Y, VK_y, 4, 1}, {VK_H, VK_h, 4, 2}, {VK_SPACE, VK_NONE, 4, 3}, {VK_N, VK_n, 4, 4}, {VK_B, VK_b, 4, 5},
        {VK_7, VK_AMPERSAND, 5, 0}, {VK_8, VK_ASTERISK, 5, 1}, {VK_U, VK_u, 5, 2}, {VK_M, VK_m, 5, 3}, {VK_J, VK_j, 5, 5},
        {VK_9, VK_LEFTPAREN, 6, 0}, {VK_I, VK_i, 6, 1}, {VK_O, VK_o, 6, 2}, {VK_COMMA, VK_LESS, 6, 3}, {VK_K, VK_k, 6, 5},
        {VK_0, VK_RIGHTPAREN, 7, 0}, {VK_P, VK_p, 7, 1}, {VK_L, VK_l, 7, 2}, {VK_PERIOD, VK_GREATER, 7, 3}, {VK_SEMICOLON, VK_COLON, 7, 5},
        {VK_MINUS, VK_UNDERSCORE, 8, 0}, {VK_EQUALS, VK_PLUS, 8, 1}, {VK_LEFTBRACKET, VK_LEFTBRACE, 8, 2}, {VK_SLASH, VK_QUESTION, 8, 3},
        {VK_QUOTE, VK_QUOTEDBL, 8, 5},
        {VK_BACKSPACE, VK_NONE, 9, 0}, {VK_RIGHTBRACKET, VK_RIGHTBRACE, 9, 1}, {VK_LEFT, VK_NONE, 9, 2}, {VK_RETURN, VK_KP_ENTER, 9, 3},
        {VK_RIGHT, VK_NONE, 9, 5},
    };
    uint8_t k[10];
    memset(k, 0xFF, sizeof(k));
    for (const K& e : map)
        if (Kbd->isVKDown(e.a) || (e.b != VK_NONE && Kbd->isVKDown(e.b)))
            k[e.row] &= (uint8_t)~(1u << e.bit);
    memcpy(Lynx::keys, k, sizeof(k));
    Lynx::brk = Kbd->isVKDown(VK_PAUSE);
    // The joystick ports #7A / #7B (bits up, down, left, right, -, fire, active low) = pad 1
    // while its type is Kempston, and pad 2. Never one pad on both: games XOR the two.
    uint8_t j = 0xFF;
    if (Config::joyLive() == JOY_KEMPSTON) {
        const uint8_t p = Ports::port[Config::kempPortLive()];     // right, left, down, up, fire
        j = (uint8_t)~((p & 8) >> 3 | (p & 4) >> 1 | (p & 2) << 1 | (p & 1) << 3 | (p & 16) << 1);
    }
    const input_bits_t& g = gamepad2_bits;
    const uint8_t j2 = (uint8_t)~(g.up | g.down << 1 | g.left << 2 | g.right << 3 | (g.a | g.b) << 5);
    Lynx::joy[Config::lxJoy & 1] = j;
    Lynx::joy[~Config::lxJoy & 1] = j2;
}
#endif

static void samKeys(fabgl::Keyboard* Kbd) {
    using namespace fabgl;
    struct K { VirtualKey a, b; uint8_t row, bit; };
    static const K map[] = {
        {VK_LSHIFT, VK_RSHIFT, 0, 0}, {VK_Z, VK_z, 0, 1}, {VK_X, VK_x, 0, 2}, {VK_C, VK_c, 0, 3}, {VK_V, VK_v, 0, 4},
        {VK_KP_1, VK_KP_END, 0, 5}, {VK_KP_2, VK_KP_DOWN, 0, 6}, {VK_KP_3, VK_KP_PAGEDOWN, 0, 7},
        {VK_A, VK_a, 1, 0}, {VK_S, VK_s, 1, 1}, {VK_D, VK_d, 1, 2}, {VK_F, VK_f, 1, 3}, {VK_G, VK_g, 1, 4},
        {VK_KP_4, VK_KP_LEFT, 1, 5}, {VK_KP_5, VK_KP_CENTER, 1, 6}, {VK_KP_6, VK_KP_RIGHT, 1, 7},
        {VK_Q, VK_q, 2, 0}, {VK_W, VK_w, 2, 1}, {VK_E, VK_e, 2, 2}, {VK_R, VK_r, 2, 3}, {VK_T, VK_t, 2, 4},
        {VK_KP_7, VK_KP_HOME, 2, 5}, {VK_KP_8, VK_KP_UP, 2, 6}, {VK_KP_9, VK_KP_PAGEUP, 2, 7},
        {VK_1, VK_EXCLAIM, 3, 0}, {VK_2, VK_AT, 3, 1}, {VK_3, VK_HASH, 3, 2}, {VK_4, VK_DOLLAR, 3, 3}, {VK_5, VK_PERCENT, 3, 4},
        {VK_ESCAPE, VK_NONE, 3, 5}, {VK_TAB, VK_NONE, 3, 6}, {VK_CAPSLOCK, VK_NONE, 3, 7},
        {VK_0, VK_RIGHTPAREN, 4, 0}, {VK_9, VK_LEFTPAREN, 4, 1}, {VK_8, VK_ASTERISK, 4, 2}, {VK_7, VK_AMPERSAND, 4, 3}, {VK_6, VK_CARET, 4, 4},
        {VK_MINUS, VK_UNDERSCORE, 4, 5}, {VK_KP_PLUS, VK_NONE, 4, 6}, {VK_BACKSPACE, VK_NONE, 4, 7},
        {VK_P, VK_p, 5, 0}, {VK_O, VK_o, 5, 1}, {VK_I, VK_i, 5, 2}, {VK_U, VK_u, 5, 3}, {VK_Y, VK_y, 5, 4},
        {VK_EQUALS, VK_PLUS, 5, 5}, {VK_QUOTE, VK_QUOTEDBL, 5, 6}, {VK_KP_0, VK_KP_INSERT, 5, 7},
        {VK_RETURN, VK_KP_ENTER, 6, 0}, {VK_L, VK_l, 6, 1}, {VK_K, VK_k, 6, 2}, {VK_J, VK_j, 6, 3}, {VK_H, VK_h, 6, 4},
        {VK_SEMICOLON, VK_NONE, 6, 5}, {VK_COLON, VK_NONE, 6, 6}, {VK_GRAVEACCENT, VK_TILDE, 6, 7},
        {VK_SPACE, VK_NONE, 7, 0}, {VK_LCTRL, VK_NONE, 7, 1}, {VK_M, VK_m, 7, 2}, {VK_N, VK_n, 7, 3}, {VK_B, VK_b, 7, 4},
        {VK_COMMA, VK_LESS, 7, 5}, {VK_PERIOD, VK_GREATER, 7, 6}, {VK_BACKSLASH, VK_VERTICALBAR, 7, 7},
        {VK_RCTRL, VK_NONE, 8, 0}, {VK_UP, VK_NONE, 8, 1}, {VK_DOWN, VK_NONE, 8, 2}, {VK_LEFT, VK_NONE, 8, 3}, {VK_RIGHT, VK_NONE, 8, 4},
    };
    // Host F1-F9 / F10 = SAM F1-F9 / F0, only while the guest owns them (Sam::keysToGuest).
    static const K fmap[] = {
        {VK_F1, VK_NONE, 0, 5}, {VK_F2, VK_NONE, 0, 6}, {VK_F3, VK_NONE, 0, 7},
        {VK_F4, VK_NONE, 1, 5}, {VK_F5, VK_NONE, 1, 6}, {VK_F6, VK_NONE, 1, 7},
        {VK_F7, VK_NONE, 2, 5}, {VK_F8, VK_NONE, 2, 6}, {VK_F9, VK_NONE, 2, 7},
        {VK_F10, VK_NONE, 5, 7},
    };
    uint8_t k[9] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    for (const K& e : map)
        if (Kbd->isVKDown(e.a) || (e.b != VK_NONE && Kbd->isVKDown(e.b)))
            k[e.row] &= (uint8_t)~(1u << e.bit);
    if (Sam::keysToGuest())
        for (const K& e : fmap)
            if (Kbd->isVKDown(e.a)) k[e.row] &= (uint8_t)~(1u << e.bit);
    memcpy(Sam::keys, k, sizeof(k));
}

// Quorum extended keyboard on #7E (machines/Quorum.h): ext[i] = row A(8+i), bits
// 0..5 active high. Map from ZXMAK2 KeyboardQuorum, keys with no Spectrum-matrix
// equivalent only (the generic layer already folds punctuation into SS combos, and
// F1-F6 stay our hot keys).
static void quorumKeys(fabgl::Keyboard* Kbd) {
    using namespace fabgl;
    struct K { VirtualKey a, b; uint8_t row, bit; };
    static const K map[] = {
        {VK_PAGEUP, VK_NONE, 0, 0}, {VK_PAGEDOWN, VK_NONE, 0, 1}, {VK_KP_1, VK_KP_END, 0, 3}, {VK_KP_2, VK_KP_DOWN, 0, 4},
        {VK_CAPSLOCK, VK_NONE, 1, 0}, {VK_KP_4, VK_KP_LEFT, 1, 3}, {VK_KP_6, VK_KP_RIGHT, 1, 5},
        {VK_TAB, VK_NONE, 2, 0}, {VK_KP_7, VK_KP_HOME, 2, 3}, {VK_KP_5, VK_KP_CENTER, 2, 4}, {VK_KP_9, VK_KP_PAGEUP, 2, 5},
        {VK_DELETE, VK_NONE, 3, 2}, {VK_KP_DIVIDE, VK_NONE, 3, 3}, {VK_KP_8, VK_KP_UP, 3, 4}, {VK_KP_MINUS, VK_NONE, 3, 5},
        {VK_KP_MULTIPLY, VK_NONE, 4, 4},
        {VK_KP_3, VK_KP_PAGEDOWN, 6, 5},
        {VK_KP_0, VK_KP_INSERT, 7, 3}, {VK_KP_PERIOD, VK_KP_DELETE, 7, 4}, {VK_KP_PLUS, VK_NONE, 7, 5},
    };
    // Only while Alt+~ hands them to the guest (NC, CP/M): F1-F6 (ZXMAK2
    // KeyboardQuorum), Backspace (ZXMAK2: row 4 bit 3) and the main-block arrows
    // on the keypad arrows' cells. Off = the generic layer's Caps Shift + 5..8 / 0,
    // which is what BASIC needs: its #7E decoder (ROM page 3 #394C) never yields the
    // cursor codes 8..11, and CS+0 plus a #7E key would be three keys = none.
    static const K fmap[] = {
        {VK_F1, VK_NONE, 7, 1}, {VK_F2, VK_NONE, 1, 1}, {VK_F3, VK_NONE, 5, 1},
        {VK_F4, VK_NONE, 2, 1}, {VK_F5, VK_NONE, 3, 1}, {VK_F6, VK_NONE, 4, 5},
        {VK_BACKSPACE, VK_NONE, 4, 3},
        {VK_LEFT, VK_NONE, 1, 3}, {VK_RIGHT, VK_NONE, 1, 5}, {VK_UP, VK_NONE, 3, 4}, {VK_DOWN, VK_NONE, 0, 4},
    };
    uint8_t k[8] = {};
    for (const K& e : map)
        if (Kbd->isVKDown(e.a) || (e.b != VK_NONE && Kbd->isVKDown(e.b)))
            k[e.row] |= (uint8_t)(1u << e.bit);
    if (Quorum::fkeysToGuest)
        for (const K& e : fmap)
            if (Kbd->isVKDown(e.a)) k[e.row] |= (uint8_t)(1u << e.bit);
    memcpy(Quorum::ext, k, sizeof(k));
}

// PK Hobbit: the PC keys that are its framing keys (Hobbit.h KEYBOARD, table A.5).
static void hobbitKeys(fabgl::Keyboard* Kbd, uint8_t* cols) {
    using namespace fabgl;
    struct K { VirtualKey vk; uint8_t code; };
    static const K edit[] = {
        {VK_BACKSPACE, 0x49}, {VK_LEFT, 0x5A}, {VK_UP, 0x5B}, {VK_RIGHT, 0x5C}, {VK_DOWN, 0x5D},
        {VK_RALT, 0x6C},                                  // Rus/Lat
    };
    static const K all[] = {
        {VK_F1, 0x48}, {VK_F2, 0x44}, {VK_F3, 0x43}, {VK_F4, 0x46}, {VK_F5, 0x45}, {VK_F6, 0x47},
        {VK_F7, 0x4D}, {VK_F8, 0x52}, {VK_INSERT, 0x41}, {VK_DELETE, 0x49}, {VK_HOME, 0x6C},
        {VK_END, 0x55}, {VK_PAGEDOWN, 0x6D},   // #5E ("Register" in table A.5) types "+" in all three firmwares
    };
    uint8_t code = 0;
    if (Hobbit::keysMode != Hobbit::KEYS_OFF) {
        for (const K& e : edit) if (Kbd->isVKDown(e.vk)) { code = e.code; break; }
        if (!code && Hobbit::keysMode == Hobbit::KEYS_ALL)
            for (const K& e : all) if (Kbd->isVKDown(e.vk)) { code = e.code; break; }
    }
    // Scanner keys (no NMI). Codes found by pressing every key number in LOGO
    // (docs/notes/other-machines.md): the Hobbit has keys of its own for the six
    // letters a PC keeps on punctuation, so the table depends on Rus/Lat.
    static const K lat[] = {
        {VK_PERIOD, 0x63}, {VK_COMMA, 0x64}, {VK_SLASH, 0x61}, {VK_EQUALS, 0x65}, {VK_MINUS, 0x5F},
        {VK_LEFTBRACKET, 0x4F}, {VK_RIGHTBRACKET, 0x50}, {VK_COLON, 0x4A}, {VK_LEFTPAREN, 0x4B},
        {VK_RIGHTPAREN, 0x4C}, {VK_ASTERISK, 0x60}, {VK_PLUS, 0x5E}, {VK_LESS, 0x67},
        {VK_GREATER, 0x66}, {VK_AT, 0x58}, {VK_HASH, 0x42}, {VK_DOLLAR, 0x6B}, {VK_AMPERSAND, 0x59},
        {VK_QUOTEDBL, 0x6A}, {VK_QUOTE, 0x51}, {VK_CARET, 0x62},
        {VK_KP_PERIOD, 0x63}, {VK_KP_DIVIDE, 0x61}, {VK_KP_MULTIPLY, 0x60}, {VK_KP_PLUS, 0x5E},
        {VK_KP_MINUS, 0x5F},
    };
    // Rus: the PC's own JCUKEN places — [ ] ; ' , . are the letters, "." and "," sit on
    // the "/" key, the double quote on Shift+2 (and Shift+' for a US keyboard).
    static const K rus[] = {
        {VK_LEFTBRACKET, 0x4E}, {VK_RIGHTBRACKET, 0x51}, {VK_SEMICOLON, 0x53}, {VK_QUOTE, 0x54},
        {VK_COMMA, 0x57}, {VK_PERIOD, 0x58}, {VK_SLASH, 0x63}, {VK_QUESTION, 0x64},
        {VK_QUOTEDBL, 0x6A}, {VK_AT, 0x6A}, {VK_BACKSLASH, 0x61}, {VK_VERTICALBAR, 0x61},
        {VK_LEFTBRACE, 0x4F}, {VK_RIGHTBRACE, 0x50},      // LOGO lists without leaving Rus
        {VK_EQUALS, 0x65}, {VK_MINUS, 0x5F}, {VK_COLON, 0x4A}, {VK_LEFTPAREN, 0x4B},
        {VK_RIGHTPAREN, 0x4C}, {VK_ASTERISK, 0x60}, {VK_PLUS, 0x5E}, {VK_LESS, 0x67},
        {VK_GREATER, 0x66}, {VK_HASH, 0x42}, {VK_DOLLAR, 0x6B}, {VK_AMPERSAND, 0x59}, {VK_CARET, 0x62},
        {VK_KP_PERIOD, 0x63}, {VK_KP_DIVIDE, 0x61}, {VK_KP_MULTIPLY, 0x60}, {VK_KP_PLUS, 0x5E},
        {VK_KP_MINUS, 0x5F},
    };
    // The keyboard layer reports the key, not the character: Shift + "=" arrives as
    // VK_EQUALS with a Shift down. Shift + key -> the Hobbit's own key for that sign,
    // (the matrix is cleared below).
    struct S { VirtualKey vk; uint8_t lat, rus, row, bit; };   // row 0xFF = no core key
    static const S shifted[] = {
        {VK_EQUALS, 0x5E, 0x5E, 0xFF, 0}, {VK_8, 0x60, 0x60, 4, 2}, {VK_9, 0x4B, 0x4B, 4, 1},
        {VK_0, 0x4C, 0x4C, 4, 0}, {VK_SEMICOLON, 0x4A, 0x4A, 0xFF, 0}, {VK_QUOTE, 0x54, 0x6A, 0xFF, 0},
        {VK_COMMA, 0x67, 0x67, 0xFF, 0}, {VK_PERIOD, 0x66, 0x66, 0xFF, 0}, {VK_2, 0x58, 0x6A, 3, 1},
        {VK_3, 0x42, 0x42, 3, 2}, {VK_4, 0x6B, 0x6B, 3, 3}, {VK_6, 0x62, 0x62, 4, 4},
        {VK_7, 0x59, 0x59, 4, 3}, {VK_LEFTBRACKET, 0x4F, 0x4F, 0xFF, 0}, {VK_RIGHTBRACKET, 0x50, 0x50, 0xFF, 0},
        {VK_SLASH, 0, 0x64, 0xFF, 0},
    };
    uint8_t s = 0;
    if (Hobbit::keysMode != Hobbit::KEYS_OFF && (Kbd->isVKDown(VK_LSHIFT) || Kbd->isVKDown(VK_RSHIFT))) {
        const bool rus = Hobbit::rusMode();
        for (const S& e : shifted) if (Kbd->isVKDown(e.vk)) {
            s = rus ? e.rus : e.lat;
            break;
        }
    }
    if (!s && Hobbit::keysMode != Hobbit::KEYS_OFF) {
        if (Hobbit::rusMode()) { for (const K& e : rus) if (Kbd->isVKDown(e.vk)) { s = e.code; break; } }
        else                   { for (const K& e : lat) if (Kbd->isVKDown(e.vk)) { s = e.code; break; } }
    }
    // While a sign key is down nothing else is: the generic layer would add its own
    // Symbol Shift combination (BASIC typed ";:" for one key) and a held Shift is not
    // the Hobbit's Caps Shift here.
    if (s) for (int i = 0; i < 8; i++) cols[i] |= 0x1F;
    Hobbit::frameKey(code, s);
}

void ESPectrum::processKeyboard() {
  static uint8_t PS2cols[8] = {0xbf, 0xbf, 0xbf, 0xbf, 0xbf, 0xbf, 0xbf, 0xbf};
  auto Kbd = PS2Controller.keyboard();
  fabgl::VirtualKeyItem NextKey;
  fabgl::VirtualKey KeytoESP;
  bool Kdown;
  bool r = false;
  bool j[10] = {true, true, true, true, true, true, true, true, true, true};
  bool jShift = true;

  if ((Config::numPcBP > 0 && Config::pcBreakHit(Z80::getRegPC())) ||
      CPU::portBasedBP) {
    int64_t osd_start = esp_timer_get_time();
    OSD::osdDebug();
    VIDEO::brdnextframe = true;
    ESPectrum::ts_start += esp_timer_get_time() - osd_start;
    CPU::portBasedBP = false;
    return;
  }

  if (Config::joySetup) nm::joyLearnTick();   // Setup mode: hold-to-learn timers

  while (Kbd->virtualKeyAvailable()) {
    r = readKbd(&NextKey);
    if (r) {
      KeytoESP = NextKey.vk;
      Kdown = NextKey.down;
      // Joystick > Setup mode: say what this pad press does (top-border banner, the
      // game keeps running). Here and not in the rules layer: the menu and the browser drain
      // the same queue, and a press there (or the cursor keys walking the menu as a
      // joystick) must neither draw over the UI nor become the "last control".
      // Press only: a release banner would flicker over it.
      // Holding a control 1 s learns its new job (joyLearnFeed/Tick, UiJoy.cpp);
      // while learning every event is its, not the game's or the hot keys'.
      if (Config::joySetup) {
        if (nm::joyLearnFeed(NextKey)) continue;
        if (Kdown) {
          const int slot = fabgl::joyPadSlot(KeytoESP);
          if (slot >= 0) nm::joySetupShow(slot, NextKey.scancode[1]);
        }
      }
      // PQ-DOS serial keyboard: feed key-downs to the #F3/#D3 queue (Profi only).
      // Harmless on non-PQDOS software — those ports are ignored unless polled.
#if FDD_PORT_TRACE
      if (Kdown)
        Debug::log("[PQKBD KEYDN] vk=%d profi=%d sc=%02X", (int)KeytoESP,
                   (int)Z80Ops::isProfi, (int)pqdosScancode(KeytoESP));
#endif
      if (Kdown && Z80Ops::isProfi) {
        uint8_t sc = pqdosScancode(KeytoESP);
        if (sc != 0xFF) Ports::pushKey(sc);
      }
      // Real Karabas-Pro "Menu"-key ROMSET hotkeys: Menu(Win/GUI)+F1..F4 pick
      // ROMSET 0..3 (ROMain / PQDOS / Flash Tool / FDImage) and reset into its
      // bank0 — mirrors the hardware combos from the Karabas-Pro manual.
      // Active only while a Karabas* romset is already selected ("1024K
      // (Original)" is not part of the real Karabas flash, so plain GUI+F1
      // there still means nothing / OSD keeps its normal F-key behavior).
      if (Kdown && Z80Ops::isProfi &&
          KeytoESP >= fabgl::VK_F1 && KeytoESP <= fabgl::VK_F4 &&
          (Kbd->isVKDown(fabgl::VK_LGUI) || Kbd->isVKDown(fabgl::VK_RGUI))) {
        static const RomsetIdx karabasRomsets[4] = {
            R_PROFI_KAR, R_PROFI_PQ, R_PROFI_FT, R_PROFI_FDI };
        bool inKarabas = false;
        for (int i = 0; i < 4; i++)
          if (Config::romSet == karabasRomsets[i]) { inKarabas = true; break; }
        if (inKarabas) {
          const RomsetIdx target = karabasRomsets[KeytoESP - fabgl::VK_F1];
          if (Config::romSet != target) {
            Config::romSet = target;
            if (Config::pref_romSetProfi == R_LAST) Config::romSetProfi = target;
            Config::save();
            Config::requestMachine(A_PROFI, target);
          }
          ESPectrum::reset(); // hardware combo resets into the ROMSET's bank0
          return;
        }
      }
      // eLeMeNt ZX: Win+F11 is the EXTRA button (User Manual "ZX + F11"); the digits
      // while it is held belong to its Spectrum menu, not to the ZX keyboard. Before
      // the hot keys: a bare F11 there is the hard reset.
      if (Z80Ops::isElm) {
        const int ek = Elm::extraKey((uint16_t)KeytoESP, Kdown,
                                     Kbd->isVKDown(fabgl::VK_LGUI) || Kbd->isVKDown(fabgl::VK_RGUI),
                                     !NextKey.LALT && !NextKey.RALT && !NextKey.CTRL,
                                     Config::hotkeys[Config::HK_HARD_RESET].vk);
        if (ek == Elm::EK_RESET || ek == Elm::EK_SETUP) {   // the board's reset button, let go
          if (Config::ram_file != NO_RAM_FILE) Config::ram_file = NO_RAM_FILE;
          Config::last_ram_file = NO_RAM_FILE;
          if (ek == Elm::EK_RESET && Elm::setupLive()) {
            // F11 inside the SetUp: leave it the way Shift+R does, or what it saved
            // (FRAM) stayed unapplied — the boot-class picks, the FRAM-only pages,
            // the validation (owner 2026-11-27).
            MachineSwitch::powerCycle();
            continue;
          }
          if (ek == Elm::EK_SETUP && !Elm::enterSetup())
            OSD::notify("SetUp not flashed: run FlashSetUp_V2.tap", LEVEL_WARN, 2000);
          ESPectrum::reset();
        }
        if (ek != Elm::EK_NONE) continue;
      }
      // The rest of the Karabas-Pro "Menu"-key combos from the user manual.
      // Unlike Menu+F1..F4 they map onto machine-independent emulator settings,
      // so they work on any arch. OSD::notify puts the confirmation in the top
      // border and returns at once — no frame-time compensation needed (the old
      // osdCenteredMsg slept for the toast duration inside the frame).
      if (Kdown && (Kbd->isVKDown(fabgl::VK_LGUI) || Kbd->isVKDown(fabgl::VK_RGUI))) {
        auto menuToast = [](const char *msg) { OSD::notify(msg, LEVEL_INFO, 900); };
        if (KeytoESP == fabgl::VK_F5) { // TurboFDC = our TR-DOS fast mode
          Config::trdosFastMode = !Config::trdosFastMode;
          rvmWD1793UpdateFastmode(&ESPectrum::fdd);
          Config::save();
          menuToast(Config::trdosFastMode ? " Turbo FDC: On  " : " Turbo FDC: Off " );
          return;
        }
        if (KeytoESP == fabgl::VK_F7) { // SSG stereo mode
          static const char* const ayModes[5] =
              { " AY stereo: ABC  ", " AY stereo: ACB  ", " AY stereo: Mono ",
                " AY stereo: BAC  ", " AY stereo: CBA  " };
          Config::ayConfig = (Config::ayConfig + 1) % 5;
          Config::save();
          menuToast(ayModes[Config::ayConfig]);
          return;
        }
        if (KeytoESP == fabgl::VK_F8 ||   // AY/YM chip select
            KeytoESP == fabgl::VK_F9 ||   // VGA/TV scan mode
            KeytoESP == fabgl::VK_F10) {  // 50/60 Hz scan rate
          menuToast(" Not supported ");
          return;
        }
        if (KeytoESP == fabgl::VK_F11) { // Turbo 3.5/7/14 MHz — 3-state cycle
          // (the configurable Turbo hotkey also offers 28 MHz as a 4th state)
          static const char* const mhz[3] =
              { " CPU: 3.5 MHz " , " CPU: 7 MHz   ", " CPU: 14 MHz  " };
          // From the LIVE clock, not the user's pick — see the HK_TURBO handler
          // in OSDMain.cpp: a guest-set clock (TS-Conf ZCLK, EFF7 D4, #028B)
          // is what the user sees and what the cycle must continue from.
          if (Config::isElm()) { Elm::setSpeed((uint8_t)((Elm::speed() + 1) & 7)); return; }   // its eight clocks
          ESPectrum::multUser = (ESPectrum::multiplicator + 1) % 3;
          ESPectrum::multiplicator = ESPectrum::multUser;
          CPU::updateStatesInFrame();
          // TS-Conf: an override until the guest's next SysConfig write (applyZclk).
          Config::turbo = ESPectrum::multUser;
          Config::save();
          // Through notifyClock, not menuToast: it records what the user was
          // shown, so the guest's next clock change is not mistaken for a repeat
          // of this one and swallowed. immediate — a keypress must always answer.
          OSD::notifyClock(mhz[ESPectrum::multUser], true);
          return;
        }
        if (KeytoESP == fabgl::VK_F12) { // NMI — route through do_OSD with the
          // combo bound to the NMI hotkey, so its DS80/AY guards apply and
          // Pentagon/Profi get the visible NMI/NMI+DOS chooser (a bare
          // triggerNMI is invisible there: the ROM's 0x66 just RETNs).
          const Config::HotkeyBinding &hk = Config::hotkeys[Config::HK_NMI];
          if (hk.vk != (uint16_t)fabgl::VK_NONE) {
            int64_t osd_start = esp_timer_get_time();
            OSD::do_OSD((fabgl::VirtualKey)hk.vk, hk.alt, hk.ctrl);
            Kbd->emptyVirtualKeyQueue();
            VIDEO::brdnextframe = true;
            ESPectrum::ts_start += esp_timer_get_time() - osd_start;
          } else
            Z80::triggerNMI();
          return;
        }
        if (KeytoESP == fabgl::VK_TAB) { // swap drive letters A<->B
          rvmWD1793SwapDrives(&ESPectrum::fdd, 0, 1);
          bool wp = Config::driveWP[0];
          Config::driveWP[0] = Config::driveWP[1];
          Config::driveWP[1] = wp;
          Config::save(); // persists the per-unit filenames + WP flags
          menuToast(" Drives A <-> B ");
          return;
        }
        if (KeytoESP == fabgl::VK_j || KeytoESP == fabgl::VK_J) { // joystick type
          static const char* const joyNames[5] =
              { " Joy: Cursor     ", " Joy: Kempston   ", " Joy: Sinclair 1 ",
                " Joy: Sinclair 2 ", " Joy: Fuller     " };
          Config::joystick = (Config::joystick + 1) % 5; // Custom stays OSD-only
          // NOT the menu's type hook — it pops a "load default map?"
          // dialog; the pad-button mapping is orthogonal to the port type and
          // stays editable in the OSD joystick menu.
          Config::save();
          menuToast(joyNames[Config::joystick]);
          return;
        }
        if (KeytoESP == fabgl::VK_ESCAPE) { // open the OSD main menu
          int64_t osd_start = esp_timer_get_time();
          OSD::do_OSD(fabgl::VK_F1, false, false);
          Kbd->emptyVirtualKeyQueue();
#ifdef DIRTY_LINES
          for (int i = 0; i < SPEC_H; i++)
            VIDEO::dirty_lines[i] |= 0x01;
#endif // DIRTY_LINES
          VIDEO::brdnextframe = true;
          ESPectrum::ts_start += esp_timer_get_time() - osd_start;
          return;
        }
      }
      if ((Kdown) &&
          ((KeytoESP >= fabgl::VK_F1 && KeytoESP <= fabgl::VK_F12) ||
            KeytoESP == fabgl::VK_PAUSE || KeytoESP == fabgl::VK_PRINTSCREEN ||
            KeytoESP == fabgl::VK_SCROLLLOCK || KeytoESP == fabgl::VK_NUMLOCK ||
            KeytoESP == fabgl::VK_INSERT ||
            KeytoESP == fabgl::VK_HOME || KeytoESP == fabgl::VK_END ||
            KeytoESP == fabgl::VK_PAGEUP || KeytoESP == fabgl::VK_PAGEDOWN ||
            KeytoESP == fabgl::VK_TILDE || KeytoESP == fabgl::VK_GRAVEACCENT ||
            KeytoESP == fabgl::VK_VOLUMEUP || KeytoESP == fabgl::VK_VOLUMEDOWN ||
            KeytoESP == fabgl::VK_VOLUMEMUTE ||
            KeytoESP == fabgl::VK_DELETE)) {
        // In Profi extended keyboard mode, F-keys and nav-keys pass to Z80 matrix
        // instead of opening OSD. PAUSE always opens OSD (escape hatch).
        // GRAVEACCENT/TILDE still go to OSD (for Alt+` toggle and max-speed hotkey).
        //
        // TS-Conf "PS/2 keys" is the same gate for a different reason: nothing
        // has to be injected there, because the ZX-Evo AVR's scancode log
        // (ZxEvoAvr::hidKey, fed from process_kbd_report) already carries every
        // F-key — swallowing the keypress here is the ONLY thing that kept them
        // from software that reads that log (Wild Commander's F1-F10 panel keys).
        // F11/F12 stay ours: F11 is the machine reset the patched TS-BIOS Setup
        // footer names and F12 reboots the RP2350, which is what F12 does on a
        // real ZX-Evo too (the AVR's hardware reset).
        const bool extKeysOn = (Z80Ops::isProfi && Config::profi_ext_keys)
            || (ZxEvoAvr::keysToGuest()
                && KeytoESP != fabgl::VK_F11 && KeytoESP != fabgl::VK_F12)
            // SAM Coupe: F1-F10 only (its keyboard has no nav keys to give).
            || (Z80Ops::isSam && Sam::keysToGuest()
                && KeytoESP >= fabgl::VK_F1 && KeytoESP <= fabgl::VK_F10)
            // Enterprise: F1-F8.
            || (Z80Ops::isEnt && Ep::keysToGuest()
                && KeytoESP >= fabgl::VK_F1 && KeytoESP <= fabgl::VK_F8)
            // Quorum: F1-F6 are its #7E keys while Alt+~ says so (quorumKeys).
            || (g_quorum && Quorum::fkeysToGuest
                && KeytoESP >= fabgl::VK_F1 && KeytoESP <= fabgl::VK_F6)
            // PK Hobbit, Alt+~ "all": F1-F8 and the nav block are its framing keys.
            || (g_hobbit && Hobbit::keysMode == Hobbit::KEYS_ALL
                && !(KeytoESP >= fabgl::VK_F9 && KeytoESP <= fabgl::VK_F12));
        bool passToZ80 = extKeysOn
            && KeytoESP != fabgl::VK_PAUSE
            && KeytoESP != fabgl::VK_TILDE
            && KeytoESP != fabgl::VK_GRAVEACCENT
            && KeytoESP != fabgl::VK_PRINTSCREEN
            && KeytoESP != fabgl::VK_SCROLLLOCK
            && KeytoESP != fabgl::VK_NUMLOCK
            && KeytoESP != fabgl::VK_VOLUMEUP
            && KeytoESP != fabgl::VK_VOLUMEDOWN
            && KeytoESP != fabgl::VK_VOLUMEMUTE;
        if (!passToZ80)
        {
          int64_t osd_start = esp_timer_get_time();
          OSD::do_OSD(
              KeytoESP,
              Kbd->isVKDown(fabgl::VK_LALT) || Kbd->isVKDown(fabgl::VK_RALT),
              Kbd->isVKDown(fabgl::VK_LCTRL) || Kbd->isVKDown(fabgl::VK_RCTRL));
          Kbd->emptyVirtualKeyQueue();
#ifdef DIRTY_LINES
          for (int i = 0; i < SPEC_H; i++)
            VIDEO::dirty_lines[i] |= 0x01;
#endif // DIRTY_LINES
          // Refresh border
          VIDEO::brdnextframe = true;
          // While paused the renderer never repaints (CPU::loop bails straight
          // to EndFrame), so whatever the OSD drew stays on screen forever.
          // Repaint the frozen frame and put the PAUSE box back on top.
          if (CPU::paused) {
            VIDEO::RedrawPausedFrame();
            if (nm::available() && !profi_ds80_active) nm::uiPausedBadge();
            else
            OSD::osdCenteredMsg(OSD_PAUSE, LEVEL_INFO, 0);
          }
          ESPectrum::ts_start += esp_timer_get_time() - osd_start;
          return;
        }
        // else: key falls through to extended keyboard polling below
      }
      // Reset keys
      if (Kdown && NextKey.LALT) {
        if (NextKey.CTRL) {
          if (KeytoESP == fabgl::VK_DELETE) {
            // printf("Ctrl + Alt + Supr!\n");
            // ESP host reset
            Config::ram_file = NO_RAM_FILE;
            Config::save();
            OSD::esp_hard_reset();
          } else if (KeytoESP == fabgl::VK_BACKSPACE) {
            // printf("Ctrl + Alt + backSpace!\n");
            // Hard
            if (Config::ram_file != NO_RAM_FILE) {
              Config::ram_file = NO_RAM_FILE;
            }
            Config::last_ram_file = NO_RAM_FILE;
            ESPectrum::reset();
            return;
          }
        } else if (KeytoESP == fabgl::VK_BACKSPACE) {
          // printf("Alt + backSpace!\n");
          // Soft reset
          if (Config::last_ram_file != NO_RAM_FILE) {
            LoadSnapshot(Config::last_ram_file, A_NONE, R_NONE);
            Config::ram_file = Config::last_ram_file;
          } else
            ESPectrum::reset();
          return;
        }
      }

      const uint8_t jt = Config::joyLive();         // NR 0x05 on the Next
      const uint8_t kp = Config::kempPortLive();
      if (jt == JOY_KEMPSTON)
        Ports::port[kp] = 0;
      else if (jt == JOY_FULLER)
        Ports::port[0x7f] = 0xff;

      if (jt == JOY_KEMPSTON) {
        // Kempston 8-bit: 0=right,1=left,2=down,3=up,4=A/fire,5=B/altfire,6=Select,7=Start.
        // The 4 direction codes always drive their own bit. Extra buttons (A,B,C,X,Y,Z,L2,R2)
        // are aliased via joydef slots 6..13: joydef[slot] gives the target action which
        // is resolved to a Kempston bit by the switch below.
        // directions: fixed bit = code - VK_JOY_RIGHT (0..3)
        // A control assigned a keyboard key ("Keyboard mapping") presses that key
        // instead (InputRules.cpp profile) and must not also move the joystick.
        static const uint8_t dirSlot[4] = { 1, 0, 3, 2 };   // right, left, down, up
        for (int i = fabgl::VK_JOY_RIGHT; i <= fabgl::VK_JOY_UP; i++)
          if (Kbd->isVKDown((fabgl::VirtualKey)i) &&
              !Config::joyKeyTarget(dirSlot[i - fabgl::VK_JOY_RIGHT]))
            bitWrite(Ports::port[kp], i - fabgl::VK_JOY_RIGHT, 1);
        // Start, Select and the extra buttons A,B,C,X,Y,Z,L2,R2 -> joydef slots 4..13.
        // Start/Select arrive from the profile as VK_JOY_START / VK_JOY_MODE; Select used to
        // be missing here, so whatever it was mapped to never reached the port.
        static const fabgl::VirtualKey extraRaw[10] = {
          fabgl::VK_JOY_START, fabgl::VK_JOY_MODE,
          fabgl::VK_JOY_A, fabgl::VK_JOY_B, fabgl::VK_JOY_C, fabgl::VK_JOY_X,
          fabgl::VK_JOY_Y, fabgl::VK_JOY_Z, fabgl::VK_JOY_L2, fabgl::VK_JOY_R2
        };
        for (int e = 0; e < 10; e++) {
          if (!Kbd->isVKDown(extraRaw[e])) continue;
          // Resolve the target action for this physical button from its joydef slot.
          // Only VK_JOY_* / VK_DPAD_* joystick targets drive a Kempston bit here;
          // VK_NONE, VK_DPAD_SELECT (no Kempston bit) or a keyboard key means this pad
          // button does nothing on Kempston (a keyboard target is pressed as a key by
          // the profile in InputRules.cpp).
          const int bit = Config::kempstonBit(Config::joydef[4 + e]);
          if (bit >= 0)
            bitWrite(Ports::port[kp], bit, 1);
        }
      } else if (jt == JOY_FULLER) { // Fuller
        if (Kbd->isVKDown(fabgl::VK_JOY_RIGHT) && !Config::joyKeyTarget(1)) {
          bitWrite(Ports::port[0x7f], 3, 0);
        }
        if (Kbd->isVKDown(fabgl::VK_JOY_LEFT) && !Config::joyKeyTarget(0)) {
          bitWrite(Ports::port[0x7f], 2, 0);
        }
        if (Kbd->isVKDown(fabgl::VK_JOY_DOWN) && !Config::joyKeyTarget(3)) {
          bitWrite(Ports::port[0x7f], 1, 0);
        }
        if (Kbd->isVKDown(fabgl::VK_JOY_UP) && !Config::joyKeyTarget(2)) {
          bitWrite(Ports::port[0x7f], 0, 0);
        }
        if (Kbd->isVKDown(fabgl::VK_JOY_A) && !Config::joyKeyTarget(6)) {
          bitWrite(Ports::port[0x7f], 7, 0);
        }
      }

      jShift =
          !(Kbd->isVKDown(fabgl::VK_LSHIFT) || Kbd->isVKDown(fabgl::VK_RSHIFT));
      // Quorum with Alt+~ on: the arrows and Backspace are its #7E keys
      // (quorumKeys), not Caps Shift + 5..8 / 0 — NC reads Caps Shift as Shift.
      const bool qExt = (g_quorum && Quorum::fkeysToGuest)
                     || (g_hobbit && Hobbit::keysMode != Hobbit::KEYS_OFF);   // hobbitKeys
      const bool kBsZx = Kbd->isVKDown(fabgl::VK_BACKSPACE) && !qExt;
      // Cursor Keys
      if (!qExt && Kbd->isVKDown(fabgl::VK_RIGHT)) {
        jShift = false;
        j[8] = jShift;
      }
      if (!qExt && Kbd->isVKDown(fabgl::VK_LEFT)) {
        jShift = false;
        j[5] = jShift;
      }
      if (!qExt && Kbd->isVKDown(fabgl::VK_DOWN)) {
        jShift = false;
        j[6] = jShift;
      }
      if (!qExt && Kbd->isVKDown(fabgl::VK_UP)) {
        jShift = false;
        j[7] = jShift;
      }
      // Spectrum Next keyboard mode (Alt+~): Tab is TRUE VIDEO there, not Extend
      const fabgl::VirtualKey tabExt =
          (Z80Ops::isNext && Config::next_ext_keys) ? fabgl::VK_NONE : VK_ESPECTRUM_TAB;
      // Check keyboard status and map it to Spectrum Ports
      bitWrite(PS2cols[0], 0,
               (jShift) & (!kBsZx) &
                   (!Kbd->isVKDown(fabgl::VK_CAPSLOCK))         // Caps lock
                   & (!Kbd->isVKDown(VK_ESPECTRUM_GRAVEACCENT)) // Edit
                   & (!Kbd->isVKDown(tabExt))         // Extended mode
                   & (!Kbd->isVKDown(fabgl::VK_ESCAPE))         // Break
      );                                                        // CAPS SHIFT
      bitWrite(PS2cols[0], 1,
               (!Kbd->isVKDown(fabgl::VK_Z)) & (!Kbd->isVKDown(fabgl::VK_z)));
      bitWrite(PS2cols[0], 2,
               (!Kbd->isVKDown(fabgl::VK_X)) & (!Kbd->isVKDown(fabgl::VK_x)));
      bitWrite(PS2cols[0], 3,
               (!Kbd->isVKDown(fabgl::VK_C)) & (!Kbd->isVKDown(fabgl::VK_c)));
      bitWrite(PS2cols[0], 4,
               (!Kbd->isVKDown(fabgl::VK_V)) & (!Kbd->isVKDown(fabgl::VK_v)));

      bitWrite(PS2cols[1], 0,
               (!Kbd->isVKDown(fabgl::VK_A)) & (!Kbd->isVKDown(fabgl::VK_a)));
      bitWrite(PS2cols[1], 1,
               (!Kbd->isVKDown(fabgl::VK_S)) & (!Kbd->isVKDown(fabgl::VK_s)));
      bitWrite(PS2cols[1], 2,
               (!Kbd->isVKDown(fabgl::VK_D)) & (!Kbd->isVKDown(fabgl::VK_d)));
      bitWrite(PS2cols[1], 3,
               (!Kbd->isVKDown(fabgl::VK_F)) & (!Kbd->isVKDown(fabgl::VK_f)));
      bitWrite(PS2cols[1], 4,
               (!Kbd->isVKDown(fabgl::VK_G)) & (!Kbd->isVKDown(fabgl::VK_g)));

      bitWrite(PS2cols[2], 0,
               (!Kbd->isVKDown(fabgl::VK_Q)) & (!Kbd->isVKDown(fabgl::VK_q)));
      bitWrite(PS2cols[2], 1,
               (!Kbd->isVKDown(fabgl::VK_W)) & (!Kbd->isVKDown(fabgl::VK_w)));
      bitWrite(PS2cols[2], 2,
               (!Kbd->isVKDown(fabgl::VK_E)) & (!Kbd->isVKDown(fabgl::VK_e)));
      bitWrite(PS2cols[2], 3,
               (!Kbd->isVKDown(fabgl::VK_R)) & (!Kbd->isVKDown(fabgl::VK_r)));
      bitWrite(PS2cols[2], 4,
               (!Kbd->isVKDown(fabgl::VK_T)) & (!Kbd->isVKDown(fabgl::VK_t)));

      bitWrite(PS2cols[3], 0,
               (!Kbd->isVKDown(fabgl::VK_1)) &
                   (!Kbd->isVKDown(fabgl::VK_EXCLAIM)) &
                   (!Kbd->isVKDown(VK_ESPECTRUM_GRAVEACCENT)) // Edit
                   & (j[1]));
      bitWrite(PS2cols[3], 1,
               (!Kbd->isVKDown(fabgl::VK_2)) & (!Kbd->isVKDown(fabgl::VK_AT)) &
                   (!Kbd->isVKDown(fabgl::VK_CAPSLOCK)) // Caps lock
                   & (j[2]));
      bitWrite(PS2cols[3], 2,
               (!Kbd->isVKDown(fabgl::VK_3)) &
                   (!Kbd->isVKDown(fabgl::VK_HASH)) & (j[3]));
      bitWrite(PS2cols[3], 3,
               (!Kbd->isVKDown(fabgl::VK_4)) &
                   (!Kbd->isVKDown(fabgl::VK_DOLLAR)) & (j[4]));
      bitWrite(PS2cols[3], 4,
               (!Kbd->isVKDown(fabgl::VK_5)) &
                   (!Kbd->isVKDown(fabgl::VK_PERCENT)) & (j[5]));

      bitWrite(PS2cols[4], 0,
               (!Kbd->isVKDown(fabgl::VK_0)) &
                   (!Kbd->isVKDown(fabgl::VK_RIGHTPAREN)) &
                   (!kBsZx) & (j[0]));
      bitWrite(PS2cols[4], 1,
               !Kbd->isVKDown(fabgl::VK_9) &
                   (!Kbd->isVKDown(fabgl::VK_LEFTPAREN)) & (j[9]));
      bitWrite(PS2cols[4], 2,
               (!Kbd->isVKDown(fabgl::VK_8)) &
                   (!Kbd->isVKDown(fabgl::VK_ASTERISK)) & (j[8]));
      bitWrite(PS2cols[4], 3,
               (!Kbd->isVKDown(fabgl::VK_7)) &
                   (!Kbd->isVKDown(fabgl::VK_AMPERSAND)) & (j[7]));
      bitWrite(PS2cols[4], 4,
               (!Kbd->isVKDown(fabgl::VK_6)) &
                   (!Kbd->isVKDown(fabgl::VK_CARET)) & (j[6]));

      bitWrite(PS2cols[5], 0,
               (!Kbd->isVKDown(fabgl::VK_P)) & (!Kbd->isVKDown(fabgl::VK_p)) &
                   (!Kbd->isVKDown(fabgl::VK_QUOTE)) // Double quote
      );
      bitWrite(PS2cols[5], 1,
               (!Kbd->isVKDown(fabgl::VK_O)) & (!Kbd->isVKDown(fabgl::VK_o)) &
                   (!Kbd->isVKDown(fabgl::VK_SEMICOLON)) // Semicolon
      );
      bitWrite(PS2cols[5], 2,
               (!Kbd->isVKDown(fabgl::VK_I)) & (!Kbd->isVKDown(fabgl::VK_i)));
      bitWrite(PS2cols[5], 3,
               (!Kbd->isVKDown(fabgl::VK_U)) & (!Kbd->isVKDown(fabgl::VK_u)));
      bitWrite(PS2cols[5], 4,
               (!Kbd->isVKDown(fabgl::VK_Y)) & (!Kbd->isVKDown(fabgl::VK_y)));

      bitWrite(PS2cols[6], 0, !Kbd->isVKDown(fabgl::VK_RETURN));
      bitWrite(PS2cols[6], 1,
               (!Kbd->isVKDown(fabgl::VK_L)) & (!Kbd->isVKDown(fabgl::VK_l)));
      bitWrite(PS2cols[6], 2,
               (!Kbd->isVKDown(fabgl::VK_K)) & (!Kbd->isVKDown(fabgl::VK_k)));
      bitWrite(PS2cols[6], 3,
               (!Kbd->isVKDown(fabgl::VK_J)) & (!Kbd->isVKDown(fabgl::VK_j)));
      bitWrite(PS2cols[6], 4,
               (!Kbd->isVKDown(fabgl::VK_H)) & (!Kbd->isVKDown(fabgl::VK_h)));

      bitWrite(PS2cols[7], 0,
               !Kbd->isVKDown(fabgl::VK_SPACE) &
                   (!Kbd->isVKDown(fabgl::VK_ESCAPE)) // Break
      );
      bitWrite(PS2cols[7], 1,
               (!Kbd->isVKDown(fabgl::VK_LCTRL)) // SYMBOL SHIFT
                   & (!Kbd->isVKDown(fabgl::VK_RCTRL)) &
                   (!Kbd->isVKDown(fabgl::VK_COMMA))       // Comma
                   & (!Kbd->isVKDown(fabgl::VK_PERIOD))    // Period
                   & (!Kbd->isVKDown(fabgl::VK_SEMICOLON)) // Semicolon
                   & (!Kbd->isVKDown(fabgl::VK_QUOTE))     // Double quote
                   & (!Kbd->isVKDown(tabExt))    // Extended mode
      );                                                   // SYMBOL SHIFT
      bitWrite(PS2cols[7], 2,
               (!Kbd->isVKDown(fabgl::VK_M)) & (!Kbd->isVKDown(fabgl::VK_m)) &
                   (!Kbd->isVKDown(fabgl::VK_PERIOD)) // Period
      );
      bitWrite(PS2cols[7], 3,
               (!Kbd->isVKDown(fabgl::VK_N)) & (!Kbd->isVKDown(fabgl::VK_n)) &
                   (!Kbd->isVKDown(fabgl::VK_COMMA)) // Comma
      );
      bitWrite(PS2cols[7], 4,
               (!Kbd->isVKDown(fabgl::VK_B)) & (!Kbd->isVKDown(fabgl::VK_b)));

      if (Z80Ops::isNext) nextExtKeys(Kbd, PS2cols);
      if (Z80Ops::isSam) samKeys(Kbd);
      if (Z80Ops::isEnt) epKeys(Kbd);
#if LYNX_ROM
      if (Z80Ops::isLynx) lynxKeys(Kbd);
#endif
      if (g_quorum) quorumKeys(Kbd);
      if (g_hobbit) hobbitKeys(Kbd, PS2cols);

      // ── Profi extended keyboard ─────────────────────────────────────────
      // Active when arch=Profi and extended keyboard mode is on.
      //
      // Mechanism (verified from profi_v10.rom bank 0 disasm):
      //  - The ROM scanner (0x03A9) reads bit5 of each port 0xFE half-row into
      //    RAM 0x99DA. Bit5 of row 6 (0xBFFE) is the "ALT" modifier (BIT 6,A at
      //    0x1303). Held bit5 is asserted via extPort[6].
      //  - When ALT is set, the decoded ZX key is remapped via the table at
      //    ROM 0x365B: ALT + bare letter A..P → codes 0x75..0x84.
      //
      //  Matrix coords: rows are the 8 port-0xFE half-rows 0..7
      //  (0xFEFE,0xFDFE,0xFBFE,0xF7FE,0xEFFE,0xDFFE,0xBFFE,0x7FFE);
      //  CapsShift=(0,0), SymbolShift=(7,1).
      //
      //  TWO produce paths (verified via test cell-table 0x3427 + decode tables
      //  0x0450/0x0478/0x04A0 + ALT-remap 0x365B):
      //   (A) ALT held → bare letter remapped: A..J→F1-F10, K..P→nav (0x7F-0x84)
      //   (B) NO ALT → CapsShift/SymShift combo decoded directly:
      //         F11=Caps+Q(0x67) F12=Caps+W(0x68) ESC=Sym+1(0x1B) TAB=Sym+I(0x09)
      //  Path-B keys MUST NOT assert ALT, or 0x365B would remap them.
      if (Z80Ops::isProfi && Config::profi_ext_keys) {
        // Path A — bare letter
        bool f1  = Kbd->isVKDown(fabgl::VK_F1);
        bool f2  = Kbd->isVKDown(fabgl::VK_F2);
        bool f3  = Kbd->isVKDown(fabgl::VK_F3);
        bool f4  = Kbd->isVKDown(fabgl::VK_F4);
        bool f5  = Kbd->isVKDown(fabgl::VK_F5);
        bool f6  = Kbd->isVKDown(fabgl::VK_F6);
        bool f7  = Kbd->isVKDown(fabgl::VK_F7);
        bool f8  = Kbd->isVKDown(fabgl::VK_F8);
        bool f9  = Kbd->isVKDown(fabgl::VK_F9);
        bool f10 = Kbd->isVKDown(fabgl::VK_F10);
        bool kHome = Kbd->isVKDown(fabgl::VK_HOME);
        bool kEnd  = Kbd->isVKDown(fabgl::VK_END);
        bool kPgUp = Kbd->isVKDown(fabgl::VK_PAGEUP);
        bool kPgDn = Kbd->isVKDown(fabgl::VK_PAGEDOWN);
        bool kIns  = Kbd->isVKDown(fabgl::VK_INSERT);
        bool kDel  = Kbd->isVKDown(fabgl::VK_DELETE);
        // Arrows = CapsShift + 5/6/7/8 (ZX cursor keys; CAPS decode layer, no ALT)
        bool kUp    = Kbd->isVKDown(fabgl::VK_UP);
        bool kDown  = Kbd->isVKDown(fabgl::VK_DOWN);
        bool kLeft  = Kbd->isVKDown(fabgl::VK_LEFT);
        bool kRight = Kbd->isVKDown(fabgl::VK_RIGHT);
        // SymShift symbol keys not in the base ZX matrix (Profi sym layer 0x3B97)
        bool sMinus  = Kbd->isVKDown(fabgl::VK_MINUS);
        bool sEqual  = Kbd->isVKDown(fabgl::VK_EQUALS);
        bool sLBrk   = Kbd->isVKDown(fabgl::VK_LEFTBRACKET);
        bool sRBrk   = Kbd->isVKDown(fabgl::VK_RIGHTBRACKET);
        bool sBSlash = Kbd->isVKDown(fabgl::VK_BACKSLASH);
        bool sSlash  = Kbd->isVKDown(fabgl::VK_SLASH);
        bool sColon  = Kbd->isVKDown(fabgl::VK_COLON);
        bool sQuote  = Kbd->isVKDown(fabgl::VK_QUOTE);
        bool sSemi   = Kbd->isVKDown(fabgl::VK_SEMICOLON);
        bool sComma  = Kbd->isVKDown(fabgl::VK_COMMA);   // Sym+N → ','
        bool sPeriod = Kbd->isVKDown(fabgl::VK_PERIOD);  // Sym+M → '.'
        bool kBS     = Kbd->isVKDown(fabgl::VK_BACKSPACE); // Caps+0 → BS

        // Path B — Caps/Sym combo
        bool f11  = Kbd->isVKDown(fabgl::VK_F11);
        bool f12  = Kbd->isVKDown(fabgl::VK_F12);
        bool kEsc = Kbd->isVKDown(fabgl::VK_ESCAPE);
        bool kTab = Kbd->isVKDown(fabgl::VK_TAB);
        bool kCaps = Kbd->isVKDown(fabgl::VK_CAPSLOCK);
        bool lAlt = Kbd->isVKDown(fabgl::VK_LALT);   // left Alt  → Sym+Enter (0x69)
        bool rAlt = Kbd->isVKDown(fabgl::VK_RALT);   // right Alt → Sym+Space (0x71)
        bool altDown = lAlt || rAlt;

        // extPort bit5 = Profi ext column. Bit5-of-row6 (0xBFFE) is the "ALT"
        // modifier (ROM BIT 6,(0x99DA) at 0x114E). ALT makes the ROM remap a
        // bare letter via table 0x3571: A..J → F1-F10 (0x75-0x7E),
        // K..P → nav (0x7F-0x84). Without ALT the letters stay as A..P.
        for (int i = 0; i < 8; i++) Ports::extPort[i] |= 0x20;
        bool anyFkey = f1||f2||f3||f4||f5||f6||f7||f8||f9||f10;
        bool anyNav  = kHome || kEnd || kPgUp || kPgDn || kIns || kDel;
        // Direct Alt+letter combo: holding physical Alt + a normal letter that
        // the 0x3571 table remaps (A..P) should yield the same F-key/nav code
        // as the dedicated F-keys do — exactly like the real Profi keyboard.
        // The letter is already placed in the matrix by the normal scan; we
        // just add bit5 so the ROM remaps it. (A..J→F1-F10, K..P→nav.)
        bool altLetter = altDown &&
          (Kbd->isVKDown(fabgl::VK_A)||Kbd->isVKDown(fabgl::VK_a)||
           Kbd->isVKDown(fabgl::VK_B)||Kbd->isVKDown(fabgl::VK_b)||
           Kbd->isVKDown(fabgl::VK_C)||Kbd->isVKDown(fabgl::VK_c)||
           Kbd->isVKDown(fabgl::VK_D)||Kbd->isVKDown(fabgl::VK_d)||
           Kbd->isVKDown(fabgl::VK_E)||Kbd->isVKDown(fabgl::VK_e)||
           Kbd->isVKDown(fabgl::VK_F)||Kbd->isVKDown(fabgl::VK_f)||
           Kbd->isVKDown(fabgl::VK_G)||Kbd->isVKDown(fabgl::VK_g)||
           Kbd->isVKDown(fabgl::VK_H)||Kbd->isVKDown(fabgl::VK_h)||
           Kbd->isVKDown(fabgl::VK_I)||Kbd->isVKDown(fabgl::VK_i)||
           Kbd->isVKDown(fabgl::VK_J)||Kbd->isVKDown(fabgl::VK_j)||
           Kbd->isVKDown(fabgl::VK_K)||Kbd->isVKDown(fabgl::VK_k)||
           Kbd->isVKDown(fabgl::VK_L)||Kbd->isVKDown(fabgl::VK_l)||
           Kbd->isVKDown(fabgl::VK_M)||Kbd->isVKDown(fabgl::VK_m)||
           Kbd->isVKDown(fabgl::VK_N)||Kbd->isVKDown(fabgl::VK_n)||
           Kbd->isVKDown(fabgl::VK_O)||Kbd->isVKDown(fabgl::VK_o)||
           Kbd->isVKDown(fabgl::VK_P)||Kbd->isVKDown(fabgl::VK_p));
        // Bit5 (the 0x3571-remap modifier): for dedicated F1-F10/nav keys, and
        // for a direct physical Alt+letter combo. NOT for Alt-alone (that lights
        // the Alt cell via Sym+Enter/Space below; bit5 on row6 would corrupt it).
        if (anyFkey || anyNav || altLetter)
          Ports::extPort[6] &= ~0x20;

        // Path A: bare letter (ROM decodes A=F1 … J=F10; K..P + ALT = nav)
        if (f1)    PS2cols[1] &= ~0x01;   // A → (1,0)  F1
        if (f2)    PS2cols[7] &= ~0x10;   // B → (7,4)  F2
        if (f3)    PS2cols[0] &= ~0x08;   // C → (0,3)  F3
        if (f4)    PS2cols[1] &= ~0x04;   // D → (1,2)  F4
        if (f5)    PS2cols[2] &= ~0x04;   // E → (2,2)  F5
        if (f6)    PS2cols[1] &= ~0x08;   // F → (1,3)  F6
        if (f7)    PS2cols[1] &= ~0x10;   // G → (1,4)  F7
        if (f8)    PS2cols[6] &= ~0x10;   // H → (6,4)  F8
        if (f9)    PS2cols[5] &= ~0x04;   // I → (5,2)  F9
        if (f10)   PS2cols[6] &= ~0x08;   // J → (6,3)  F10
        if (kHome) PS2cols[6] &= ~0x04;   // K → (6,2)  HOME (0x7F)
        if (kEnd)  PS2cols[6] &= ~0x02;   // L → (6,1)  END  (0x80)
        if (kPgUp) PS2cols[7] &= ~0x04;   // M → (7,2)  PgUp (0x81)
        if (kPgDn) PS2cols[7] &= ~0x08;   // N → (7,3)  PgDn (0x82)
        if (kIns)  PS2cols[5] &= ~0x02;   // O → (5,1)  INS  (0x83)
        if (kDel)  PS2cols[5] &= ~0x01;   // P → (5,0)  DEL  (0x84)

        // Arrows = CapsShift + 5/6/7/8 (CAPS decode layer, no ALT)
        //   LEFT=Caps+5(3,4) DOWN=Caps+6(4,4) UP=Caps+7(4,3) RIGHT=Caps+8(4,2)
        if (kLeft)  { PS2cols[0] &= ~0x01; PS2cols[3] &= ~0x10; } // Caps+5 LEFT
        if (kDown)  { PS2cols[0] &= ~0x01; PS2cols[4] &= ~0x10; } // Caps+6 DOWN
        if (kUp)    { PS2cols[0] &= ~0x01; PS2cols[4] &= ~0x08; } // Caps+7 UP
        if (kRight) { PS2cols[0] &= ~0x01; PS2cols[4] &= ~0x04; } // Caps+8 RIGHT

        // Path B: shift-combo specials (hddboot decode tables 0x3B6F/97/BF).
        //   F11=Sym+Q(0x67) F12=Sym+W(0x68) ESC=Caps+1(0x1B) TAB=Caps+I(0x09)
        // The normal scanner maps VK_ESCAPE→Break (Caps+Space), so release the
        // stray Space bit first so ESC decodes cleanly to 0x1B.
        if ((kEsc || kTab) && !Kbd->isVKDown(fabgl::VK_SPACE))
          PS2cols[7] |= 0x01;            // release Space (7,0) left by ESC=Break
        // TAB: normal scan sets "Extended mode" = Caps+Sym; release stray SymShift.
        if (kTab) PS2cols[7] |= 0x02;
        // QUOTE: normal scan sets "Double quote" = Sym+P; release stray P (5,0).
        if (sQuote) PS2cols[5] |= 0x01;
        // CAPSLOCK: normal scan sets Caps+"2"; release stray "2" (3,1) so the
        // CpLoc cell (code 0x70 = Caps+Sym) decodes cleanly.
        if (kCaps) PS2cols[3] |= 0x02;
        if (f11) { PS2cols[7] &= ~0x02; PS2cols[2] &= ~0x01; } // Sym+Q → F11 (0x67)
        if (f12) { PS2cols[7] &= ~0x02; PS2cols[2] &= ~0x02; } // Sym+W → F12 (0x68)
        if (kEsc) { PS2cols[0] &= ~0x01; PS2cols[3] &= ~0x01; } // Caps+1 → ESC (0x1B)
        if (kTab) { PS2cols[0] &= ~0x01; PS2cols[5] &= ~0x04; } // Caps+I → TAB (0x09)
        if (kCaps){ PS2cols[0] &= ~0x01; PS2cols[7] &= ~0x02; } // Caps+Sym → CpLoc (0x70)
        // Alt cell (code 0x69) = SymShift + Enter. The bit5 modifier alone is
        // stripped by the scanner (AND 0x1F at 0x0618) and never decodes to a
        // code, so the test can't show it from extPort[6]; the real Profi Alt
        // key closes Sym+Enter. Assert that so the Alt cell lights.
        // Alt cell (Alt held alone, no remappable letter): L=Sym+Enter, R=Sym+Space.
        // Skipped when altLetter — then Alt acts as the F-key/nav remap modifier.
        if (lAlt && !altLetter) { PS2cols[7] &= ~0x02; PS2cols[6] &= ~0x01; } // → L-Alt (0x69)
        if (rAlt && !altLetter) { PS2cols[7] &= ~0x02; PS2cols[7] &= ~0x01; } // → R-Alt (0x71)

        // SymShift symbol keys (Profi sym layer): assert SymShift(7,1) + base key
        if (sMinus)  { PS2cols[7] &= ~0x02; PS2cols[6] &= ~0x08; } // Sym+J → '-'
        if (sEqual)  { PS2cols[7] &= ~0x02; PS2cols[6] &= ~0x02; } // Sym+L → '='
        if (sLBrk)   { PS2cols[7] &= ~0x02; PS2cols[5] &= ~0x10; } // Sym+Y → '['
        if (sRBrk)   { PS2cols[7] &= ~0x02; PS2cols[5] &= ~0x08; } // Sym+U → ']'
        if (sBSlash) { PS2cols[7] &= ~0x02; PS2cols[1] &= ~0x04; } // Sym+D → '\'
        if (sSlash)  { PS2cols[7] &= ~0x02; PS2cols[0] &= ~0x10; } // Sym+V → '/'
        if (sColon)  { PS2cols[7] &= ~0x02; PS2cols[0] &= ~0x02; } // Sym+Z → ':'
        if (sQuote)  { PS2cols[7] &= ~0x02; PS2cols[4] &= ~0x08; } // Sym+7 → '\''
        if (sSemi)   { PS2cols[7] &= ~0x02; PS2cols[5] &= ~0x02; } // Sym+O → ';'

        // Profi labels Ctrl/Shift opposite to ZX: cell "Ctrl"=CapsShift(0,0),
        // cell "Shift"=SymShift(7,1). Normal scanner maps phys-Shift→CapsShift
        // and phys-Ctrl→SymShift, so they appear swapped. In Ext mode drive
        // these two bits from the swapped physical keys so cells match labels.
        bool physCtrl  = Kbd->isVKDown(fabgl::VK_LCTRL)  || Kbd->isVKDown(fabgl::VK_RCTRL);
        bool physShift = Kbd->isVKDown(fabgl::VK_LSHIFT) || Kbd->isVKDown(fabgl::VK_RSHIFT);
        // Final authoritative value of the two shift bits, computed from ALL
        // sources at once (the normal scanner's reversed phys-Shift→CapsShift /
        // phys-Ctrl→SymShift is overridden here). A bit is asserted (cleared)
        // if ANY consumer needs it; otherwise released.
        //   CapsShift(0,0): phys Ctrl (swap), arrows, ESC, TAB, CapsLock
        //   SymShift(7,1):  phys Shift (swap), F11, F12, CapsLock, all sym-symbols
        bool anyArrow = kUp || kDown || kLeft || kRight;
        // Disasm: CapsShift-alone→0x74→cell "Ctrl"; SymShift-alone→0x73→cell
        // "Shift". So phys Ctrl → CapsShift, phys Shift → SymShift.
        bool needCaps = physCtrl || anyArrow || kEsc || kTab || kCaps || kBS;
        bool needSym  = physShift || f11 || f12 || kCaps || (altDown && !altLetter)
                      || sMinus || sEqual || sLBrk || sRBrk || sBSlash
                      || sSlash || sColon || sQuote || sSemi
                      || sComma || sPeriod;
        bitWrite(PS2cols[0], 0, !needCaps);
        bitWrite(PS2cols[7], 1, !needSym);

      } else {
        // Not in extended mode — release all extended bits
        for (int i = 0; i < 8; i++) Ports::extPort[i] = 0xFF;
      }
    }
  }
  if (r) {
    for (uint8_t rowidx = 0; rowidx < 8; rowidx++) {
      Ports::port[rowidx] = PS2cols[rowidx];
    }
  }
}

// The beeper keeps the one absolute T-state cursor of the audio mixers (AY,
// Covox and the rest derive their position from CPU::tstates itself). A guest
// that drops the clock mid-frame — NextZXOS's Browser writes NR 0x07 = 0 around
// its error BEEP and back to 3 after it — has CPU::tstates shifted right while
// lastBeeperTstates stays in the old units: the next delta wrapped to ~4e9,
// the sample loop below ran past overSamplebuf (640 B) for good and corrupted
// the HDMI audio ring pointer and the frame-buffer row table behind it —
// SIGBUS on both cores at once (hw 2026-10-08). Same shift as the caller's.
void ESPectrum::beeperClockRescale(uint8_t om, uint8_t nm) {
  if (om == nm) return;
  auto sc = [&](uint32_t v) { return nm > om ? v << (nm - om) : v >> (om - nm); };
  lastBeeperTstates     = sc(lastBeeperTstates);
  beeperTstatesInSample = sc(beeperTstatesInSample);
  beeperSampleAccum     = sc(beeperSampleAccum);
  accumulatorFP         = sc(accumulatorFP);
}

__not_in_flash("audio") void ESPectrum::BeeperGetSample() {
  uint32_t currentTstates = CPU::tstates;
  uint32_t delta = currentTstates - lastBeeperTstates;
  lastBeeperTstates = currentTstates;

  uint32_t effectiveFP = tstatesPerSampleFP;
  if (multiplicator) effectiveFP <<= multiplicator;

  // Accumulate beeper value weighted by time
  beeperSampleAccum += lastaudioBit * delta;
  beeperTstatesInSample += delta;
  accumulatorFP += (delta << 8);

  // Generate completed output samples
  // Bounded by the buffer: a T-state cursor that ever goes wrong must cost a
  // click, not the memory behind overSamplebuf (see beeperClockRescale).
  while (accumulatorFP >= effectiveFP && audbufcntover < ESP_AUDIO_SAMPLES_PENTAGON) {
    accumulatorFP -= effectiveFP;
    // Overflow tstates belong to next sample
    uint32_t overflowTstates = accumulatorFP >> 8;
    uint32_t completedAccum = beeperSampleAccum - lastaudioBit * overflowTstates;
    uint32_t completedTstates = beeperTstatesInSample - overflowTstates;
    // Write tstate-weighted average directly. At 14/28 MHz (multiplicator >= 2)
    // one output sample spans 448/896 T — past the 256-entry beeper_recip table,
    // so the guard zeroed EVERY sample (beeper + tape audio silent in turbo).
    // Scaling both halves of the average down by the multiplicator keeps the
    // quotient and puts the divisor back in table range; m<=1 (112/224 T) stays
    // on the exact original path.
    uint32_t ca = completedAccum, ct = completedTstates;
    if (multiplicator >= 2) {
      ca >>= multiplicator;
      ct >>= multiplicator;
    }
    overSamplebuf[audbufcntover++] = (ct > 0 && ct < 256)
        ? (uint32_t)(ca * beeper_recip[ct]) >> 16 : 0;
    // Carry overflow to next sample
    beeperSampleAccum = lastaudioBit * overflowTstates;
    beeperTstatesInSample = overflowTstates;
  }
}

// The T-state at which audbufpos next exceeds audbufcntCovox depends on
// (audbufcntCovox, divider, multiplicator) only — (t / d) >> m is
// floor(t / (d << m)) — so it is cached against those three and a call before
// it is a no-op without the division. A CTC sample player writes 4 DAC ports
// per interrupt, ~2500 calls a frame, and nearly all of them land inside one
// sample (NXModPlayer, 1.7% of core0, 2026-10-14).
// The held DAC levels into the frame mix over [pos, pos + n): Covox, SounDrive
// and the Next / SAM DACs (lastCovoxVal = left, lastCovoxValR = right).
static inline __attribute__((always_inline)) void covoxAdd(int pos, int n) {
  if (n <= 0 || pos < 0 || pos >= ESP_AUDIO_SAMPLES_PENTAGON) return;
  if (pos + n > ESP_AUDIO_SAMPLES_PENTAGON) n = ESP_AUDIO_SAMPLES_PENTAGON - pos;
  const uint32_t vl = (uint8_t)ESPectrum::lastCovoxVal, vr = (uint8_t)ESPectrum::lastCovoxValR;
  uint8_t* l = ESPectrum::audioBuffer_L + pos;
  uint8_t* r = ESPectrum::audioBuffer_R + pos;
  while (n-- > 0) {
    uint32_t t = *l + vl; *l++ = t > 255u ? 255u : (uint8_t)t;
    t = *r + vr;          *r++ = t > 255u ? 255u : (uint8_t)t;
  }
}

static uint32_t s_cvNextT = 0, s_cvKeyCnt = 0xFFFFFFFFu;
static uint8_t  s_cvKeyD = 0, s_cvKeyM = 0xFF;
__not_in_flash("audio") void ESPectrum::CovoxGetSample() {
  if (!CovoxSubsys::enabled) return;
  if (audbufcntCovox == s_cvKeyCnt && audioCOVOXDivider == s_cvKeyD && multiplicator == s_cvKeyM &&
      CPU::tstates < s_cvNextT)
    return;
  uint32_t audbufpos = CPU::tstates / audioCOVOXDivider;
  if (multiplicator)
    audbufpos >>= multiplicator;
  if (audbufpos > audbufcntCovox) {
    if (audbufpos > ESP_AUDIO_SAMPLES_PENTAGON) audbufpos = ESP_AUDIO_SAMPLES_PENTAGON;
    covoxAdd(audbufcntCovox, (int)audbufpos - (int)audbufcntCovox);
    audbufcntCovox = audbufpos;
  }
  s_cvKeyCnt = audbufcntCovox; s_cvKeyD = audioCOVOXDivider; s_cvKeyM = multiplicator;
  s_cvNextT = ((audbufcntCovox + 1) * (uint32_t)audioCOVOXDivider) << multiplicator;
}

// One-pole DC blocker — the model of a sound card's output coupling cap.
// The FM chips can legitimately emit a CONSTANT: a mute sequence that writes
// RR=0 freezes slots mid-release forever (infinity rate), and with the phase
// stopped the operator output is a frozen sine sample — pure DC. A real card
// AC-couples that away; digitally it sat on the mix as a permanent level
// after playback (hw 2026-09-02, "все YM чипы"). k = 255/256 (~20 Hz at
// 31250), inaudible against music. The per-buffer quiet counters below gate
// the mixer's mid-scale bias by the FILTERED output — EG-state-based gating
// can be wedged forever by exactly those frozen slots.
// dc = the running DC estimate in Q16 (a one-pole low-pass, ~19 Hz at
// 31250). NOT the naive `y = x - x1 + y1 - (y1>>8)` integer high-pass: that
// one has a dead zone of +/-256 (the >>8 rounds to zero for |y1|<256) and
// leaves up to 255 of residual DC — above the 128 mix threshold, so the gate
// never cleared (hw 2026-09-02). Estimating DC in Q16 and subtracting leaves
// a residual under 1 LSB, so a frozen-DC chip really reads as silent.
struct DcBlock { int32_t dc; };
static DcBlock s_dcOplL, s_dcOplR, s_dcOpll, s_dcFm;
static uint32_t s_oplOutQuiet = 1u << 30, s_opllOutQuiet = 1u << 30;

__not_in_flash("audio") static void dcblock_run(int16_t* buf, int count, DcBlock& st, uint32_t* quiet) {
  bool active = false;
  int32_t dc = st.dc;
  for (int i = 0; i < count; i++) {
    int32_t x = buf[i];
    dc += (int32_t)((((int64_t)x << 16) - dc) >> 8);
    int32_t y = x - (dc >> 16);
    if (y > 32767) y = 32767; else if (y < -32768) y = -32768;
    buf[i] = (int16_t)y;
    // "Active" means the sample actually contributes to the mix: the mixer
    // taps this buffer as (y >> 7), so |y| < 128 adds exactly zero — the
    // precise silence test the EG-state one could never be.
    if (y >= 128 || y <= -128) active = true;
  }
  st.dc = dc;
  if (quiet) {
    if (active) *quiet = 0;
    else if (*quiet < 0x40000000u) *quiet += count;
  }
}

// Both YM2203 FM halves into audioBufferFM[bufpos .. bufpos+count-1]. The range
// is cleared first because gen() accumulates: on a TFM board the two chips' FM
// outputs are summed on the way to the DAC, exactly like this.
// In FLASH since 2026-11-21 (was __not_in_flash "audio", 508 B of SRAM on every
// build): all it does is call OpnFm::gen, which is flash code anyway. The RAM
// caller (AYGetSample) tests TsfmSubsys::enabled first, so with TSFM off an AY
// write never reaches flash through here.
#ifndef MIX_PROBE
#define MIX_PROBE 0
#endif
#if MIX_PROBE
// [MIXT] (2026-12-03, TheLink dragon: post 3 ms, mix 2.7): FMGenSound's time in all its
// callers (the frame-end block AND AYGetSample's catch-up inside the guest), per second.
static uint32_t s_mixt_fm_us = 0, s_mixt_fm_n = 0, s_mixt_fm_smp = 0;
// per chip: gen time, and audible operators (OpnFm::activeOps) summed per call
static uint32_t s_mixt_chip_us[2] = {0, 0}, s_mixt_chip_ops[2] = {0, 0};
#endif
void ESPectrum::FMGenSound(int count, int bufpos) {
  if (!TsfmSubsys::enabled || !audioBufferFM) return;
#if MIX_PROBE
  const uint32_t _t = time_us_32();
#endif
  memset(audioBufferFM + bufpos, 0, count * sizeof(int16_t));
#if MIX_PROBE
  if (opnfm[0]) { const uint32_t t0 = time_us_32(); opnfm[0]->gen(audioBufferFM, count, bufpos); s_mixt_chip_us[0] += time_us_32() - t0; s_mixt_chip_ops[0] += opnfm[0]->activeOps(); }
  if (opnfm[1]) { const uint32_t t0 = time_us_32(); opnfm[1]->gen(audioBufferFM, count, bufpos); s_mixt_chip_us[1] += time_us_32() - t0; s_mixt_chip_ops[1] += opnfm[1]->activeOps(); }
#else
  if (opnfm[0]) opnfm[0]->gen(audioBufferFM, count, bufpos);
  if (opnfm[1]) opnfm[1]->gen(audioBufferFM, count, bufpos);
#endif
  dcblock_run(audioBufferFM + bufpos, count, s_dcFm, nullptr);
#if MIX_PROBE
  s_mixt_fm_us += time_us_32() - _t; s_mixt_fm_n++; s_mixt_fm_smp += count;
#endif
}

#define OPL_WRITE_QUEUE_LEN 512
// Queue entry: pos (bits 0-14; a frame is < 1024 samples) | bit 15 = MoonSound
// wave write | FM port (bits 16-17) or wave register (bits 16-23) | value << 24.
#define OPLQ_POS_MASK 0x7FFFu
#define OPLQ_WAVE     0x8000u

static inline void oplQueueApply(uint32_t e) {
  if (e & OPLQ_WAVE) { if (moonpcm) moonpcm->write((uint8_t)(e >> 16), (uint8_t)(e >> 24)); }
  else oplfm->write((e >> 16) & 3, (uint8_t)(e >> 24));
}
static uint8_t s_oplHiAddr = 0;   // last #C6 address byte (NEW2 = reg 0x105 bit 1)

// YMF262 into audioBufferOPL_L/R[bufpos .. bufpos+count-1]; cleared first
// because OplFm::gen accumulates. Queued register writes are applied at their
// exact sample positions inside the pass (see oplWriteQueue in ESPectrum.h),
// so one contiguous per-frame call reproduces the per-write catch-up stream
// sample for sample.
// OPL cost meter (OPL_PERF_TRACE builds): microseconds spent generating OPL
// audio, dumped once per ~300 frames from the frame-boundary block below
// while audible. This is the number that attributed the Doom IDL<0 dips.
#if OPL_PERF_TRACE
static uint32_t g_opl_gen_us = 0;
static uint32_t g_moon_gen_us = 0;   // the MoonPcm share of the above
#endif
#if MOONSOUND
static uint32_t g_opl_frame_us = 0;  // this frame's OPLGenSound time (the half-rate policy)
#endif

void ESPectrum::OPLGenSound(int count, int bufpos) {
  if (!OplSubsys::enabled || !audioBufferOPL_L || !oplfm) return;
#if MOONSOUND
  if (g_moon_c1_live) return;   // both halves generate on core1 (MoonSplit); the frame end joins + sums
#endif
#if OPL_PERF_TRACE
  uint32_t _t0 = time_us_32();
#endif
#if MOONSOUND
  const uint32_t _f0 = time_us_32();
#endif
  memset(audioBufferOPL_L + bufpos, 0, count * sizeof(int16_t));
  memset(audioBufferOPL_R + bufpos, 0, count * sizeof(int16_t));
  uint32_t cur = bufpos, end = bufpos + count;
  while (cur < end) {
    uint32_t next = end;
    if (oplWriteQueue && oplQHead < oplQTail) {
      uint32_t e = oplWriteQueue[oplQHead];
      uint32_t p = e & OPLQ_POS_MASK;
      if (p <= cur) {          // due now — apply before generating further
        oplQueueApply(e);
        oplQHead++;
        continue;
      }
      if (p < next) next = p;
    }
    oplfm->gen(audioBufferOPL_L, audioBufferOPL_R, next - cur, cur);
    // MoonSound: the FM half is in the buffer now; the PCM half mixes onto it —
    // here only without the core1 split (MoonSplit: the wave half is then
    // synthesized on core1 and summed at the frame end, frameFinish).
    if (moonpcm && !g_moon_c1_live) {
#if OPL_PERF_TRACE
      const uint32_t _m0 = time_us_32();
#endif
      moonpcm->gen(audioBufferOPL_L, audioBufferOPL_R, next - cur, cur);
#if OPL_PERF_TRACE
      g_moon_gen_us += time_us_32() - _m0;
#endif
    }
    cur = next;
  }
  // writes stamped exactly at `end` belong before whatever comes next
  while (oplWriteQueue && oplQHead < oplQTail && (oplWriteQueue[oplQHead] & OPLQ_POS_MASK) <= end) {
    oplQueueApply(oplWriteQueue[oplQHead++]);
  }
  if (oplQHead == oplQTail) { oplQHead = oplQTail = 0; }
  dcblock_run(audioBufferOPL_L + bufpos, count, s_dcOplL, &s_oplOutQuiet);
  dcblock_run(audioBufferOPL_R + bufpos, count, s_dcOplR, nullptr);
#if OPL_PERF_TRACE
  g_opl_gen_us += time_us_32() - _t0;
#endif
#if MOONSOUND
  if (moonpcm) g_opl_frame_us += time_us_32() - _f0;
#endif
}

// Queue one OPL register write at the current T-state's sample position.
void ESPectrum::OPLPortWrite(uint8_t a, uint8_t v) {
  if (!OplSubsys::enabled || !oplfm) return;
  // NEW2 opens the MoonSound wave registers; it gates the writes at the port, so
  // it is tracked here, not at queue time.
  if (moonpcm) {
    if ((a & 3) == 2) s_oplHiAddr = v;
    else if ((a & 3) == 3 && s_oplHiAddr == 0x05) moonpcm->setNew2((v & 2) != 0);
  }
#if MOONSOUND
  if (g_moon_c1_live) {   // the core1 chip: its ring, and a write IS a point the guest has reached
    uint32_t pos = CPU::tstates / audioAYDivider;
    if (multiplicator) pos >>= multiplicator;
    MoonSplit::fmWrite(pos, (uint8_t)(a & 3), v);
    MoonSplit::publish(pos);
    return;
  }
#endif
  if (!oplWriteQueue) { oplfm->write(a, v); return; }   // no queue: degrade to direct
  if (oplQTail >= OPL_WRITE_QUEUE_LEN) OPLGetSample();  // overflow: flush (drains + resets)
  uint32_t pos = CPU::tstates / audioAYDivider;
  if (multiplicator) pos >>= multiplicator;
  oplWriteQueue[oplQTail++] = (pos & OPLQ_POS_MASK) | ((uint32_t)(a & 3) << 16) | ((uint32_t)v << 24);
}

// MoonSound wave data port (#7F). The memory access registers (2-6) take effect
// at once — a sample upload is hundreds of KB through register 6 and must not
// go through the 512-entry queue; register 2 also picks the header bank, so the
// queue is drained first to keep it in order with the queued writes before it.
// Everything else is queued at its sample position like an FM write.
void ESPectrum::MoonWaveData(uint8_t v) {
  if (!moonpcm || !moonpcm->new2()) return;
  const uint8_t reg = moonpcm->addr();
  uint32_t pos = CPU::tstates / audioAYDivider;
  if (multiplicator) pos >>= multiplicator;
  if (g_moon_c1_live) {
    // the core1 split: timed writes go to its ring (and publish the position —
    // a write IS a point the guest has reached); the immediate ones apply here
    // after the ring has been drained up to now, so they stay in order.
    if (MoonPcm::immediate(reg)) {
      if (reg == 2) MoonSplit::sync(pos);
      moonpcm->write(reg, v);
      return;
    }
    MoonSplit::waveWrite(pos, reg, v);
    MoonSplit::publish(pos);
    return;
  }
  if (MoonPcm::immediate(reg) || !oplWriteQueue) {
    if (reg == 2) OPLGetSample();
    moonpcm->write(reg, v);
    return;
  }
  if (oplQTail >= OPL_WRITE_QUEUE_LEN) OPLGetSample();
  oplWriteQueue[oplQTail++] = (pos & OPLQ_POS_MASK) | OPLQ_WAVE | ((uint32_t)reg << 16) | ((uint32_t)v << 24);
}

// A read sees every write before it (players read-modify-write the key register).
uint8_t ESPectrum::MoonWaveRead() {
  if (!moonpcm) return 0xFF;
  if (!MoonPcm::immediate(moonpcm->addr())) {
    if (g_moon_c1_live) {
      uint32_t pos = CPU::tstates / audioAYDivider;
      if (multiplicator) pos >>= multiplicator;
      MoonSplit::sync(pos);
    } else {
      OPLGetSample();
    }
  }
  return moonpcm->read(moonpcm->addr());
}

// Catch the OPL3 stream (and its write queue) up to the current T-state.
// Only STATUS reads and queue overflow need this now — the VGM plugin's
// detect is "start timer 1, busy-wait ~950 us, expect 0xC0", and the timers
// only move inside gen(); the queued timer-start write is applied at its own
// position first, so the elapsed time it sees is exact.
void ESPectrum::OPLGetSample() {
  uint32_t audbufpos = CPU::tstates / audioAYDivider;
  if (multiplicator) audbufpos >>= multiplicator;
#if MOONSOUND
  if (g_moon_c1_live) { MoonSplit::sync(audbufpos); return; }   // timers + queued writes caught up on core0
#endif
  if (audbufpos > audbufcntOPL) {
    OPLGenSound(audbufpos - audbufcntOPL, audbufcntOPL);
    audbufcntOPL = audbufpos;
  }
}

// YM2413/OPLL: the same queued-write scheme as the OPL3 above. The chip is
// write-only (no status, no timers), so the queue only ever flushes on
// overflow or at the frame boundary.
#define OPLL_WRITE_QUEUE_LEN 256

void ESPectrum::OPLLGenSound(int count, int bufpos) {
  if (!OpllSubsys::enabled || !audioBufferOPLL || !opllfm) return;
  memset(audioBufferOPLL + bufpos, 0, count * sizeof(int16_t));
  uint32_t cur = bufpos, end = bufpos + count;
  while (cur < end) {
    uint32_t next = end;
    if (opllWriteQueue && opllQHead < opllQTail) {
      uint32_t e = opllWriteQueue[opllQHead];
      uint32_t p = e & 0xFFFF;
      if (p <= cur) {
        if (e & 0x10000) opllfm->writeData((uint8_t)(e >> 24));
        else             opllfm->writeAddr((uint8_t)(e >> 24));
        opllQHead++;
        continue;
      }
      if (p < next) next = p;
    }
    opllfm->gen(audioBufferOPLL, next - cur, cur);
    cur = next;
  }
  while (opllWriteQueue && opllQHead < opllQTail && (opllWriteQueue[opllQHead] & 0xFFFF) <= end) {
    uint32_t e = opllWriteQueue[opllQHead++];
    if (e & 0x10000) opllfm->writeData((uint8_t)(e >> 24));
    else             opllfm->writeAddr((uint8_t)(e >> 24));
  }
  if (opllQHead == opllQTail) { opllQHead = opllQTail = 0; }
  dcblock_run(audioBufferOPLL + bufpos, count, s_dcOpll, &s_opllOutQuiet);
}

void ESPectrum::OPLLPortWrite(uint8_t a, uint8_t v) {
  if (!OpllSubsys::enabled || !opllfm) return;
  if (!opllWriteQueue) {
    if (a & 1) opllfm->writeData(v); else opllfm->writeAddr(v);
    return;
  }
  if (opllQTail >= OPLL_WRITE_QUEUE_LEN) OPLLGetSample();
  uint32_t pos = CPU::tstates / audioAYDivider;
  if (multiplicator) pos >>= multiplicator;
  opllWriteQueue[opllQTail++] = (pos & 0xFFFF) | ((uint32_t)(a & 1) << 16) | ((uint32_t)v << 24);
}

void ESPectrum::OPLLGetSample() {
  uint32_t audbufpos = CPU::tstates / audioAYDivider;
  if (multiplicator) audbufpos >>= multiplicator;
  if (audbufpos > audbufcntOPLL) {
    OPLLGenSound(audbufpos - audbufcntOPLL, audbufcntOPLL);
    audbufcntOPLL = audbufpos;
  }
}

// Both SN76489s added into the frame mix [bufpos..] (both sides).
void ESPectrum::SNGenSound(int count, int bufpos) {
  if (!SnSubsys::enabled || !snChip) return;
  if (bufpos < 0 || count <= 0 || bufpos + count > ESP_AUDIO_SAMPLES_PENTAGON) return;
  snChip->genLR(audioBuffer_L, audioBuffer_R, count, bufpos);
}

void ESPectrum::SNGetSample() {
  uint32_t audbufpos = CPU::tstates / audioAYDivider;
  if (multiplicator) audbufpos >>= multiplicator;
  if (audbufpos > audbufcntSN) {
    SNGenSound(audbufpos - audbufcntSN, audbufcntSN);
    audbufcntSN = audbufpos;
  }
}

// Catch the CMS pair up; both SAASounds add into the frame mix (silent while a
// tape loads — the frame end used to clear their buffers then).
void ESPectrum::CMSGetSample() {
  uint32_t audbufpos = CPU::tstates / audioAYDivider;
  if (multiplicator) audbufpos >>= multiplicator;
  if (audbufpos > audbufcntCMS && cmsChip[0] && cmsChip[1]) {
    cmsChip[0]->mix = cmsChip[1]->mix = (Tape::tapeStatus == TAPE_LOADING) ? 0 : 0xFF;
    cmsChip[0]->gen_sound(audbufpos - audbufcntCMS, audbufcntCMS);
    cmsChip[1]->gen_sound(audbufpos - audbufcntCMS, audbufcntCMS);
    audbufcntCMS = audbufpos;
  }
}

// Which AY sides are heard — the gates the frame-end mixer used to apply to the
// chips' own buffers (mix_chipN / pNL / pNR), now set on the chips before every
// generation, since they add straight into the frame mix. Same rules:
//  - not a Next: chip0 and chip1 under TurboSound (or the selected one alone),
//    chip1 only with TurboSubsys up; everything silent without AY_emu;
//  - Next (turbosound.vhd): with TurboSound off only the AY last selected is
//    heard; NR 0x06 PSG mode 11 holds all three (silent); each side by its pan
//    bits (ay_next_pan: bit1 = left, bit0 = right).
// A gate change mid-frame now lands on the sample it happens at, not on the
// whole frame.
static __attribute__((noinline, optimize("Os"))) __not_in_flash("audio") void ayGate() {
  const bool emu = ESPectrum::AY_emu;
  const int sel = AySound::selected_chip;
  if (Z80Ops::isNext) {
    const bool ts   = NextReg::reg[0x08] & 0x02;
    const bool held = (NextReg::reg[0x06] & 3) == 3;
    for (int n = 0; n < 3; n++) {
      AySound* c = chips[n];
      if (!c) continue;
      const bool on = emu && !held && (ts || sel == n);
      c->mixL = (on && (ay_next_pan[n] & 2)) ? 0xFF : 0;
      c->mixR = (on && (ay_next_pan[n] & 1)) ? 0xFF : 0;
    }
  } else {
    const bool two = Config::twoAyChips();
    chip0.mixL = chip0.mixR = (emu && (two || sel == 0)) ? 0xFF : 0;
    if (chip1) chip1->mixL = chip1->mixR = (emu && (two || sel == 1) && TurboSubsys::enabled) ? 0xFF : 0;
  }
}

__not_in_flash("audio") void ESPectrum::AYGetSample() {
  uint32_t audbufpos = CPU::tstates / audioAYDivider;
    if (multiplicator) audbufpos >>= multiplicator;
    if (audbufpos > audbufcntAY) {
        ayGate();
        chip0.gen_sound(audbufpos - audbufcntAY, audbufcntAY);
        // chip1 only present when TurboSubsys::enabled
    if ((Config::twoAyChips() || Z80Ops::isNext) && chip1)   // Next: TurboSound AY 1
            chip1->gen_sound(audbufpos - audbufcntAY, audbufcntAY);
    if (Z80Ops::isNext && chip2)
            chip2->gen_sound(audbufpos - audbufcntAY, audbufcntAY);
    // FM shares the AY counter deliberately: both are caught up by the same
    // register-write hook, so one position keeps the two halves of a YM2203 in
    // step with no second counter to get out of sync. The gate is here, in RAM:
    // FMGenSound itself lives in flash.
    if (TsfmSubsys::enabled) FMGenSound(audbufpos - audbufcntAY, audbufcntAY);
    audbufcntAY = audbufpos;
  }
}

__not_in_flash("audio") void ESPectrum::SAAGetSample() {
  uint32_t audbufpos = CPU::tstates / audioAYDivider; // SAA counter = 8MHz/256 = 31.25kHz, same rate as AY
  if (multiplicator) audbufpos >>= multiplicator;
  if (audbufpos > audbufcntSAA && saaChip) {
    saaChip->mix = (Tape::tapeStatus == TAPE_LOADING) ? 0 : 0xFF;   // the frame end used to clear it
    saaChip->gen_sound(audbufpos - audbufcntSAA, audbufcntSAA);
    audbufcntSAA = audbufpos;
  }
}

__not_in_flash("audio") void ESPectrum::PITGetSample() {
  uint32_t audbufpos = CPU::tstates >> 7; // /128 instead of /112 — fast shift for PIT buffer position
  if (multiplicator)
    audbufpos >>= multiplicator;
  if (audbufpos > ESP_AUDIO_SAMPLES_PENTAGON) audbufpos = ESP_AUDIO_SAMPLES_PENTAGON;
  if (audbufpos > audbufcntPIT && PitSubsys::enabled) {
    Ports::pitGenSound(audioBuffer_L + audbufcntPIT, audioBuffer_R + audbufcntPIT, audbufpos - audbufcntPIT);
    audbufcntPIT = audbufpos;
  }
}

void ESPectrum::FDDGenSound() {
    // The +3's uPD765 is a third controller in the same position: it keeps the same two
    // signals (head steps to click on, activity to hum on) under its own names, so it
    // feeds the shared generator through the same two locals.
    if (Z80Ops::isP3) {
        uint8_t clicks = Plus3Fdc::fdc.clicks;
        Plus3Fdc::fdc.clicks = 0;
        if (clicks > 8) clicks = 8;
        if (clicks > 0) {
            fddSound.click_count = clicks;
            fddSound.motor_noise = false;
            const int spacing = samplesPerFrame / (clicks + 1);
            for (int c = 0; c < clicks; c++) fddSound.click_pos[c] = spacing * (c + 1);
        } else {
            fddSound.click_count = 0;
            // The +3 ROM turns the motor off between accesses, so the motor bit alone
            // is the honest "the drive is spinning" signal here — no need for the
            // activity heuristic the WD1793 path has to use.
            fddSound.motor_noise = Plus3Fdc::fdc.motor;
        }
        return;
    }
    // MB-02+ and Betadisk are mutually exclusive, so the active controller's
    // click and LED state feeds the shared fddSound generator.
    rvmWD1793 *ctrl = &fdd;
    if (MB02::enabled) ctrl = &mb02_fdd;
    uint8_t clicks = ctrl->fdd_clicks;
    ctrl->fdd_clicks = 0;
    if (clicks > 0) {
        if (clicks > 8) clicks = 8;
        fddSound.click_count = clicks;
        fddSound.motor_noise = false;
        int spacing = samplesPerFrame / (clicks + 1);
        for (int c = 0; c < clicks; c++) {
            fddSound.click_pos[c] = spacing * (c + 1);
        }
    } else if (ctrl->fdd_active_decay) {
        // Motor hum while the drive is genuinely spinning/transferring (head-load,
        // header search, real sector/track data movement — see wd1793.cpp). NOT
        // driven by LED::readActive/writeActive(FDD): those also fire on bare
        // WD1793 *command* writes (Ports.cpp counts reg 0 on write for LED colour
        // purposes), so bus-probing software that issues commands without ever
        // moving a real byte would otherwise keep the hum going with no disk
        // rotation/transfer actually happening. Decays once per frame in
        // LED::decay() — shared with the corner lamp and LED indicator glyph.
        fddSound.click_count = 0;
        fddSound.motor_noise = true;
    } else {
        fddSound.click_count = 0;
        fddSound.motor_noise = false;
    }
    fddSound.click_idx = 0;
    fddSound.decay_pos = 12;
}

// === Таймер ===
bool __not_in_flash_func(ESPectrum::AY_timer_callback)(repeating_timer_t *rt) {
  // uint32_t audbufpos = audbufcntAY++;
  // if (multiplicator) audbufpos >>= multiplicator;
  // if (audbufpos > audbufcntAY) {
  //     chip0.gen_sound(audbufpos - audbufcntAY, audbufcntAY);
  //     if (Config::turbosound)
  //         chip1.gen_sound(audbufpos - audbufcntAY, audbufcntAY);
  //     audbufcntAY = audbufpos;
  // }
  // uint8_t chip0Sample[2] = {0,0};
  // uint8_t chip1Sample[2] = {0,0};

  // if (AY_emu) {
  //     if (Config::turbosound != 0 || AySound::selected_chip == 0) {
  //         uint8_t *p0 = chip0.gen_sound();
  //         if (p0) { chip0Sample[0] = p0[0]; chip0Sample[1] = p0[1]; }
  //     }
  //     if (Config::turbosound != 0 || AySound::selected_chip == 1) {
  //         uint8_t *p1 = chip1.gen_sound();
  //         if (p1) { chip1Sample[0] = p1[0]; chip1Sample[1] = p1[1]; }
  //     }
  // }

  // // 4. Смешивание
  // int32_t mix_L = 0;
  // int32_t mix_R = mix_L;

  // if (AY_emu) {
  //     if (Config::turbosound != 0 || AySound::selected_chip == 0) {
  //         mix_L += chip0Sample[0];
  //         mix_R += chip0Sample[1];
  //     }
  //     if (Config::turbosound != 0 || AySound::selected_chip == 1) {
  //         mix_L += chip1Sample[0];
  //         mix_R += chip1Sample[1];
  //     }
  // }

  // // 5. Ограничение значений (для 8-бит)
  // uint8_t out_L = mix_L > 255 ? 255 : (mix_L < 0 ? 0 : mix_L);
  // uint8_t out_R = mix_R > 255 ? 255 : (mix_R < 0 ? 0 : mix_R);

  // pwm_audio_write(&out_L, &out_R, 1, nullptr, 0);

  return true;
}

uint8_t debug_number = 0;

#if defined(VGA_HDMI)
extern "C" int hdmi_audio_dbg_stage(void);
extern "C" void hdmi_audio_dbg_stats(uint32_t *q_prod, uint32_t *q_cons, uint32_t *s_prod, uint32_t *s_cons);
extern "C" void hdmi_audio_health_dump(void);
extern "C" void hdmi_tmds_stall_log(void);
extern "C" void hdmi_audio_session_tick(uint32_t hold_ct);
#endif
// One step of the background network housekeeping, shared by the emulation loop
// and the OSD's idle loops (nm::uiIdle). Everything here is asynchronous and
// therefore only advances when something pumps it: the CYW43/lwIP poll delivers
// the join result, DHCP and the SNTP reply, and the boot state machine steps one
// AT command / one link check per call. Left to loop() alone it stopped dead for
// as long as the menu was open — "it connects in seconds unless you sit in
// Network, where it never connects at all".
void ESPectrum::netBackgroundTick() {
    // The UART console's ring is otherwise drained only from loop(): inside a
    // menu, a zip picker or a blocking box every line past the 32-byte FIFO sat
    // in the ring until the modal ended, so a capture of a failure that happens
    // INSIDE a modal stopped mid-line (hw 2026-10-06, the RZX sibling search).
    // This is the one funnel every modal wait already calls.
    Debug::pumpUart();
#ifdef VGA_HDMI
    hdmi_tmds_stall_log();
#endif
#if PICOSPECCY_WIFI
    WifiNet::poll();   // on-chip radio + lwIP housekeeping (DHCP, ARP, ACKs); cheap when idle
#endif
#if PICOSPECCY_WIFI
    BtHost::pump();    // A2DP stream: encode what core1 produced, send it (no-op when idle)
    BtHost::bootTick(); // a remembered keyboard/mouse/pad: bring Bluetooth up after boot
    Tape::BT_Frame();   // tape from a phone: start / stop the live deck, trim its clock
#endif

    // A WiFi dialog on screen owns the radio (its scan/connect cancelled the FSM
    // on purpose) — don't start or step it underneath the user.
    if (ZiFiAT::uiBusy()) return;

    // Auto-sync the RTC over SNTP at startup when both ZiFi and RTC are on and a
    // WiFi network is configured. Runs entirely in the background (non-blocking
    // state machine, no OSD) so it never freezes audio/video. Kicked off ~4s into
    // the run so the ESP has time to auto-reconnect; then stepped each tick.
    static bool     rtc_autosync_begun = false;
    static uint32_t rtc_autosync_at    = 0;
    // Reconnect WiFi at boot whenever WiFi is enabled and an SSID is saved. This is
    // driven ONLY by the WiFi switch — the NIC is no longer a trigger (it used to
    // pull WiFi up as a side effect via `ZiFi::enabled && rtc_enabled`, which is
    // exactly the leak that made FTP/SSH work only with the NIC on). The same state
    // machine then runs SNTP, unless Config::sntp_auto says not to: that poll is the
    // only unsolicited traffic the firmware puts on the link, and it is AT+CIPSNTPCFG
    // plus up to 15 AT+CIPSNTPTIME? a second apart — noise for anything on that UART
    // that is not an ESP, and pointless when the clock is not wanted.
    if (!Config::wifi_ssid.empty() && Config::wifi_enabled) {
        if (!rtc_autosync_begun) {
            uint32_t now = to_ms_since_boot(get_absolute_time());
            if (rtc_autosync_at == 0) rtc_autosync_at = now + 4000;
            else if (now >= rtc_autosync_at) {
                rtc_autosync_begun = true;
                // Profi heap guard (decided once, replaces the old blanket
                // `arch != "Profi"` exclusion that left the ROMain/PQDOS clock
                // permanently at 00.00.00): autoSyncBegin brings the ESP link up
                // (ZiFi::init allocs the 8 KB RX ring + TX FIFO on the heap) —
                // fine on butter-PSRAM Profi (~68 KB free with CDC up), but the
                // SPI-PSRAM m1p2 Profi runs with ~10 KB free and OOMs (see
                // profi_zifi_oom_fix). Skip only when the headroom isn't there.
                if (Config::arch != A_PROFI || getLargestAllocatable() >= 16384)
                    ZiFiAT::autoSyncBegin(Config::wifi_ssid, Config::wifi_pass,
                                          Config::wifi_tz, Config::sntp_auto);
            }
        } else {
            ZiFiAT::autoSyncPoll(); // no-op unless autoSyncBegin actually ran
        }
    }
}

// Frame pacing debt (V-Sync off): what the frames before this one overran, paid back
// from the idle of short ones (loop, below). File scope for frameSkipDecide.
static int64_t s_debt = 0;
static bool s_debtDrop = true;   // the period that ends now does not count (V-Sync, max speed, a stall, the first)
// frameSkipDecide: when this frame's EndFrame ran, and the last frame's work after it.
static uint64_t s_efAt = 0;
static int64_t  s_postLast = 0;

// Video > Frame skip (Config::frame_skip), pico-amiga's rule (main.c there):
// a frame that starts over 1 ms behind its time is emulated but not drawn - the
// machine keeps its speed and its sound, the picture gives way, as little as it
// takes. After FS_MAX skipped in a row one is drawn whatever the delay, so the
// picture still moves when the emulation alone overruns. Called once a frame at the
// top of VIDEO::EndFrame, i.e. while the frame just emulated is ending: its own
// overrun so far plus the debt before it is how late the next one starts (V-Sync on:
// the overrun alone - that wait has its own clock). The answer is VIDEO::skipLate,
// read by every machine's renderer for the frame that begins now. Flash: once a frame.
// A machine that cannot skip a frame (eLeMeNt HGFX outside its pair modes, VDAC2,
// Gigascreen) is asked and draws anyway: only VIDEO::skipTaken, set by the renderer
// that did skip, counts as not drawn (g_frame_skips: F8's DRW, the [SKIP] line).
volatile uint32_t g_frame_skips = 0;            // frames not drawn (since boot)
__attribute__((noinline)) bool ESPectrum::frameSkipDecide() {
    enum { FS_LATE_US = 1000 };
    const unsigned FS_MAX = Config::frame_skip_max;   // 8, fixed
    static uint8_t s_skipped = 0;
    if (VIDEO::skipTaken) { VIDEO::skipTaken = false; g_frame_skips = g_frame_skips + 1; }
    const uint64_t now64 = time_us_64();
    // The frame's work does not end here: after EndFrame come the sound chips' frame-end
    // generation and mix (TSFM, OPL, SAA...), NeoGS MP3, disk I/O. Judged at this point
    // alone, a TS-Conf demo at 30 FPS was never late (hw 2026-11-22: FPS 30 = DRW 30):
    // the last frame's tail after EndFrame (s_postLast, measured in loop) is added.
    const int64_t over = (int64_t)(now64 - ts_start) - target;
    const int64_t late = over + s_postLast + (Config::loopVsync() ? 0 : s_debt);
    s_efAt = now64;
    bool skip = false;
    if (Config::frame_skip && !maxSpeed && !CPU::paused)
        skip = late > FS_LATE_US && s_skipped < FS_MAX;
#if HOST_BUILD
    // Bench: PICOSPECCY_SKIP=N skips N frames of every N+1 whatever the lateness (the
    // PC is never late), so a drawn frame can be diffed against a run without it.
    static const int s_force = getenv("PICOSPECCY_SKIP") ? atoi(getenv("PICOSPECCY_SKIP")) : 0;
    if (s_force > 0 && !CPU::paused) { static uint32_t s_n = 0; skip = (++s_n % (uint32_t)(s_force + 1)) != 0; }
#endif
    s_skipped = skip ? s_skipped + 1 : 0;
    // One line a second while the option is on (the hw test reads it): emulated frames,
    // not drawn, asked (asked > not drawn = the machine could not skip), and what the
    // decision saw - the overrun at EndFrame, the tail after it, the debt - avg / max.
    if (Config::frame_skip && !CPU::paused) {
        static uint32_t s_fr = 0, s_ask = 0, s_skip0 = 0, s_t = 0;
        static int64_t s_ovSum = 0, s_ovMax = INT64_MIN, s_poSum = 0, s_poMax = 0, s_dbSum = 0;
        s_fr++; if (skip) s_ask++;
        s_ovSum += over; if (over > s_ovMax) s_ovMax = over;
        s_poSum += s_postLast; if (s_postLast > s_poMax) s_poMax = s_postLast;
        s_dbSum += s_debt;
        const uint32_t now = (uint32_t)now64;
        if ((uint32_t)(now - s_t) >= 1000000u) {
            if (s_t)
                Debug::log("[SKIP] %u ms: %u frames, %u not drawn (%u late) | over %d/%d post %d/%d debt %d us | vsync %d",
                           (unsigned)((now - s_t) / 1000u), (unsigned)s_fr, (unsigned)(g_frame_skips - s_skip0),
                           (unsigned)s_ask, (int)(s_ovSum / s_fr), (int)s_ovMax, (int)(s_poSum / s_fr), (int)s_poMax,
                           (int)(s_dbSum / s_fr), (int)Config::loopVsync());
            s_t = now; s_fr = s_ask = 0; s_skip0 = g_frame_skips;
            s_ovSum = s_poSum = s_dbSum = 0; s_ovMax = INT64_MIN; s_poMax = 0;
        }
    }
    return skip;
}

//=======================================================================================
// MAIN LOOP
//=======================================================================================
#if HDMI_LIVE_AUDIO_DIAG && defined(VGA_HDMI)
// Last complete second while guest frames were running. The Speed Test menu
// pauses the guest, so its own one-second meter cannot answer this question.
uint32_t hdmi_live_pcm_hz = 0, hdmi_live_pkt_hz = 0;
uint32_t hdmi_live_hold = 0, hdmi_live_und = 0, hdmi_live_skip = 0, hdmi_live_dup = 0;
uint32_t hdmi_live_qmin = 0, hdmi_live_qmax = 0, hdmi_live_late = 0;
uint32_t hdmi_live_gs_int_hz = 0;
int16_t hdmi_live_lvl[4] = {0, 0, 0, 0};
extern "C" void hdmi_audio_levels(int16_t out[4]);
#endif

#if PERF_TRACE
static uint32_t s_post[8];   // the frame tail split, see POST_MARK
#endif
void ESPectrum::loop() {

  // Check if we're booting into a pending (unconfirmed) video mode
  // Must be here (not in setup) because HDMI DMA starts on core1 after setup returns
  {
      uint8_t pend_hdmi = 0, pend_vga = 0;
#if HOST_BUILD
      // A PC window shows any framebuffer size: nothing to confirm.
      if (Config::loadPendingVideoMode(pend_hdmi, pend_vga)) Config::clearPendingVideoMode();
      else
#endif
      if (Config::loadPendingVideoMode(pend_hdmi, pend_vga)) {
          sleep_ms(500); // Let HDMI stabilize
          if (!OSD::videoModeConfirm(15)) {
              Config::hdmi_video_mode = pend_hdmi;
              Config::vga_video_mode = pend_vga;
              Config::save();
              Config::clearPendingVideoMode();
              OSD::esp_hard_reset();
          } else {
              Config::clearPendingVideoMode();
          }
      }
  }


  // Factory reset: hold R or Del at boot -> wipe storage.nvs -> reboot to
  // compiled-in defaults. NO confirmation (owner 2026-12-12): the factory reset
  // exists for the case where the saved video mode gives no picture, and a dialog
  // nobody can see is just a second way for it to fail. Del as in murm386. (That is all it takes now: Config::load() has no
  // fallback to suppress. The Hold-M twin that reverted to the user's saved
  // default.nvs went with the file itself — saved configs are named profiles
  // under Options now, and loading one needs a working screen anyway.)
  // Pico-Scwong: hold S at boot -> the built-in game, straight from the same
  // window (no SD card needed); boot continues normally when it exits.
  // Pump the keyboard at FULL SPEED here, BEFORE the emulation for(;;)
  // starts: once it runs, a thrashing machine (Profi DS80 on SPI-PSRAM, ~4 FPS)
  // pumps tuh_task too rarely for USB to even enumerate, so a per-frame check inside
  // the loop never saw the key. R/S read as VK_R/VK_r or VK_S/VK_s depending on CAPSLOCK.
  //
  // Reliability (was ~50/50): the window is now guided and keyboard-aware.
  //  - We poll until the keyboard is actually READY (PS/2: instant; USB: mounted),
  //    then a short grace, instead of a blind fixed timeout that closed before a
  //    slow USB keyboard finished enumerating. Hard cap FR_MAX_US if none appears.
  //  - After FR_PROMPT_DELAY_US we draw a centered "Hold R / Hold M" hint
  //    so the user knows the window is open and holds long enough. A fast PS/2 hold
  //    is caught before the delay, so a normal reset never flashes the prompt.
  // Not on a warm restart (app/WarmBoot.h): that is a settings reboot the user did
  // not ask for as a reboot, and it must not look like one (owner 2026-11-28). The
  // window belongs to power-on and F12, which go through the chip reset.
  if (board_warm_boot()) {
      Debug::log("factory-reset: skipped (warm restart)");
  } else if (watchdog_hw->scratch[FRESET_SCRATCH] == FRESET_TAG) {
      watchdog_hw->scratch[FRESET_SCRATCH] = 0;
      Debug::log("factory-reset: done on the previous boot, probe skipped");
  } else {
      extern void repeat_me_for_input();
      auto Kbd = PS2Controller.keyboard();

      // The state of a key held BEFORE this point: crt0 zeroes .bss on every boot,
      // so the key layer starts empty and learns a held key only from the device.
      //  - PS/2 has no "what's held" query, but the keyboard's own typematic re-sends
      //    the make code of a held key (and after its power-on BAT it reports a key
      //    that is already down), so the window below catches it.
      //  - USB: a boot keyboard reports CHANGES only, and many send nothing for a key
      //    held while they enumerated: the interrupt pipe stays silent and the hold
      //    was missed (owner 2026-12-12). So once one is mounted we also ask it for
      //    its current state (GET_REPORT, usb_kbd_boot_snapshot).
      // The held state is read on the PHYSICAL layer (InputLogic::held by HID usage),
      // not as VKs: game mode turns S into Joy Down, CAPSLOCK turns R into r.
      const uint32_t FR_PROMPT_DELAY_US = 400000;   // fast key-hold skips the prompt
      const uint32_t FR_GRACE_US        = 1000000;   // poll this long once kbd is ready
      const uint32_t FR_MAX_US          = 3500000;   // hard cap if no keyboard appears
      constexpr uint8_t U_R = 0x15, U_S = 0x16, U_DEL = 0x4C;   // HID usages
      auto physHeld = [](uint8_t u) { return InputLogic::held(InputLogic::DEV_KBD, u); };

      uint32_t fr_t0 = time_us_32();
      uint32_t fr_ready_at = 0;        // elapsed us when the keyboard became available
      bool rHeld = false;
      bool sHeld = false;
      bool promptShown = false;
#ifdef KBDUSB
      bool snapDone = false;
#endif
      Debug::log("factory-reset: probing for held R/Del/S (guided window)");
      for (;;) {
          uint32_t el = (uint32_t)(time_us_32() - fr_t0);
          repeat_me_for_input();       // pump USB (tuh_task) + PS/2 at full speed
          if (physHeld(U_R) || physHeld(U_DEL)) { rHeld = true; break; }
          if (physHeld(U_S)) { sHeld = true; break; }
#ifdef KBDUSB
          if (!snapDone) {
              uint8_t rep[8];
              const int st = usb_kbd_boot_snapshot(rep);
              if (st != 0) {
                  snapDone = true;
                  // Believe only what looks like a person holding ONE key: no
                  // modifier, one keycode in the first slot. The reply never presses
                  // anything elsewhere, but here it wipes the settings unasked, and a
                  // device whose GET_REPORT is not a boot report answers junk
                  // (hid_app.cpp, the Rapoo note).
                  bool one = st > 0 && rep[0] == 0 && rep[2] != 0;
                  for (int i = 3; i < 8 && one; i++) if (rep[i]) one = false;
                  if (one && (rep[2] == U_R || rep[2] == U_DEL)) { rHeld = true; break; }
                  if (one && rep[2] == U_S) { sHeld = true; break; }
              }
          }
#endif

          if (!fr_ready_at) {
#ifdef KBDUSB
              bool ready = usb_keyboard_mounted();
#else
              bool ready = true;       // PS/2 keyboard state is available immediately
#endif
              if (ready) fr_ready_at = el ? el : 1;
          }

          if (!promptShown && el >= FR_PROMPT_DELAY_US) {
              OSD::osdCenteredMsg(MSG_FACTORY_RESET_HOLD, LEVEL_INFO, 0);
              promptShown = true;      // persistent draw; emulation repaint erases it
          }

          if (el >= FR_MAX_US) break;                             // no keyboard ever seen
          if (fr_ready_at && (el - fr_ready_at) >= FR_GRACE_US) break;  // ready + grace, no key
          sleep_ms(2);
      }
      if (rHeld) {
          bool ok = false;
          if (FileUtils::fsMount) ok = (f_unlink(STORAGE_NVS) == FR_OK);
          Debug::log("factory-reset: R/Del held -> unlink %s -> reboot", ok ? "OK" : "FAIL");
          OSD::osdCenteredMsg(MSG_FACTORY_RESET_DONE, LEVEL_WARN, 0);
          sleep_ms(1000);              // readable if the screen works; costs nothing if not
          watchdog_hw->scratch[FRESET_SCRATCH] = FRESET_TAG;
          OSD::esp_hard_reset();       // never returns; Config::load() then uses compiled defaults
      } else if (sHeld) {
          // The built-in game, before the emulation loop ever runs. Blocks
          // until the player leaves it, then boot continues normally.
          Debug::log("boot-game: S held -> Pico-Scwong");
          nm::gameScwongStandalone();
      } else {
          Debug::log("factory-reset: no R/Del/S (continue)");
      }
  }

  // Profi DS80 (hires) on SPI-PSRAM-only boards (no fast butter/QSPI-XIP PSRAM)
  // loads slowly through the slow SPI bus.  When DS80 mode turns on we want a
  // "loading" notice over the "PROFI PLUS" startup screen — but it has to wait
  // until the SYS ROM has actually painted that screen (see the handler after
  // CPU::loop()), otherwise the blocking box freezes a still-black pre-logo frame.
  const bool profi_spi_boot = (Config::arch == A_PROFI) &&
                              (butter_psram_size() == 0) &&
                              (psram_size() >= (16 << 10));
  bool prev_ds80_active = false;
  uint64_t profi_ds80_msg_at = 0; // 0 = not scheduled; else time_us_64() deadline
  // Delay from DS80-on to showing the box: long enough for the startup screen to
  // be drawn.  Tunable — raise if the box still lands before the logo appears.
  const uint64_t PROFI_DS80_MSG_DELAY_US = 2500000ull;

  for (;;) {
    if (debug_number != 0) {
      char msg[16];
      snprintf(msg, 16, "%02Xh", debug_number);
      OSD::osdCenteredMsg(msg, LEVEL_WARN, 5000);
      debug_number = 0;
    }
    // Anything that self-disabled during setup() (no video yet) queued a message —
    // show it once, now that the OSD can draw. No-op from the second frame on.
    OSD::flushBootNotices();
    // A guest-set CPU clock is announced only once it has stopped moving.
    OSD::pollClockNotify();

    // A card turned up under a session that booted without one, and it carries
    // settings this session never loaded. Only a boot can apply them — arch,
    // video mode, memory layout and most subsystems are reboot-class — and
    // half-applying some of them live is exactly the ambiguity this offer avoids.
    // Asked at the top of a FRAME, beside flushBootNotices() and for the same
    // reason: this is before the frame's own pwm_audio_write, so a blocking
    // dialog does not sit between an emulated frame and the audio that belongs to
    // it. NOT at the top of loop() — everything above the for(;;) runs exactly
    // once, at boot, long before a card can be inserted (that is what made the
    // first cut of this offer never appear). The flag is latched at the mount, so
    // a card inserted while the menu or the browser owned the screen is asked
    // about once they close, never over them.
    switch (FileUtils::cardConfigState()) {
        case FileUtils::CFG_FOUND:
            // nm:: is the UI; OSD::msgDialog is the classic chrome and only
            // stands in where the fullscreen layout does not fit at all.
            if (nm::available()
                    ? nm::uiConfirmStandalone(MSG_SD_CFG_BODY, MSG_SD_CFG_YES, MSG_SD_CFG_NO)
                    : (OSD::msgDialog(MSG_SD_CFG_TITLE, MSG_SD_CFG_ASK) == DLG_YES))
                OSD::esp_hard_reset();
            // Declined: nothing is applied and Config::save() keeps refusing to
            // write — which is right (it would overwrite the card's configuration
            // with this session's defaults) but used to be silent. The refusal
            // announces itself now, from the storage block further down.
            break;
        case FileUtils::CFG_ABSENT:
            // The card has no config for this firmware version, so a reboot would
            // pick up nothing and the first save will just create the file. Say
            // so rather than leave the user wondering why nothing was offered —
            // this is also the line that tells the two branches apart on hardware.
            OSD::notify(MSG_SD_CFG_NONE, LEVEL_INFO, 2000);
            break;
        default: break;
    }

    {   // The pacing debt is kept against the frame's START, i.e. over the whole period: the
        // wait at the end of the loop is cut from an idle taken before the frame's tail, so
        // every period came out 35-85 us over the target ([NEG3] period 20515-20566 of
        // 20480, hw 2026-12-18). Nothing paid that back, the audio timer runs on the exact
        // target, and the ring's one frame of lead leaked away in ~10 s: a write into a dry
        // ring puts a frame of the last level in front, a 20 ms flat hole in the music (four
        // in a minute of WOWDEMO on a capture; none on the bench). Short periods pay it back,
        // a stall (over a frame) drops it, the debt never goes below zero.
        const uint64_t now = time_us_64();
        const int64_t slip = (int64_t)(now - (uint64_t)ts_start) - target;
        if (s_debtDrop || slip > target) s_debt = 0;
        else { s_debt += slip; if (s_debt < 0) s_debt = 0; else if (s_debt > target) s_debt = target; }
        s_debtDrop = false;
        ts_start = now;
    }

    if (!CPU::paused) {
#if HOST_BUILD
      host_frame_done();   // the window shows this complete frame (host_main.cpp)
#endif
      uint64_t _aud_t0 = time_us_64();
      pwm_audio_write((uint8_t *)audioBuffer_L, (uint8_t *)audioBuffer_R,
                      maxSpeed ? 1 : samplesPerFrame, 0, 0);
      g_aud_write_us = (uint32_t)(time_us_64() - _aud_t0);
    } else
      g_aud_write_us = 0;

    // Send audioBuffer to pwmaudio
    audbufcnt = 0;
    audbufcntover = 0;
    audbufcntAY = 0;
    audbufcntCovox = 0;

    audbufcntSAA = 0;
    audbufcntPIT = 0;
    // The frame mix is also the unipolar sources' accumulator (see ESPectrum.h):
    // pwm_audio_write has copied the last frame out above, so it starts empty.
    // Unconditional, like the counter resets it pairs with — a source that
    // added past here with its counter at 0 would otherwise be counted twice.
    memset(audioBuffer_L, 0, sizeof(audioBuffer_L));
    memset(audioBuffer_R, 0, sizeof(audioBuffer_R));
#if MOONSOUND
    // ZXM-MoonSound budget: an OPL4 track keys the FM half AND up to 24 wave
    // channels — measured 8.5-10.5 ms a frame at full rate (FM ~5.2, wave
    // 3.4-5.3; hw 2026-10-22, TS-Conf + VGMPLAY.WMF, "05 encounter"), where a
    // plain OPL3 score alone fits a 504 MHz frame. So the policy is the measured
    // cost itself (g_opl_frame_us, an always-on timer round OPLGenSound): ten
    // frames over 6.5 ms switch the FM half to half-rate synthesis, two seconds
    // under 2.5 ms switch back; the <450 MHz rule stays underneath. The WAVE
    // half stays at full rate: point-decimating 44.1 kHz samples to 15.6 kHz
    // aliases them (host: -9 dB of in-band error against the full-rate render
    // of the "05" track; hw: "sound is bad, to put it mildly"), where the FM
    // synth at half rate only loses what it would have generated above 7.8 kHz.
    // OplFm::setRates re-derives its constants AND the held notes' increments,
    // so it is called only on a change. With the chip on core1 (MoonSplit)
    // the policy is OFF: core0 pays only what core1 did not finish (the
    // frame-end join), and that is the balancer; it remains for the inline path.
    if (moonpcm && oplfm && OplSubsys::enabled && !g_moon_c1_live) {
      static uint8_t over = 0, under = 0;
      const uint32_t us = g_opl_frame_us;
      g_opl_frame_us = 0;
      const bool clkHalf = clock_get_hz(clk_sys) < 450000000u;
      bool half = oplfm->halfRate();
      if (!half) {
        if (us > 6500) { if (++over >= 10) { half = true; over = 0; } } else over = 0;
      } else if (!clkHalf) {
        if (us < 2500) { if (++under >= 100) { half = false; under = 0; } } else under = 0;
      }
      if (half != oplfm->halfRate()) {
        oplfm->setRates(OPL3_YMF262_CLOCK, Audio_freq, half);
        Debug::log("[MOON] OPL4 FM synthesis at %s rate (%lu us/frame)", half ? "half" : "full", (unsigned long)us);
      }
    }
#endif
#if OPL_PERF_TRACE
    // OPL cost meter: ~us per frame averaged over 300 frames, only while the
    // chip is audible. This is the number to read against the ~20500 us frame.
    if (OplSubsys::enabled && oplfm) {
      static uint16_t oplPerfFrames = 0;
      if (++oplPerfFrames >= 300) {
        uint32_t c1fm = 0, c1wave = 0, joinus = 0;
#if MOONSOUND
        if (g_moon_c1_live) MoonSplit::perfTake(c1fm, c1wave, joinus);
#endif
        // split: `gen` is the inline path's cost (0 with the chip on core1), `join`
        // is what core0 pays — the frame-end tail core1 did not reach + the sum.
        if ((oplfm->audible() || g_moon_gen_us || c1fm || c1wave) && (g_opl_gen_us || joinus))
          Debug::log("OPL: gen %lu us/fr (moon %lu; core1 fm %lu wave %lu, join %lu)", (unsigned long)(g_opl_gen_us / oplPerfFrames),
                     (unsigned long)(g_moon_gen_us / oplPerfFrames), (unsigned long)(c1fm / oplPerfFrames),
                     (unsigned long)(c1wave / oplPerfFrames), (unsigned long)(joinus / oplPerfFrames));
        oplPerfFrames = 0;
        g_opl_gen_us = 0;
        g_moon_gen_us = 0;
      }
    }
#endif
    // Frame boundary: the frame-end OPLGenSound consumed every due entry; a
    // skipped-mix frame (maxSpeed) may leave stragglers — apply them directly
    // so no register write is ever lost, then restart the queue.
    if (oplWriteQueue && oplfm) {
      while (oplQHead < oplQTail) oplQueueApply(oplWriteQueue[oplQHead++]);   // FM and (inline path) wave entries alike
    }
    oplQHead = oplQTail = 0;
#if MOONSOUND
    if (g_moon_c1_live) {
      const bool fm = OplSubsys::enabled && oplfm && audioBufferOPL_L;
      MoonSplit::frameBoundary(samplesPerFrame, fm ? oplfm : nullptr,
                               fm ? audioBufferOPL_L : nullptr, fm ? audioBufferOPL_R : nullptr);
    }
#endif
    if (opllWriteQueue && opllfm) {
      while (opllQHead < opllQTail) {
        uint32_t e = opllWriteQueue[opllQHead++];
        if (e & 0x10000) opllfm->writeData((uint8_t)(e >> 24));
        else             opllfm->writeAddr((uint8_t)(e >> 24));
      }
    }
    opllQHead = opllQTail = 0;
    audbufcntOPL = 0;
    audbufcntOPLL = 0;
    audbufcntSN = 0;
    audbufcntCMS = 0;

    // Frame boundary: safe to apply pending subsystem (de)allocations.
    // Audio producers and the mixer are quiescent here.
    Subsystems::applyPending();

    lastBeeperTstates = 0;
    accumulatorFP = 0;
    beeperSampleAccum = 0;
    beeperTstatesInSample = 0;

    // eLeMeNt: the SetUp's RST 0 (Elm::rst0) = the board's restart: the machine reset,
    // the personality written in the SetUp is applied by CPU::reset. esxDOS cold
    // (DivMMC::init, the menu's Hard Reset): with DivMMC::reset its RAM survived, it
    // warm-booted on the mount state of the previous personality / ROM pick and
    // answered "No such FILE or DIR" (hw 2026-11-03, Shift+L: 07 -> 01, e_02D 1 -> 0;
    // the SPI trace showed no sector 0 read, only stray directory clusters).
    // The EXTRA button's warm reset (kind 2) keeps the divSD as it is: DivMMC::reset
    // inside ESPectrum::reset, no init.
    if (const int rk = Z80Ops::isElm ? Elm::takeReset() : 0) {
      Debug::log("[ELM] reset after the %s (PC was %04X): esxDOS %s", rk == 2 ? "EXTRA button" : "SetUp",
                 Z80::getRegPC(), rk == 2 ? "warm" : "cold");
      if (Config::ram_file != NO_RAM_FILE) Config::ram_file = NO_RAM_FILE;
      Config::last_ram_file = NO_RAM_FILE;
      if (rk == 1) {
        // The board's restart is a power-up: the light power cycle (Alt+F12) — FRAM
        // registers, fresh RAM, esxDOS cold — and the RP2350 reboots only when a
        // boot-time item changed (AA-SRAM / divSD / DMA / UART: Elm::rebootWanted).
        MachineSwitch::powerCycle();
      } else {
        if (Elm::rebootWanted()) {    // AA-SRAM, esxDOS, DMA, UART: laid out by setup()
          Debug::log("[ELM] a boot-time item changed in the SetUp (AA-SRAM / divSD / DMA / UART): settings restart");
          Config::save();
          OSD::esp_settings_reboot(); // never returns
        }
        ESPectrum::reset();
      }
    }
    if (Z80Ops::isNext && NextReg::resetPending) {
      // nextreg 0x02 (Reset). The WHOLE POINT of resetting through this
      // register is that NextReg state, RAM, the MMU and the divMMC pager
      // all SURVIVE (zx_go's VHDL notes) — our earlier full machine reset
      // wiped them and every boot stage restarted cold, forever. Model:
      // CPU reset + ROM select back to 0 + sticky reason + Alt-ROM staged
      // nibble promote + divMMC unmap. A hard request still does the full
      // machine reset.
      uint8_t rp = NextReg::resetPending;
      NextReg::resetPending = 0;
      Debug::log("NextReg: 0x02 %s reset request (PC was %04X)",
                 rp == 2 ? "hard" : "soft", Z80::getRegPC());
      if (rp == 2) {
        NextReg::reset(true);
        ESPectrum::reset();
      } else {
        // The board asserts the core reset on a soft reset too
        // (zxnext_top_issue5.vhd 880: reset <= reset_hard or reset_soft;
        // zxnext.vhd 1730), so the whole NR reset block (4930-5111) runs:
        // layer order, clip windows, line IRQ, scroll, palette index / NR
        // 0x43, copper, transparency, tilemap, Layer 2, MMU (4610-4617).
        // NextReg::reset(false) keeps what that block keeps (NR 0x03 and the
        // config/bootrom flags, NR 0x05-0x0A and 0x82-0x85 per their own
        // rules, 0x7F) and promotes the Alt-ROM nibble. RAM, palette RAM,
        // sprite and copper RAM survive. It used to leave every register as
        // the program had set it (line IRQ armed, sprites/tilemap/L2 on).
        MemESP::romInUse = 0;
        MemESP::romLatch = 0;
        NextReg::reset(false);           // also reg[0x02] = 0x01 (last = soft)
        MemESP::resetNextMapping();
        NEXTVID::softReset();
        // turbosound.vhd: all three AYs reset with the core (audio_ay_reset)
        for (int i = 0; i < 3; i++) if (chips[i]) chips[i]->reset();
        Z80DMA::reset();                 // dma.vhd reset_i: both reset types
        // divMMC: overlay off. Its RAM survives (NextZXOS keeps boot-stage
        // state there), but port 0xE3 does NOT: zxnext.vhd ~4177 clears
        // port_e3_reg on every reset, soft included. TBBLUE.FW runs with
        // MAPRAM set, and a stale MAPRAM put divMMC RAM bank 3 (FW leftovers)
        // at 0x0000 in place of ESXMMC.BIN in every esxDOS personality —
        // the esxDOS NMI ran into it and crashed (hw 2026-10-07).
        DivMMC::automap = false;
        DivMMC::conmem = false;
        DivMMC::mapram = false;
        DivMMC::bank = 0;
        DivMMC::next_nmi_btn = false;
        DivMMC::next_nmi_hold = false;
        // The $0000 entry point is live on this reset vector: the FPGA
        // bootrom overlay that hides it on a cold boot is long gone once
        // TBBLUE.FW soft-resets into a personality (zxnext.vhd: B8/B9 bit 0
        // = always). Disarmed, esxDOS never ran its cold init at $0000 and
        // the first NMI came up as "loading esxDOS" + "No such FILE or DIR"
        // (hw 2026-10-07). The direct enNextZX boot (no bootrom) keeps the
        // old rule — that is where the disarm came from.
        { extern bool g_next_automap_armed;
          if (MemESP::nextBootRom) g_next_automap_armed = true; }
        DivMMC::applyMapping();
        // speed back to 3.5MHz (VHDL soft-reset default for nextreg 0x07)
        NextReg::reg[0x07] = 0;
        if (multiplicator) {
          CPU::tstates >>= multiplicator;
          multiplicator = 0;
          CPU::updateStatesInFrame();
          NEXTVID::onClockChange();
        }
        // The BIOS soft-resets into a personality from TURBO: contention was
        // derived at the old clock and stayed off until F11 (hw 2026-10-07).
        NextReg::contendRecalc();
        Z80::reset();
      }
    }
#if NEXT_TRACE
    extern volatile uint32_t g_sd_stall_us, g_nx_drain_us, g_nx_qwait_us;
    extern volatile uint32_t g_sd_as_c0wait_us;
    const uint32_t wf_c0 = time_us_32();
    const uint32_t wf_sd = g_sd_stall_us, wf_dr = g_nx_drain_us, wf_q = g_nx_qwait_us, wf_w = g_sd_as_c0wait_us;
    if (Z80Ops::isNext) { NxFrameProf::init(); NxFrameProf::frameBegin(); }
#endif
#if NXNEG_PROF && !NEXT_TRACE
    if (Z80Ops::isNext || Z80Ops::isElm) { NxFrameProf::init(); NxFrameProf::frameBegin(); }   // [NXNEG] / the eLeMeNt's [NEG2] worst-frame samples
#endif
    NexLaunch::poll();
#if PERF_TRACE || NEXT_TRACE
    DivMMC::sdStatTick();
#endif
    const uint64_t n3_c0 = time_us_64();   // [NEG3]: CPU::loop measured here (PERF resets cpu_frame_us mid-frame)
    CPU::loop();
    const uint64_t n3_c1 = time_us_64();
#if PERF_TRACE
    // Where the frame's tail (post in [NEG2]) goes, per frame: bg (ZiFi/RTC/overlays/
    // NVRAM/FRAM flushes), net, stor (PiMusica, storage watch, notices), pre (to the
    // mix), mixkbd, gs (NeoGS boot/SD/MP3 service), osd (stats, LED). The worst frame
    // of each second prints them on the [NEG2+] line (eLeMeNt, Profi).
    uint32_t post_t = (uint32_t)n3_c1;
#define POST_MARK(i) do { const uint32_t _n = time_us_32(); s_post[i] = _n - post_t; post_t = _n; } while (0)
#else
#define POST_MARK(i) ((void)0)
#endif
#if NXNEG_PROF && !NEXT_TRACE
    NxFrameProf::frameEnd();
#endif
    if (__builtin_expect(Quorum::rasterPending, 0)) quorumRasterApply();
#if NEXT_TRACE
    const uint32_t wf_c1 = time_us_32();
    uint32_t wf_trace_us = 0;
    uint32_t wf_post[5] = {}; // background, storage, audio, keyboard, tail
    uint32_t wf_bg[6] = {}; // ZiFi, RTC, overlays, NVRAM, mouse, network/UART
    NxFrameProf::frameEnd();
    const uint32_t wf_sd1 = g_sd_stall_us - wf_sd, wf_dr1 = g_nx_drain_us - wf_dr,
                   wf_q1 = g_nx_qwait_us - wf_q, wf_w1 = g_sd_as_c0wait_us - wf_w;
#endif

    if (profi_spi_boot) {
      // DS80 turning on (rising edge) schedules the notice; we show it only after
      // PROFI_DS80_MSG_DELAY_US so the startup screen is painted behind it (the box
      // is blocking and pauses rendering — see below — so the logo must be drawn
      // first, with the emulation running, before we freeze it).
      if (profi_ds80_active && !prev_ds80_active)
        profi_ds80_msg_at = time_us_64() + PROFI_DS80_MSG_DELAY_US;
      if (profi_ds80_msg_at && time_us_64() >= profi_ds80_msg_at) {
        // The notice MUST be the blocking variant (millispause>0): the framebuffer
        // is single-buffered and the centre is re-rendered every frame during
        // active scan, so a non-blocking centre draw races the renderer and never
        // shows.  The blocking path sleeps with rendering paused so it stays put.
        // When DS80 is still active, wrap it in the same palette guard the menu's
        // DS80Guard uses, so the standard OSD colour bytes render correctly over
        // the DS80 packed-pair framebuffer instead of as striped garbage.  (If the
        // startup screen turns out to be standard mode by now, skip the guard.)
        const bool ds80 = profi_ds80_active;
        if (ds80) VIDEO::profi_ds80_osd_active = true;
        if (ds80) {
          VIDEO::profi_ds80_osd_active = false;
          if (profi_ds80_active) VIDEO::clearDS80Padding();
        }
        profi_ds80_msg_at = 0; // one-shot per DS80 activation
      }
      prev_ds80_active = profi_ds80_active;
    }

#if NEXT_TRACE
    uint32_t wf_bg_at = time_us_32();
    auto wf_bg_mark = [&](unsigned i) {
        const uint32_t now = time_us_32();
        wf_bg[i] = now - wf_bg_at;
        wf_bg_at = now;
    };
#endif
    if (ZiFi::enabled) ZiFi::tick();
#if NEXT_TRACE
    wf_bg_mark(0);
#endif
    RTC::flushNVRAM(); // persist CMOS NVRAM to SD when dirty (debounced)
#if NEXT_TRACE
    wf_bg_mark(1);
#endif
    MemESP::materializeOverlays(); // one pending ROM overlay page per frame into butter PSRAM
#if NEXT_TRACE
    wf_bg_mark(2);
#endif
    Nvram24::flush();  // ...and the SMUC card's own 24LC16, same contract
    if (Z80Ops::isSam) SamClock::flush();   // the Dallas clock's user RAM, same contract
    if (Z80Ops::isElm) Elm::flush();        // eLeMeNt FlashRAM sectors + FRAM, same contract
    POST_MARK(0);
#if NEXT_TRACE
    wf_bg_mark(3);
#endif
    Ports::serialMouseTick(); // arm the COM-mouse RST20H when movement queued
#if NEXT_TRACE
    wf_bg_mark(4);
#endif

    netBackgroundTick();      // radio poll + the boot join/SNTP FSM (also pumped
                              // from the OSD idle loops — see nm::uiIdle)
    POST_MARK(1);
    if (g_pimus_on) PiMusica::frameTick();   // telemetry, file open, .mid render, ring top-up
#if NEXT_TRACE
    wf_bg_mark(5);
#endif

    // TS-Conf: F1-F10 silently ceasing to open the menu is exactly the kind of
    // thing a user cannot be asked to guess, so say it once per transition.
    if (Z80Ops::isTsconf || Z80Ops::isSam || Z80Ops::isEnt) {
        static bool s_keys_prev = false;
        const bool  keys_now = Z80Ops::isSam ? Sam::keysToGuest()
                             : Z80Ops::isEnt ? Ep::keysToGuest() : ZxEvoAvr::keysToGuest();
        if (keys_now != s_keys_prev) {
            s_keys_prev = keys_now;
            OSD::notify(!Z80Ops::isTsconf ? (keys_now ? " F-keys: ON " : " F-keys: OFF ")
                                      : (keys_now ? " PS/2 keys: ON " : " PS/2 keys: OFF "), LEVEL_INFO, 900);
            Debug::log("[PS2] keys -> %s", keys_now ? (Z80Ops::isTsconf ? "ON (guest is reading the scancode log)"
                                                                         : "ON (guest is scanning the F-key row)")
                                                    : "OFF (the hotkey layer keeps them)");
        }
    }

    // Storage watch: a card inserted into a machine that booted without one (or
    // a stick re-plugged), and a card pulled out from under a running session.
    // The probes, the throttle and every storage-side consequence live in
    // FileUtils::storageTick(); here we only own the toast. The same tick runs
    // from the menu and browser idle loops, which block this one while they are
    // up — that is the whole reason it is a shared function.
    //
    // A USB stick is drained FIRST and from its own latch: while a card is
    // mounted the tick above returns at its first line, so a stick plugged in
    // beside one is invisible to it — and a stick pulled out clears fsMount in
    // the umount callback itself, so it never reaches storageLost() either.
    // usb_announced then keeps the one stick that IS about to become the root
    // volume from being announced twice: the adoption arrives as Online a
    // couple of seconds after the latch this drained.
#if NEXT_TRACE
    const uint32_t wf_storage_start = time_us_32();
    wf_post[0] = wf_storage_start - wf_c1;
#endif
    static bool usb_announced = false;
    switch (UsbMsc::takeEvent()) {
        case UsbMsc::Event::Mounted:
            OSD::notify(MSG_USB_AUTOMOUNT, LEVEL_INFO, 1500);
            usb_announced = true;
            break;
        case UsbMsc::Event::Removed:
            OSD::notify(MSG_USB_REMOVED, LEVEL_WARN, 2000);
            usb_announced = false;
            break;
        default: break;
    }
    switch (FileUtils::storageTick()) {
        case FileUtils::StorageEvent::Online:
            if (!FileUtils::usbRoot)
                OSD::notify(MSG_SD_AUTOMOUNT, LEVEL_INFO, 1500);
            else if (!usb_announced) {   // enumerated inside the boot grace
                OSD::notify(MSG_USB_AUTOMOUNT, LEVEL_INFO, 1500);
                usb_announced = true;
            }
            break;
        case FileUtils::StorageEvent::Swapped:
            OSD::notify(MSG_SD_SWAPPED, LEVEL_WARN, 2500);
            break;
        case FileUtils::StorageEvent::Lost:
            OSD::notify(MSG_SD_REMOVED, LEVEL_WARN, 2000);
            break;
        default: break;
    }
    if (Config::save_blocked) {
        Config::save_blocked = false;
        OSD::notify(MSG_CFG_NOT_SAVED, LEVEL_WARN, 2500);
    }

#if NEXT_TRACE
    wf_post[1] = time_us_32() - wf_storage_start;
#endif
    POST_MARK(2);
#if defined(VGA_HDMI)
    // HDMI-audio health heartbeat (1 Hz, no-op unless the driver is live).
    // Same rationale as the NGS_TRACE counters: dropouts in this pipeline
    // (duplicate packets on late ISRs, queue underruns) leave no other trace.
    {
        static uint64_t hdmiau_at = 0;
        uint64_t now_au = time_us_64();
        if (now_au >= hdmiau_at) {
            hdmiau_at = now_au + 1000000ull;
#if HDMI_AUDIO_TRACE
            hdmi_audio_health_dump();
#endif
        }
    }
#endif

#if PERF_TRACE && PERF_HIST && !NEXT_TRACE
    // Next profile build: opcode / prefix / guest-PC histograms + core0 PC samples.
    if (Config::arch == A_NEXT) {
        static uint64_t nxprof_at = 0;
        static uint32_t nxprof_frames = 0;
        nxprof_frames++;
        const uint64_t now_np = time_us_64();
        if (now_np >= nxprof_at) {
            nxprof_at = now_np + 1000000ull;
            extern void nxprof_dump(uint32_t);
            nxprof_dump(nxprof_frames);
            nxprof_frames = 0;
        }
    }
#endif
#if NEXT_TRACE
    // Next 1 Hz health line: machine state + the nextreg/automap event ring.
    // loop() runs once per emulated frame, so the frame delta doubles as FPS.
    if (Config::arch == A_NEXT) {
        static uint64_t next_trace_at = 0;
        static uint32_t next_trace_frames = 0;
        next_trace_frames++;
        uint64_t now_nt = time_us_64();
        if (now_nt >= next_trace_at) {
            next_trace_at = now_nt + 1000000ull;
            const uint32_t trace_start = time_us_32();
            next_trace_dump(next_trace_frames);
            wf_trace_us = time_us_32() - trace_start;
            next_trace_frames = 0;
        }
        extern void nxJumpPump();
        const uint32_t jump_start = time_us_32();
        nxJumpPump();
        wf_trace_us += time_us_32() - jump_start;
    }
#endif

    // GS-Z80 runs on core1 alongside the TS renderer; core0 only reads the ring.

    // Профилирование AY (только для отладки - закомментируйте после)
    // static uint64_t ay_total = 0, ay_count = 0;
    // uint64_t ay_start = time_us_64();

    // Process audio buffer
    POST_MARK(3);
    uint64_t _mix_t0 = time_us_64();
    faudbufcnt = audbufcnt;
    faudioBit = lastaudioBit;
    faudbufcntAY = audbufcntAY;
    faudbufcntCovox = audbufcntCovox;

    faudbufcntPIT = audbufcntPIT;
    faudbufcntSAA = audbufcntSAA;
    faudbufcntOPL = audbufcntOPL;
    faudbufcntOPLL = audbufcntOPLL;
    faudbufcntSN = audbufcntSN;
    faudbufcntCMS = audbufcntCMS;

#if HOST_BUILD
    if (Z80Ops::isEnt) Ep::hostPssPoll();
#if LYNX_ROM
    LynxTape::hostPoll();
#endif
#endif
    if (!CPU::paused) {
#ifdef LOAD_WAV_PIO
      if (Config::real_player) {
        if (Tape::tapeStatus != TAPE_LOADING) { // W/A
          Tape::tapeStatus = TAPE_LOADING;
          Tape::tapeFileType = TAPE_FTYPE_EMPTY;
          Tape::tapeFileName = "REAL AUDIO";
          TapeNameScroller = 0;
          Tape::tapeCurBlock = 0;
          Tape::tapeNumBlocks = 1;
          Tape::tapebufByteCount = 0;
          Tape::tapePlayOffset = 0;
          Tape::tapeFileSize = 100;
        }
        pwm_audio_in_frame_started();
      }
#endif
      // (The old "Frameskip" µs option sat here: with the last frame's idle under it,
      // this frame's sound was left unfinished - nothing was skipped but audio. The
      // picture is skipped now, Video > Frame skip: frameSkipDecide.)
      if (!(maxSpeed && Tape::tapeStatus == TAPE_LOADING)) {
        // Finish fill of beeper audio buffer (tstate-weighted)
        if (beeperTstatesInSample > 0 && audbufcntover < (uint32_t)samplesPerFrame) {
          // Complete partial sample with constant beeper value
          uint32_t tstatesPerSampleInt = tstatesPerSampleFP >> 8;
          if (beeperTstatesInSample < tstatesPerSampleInt) {
            uint32_t remaining = tstatesPerSampleInt - beeperTstatesInSample;
            beeperSampleAccum += faudioBit * remaining;
            beeperTstatesInSample += remaining;
          }
          overSamplebuf[audbufcntover++] = beeperTstatesInSample < 256
              ? (uint32_t)(beeperSampleAccum * beeper_recip[beeperTstatesInSample]) >> 16
              : beeperSampleAccum / beeperTstatesInSample;
          beeperSampleAccum = 0;
          beeperTstatesInSample = 0;
        }
        // Fill remaining samples with constant beeper value
        while (audbufcntover < (uint32_t)samplesPerFrame) {
          overSamplebuf[audbufcntover++] = faudioBit;
        }
        if (Tape::tapeStatus != TAPE_LOADING) {
          // Smooth beeper buffer + detect constant DC in single pass
          static uint32_t dc_fade_q8 = 256u;
          uint8_t v0 = overSamplebuf[0];
          uint8_t prev = v0;
          bool is_const = true;
          for (int i = 1; i < samplesPerFrame; i++) {
            uint8_t curr = overSamplebuf[i];
            if (curr != v0) is_const = false;
            overSamplebuf[i] = ((uint32_t)prev + curr + 1) >> 1;
            prev = curr;
          }
          if (is_const && v0 > 0) {
            if (dc_fade_q8 >= 26u) dc_fade_q8 -= 26u; else dc_fade_q8 = 0u;
            uint8_t faded = (v0 * dc_fade_q8) >> 8;
            for (int i = 0; i < samplesPerFrame; i++)
              overSamplebuf[i] = faded;
          } else if (!is_const) {
            dc_fade_q8 = 256u;
          }
        }
        // The DACs hold their level to the end of the frame. For every DAC user
        // now (Covox / SounDrive AND the Next and SAM DACs): those two used to
        // skip this fill and replay the previous frame's tail from their buffer.
        if (CovoxSubsys::enabled && faudbufcntCovox < samplesPerFrame)
          covoxAdd(faudbufcntCovox, samplesPerFrame - faudbufcntCovox);
        // KR580VI53 (8253 PIT) — the rest of the frame
        if (PitSubsys::enabled && Z80Ops::isByte && faudbufcntPIT < samplesPerFrame) {
          Ports::pitGenSound(audioBuffer_L + faudbufcntPIT, audioBuffer_R + faudbufcntPIT,
                             samplesPerFrame - faudbufcntPIT);
        }
        {
            bool fddSndEnabled = (Config::trdosSoundLed & 2) != 0;
            if (MB02::enabled) fddSndEnabled = (Config::mb02SoundLed & 2) != 0;
            if (fddSndEnabled) FDDGenSound();
        }
#if MIX_PROBE
        const uint32_t mx_a = time_us_32();
        uint32_t mx_b = mx_a, mx_c = mx_a;
#endif
        if (AY_emu && faudbufcntAY < samplesPerFrame) {
            ayGate();
            if(Config::twoAyChips() || Z80Ops::isNext || AySound::selected_chip == 0) chip0.gen_sound(samplesPerFrame - faudbufcntAY , faudbufcntAY);
            if((Config::twoAyChips() || Z80Ops::isNext || AySound::selected_chip == 1) && chip1) chip1->gen_sound(samplesPerFrame - faudbufcntAY , faudbufcntAY);
            if(Z80Ops::isNext && chip2) chip2->gen_sound(samplesPerFrame - faudbufcntAY , faudbufcntAY);
#if MIX_PROBE
            mx_b = time_us_32();
#endif
            FMGenSound(samplesPerFrame - faudbufcntAY, faudbufcntAY);
#if MIX_PROBE
            mx_c = time_us_32();
#endif
        }
        if (OplSubsys::enabled && audioBufferOPL_L && faudbufcntOPL < samplesPerFrame)
            OPLGenSound(samplesPerFrame - faudbufcntOPL, faudbufcntOPL);
#if MOONSOUND
        // MoonSound wave half from core1: join + sum onto the FM buffer. A sounding
        // wave half keeps the OPL mix open (the quiet gate below only ever saw FM).
        if (g_moon_c1_live && OplSubsys::enabled && audioBufferOPL_L) {
            const bool wave = MoonSplit::frameJoin(samplesPerFrame);
            // the FM half's coupling-cap model + quiet gate, once over the frame (FM only)
            dcblock_run(audioBufferOPL_L, samplesPerFrame, s_dcOplL, &s_oplOutQuiet);
            dcblock_run(audioBufferOPL_R, samplesPerFrame, s_dcOplR, nullptr);
            MoonSplit::frameSum(audioBufferOPL_L, audioBufferOPL_R, samplesPerFrame);
            if (wave) s_oplOutQuiet = 0;
        }
#endif
        if (OpllSubsys::enabled && audioBufferOPLL && faudbufcntOPLL < samplesPerFrame)
            OPLLGenSound(samplesPerFrame - faudbufcntOPLL, faudbufcntOPLL);
        if (SnSubsys::enabled && faudbufcntSN < samplesPerFrame)
            SNGenSound(samplesPerFrame - faudbufcntSN, faudbufcntSN);
        if (CmsSubsys::enabled && cmsChip[0] && cmsChip[1] && faudbufcntCMS < samplesPerFrame) {
          // Silent while a tape loads (the mid-frame catch-up mutes them the same way).
          if (Tape::tapeStatus != TAPE_LOADING) {
            cmsChip[0]->mix = cmsChip[1]->mix = 0xFF;
            cmsChip[0]->gen_sound(samplesPerFrame - faudbufcntCMS, faudbufcntCMS);
            cmsChip[1]->gen_sound(samplesPerFrame - faudbufcntCMS, faudbufcntCMS);
          }
        }
        if (SaaSubsys::enabled && saaChip && faudbufcntSAA < samplesPerFrame)
        {
          if (Tape::tapeStatus != TAPE_LOADING) {
            saaChip->mix = 0xFF;
            saaChip->gen_sound(samplesPerFrame - faudbufcntSAA, faudbufcntSAA);
          }
        }
        if (MidiSubsys::enabled && Midi::enabled == 4) {
          // A PI-CARD MUSICA .mid owns midi_wt (its render goes to the card
          // ring); rendering it here too would advance every voice twice.
          if (!(g_pimus_on && PiMusica::ownsMidiSynth()))
            MidiSynth::gen_sound(audioBuffer_L, audioBuffer_R, samplesPerFrame);   // adds into the mix
        }
        // The unipolar sources (AYs, SAA, CMS, SN, Covox/DACs, PIT, MIDI) are
        // already IN audioBuffer_L/R: they added themselves in while the frame
        // ran, gated at generation (ayGate, the SAA/CMS tape mute). What is left
        // for here is the beeper, the FDD clicks, the FT812 / Enterprise PCM and
        // the bipolar chips, added in place.
        // FM is audible only while the CPLD's FM_DIS flip-flop is clear, i.e. after
        // a %11111 0 r c select. Generation still runs (timers and envelopes keep
        // going on a real card too) — only the DAC path is gated, as in the CPLD.
        bool mix_fm = TsfmSubsys::enabled && audioBufferFM && AySound::ts_fm_enabled;
        // Gated on the FILTERED output having been non-silent within the last
        // second — the +128 re-centre below is a CONSTANT the clip ceiling
        // pays for, so a silent-but-enabled chip must not tax AY/beeper
        // programs with it. EG-state gating was tried first and gets wedged
        // by slots frozen mid-release (RR=0) after a player's mute sequence.
        bool mix_opl = OplSubsys::enabled && audioBufferOPL_L && s_oplOutQuiet < 2048;
        bool mix_opll = OpllSubsys::enabled && audioBufferOPLL && s_opllOutQuiet < 2048;
        bool nx_beep_off = false, nx_mute = false;
        if (Z80Ops::isNext) {
          // The three AYs' TurboSound / PSG-hold / pan gates: ayGate().
          // zxnext.vhd 6504 + audio_mixer.vhd: NR 06 bit 6 AND NR 08 bit 4 send the
          // beeper (EAR/MIC) to the internal speaker ONLY; it leaves the mixed PCM.
          // We have no internal speaker, so it is simply not heard.
          nx_beep_off = (NextReg::reg[0x06] & 0x40) && (NextReg::reg[0x08] & 0x10);
          // NR 09 bit 2 = HDMI audio off (o_AUDIO_HDMI_AUDIO_EN). Only HDMI is muted
          // on the board; here that is our output when the audio driver is HDMI.
          nx_mute = (NextReg::reg[0x09] & 0x04) && Config::audio_driver == 4;
        }
        // VDAC2 (FT812) MJPEG player: the AVI's 8-bit PCM track, resampled to our rate,
        // mixed unipolar like the beeper/Covox (it is unsigned 8-bit already).
        const uint8_t* ftv = Ft812::enabled ? Ft812::videoAudioFrame(samplesPerFrame, ESP_AUDIO_FREQ_PENTAGON) : nullptr;
        // Enterprise Dave: unipolar 0..252 a side, rendered by Ep::frameEnd.
        const uint8_t* epL = nullptr; const uint8_t* epR = nullptr;
        if (Config::arch == A_ENT && !Ep::audio(&epL, &epR)) epL = epR = nullptr;
#if LYNX_ROM
        if (Z80Ops::isLynx) epL = epR = Lynx::audio();       // the 6-bit DAC, unipolar too
#endif
        // eLeMeNt ZX SoundDMA: already re-centred.
        const int16_t* elmL = Z80Ops::isElm ? ElmSdma::mixL() : nullptr;
        const int16_t* elmR = Z80Ops::isElm ? ElmSdma::mixR() : nullptr;
        const int16_t* elmSid = Z80Ops::isElm ? ElmSid::mix() : nullptr;
        bool fddSndEnabledMix = (Config::trdosSoundLed & 2) != 0;
        if (MB02::enabled) fddSndEnabledMix = (Config::mb02SoundLed & 2) != 0;
        bool mix_fdd = fddSndEnabledMix && (fddSound.click_count > 0 || fddSound.motor_noise);
        int flat_mn = 255, flat_mx = 0;
#if MIX_PROBE
        const uint32_t mx_d = time_us_32();
#endif
        for (int i = 0; i < samplesPerFrame; i++)
        {
          int beeper_L = nx_beep_off ? 0 : overSamplebuf[i];
          if (mix_fdd) beeper_L += getFDDSample(i);
          if (ftv) beeper_L += ftv[i] >> 1;
          int beeper_R = beeper_L;
          beeper_L += audioBuffer_L[i];   // the accumulated unipolar mix
          beeper_R += audioBuffer_R[i];
          if (epL) { beeper_L += epL[i]; beeper_R += epR[i]; }
          if (elmL) { beeper_L += elmL[i]; beeper_R += elmR[i]; }
          if (elmSid) { beeper_L += elmSid[i]; beeper_R += elmSid[i]; }
          if (mix_fm) {
            // Bipolar, so it needs a mid-scale offset or the negative half
            // would clip against 0 when FM plays alone — but the offset is a
            // CONSTANT the 255 ceiling pays for on top of everything else.
            // +64 covers a single YM2203's full +/-63 swing (after >>1)
            // exactly; both chips flat out can dip a rare peak below the rail,
            // which the final 0-clamp absorbs — far better than the +128 that
            // shoved every loud SSG+FM mix into the ceiling and crushed it to
            // a whisper (hw 2026-09-01, PC-88 YM2203 VGM rips). pwm_audio
            // removes the residual DC downstream.
            int fm = audioBufferFM[i] >> 1;
            beeper_L += 64 + fm;
            beeper_R += 64 + fm;
          }
          // The re-centre biases RAMP (1/sample, ~4 ms full swing) instead of
          // stepping with their gates — a 128 step on the rail is an audible
          // pop at every track start/stop.
          {
            static int oplBias = 0, opllBias = 0;
            int tgt = mix_opl ? 128 : 0;
            if (oplBias < tgt) oplBias++; else if (oplBias > tgt) oplBias--;
            if (oplBias) {
              // Full-resolution chip output (a loud OPL3 tune peaks near
              // +/-16k) scaled to a ~+/-127 swing; the shift is the one
              // volume knob if hardware says it sits wrong against AY.
              int opl = audioBufferOPL_L[i] >> 7;
              if (opl > 127) opl = 127; else if (opl < -128) opl = -128;
              beeper_L += oplBias + opl;
              opl = audioBufferOPL_R[i] >> 7;
              if (opl > 127) opl = 127; else if (opl < -128) opl = -128;
              beeper_R += oplBias + opl;
            }
            tgt = mix_opll ? 128 : 0;
            if (opllBias < tgt) opllBias++; else if (opllBias > tgt) opllBias--;
            if (opllBias) {
              int opll = audioBufferOPLL[i] >> 7;
              if (opll > 127) opll = 127; else if (opll < -128) opll = -128;
              beeper_L += opllBias + opll;
              beeper_R += opllBias + opll;
            }
          }
          // GS is mixed live in the audio timer IRQ (pcm_call_inner),
          // not here — burst-sampling on core0 would time-compress it.
          if (nx_mute) beeper_L = beeper_R = 0;
          audioBuffer_L[i] = beeper_L > 255 ? 255 : (beeper_L < 0 ? 0 : beeper_L);
          audioBuffer_R[i] = beeper_R > 255 ? 255 : (beeper_R < 0 ? 0 : beeper_R);
          if (audioBuffer_L[i] < flat_mn) flat_mn = audioBuffer_L[i];
          if (audioBuffer_L[i] > flat_mx) flat_mx = audioBuffer_L[i];
        }
        if (flat_mn == flat_mx) g_aud_flat_frames++;
#if MIX_PROBE
        {
          static uint32_t a_pre = 0, a_ay = 0, a_fm = 0, a_oth = 0, a_loop = 0, a_n = 0, a_t0 = 0;
          const uint32_t mx_e = time_us_32();
          if (mx_b == mx_a) mx_b = mx_c = mx_a;   // no AY block this frame
          a_pre += mx_a - (uint32_t)_mix_t0; a_ay += mx_b - mx_a; a_fm += mx_c - mx_b;
          a_oth += mx_d - mx_c; a_loop += mx_e - mx_d; a_n++;
          if (!a_t0) a_t0 = mx_e;
          else if (mx_e - a_t0 >= 1000000u && a_n) {
            Debug::log("[MIXT] per frame: beeper/covox/fdd %lu + AY %lu + FM tail %lu + other devs %lu + final loop %lu us | FMGenSound all callers %lu us/f, %lu calls/f, %lu smp/f (spf %d)",
                       (unsigned long)(a_pre / a_n), (unsigned long)(a_ay / a_n), (unsigned long)(a_fm / a_n),
                       (unsigned long)(a_oth / a_n), (unsigned long)(a_loop / a_n),
                       (unsigned long)(s_mixt_fm_us / a_n), (unsigned long)(s_mixt_fm_n / a_n),
                       (unsigned long)(s_mixt_fm_smp / a_n), samplesPerFrame);
            {
              const uint32_t calls = s_mixt_fm_n ? s_mixt_fm_n : 1;
              Debug::log("[MIXT] chip0 %lu us/f, %lu.%lu ops on | chip1 %lu us/f, %lu.%lu ops on (of 12, avg per call)",
                         (unsigned long)(s_mixt_chip_us[0] / a_n),
                         (unsigned long)(s_mixt_chip_ops[0] / calls), (unsigned long)((s_mixt_chip_ops[0] * 10 / calls) % 10),
                         (unsigned long)(s_mixt_chip_us[1] / a_n),
                         (unsigned long)(s_mixt_chip_ops[1] / calls), (unsigned long)((s_mixt_chip_ops[1] * 10 / calls) % 10));
            }
            // One-shot: both chips' register files once FM has been heavy for 15 s, to
            // replay the real patches in the M33 bench (chip0 costs more than chip1).
            {
              static uint8_t heavy = 0, dumped = 0;
              if (!dumped && s_mixt_fm_us / a_n > 1500) {
                if (++heavy >= 15) {
                  dumped = 1;
                  static uint8_t snap[OpnFm::SNAP_SIZE];
                  for (int c = 0; c < 2; c++) {
                    if (!opnfm[c]) continue;
                    opnfm[c]->snapSave(snap);
                    for (int r = 0x20; r < 0x100; r += 32) {
                      char line[100]; int o = 0;
                      for (int k = 0; k < 32; k++) o += snprintf(line + o, sizeof(line) - o, "%02X", snap[4 + r + k]);
                      Debug::log("[OPNDUMP] c%d %02X %s", c, r, line);
                    }
                    Debug::log("[OPNDUMP] c%d keys %02X %02X %02X", c, snap[4 + 8], snap[4 + 9], snap[4 + 10]);
                    static char sl[400];
                    opnfm[c]->dbgSlots(sl, sizeof(sl));
                    Debug::log("[OPNDUMP] c%d slots %s", c, sl);
                  }
                }
              } else heavy = 0;
            }
            a_pre = a_ay = a_fm = a_oth = a_loop = a_n = 0; a_t0 = mx_e;
            s_mixt_fm_us = s_mixt_fm_n = s_mixt_fm_smp = 0;
            s_mixt_chip_us[0] = s_mixt_chip_us[1] = s_mixt_chip_ops[0] = s_mixt_chip_ops[1] = 0;
          }
        }
#endif
      }
    }
    g_mix_us = (uint32_t)(time_us_64() - _mix_t0);
#if NEXT_TRACE
    wf_post[2] = g_mix_us;
#endif
    {
      uint64_t _kbd_t0 = time_us_64();
      processKeyboard();
      g_kbd_us = (uint32_t)(time_us_64() - _kbd_t0);
    }
#if HOST_BUILD
    // Bench: PICOSPECCY_SWITCH=<frame>:<arch name> runs the menu's machine switch at that
    // emulated frame (once: the variable is dropped first, the switch may re-exec us).
    {
      static uint32_t swFrames;
      static const char* sw = getenv("PICOSPECCY_SWITCH");
      if (sw && ++swFrames == (uint32_t)atoi(sw) && strchr(sw, ':')) {
        const char* name = strchr(sw, ':') + 1;
        ArchIdx a = A_48K;
        for (int i = 0; i < (int)ARCH_COUNT; i++) if (!strcmp(archToStr((ArchIdx)i), name)) a = (ArchIdx)i;
        Debug::log("host: PICOSPECCY_SWITCH -> %s", archToStr(a));
        unsetenv("PICOSPECCY_SWITCH");
        MachineSwitch::commit(a, defaultRomsetFor(a));
      }
    }
#endif
    POST_MARK(4);
#if NEXT_TRACE
    wf_post[3] = g_kbd_us;
    const uint32_t wf_tail_start = time_us_32();
#endif
    GS::pollPerf();
#if GMX_TRACE
    // ~1 Hz GMX heartbeat: WHERE the machine is, once a second. The paging trace
    // only fires on events, so a firmware that has wedged inside one repeating
    // cycle (or wandered into a bank it should not be in) produces no new lines at
    // all — which is exactly the state an F11-after-a-game hang leaves. Goes
    // through gmxTraceHb, not gmxTrace: it must survive both the event budget and
    // the collapsing ring. Counted in frames HERE, on the unconditional per-frame
    // path: the 1-second block further down only runs while the F8 stats overlay
    // is on, which is why the first version of this never logged a line at all.
    if (g_scorp_gmx) {
      static uint16_t gmx_hb_frames = 0;
      if (++gmx_hb_frames >= 50) {
        gmx_hb_frames = 0;
        gmxTraceHb("[GMX hb] pc=%04X sp=%04X romU=%u 1FFD=%02X 7FFD=%02X plane=%u"
                   " gfx=%u dos=%u p0ram=%u iff=%u mult=%u/%u 7EFD=%02X",
                   Z80::getRegPC(), Z80::getRegSP(), (unsigned)MemESP::romInUse,
                   Ports::port1FFD,
                   (unsigned)((MemESP::romLatch << 4) | (MemESP::videoLatch << 3)
                              | (MemESP::bankLatch & 7)),
                   (unsigned)Ports::gmxPlane,
                   (unsigned)((Ports::gmxPort7EFD >> 3) & 1),
                   (unsigned)ESPectrum::trdos, (unsigned)MemESP::page0ram,
                   (unsigned)(Z80::isIFF1() ? 1 : 0),
                   // The firmware's clock request (7EFD D7) vs what we actually
                   // run: with the user's turbo off, multUser is 0 and the request
                   // is dropped, so the GMX firmware executes at half the speed it
                   // was written for — which changes how much of its code fits
                   // between two 50 Hz interrupts.
                   (unsigned)ESPectrum::multiplicator, (unsigned)ESPectrum::multUser,
                   Ports::gmxPort7EFD);
      }
    }
#endif
    // NeoGS SD + MP3: execute a sector request posted by the GS-Z80 on core1
    // (FatFs/SD SPI are core0-only) and decode buffered MP3 frames. Cheap
    // no-ops when idle; also serviced from the frame-pacing waits below.
    // ngsBootRelease un-parks the GS-Z80 on the first iteration — its SD
    // boot needs this mailbox pump, which doesn't exist during setup().
    // This is the ONE place MP3 frames are decoded: once per emulated frame,
    // before the pacing wait below, so the cost lands in the frame budget we
    // then wait out rather than on top of it.
    if (GS::neogs) { GS::ngsBootRelease(); NgsSd::service(); NgsMp3::service(); }
    POST_MARK(5);
#if HOST_BUILD
    GS::pumpGuest();   // host: the card runs here, in step with the guest (GS.cpp)
#endif
    // Update stats every 50 frames
    if (VIDEO::OSD && VIDEO::framecnt >= 10) {
      if (VIDEO::OSD & 0x04) {
        // printf("Vol. OSD out -> Framecnt: %d\n", VIDEO::framecnt);
        if (VIDEO::framecnt >= 100) {
          VIDEO::OSD &= 0xfb;
          if (ESPectrum::vol_changed) {
            ESPectrum::vol_changed = false;
            Config::save();
          }
          if (VIDEO::OSD == 0) {
            VIDEO::Draw_OSD43 = VIDEO::BottomBorder;
            VIDEO::brdnextframe = true;
          }
        }
      }
      if ((VIDEO::OSD & 0x04) == 0 && !CPU::paused) {
#if PICOSPECCY_WIFI
        if (VIDEO::OSD == 1 && Tape::btLive) {   // tape from a phone: no file, no blocks list
          Tape::BT_Stats(OSD::stats_lin1, sizeof(OSD::stats_lin1), OSD::stats_lin2,
                         sizeof(OSD::stats_lin2), ESPectrum::TapeNameScroller);
          if ((++ESPectrum::TapeNameScroller + 12) > Tape::tapeFileName.length())
            ESPectrum::TapeNameScroller = 0;
          OSD::drawStats();
        } else
#endif
        if (VIDEO::OSD == 1 && Tape::tapeStatus == TAPE_LOADING) {
          snprintf(
              OSD::stats_lin1, sizeof(OSD::stats_lin1), " %-12s %04d/%04d ",
              Tape::tapeFileName.substr(0 + ESPectrum::TapeNameScroller, 12)
                  .c_str(),
              Tape::tapeCurBlock + 1, Tape::tapeNumBlocks);
          float percent =
              (float)((Tape::tapebufByteCount + Tape::tapePlayOffset) * 100) /
              (float)Tape::tapeFileSize;
          snprintf(OSD::stats_lin2, sizeof(OSD::stats_lin2),
                   " %05.2f%% %07d%s%07d ", percent,
                   Tape::tapebufByteCount + Tape::tapePlayOffset, "/",
                   Tape::tapeFileSize);
          if ((++ESPectrum::TapeNameScroller + 12) >
              Tape::tapeFileName.length())
            ESPectrum::TapeNameScroller = 0;
          OSD::drawStats();
        } else if (VIDEO::OSD == 2) {
          snprintf(OSD::stats_lin1, sizeof(OSD::stats_lin1),
                   "TST: %05d / IDL: %05d ", CPU::tstates_active,
                   idleShownTake());
          // A rolling 50-frame window, redrawn every 10 frames (this block's period, which
          // the other F8 pages share): over 10 frames one 25-35 ms frame that the pacing
          // pays back over the next ones read as ~40 FPS (eLeMeNt, hw 2026-11-22).
          // Video > Frame skip: FND gives way to DRW, the frames actually
          // drawn a second (FPS counts every emulated frame, drawn or not).
          extern volatile uint32_t g_frame_skips;
          static uint32_t s_skipBase = 0;
          static double s_wSec[5], s_wNd[5];
          static uint32_t s_wFr[5], s_wSk[5];
          static uint8_t s_wi = 0, s_wn = 0;
          static uint32_t s_wAt = 0;   // F8 reopened, a menu, a pause: start the window again
          { const uint32_t now = time_us_32(); if ((uint32_t)(now - s_wAt) > 500000u) s_wi = s_wn = 0; s_wAt = now; }
          s_wSec[s_wi] = ESPectrum::totalseconds; s_wNd[s_wi] = ESPectrum::totalsecondsnodelay;
          s_wFr[s_wi] = (uint32_t)VIDEO::framecnt; s_wSk[s_wi] = g_frame_skips - s_skipBase;
          s_skipBase = g_frame_skips;
          s_wi = (uint8_t)((s_wi + 1) % 5); if (s_wn < 5) s_wn++;
          double sec = 0, nd = 0; uint32_t fr = 0, sk = 0;
          for (int k = 0; k < s_wn; k++) { sec += s_wSec[k]; nd += s_wNd[k]; fr += s_wFr[k]; sk += s_wSk[k]; }
          sec /= 1000000; nd /= 1000000;
          if (Config::frame_skip)
            snprintf(OSD::stats_lin2, sizeof(OSD::stats_lin2), "FPS:%6.2f / DRW:%6.2f ",
                     fr / sec, (fr > sk ? fr - sk : 0) / sec);
          else
            snprintf(OSD::stats_lin2, sizeof(OSD::stats_lin2), "FPS:%6.2f / FND:%6.2f ",
                     fr / sec, fr / nd);
          OSD::drawStats();
        } else if (VIDEO::OSD == 3) {
          snprintf(OSD::stats_lin1, sizeof(OSD::stats_lin1),
                   "TST: %05d / IDL: %05d ", CPU::tstates_active,
                   idleShownTake());

          if (MB02::enabled) {
            snprintf(OSD::stats_lin2, sizeof(OSD::stats_lin2),
                     "MB02 TR:#%02X/SEC:#%02X/S:%d ",
                     ESPectrum::mb02_fdd.track, ESPectrum::mb02_fdd.sector,
                     ESPectrum::mb02_fdd.side);
            OSD::drawStats();
          } else if (Z80Ops::isSam || PlusD::enabled || Opus::enabled) {
            // The SamFdc pair (VL1772 / WD1772): not the Betadisk's WD1793.
            SamFdc::statLine(OSD::stats_lin2, sizeof(OSD::stats_lin2));
            OSD::drawStats();
          } else if (If1::enabled) {
            If1::statLine(OSD::stats_lin2, sizeof(OSD::stats_lin2));
            OSD::drawStats();
          } else if (Z80Ops::isP3) {
            // The +3's uPD765, in the WD1793 line's own format: state, the selected
            // unit's head position (physical cylinder) and the sector ID. The
            // controller has no "current sector" register the way the WD1793 does —
            // R is what the last READ/WRITE asked for, and it advances per sector.
            // "STOP" in the state field is the #1FFD D3 motor line being off.
            const Upd765& f = Plus3Fdc::fdc;
            snprintf(OSD::stats_lin2, sizeof(OSD::stats_lin2),
                     "ST:%-6sTR:#%02X/SEC:#%02X ",
                     updStateName(&f), f.drive[f.us & 1].pcn, f.dataReg[3]);
            OSD::drawStats();
          } else
          {
            snprintf(OSD::stats_lin2, sizeof(OSD::stats_lin2),
                    "ST:%-6sTR:#%02X/SEC:#%02X ",
                    rvmWD1793StepStateName(&ESPectrum::fdd).c_str(),
                    ESPectrum::fdd.track, ESPectrum::fdd.sector);
            OSD::drawStats();
          }
        }
        totalseconds = 0;
        totalsecondsnodelay = 0;
        VIDEO::framecnt = 0;
      }
    }
    // DS80: the stats overlay (F8) is only refreshed every 10 frames above. The DS80
    // renderers carve its rect (Update_Border_DS80, the content renderer), but a DS80
    // (re)activation clears the fb: keepStatsDS80 redraws it only when the rect no
    // longer holds what drawStats left there (see OSDMain.cpp).
    // The F9/F10 volume box (OSD bit 0x04) is carved the same way now and kept by
    // the same check; it used to be repainted every frame here, and with the scan
    // not locked to the frame (1024x768 @59, V-Sync off) the scan caught the rows
    // between the content write and the repaint: the box flickered (2026-12-15).
    if (profi_ds80_active && (VIDEO::OSD & 0x07) && ((VIDEO::OSD & 0x04) || !CPU::paused))
      OSD::keepStatsDS80();
    // Flashing flag change (disabled when ULA+ palette is active)
    if (!(VIDEO::flash_ctr++ & 0x0f) && !VIDEO::ulaplus_enabled)
      VIDEO::flashing ^= 0x80;

    // Draw fdd led indicator in top-right corner. Scorpion carries the Beta
    // interface on board (betadisk forced on), so it counts like Pentagon here;
    // the +3 has its own uPD765.
    bool hasFdd = ((Z80Ops::isPentagon || Z80Ops::isProfi || Z80Ops::isScorpion || Z80Ops::isTsconf || Z80Ops::isAtm) ||
                   (Z80Ops::is128 && Z80Ops::isByte) || Z80Ops::isP3 || g_hobbit) && Tape::tapeStatus != TAPE_LOADING
        && !DivMMC::enabled
        ;
    // Indicator sits at x=311 — inside the DS80 right border band / normal top border.
    // Corner FDD lamp. ON/OFF follows rvmWD1793::fdd_active_decay — genuine
    // head-load/header-search/data-transfer activity, decremented once per frame by
    // LED::decay() (auto-clears; unlike the old rvmWD1793::led it can't stick on, and
    // unlike LED::readActive/writeActive(FDD) it isn't fooled by a bare command write
    // with no real disk access — see wd1793.h). COLOUR by the actual WD1793 command —
    // write-sector/track → red, else (read/seek) → blue.
    rvmWD1793 *fctrl = &fdd;
    if (MB02::enabled) fctrl = &mb02_fdd;
    bool fdd_active = fctrl->fdd_active_decay != 0;
    bool fdd_write  = ((fctrl->command & 0xE0) == 0xA0) ||   // Write Sector (0xA_/0xB_)
                      ((fctrl->command & 0xF0) == 0xF0);     // Write Track  (0xF_)
    if (Z80Ops::isP3) {                       // the +3's own controller, same signals
        fdd_active = Plus3Fdc::fdc.activity != 0;
        fdd_write  = Plus3Fdc::fdc.wroteRecently;
    }
    if (Z80Ops::isSam || PlusD::enabled || Opus::enabled) {   // SAM / Plus D / Opus: the SamFdc pair
        fdd_active = SamFdc::active();
        fdd_write  = SamFdc::wroteRecently();
    }
    if (If1::enabled) {                       // the Microdrives
        fdd_active = If1::active();
        fdd_write  = If1::wroteRecently();
    }
    if (Z80Ops::isEnt) {                      // Enterprise: the EXDOS WD1770
        fdd_active = EpFdc::active();
        fdd_write  = EpFdc::wroteRecently();
    }
#if LYNX_ROM
    if (Z80Ops::isLynx) {                     // Camputers Lynx: the FD1793
        fdd_active = LynxFdc::active();
        fdd_write  = LynxFdc::wroteRecently();
    }
#endif
    // While active: draw ONLY the sprite's foreground pixels (border shows through);
    // dotFast maps the ZX index for the current mode (DS80 → solid pair slot).
    // On the active→idle edge: erase by scheduling a full border repaint instead of
    // painting the cell with a computed "border colour" byte. The old self-erase
    // (drawGlyph fg=bg=led_off_col every frame) had to stay byte-identical with the
    // band the border machine painted at the last brdChange — any mode/palette
    // history divergence left a permanent square in the band (hw 2026-08-13:
    // Karabas ROMain menu, stale 8x8 pair-slot block at 311,2 rendering grey in
    // the black DS80 right border).
    bool lamp_on = fdd_active &&
                   ((MB02::enabled && (Config::mb02SoundLed & 1)) ||
                    ((Z80Ops::isP3 || Z80Ops::isSam || PlusD::enabled || Opus::enabled || If1::enabled) && (Config::trdosSoundLed & 1)) ||
                    (hasFdd && (Config::trdosSoundLed & 1)));
    // The floppy, plus the IDE drive's HDD / CD and the SD card icons beside it (LEDIndicators.cpp).
    LED::drawCornerIcons(lamp_on, fdd_write);
    POST_MARK(6);

    elapsed = time_us_64() - ts_start;
    // The frame's own work outside the guest (pre + post: audio write, mix, EndFrame's
    // tail), for the GS #BB pacing (GS.cpp gs_host_frame_behind): the guest has only
    // target - this to run its frame in. TheLink's dragon: post ~3 ms (mix 2.7).
    // Plus a self-correcting term: the even spread over the window misjudges a guest whose
    // frame ends in heavy work after the last poll (the dragon: [NEG3] 13-18/60 frames on
    // time with the overhead alone, hw 2026-12-03), so a late frame shrinks the next ones'
    // window by its overrun; on-time frames give back 20 us each (1 ms a second).
    {
      static uint32_t s_ovh_adj = 0;
      const uint32_t loop_us = (uint32_t)(n3_c1 - n3_c0);
      const uint32_t el = (uint32_t)elapsed;
      if ((int64_t)elapsed > target) {
        s_ovh_adj += (uint32_t)((int64_t)elapsed - target);
        if (s_ovh_adj > 3000) s_ovh_adj = 3000;
      } else {
        s_ovh_adj = s_ovh_adj > 20 ? s_ovh_adj - 20 : 0;
      }
      g_frame_ovh_us = (el > loop_us ? el - loop_us : 0) + s_ovh_adj;
    }
    // frameSkipDecide's tail: this frame's work after its EndFrame (0 when none ran).
    s_postLast = s_efAt >= (uint64_t)ts_start ? (int64_t)(ts_start + elapsed - s_efAt) : 0;
    idle = target - elapsed;
    if (s_idleN < 64) { s_idleSum += (int32_t)idle; s_idleN++; }   // F8 IDL: the mean since the last redraw (idleShownTake)
    // [NXNEG] (machines/Next/NextNeg.cpp, flash): the worst overrun frame of each second
    if (__builtin_expect(Z80Ops::isNext, 0)) {
      NextNeg::frame((int32_t)idle, (uint32_t)elapsed, g_aud_write_us, g_mix_us, g_kbd_us);
    }
#if NEXT_TRACE
    {
      extern volatile int32_t g_nx_idle_min; extern volatile uint32_t g_nx_idle_neg;
      if ((int32_t)idle < g_nx_idle_min) {
          g_nx_idle_min = (int32_t)idle;
          extern volatile uint32_t g_nx_worst[7];   // pre cpu post | in cpu: sd drain queue sdwait
          const uint32_t ts0 = (uint32_t)ts_start;
          g_nx_worst[0] = wf_c0 - ts0; g_nx_worst[1] = wf_c1 - wf_c0;
          g_nx_worst[2] = (uint32_t)elapsed - (wf_c1 - ts0);
          g_nx_worst[3] = wf_sd1; g_nx_worst[4] = wf_dr1; g_nx_worst[5] = wf_q1; g_nx_worst[6] = wf_w1;
          extern volatile uint32_t g_nx_worst_trace_us;
          g_nx_worst_trace_us = wf_trace_us;
          extern volatile uint32_t g_nx_worst_post[5];
          wf_post[4] = (uint32_t)ts_start + (uint32_t)elapsed - wf_tail_start;
          for (unsigned i = 0; i < 5; ++i) g_nx_worst_post[i] = wf_post[i];
          extern volatile uint32_t g_nx_worst_bg[6];
          for (unsigned i = 0; i < 6; ++i) g_nx_worst_bg[i] = wf_bg[i];
          NxFrameProf::keep();
      }
      if ((int32_t)idle < 0) g_nx_idle_neg = g_nx_idle_neg + 1;
    }
#endif

#if GS_PERF_TRACE
    // Track min per-frame IDL across the current pollPerf interval — lets
    // us correlate worst-case host stalls with concurrent GS-side activity.
    extern volatile int32_t gs_perf_idle_min;
    extern volatile uint32_t gs_perf_idle_neg_frames;
    extern volatile uint32_t gs_perf_frames;
    int32_t i32 = (int32_t)idle;
    if (i32 < gs_perf_idle_min) gs_perf_idle_min = i32;
    if (i32 < 0) gs_perf_idle_neg_frames++;
    gs_perf_frames++;
#endif

#if SND_PORT_TRACE
    {
      static uint32_t snd_trace_frames = 0;
      if (++snd_trace_frames >= 250) {
        snd_trace_frames = 0;
        Ports::sndTraceDump();
      }
    }
#endif

    // Negative-IDL attribution (Profi): track the worst frame of every
    // 60-frame window and, when at least one frame overran the target, log a
    // breakdown of where its time went.  Counter deltas are robust to the
    // per-frame resets a PERF_TRACE build performs (cur < prev → external
    // reset → the current value IS the delta).
#ifndef NEG3_ANY
#define NEG3_ANY 0   // test builds: the [NEG2]/[NEG3] lines on every machine (TheLink dragon, 2026-12-03)
#endif
    if (NEG3_ANY || Z80Ops::isProfi || Z80Ops::isElm) {   // eLeMeNt too (WOWDEMO's 26-31 ms frames, 2026-11-18)
      extern volatile uint32_t cpu_frame_us, fdd_step_us, endframe_us;
      extern volatile uint32_t g_frame_swap_us, g_frame_swap_idle_us, g_frame_accb;
      extern volatile uint32_t g_aud_write_us;
      static uint32_t p_fdd = 0, p_ports = 0, p_pcalls = 0;
      uint32_t c;
      // cpu = CPU::loop as measured around the call (n3_c0..n3_c1). It used to be the
      // delta of cpu_frame_us, which PERF_TRACE's per-frame stats in VIDEO::EndFrame zero
      // every frame - the delta was then the DIFFERENCE between two frames' loop times,
      // and el - cpu put the missing part into "post" (2026-11-24: 25 ms of "tail" that
      // the tail timers could not find; it was the Z80 + DMA of the frame itself).
      uint32_t d_cpu = (uint32_t)(n3_c1 - n3_c0);
      c = fdd_step_us;         uint32_t d_fdd   = (c >= p_fdd)   ? c - p_fdd   : c; p_fdd = c;
      c = Ports::fdd_ports_us; uint32_t d_ports = (c >= p_ports) ? c - p_ports : c; p_ports = c;
      c = Ports::fdd_ports_calls; uint32_t d_pcalls = (c >= p_pcalls) ? c - p_pcalls : c; p_pcalls = c;
      uint32_t pmax_win = Ports::fdd_ports_max; Ports::fdd_ports_max = 0;
      static uint32_t neg_cnt = 0, frame_cnt = 0;
      static int32_t  w_idle = INT32_MAX;
      static uint32_t w_el = 0, w_cpu = 0, w_fdd = 0, w_ports = 0, w_pcalls = 0;
      static uint32_t w_swap = 0, w_swapidle = 0, w_accb = 0;
      static uint32_t w_ef = 0, w_aud = 0, w_kbd = 0, w_pmax = 0, w_mix = 0;
#if PERF_TRACE
      static uint32_t w_post[8];
#endif
#if PERF_TRACE
      // The loop's own split for the worst frame: pre (ts_start -> CPU::loop), loop
      // (CPU::loop as [NEG3] measures it) and inside it the slice timers of CPU.cpp
      // (exec / HALT advance / INT / DMA; the Next's loop only - zeros elsewhere and on the host).
      uint32_t d_hb[4] = { 0, 0, 0, 0 };
#if !HOST_BUILD
      extern volatile uint32_t g_hb_exec, g_hb_halt, g_hb_int, g_hb_dma;
      static uint32_t p_hb[4];
      { const uint32_t cur[4] = { g_hb_exec, g_hb_halt, g_hb_int, g_hb_dma };
        for (int i = 0; i < 4; i++) { d_hb[i] = cur[i] - p_hb[i]; p_hb[i] = cur[i]; } }
#endif
      static uint32_t w_hb[4], w_pre, w_loop;
#endif
      if ((int32_t)idle < w_idle) {
        w_idle = (int32_t)idle;   w_el = (uint32_t)elapsed;
#if NXNEG_PROF && !NEXT_TRACE
        if (Z80Ops::isElm) { NxFrameProf::keep(); NxFrameProf::keep1((uint32_t)(elapsed / 100)); }   // core0 CPU::loop + core1 over the frame ([NEG2] prof / pf / pf1)
#endif
#if PERF_TRACE
        memcpy(w_hb, d_hb, sizeof w_hb);
        w_pre = (uint32_t)(n3_c0 - ts_start); w_loop = (uint32_t)(n3_c1 - n3_c0);
#endif
        w_cpu = d_cpu;            w_fdd = d_fdd;   w_ports = d_ports;
        w_pcalls = d_pcalls;
        w_swap = g_frame_swap_us; w_swapidle = g_frame_swap_idle_us;
        w_accb = g_frame_accb;
        w_ef = endframe_us;       w_aud = g_aud_write_us;
        w_kbd = g_kbd_us;         w_mix = g_mix_us;
#if PERF_TRACE
        memcpy(w_post, s_post, sizeof w_post);
#endif
      }
      if (pmax_win > w_pmax) w_pmax = pmax_win;
      if (idle < 0) neg_cnt++;
      // [NEG3] the window's AVERAGES (NEG2 shows only the worst frame): the frame period
      // (ts_start to ts_start), its work (el) and where el went. HAMCOLOR ran 48.8 FPS in
      // one session and 46.4 in a later one with the same ELF and the same cpu (2026-11-22).
      static uint64_t a_prev_ts = 0;
      static uint32_t a_per = 0, a_el = 0, a_pre = 0, a_loop = 0, a_aud = 0, a_mix = 0, a_kbd = 0, a_n = 0;
      static uint32_t a_paced = 0, a_short = 0;   // sum of max(el, target); frames under the target
      if (a_prev_ts) { a_per += (uint32_t)(ts_start - a_prev_ts); a_n++; }
      a_prev_ts = ts_start;
      a_el += (uint32_t)elapsed; a_pre += (uint32_t)(n3_c0 - ts_start); a_loop += (uint32_t)(n3_c1 - n3_c0);
      a_aud += g_aud_write_us; a_mix += g_mix_us; a_kbd += g_kbd_us;
      a_paced += (uint32_t)(elapsed > (uint64_t)target ? elapsed : (uint64_t)target);
      if (elapsed < (uint64_t)target) a_short++;
      if (++frame_cnt >= 60) {
        // el = pre (ts_start -> CPU::loop, holds aud) + loop (CPU::loop) + post (the rest, holds mix, kbd)
        // paced = the mean of max(el, target): the period a per-frame pacing without
        // catch-up gives; short = frames under the target (the rest overran).
        Debug::log("[NEG3] 60f avg: period=%u paced=%u el=%u = pre %u (aud %u) + loop %u + post %u (mix %u kbd %u) | short %u/60",
                   a_n ? a_per / a_n : 0, a_paced / 60, a_el / 60, a_pre / 60, a_aud / 60, a_loop / 60,
                   (a_el - a_pre - a_loop) / 60, a_mix / 60, a_kbd / 60, a_short);
        a_per = a_el = a_pre = a_loop = a_aud = a_mix = a_kbd = a_n = a_paced = a_short = 0;
        // ef is inside cpu (EndFrame: DS80 border flush + the [SPI] print —
        // Debug::log over USB-CDC can cost ms, so a worst frame with big ef
        // and zero everything else is usually the diagnostics frame itself);
        // aud = pwm_audio_write DMA wait; kbd = processKeyboard;
        // post = el - cpu - aud - kbd (OSD stats/LED/ZiFi/RTC…);
        // pmax = longest single WD stepping call in the window.
        if (neg_cnt)
          Debug::log("[NEG2] 60f: neg=%u worst: idle=%d el=%u cpu=%u ef=%u aud=%u mix=%u kbd=%u post=%d fdd=%u ports=%u/%u pmax=%u swap=%u(idle %u) accb=%u",
                     neg_cnt, w_idle, w_el, w_cpu, w_ef, w_aud, w_mix, w_kbd,
                     (int)(w_el - w_cpu - w_aud - w_mix - w_kbd),
                     w_fdd, w_ports, w_pcalls, w_pmax,
                     w_swap, w_swapidle, w_accb);
#if NXNEG_PROF && !NEXT_TRACE
        // The eLeMeNt's worst frame: its CPU::loop PCs (100 us) in 64-byte buckets, the 16
        // biggest - resolve 0x2000xxxx against .elmovl's own symbols (shared VMAs).
        // Every 3rd such window instead: ALL its buckets, `[NEG2] pf` lines of (pc >> 6):count, for
        // a per-function sum on the PC (PF2026: the top 16 covered only 20 % of the samples, 2026-11-28).
        static uint32_t s_pfWin = 0;
        if (neg_cnt && Z80Ops::isElm && g_nxprof_worst && (++s_pfWin % 3) == 0) {
          const uint32_t m = g_nxprof_worst_n;
          uint32_t* v = g_nxprof_worst;
          for (uint32_t i = 0; i < m; i++) v[i] &= ~63u;
          for (uint32_t i = 1; i < m; i++) {   // insertion sort: <= 512 samples, a diagnostic build
            const uint32_t x = v[i]; uint32_t j = i;
            while (j && v[j - 1] > x) { v[j] = v[j - 1]; j--; }
            v[j] = x;
          }
          static uint32_t s_pfSeq = 0;
          s_pfSeq++;
          char pb[200]; int po = 0, ne = 0;
          for (uint32_t i = 0; i < m; ) {
            uint32_t j = i; while (j < m && v[j] == v[i]) j++;
            if (!ne) po = snprintf(pb, sizeof pb, "[NEG2] pf %u/%u:", (unsigned)s_pfSeq, (unsigned)m);
            po += snprintf(pb + po, sizeof pb - po, " %06X:%u", (unsigned)(v[i] >> 6), (unsigned)(j - i));
            i = j;
            if (++ne == 14 || i == m) { Debug::log("%s", pb); ne = 0; }
          }
          // core1 over the same frame (its ring's last el / 100 us), the same format.
          if (g_nxprof1_worst) {
            const uint32_t m1 = g_nxprof1_worst_n;
            uint32_t* v1 = g_nxprof1_worst;
            for (uint32_t i = 0; i < m1; i++) v1[i] &= ~63u;
            for (uint32_t i = 1; i < m1; i++) {
              const uint32_t x = v1[i]; uint32_t j = i;
              while (j && v1[j - 1] > x) { v1[j] = v1[j - 1]; j--; }
              v1[j] = x;
            }
            ne = 0;
            for (uint32_t i = 0; i < m1; ) {
              uint32_t j = i; while (j < m1 && v1[j] == v1[i]) j++;
              if (!ne) po = snprintf(pb, sizeof pb, "[NEG2] pf1 %u/%u:", (unsigned)s_pfSeq, (unsigned)m1);
              po += snprintf(pb + po, sizeof pb - po, " %06X:%u", (unsigned)(v1[i] >> 6), (unsigned)(j - i));
              i = j;
              if (++ne == 14 || i == m1) { Debug::log("%s", pb); ne = 0; }
            }
          }
        } else if (neg_cnt && Z80Ops::isElm && g_nxprof_worst) {
          const uint32_t m = g_nxprof_worst_n;
          uint32_t pk[48]; uint16_t pcn[48]; int np = 0;
          for (uint32_t i = 0; i < m; i++) {
            const uint32_t k = g_nxprof_worst[i] & ~63u;
            int j = 0; while (j < np && pk[j] != k) j++;
            if (j == np) { if (np == 48) continue; pk[np] = k; pcn[np] = 0; np++; }
            pcn[j]++;
          }
          for (int part = 0; part < 2; part++) {
            char pb[200]; int po = snprintf(pb, sizeof pb, part ? "[NEG2] prof+" : "[NEG2] prof %u:", (unsigned)m);
            for (int t = 0; t < 8; t++) {
              int b = -1; for (int j = 0; j < np; j++) if (pcn[j] && (b < 0 || pcn[j] > pcn[b])) b = j;
              if (b < 0) break;
              po += snprintf(pb + po, sizeof pb - po, " %08X:%u", (unsigned)pk[b], (unsigned)pcn[b]);
              pcn[b] = 0;
            }
            Debug::log("%s", pb);
          }
        }
#endif
#if PERF_TRACE
        if (neg_cnt)
          Debug::log("[NEG2+] worst: pre %u loop %u (exec %u halt %u int %u dma %u) | post split: bg %u net %u stor %u pre %u mixkbd %u gs %u osd %u us",
                     w_pre, w_loop, w_hb[0], w_hb[1], w_hb[2], w_hb[3],
                     w_post[0], w_post[1], w_post[2], w_post[3], w_post[4], w_post[5], w_post[6]);
#endif
        frame_cnt = 0; neg_cnt = 0; w_idle = INT32_MAX; w_pmax = 0;
      }
    }
#if FDD_PORT_TRACE
    // [FDC IDLE]: one-shot marker for "disk loading stopped here" — fires the
    // first time 3 consecutive 60-frame windows (~3-4s) pass with no new WD1793
    // command after having seen at least one, so a boot-load hang shows exactly
    // which track/sector/side/PC the last accepted command was, instead of
    // requiring a manual scan of every [FDC CMD]/[FDC RD-END] line by hand.
    // Re-arms if disk activity resumes and later stops again.
    if (Z80Ops::isProfi) {
      extern uint32_t g_fdcCmdCount;
      extern uint16_t g_fdcLastTrk, g_fdcLastPc;
      extern uint8_t  g_fdcLastSec, g_fdcLastSide, g_fdcLastCmd;
      static uint32_t p_fdcCmdCount = 0;
      static uint32_t idleWindows = 0;
      static bool reported = false;
      if (g_fdcCmdCount != p_fdcCmdCount) {
        p_fdcCmdCount = g_fdcCmdCount;
        idleWindows = 0;
        reported = false;
      } else if (g_fdcCmdCount > 0 && !reported) {
        if (++idleWindows >= 3) {
          reported = true;
          Debug::log("[FDC IDLE] no new WD1793 command for ~%u frames (total cmds=%u); "
                     "last: cmd=%02X trk=%d sec=%d side=%d pc=%04X",
                     idleWindows * 60, g_fdcCmdCount, g_fdcLastCmd, g_fdcLastTrk,
                     g_fdcLastSec, g_fdcLastSide, g_fdcLastPc);
        }
      }
    }
#endif
    // Deferred WD1793 SD I/O (track loads, PRO flush/f_sync) runs inside this
    // frame's idle window, so disk operations stop eating frame time (negative
    // IDL on Profi CP/M disk ops).  g_wdDeferLoads is refreshed EVERY frame,
    // including maxSpeed ones — a stale 'true' with no idle runner would leave
    // every track load waiting for wdTrackReady's in-frame fallback.
    g_wdDeferLoads = !maxSpeed && Z80Ops::isProfi;
    // The +3 FDC is otherwise only pumped from its own port handlers, so a guest
    // sitting in HALT would never see a seek complete.
    Plus3Fdc::frameTick();
    if (Opus::enabled) Opus::frameEnd();     // Opus Discovery, the same
    if (If1::enabled) If1::frameEnd();       // Microdrives: idle write-back
    if (PlusD::enabled) PlusD::frameEnd();   // MGT Plus D: motor timeout, write-back
    Plus3Fdc::traceFlush();   // no-op unless FDD_PORT_TRACE
    plus3AutoBootTick();
    tsBootKeyTick();
    Ports::ideTraceFlush();   // no-op unless IDE_PORT_TRACE
    // Deferred pool promotions (butter accessor banks): allow 1 inline
    // promotion per frame; the rest queue for the idle window below.  On
    // maxSpeed there is no idle window — run everything inline as before.
    MemESP::promoFrameReset(maxSpeed ? 255 : 1);
    // Run the I/O hook also when a deferred track load is pending even with
    // no idle budget: in negative-IDL streaks the guest is FROZEN on that
    // load, and wdIdleIO's overdue escape must get a chance to run it (else
    // it waits for the 100 ms in-frame fallback — long stall AND the same
    // blocking cost).
    if (!maxSpeed && (idle > 3000 || fdd.trackLoadPending)) {
      uint64_t io_deadline = (uint64_t)(ts_start + target - 1200);
      wdIdleIO(&fdd, io_deadline);
      if (idle > 3000) MemESP::idleService(io_deadline);
      // The I/O consumed part of the wait budget — re-derive the remaining
      // idle for the pacing below (stats above keep the pre-I/O values).
      int64_t rem = target - (int64_t)(time_us_64() - ts_start);
      idle = rem > 0 ? rem : 0;
    }

    totalsecondsnodelay += elapsed;

    if (!maxSpeed && Z80Ops::isNext && !Config::loopVsync() && idle > 0) {
      // The Next renders on core1; rows it has not reached yet are rendered
      // here while core0 would only wait (NEXTVID::c0Help, one row a call).
      // TX-1696 at 576p, sprite-heavy scenes: core1 22 ms a frame, core0 14
      // (hw 2026-10-13). A row costs < 0.1 ms, so the deadline holds.
      const int64_t e = (int64_t)ts_start + (int64_t)target - 200;
      while ((int64_t)time_us_64() < e && NEXTVID::c0Help()) {}
      const int64_t rem = target - (int64_t)(time_us_64() - ts_start);
      idle = rem > 0 ? rem : 0;
    }
    // A frame under the target pays back what the frames before it overran (every
    // machine, V-Sync off; the V-Sync wait has its own clock). Each frame used to wait
    // out its own target only, so the period was the mean of max(el, target), not of
    // el: the eLeMeNt's HAMCOLOR with 52 of 60 frames ~1.4 ms over and the rest short
    // ran 46.4 FPS at a mean el of 19.5 ms of 20.48, the audio ring running dry
    // ([PERF] aud hold > 0; hw [NEG3] 2026-11-22; eLeMeNt-only first, b5286257). The
    // debt is capped at one frame and dropped on a stall or fast-forward - catching up
    // never runs ahead; a machine that overruns every frame sees no change.
    if (!Config::loopVsync()) {
      const int64_t over = (int64_t)(time_us_64() - ts_start) - target;
      // The debt itself is counted at the top of the loop, from whole periods (see there).
      if (maxSpeed || over > target) { s_debt = 0; s_debtDrop = true; }
      else if (over <= 0 && s_debt > 0 && idle > 0) idle -= s_debt < idle ? s_debt : idle;
    } else { s_debt = 0; s_debtDrop = true; }
    if (!maxSpeed) {
      // ZiFi over USB-CDC: the frame-pacing waits below are the longest no-pump
      // windows in the whole loop (up to ~13 ms busy-NOP) — long enough for a
      // mid-burst +IPD to overflow the CH340's ~256 B internals (hw: MRF's gopher
      // page truncated at the same offset every run). Keep servicing the host
      // stack while we wait; cdcPump() self-limits to ~1 kHz and is a no-op on
      // the GPIO UART transport.
      if (Config::loopVsync()) {
        for (;;) {
          if (ZiFi::cdcNicActive) ZiFi::cdcPump();
#if PICOSPECCY_WIFI
          BtHost::pump();   // self-limited to one pass per 2 ms, no-op unless streaming
#endif
          // SD only. An MP3 frame decode is an indivisible multi-millisecond
          // unit of work, and started here it delays our notice of v_sync by
          // its whole duration — the frame ends late, which shows up as FPS
          // slightly under the Pentagon 48.83 and as clicks in the ZX audio
          // (hw 2026-08-06: ~47.8 fps with MP3 playing). Decoding happens once
          // per frame further up, BEFORE this wait, where its cost is absorbed
          // by shortening the idle instead of overrunning the frame — 48.8
          // opportunities a second against the 38.28 a 44.1 kHz stream needs.
          // The SD mailbox does have to stay: the GS-Z80 blocks on it.
          if (GS::neogs) NgsSd::service();
          Debug::pumpUart();
          // the Next: render a queued row here instead of spinning (c0Help)
          if (Z80Ops::isNext && !v_sync) NEXTVID::c0Help();
          // A TS-Conf palette change waiting for the beam to reach its row
          // (VIDEO::tsPalettePoll): the beam moves while we wait here.
          if (Z80Ops::isTsconf && VIDEO::tsPollWanted()) VIDEO::tsPalettePoll(false);
          // eLeMeNt pair frame: core1 started the draw of a staged palette (Hgfx::pairPushPoll).
          // Its line tick does not run here, and in HRXC core0 spends most of the frame here.
          if (Hgfx::g_pairPushNow | Hgfx::g_cowRelease) Hgfx::c0Poll();
          // TS-Conf: take queued lines off core1 while there is nothing else to do.
          if (g_ts_c1_live) VIDEO::tsC1HelpOne();
#if HOST_BUILD
          // Counted ticks: a late frame is made up instead of lost (host_main.cpp).
          if (host_vsync_take()) {
            v_sync = false;
            break;
          }
#else
          if (v_sync) {
            v_sync = false;
            break;
          }
#endif
#if HOST_BUILD
          // A PC core: wait for the frame thread without spinning. sleep_us()
          // busy-waits below 2 ms on the host, which held a whole core at 100%
          // between frames (and the laptop's cores at a lower clock). The tick
          // wakes this early; 2 ms is only the poll period for the helpers above.
          host_idle_us(2000);
#endif
        }
        // Blanking just started (v_sync fires at scanout line v_active): apply
        // any pending Profi DS80 palette refresh now, while the scanout DMA is
        // off-screen — tear-free palette animation (see profiPaletteApplyPending).
        VIDEO::profiPaletteApplyPending();
        // ...and whatever TS-Conf palette change the beam never reached — the
        // next display frame starts now and must carry it.
        if (Z80Ops::isTsconf && VIDEO::tsPollWanted()) VIDEO::tsPalettePoll(true);
      } else {
        if (idle > 0) {
          Debug::pumpUart();
#if PICOSPECCY_WIFI
          if (BtHost::streaming()) {
            // Bluetooth audio wants a send slot every few ms: spend the idle
            // pumping the radio instead of sleeping through it.
            int64_t e = (int64_t)time_us_64() + idle;
            while ((int64_t)time_us_64() < e) {
              BtHost::pump();
              if (GS::neogs) NgsSd::service();
              if (Z80Ops::isTsconf && VIDEO::tsPollWanted()) VIDEO::tsPalettePoll(false);
              if (Hgfx::g_pairPushNow | Hgfx::g_cowRelease) Hgfx::c0Poll();   // eLeMeNt pair frame: the staged palette, at its draw
              if (g_ts_c1_live) VIDEO::tsC1HelpOne();
            }
          } else
#endif
          if (ZiFi::cdcNicActive) {
            int64_t e = (int64_t)time_us_64() + idle;
            while ((int64_t)time_us_64() < e) {
              ZiFi::cdcPump();
              if (Z80Ops::isTsconf && VIDEO::tsPollWanted()) VIDEO::tsPalettePoll(false);
              if (Hgfx::g_pairPushNow | Hgfx::g_cowRelease) Hgfx::c0Poll();   // eLeMeNt pair frame: the staged palette, at its draw
              if (g_ts_c1_live) VIDEO::tsC1HelpOne();
            }
          } else
          if (GS::neogs) {
            int64_t e = (int64_t)time_us_64() + idle;
            // SD only — see the note in the v_sync branch above.
            while ((int64_t)time_us_64() < e) {
              NgsSd::service();
              if (Z80Ops::isTsconf && VIDEO::tsPollWanted()) VIDEO::tsPalettePoll(false);
              if (Hgfx::g_pairPushNow | Hgfx::g_cowRelease) Hgfx::c0Poll();   // eLeMeNt pair frame: the staged palette, at its draw
              if (g_ts_c1_live) VIDEO::tsC1HelpOne();
            }
          } else
          if (Z80Ops::isTsconf && (VIDEO::tsPollWanted() || g_ts_c1_live)) {
            // Palette change waiting for the beam (tsPalettePoll): poll instead
            // of sleeping through the rows it is waiting for. And render queued
            // lines here instead of leaving them all to core1.
            int64_t e = (int64_t)time_us_64() + idle;
            while ((int64_t)time_us_64() < e) {
              if (VIDEO::tsPollWanted()) VIDEO::tsPalettePoll(false);
              if (!g_ts_c1_live || !VIDEO::tsC1HelpOne()) tight_loop_contents();
            }
          } else
          if (Z80Ops::isElm && g_elm_c1_live) {
            // eLeMeNt: core1 starts a pair-frame draw with the beam below the picture and
            // needs its staged palette pushed from core0 within a line (pairPushPoll); a
            // sleep through the idle pushed it up to a frame late, wherever the beam was
            // (hw 2026-11-16: "beam 33..240" at the push, speckles in LIMSHOWM's fade-in).
            int64_t e = (int64_t)time_us_64() + idle;
            while ((int64_t)time_us_64() < e) {
              if (Hgfx::g_pairPushNow | Hgfx::g_cowRelease) Hgfx::c0Poll();
              tight_loop_contents();
            }
          } else
          {
            delayMicroseconds(idle);
          }
        }
      }
    }
#if !HDMI_LIVE_AUDIO_DIAG && defined(VGA_HDMI)
    // Speed Test "Session" rows: the HDMI audio counters folded once a second (hdmi.c).
    if (Config::hdmiAudio()) {
      extern volatile uint32_t g_pcm_hold_ct;
      hdmi_audio_session_tick(g_pcm_hold_ct);
    }
#endif
#if HDMI_LIVE_AUDIO_DIAG && defined(VGA_HDMI)
    if (Config::hdmiAudio() && !CPU::paused) {
      static uint64_t last_us = 0;
      static uint32_t last_pcm = 0, last_pkt = 0, last_hold = 0, last_late = 0;
      static uint32_t last_gs_int = 0;
      extern volatile uint32_t g_pcm_tick_ct, g_pcm_hold_ct;
      const uint64_t now = time_us_64();
      if (now - last_us >= 1000000u) {
        uint32_t pkt = 0, cr = 0, cap = 0;
        hdmi_audio_meter(&pkt, &cr, &cap);
        const uint32_t pcm = g_pcm_tick_ct, hold = g_pcm_hold_ct;
        const uint32_t late = hdmi_au_late_write_ct;
        const uint32_t gs_int = GS::int_count;
        const uint64_t dt = now - last_us;
        if (last_us && dt < 2000000u) {
          hdmi_live_pcm_hz = (uint32_t)((uint64_t)(pcm - last_pcm) * 1000000u / dt);
          hdmi_live_pkt_hz = (uint32_t)((uint64_t)(pkt - last_pkt) * 1000000u / dt);
          hdmi_live_hold = hold - last_hold;
          hdmi_live_late = late - last_late;
          hdmi_live_gs_int_hz = GS::enabled
              ? (uint32_t)((uint64_t)(gs_int - last_gs_int) * 1000000u / dt) : 0;
          hdmi_audio_health_snapshot(&hdmi_live_und, &hdmi_live_skip,
                                     &hdmi_live_dup, &hdmi_live_qmin, &hdmi_live_qmax);
          hdmi_audio_levels(hdmi_live_lvl);
        } else {
          uint32_t discard[5];
          hdmi_audio_health_snapshot(&discard[0], &discard[1], &discard[2],
                                     &discard[3], &discard[4]);
        }
        last_us = now; last_pcm = pcm; last_pkt = pkt; last_hold = hold;
        last_late = late; last_gs_int = gs_int;
      }
    }
#endif
    totalseconds += time_us_64() - ts_start;
  }
}
