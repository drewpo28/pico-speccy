# pico-speccy on a PC (SDL2) — stage 1

The emulator from `src/` built for Linux and Windows (macOS later) against host
stand-ins for the Pico SDK (`host/include`) and the board drivers (`host/*.cpp`).
The firmware build (root `CMakeLists.txt`) is not affected; firmware sources only
gained a few `#if HOST_BUILD` branches where they contained ARM assembly.

## Build and run

    sudo apt install build-essential cmake ninja-build libsdl2-dev
    cmake -S host -B build-all/host -G Ninja && ninja -C build-all/host
    build-all/host/pico-speccy

The "SD card" is an ordinary folder, `~/pico-speccy` by default (`--root DIR` picks
another): put `.tap`/`.trd`/`.z80`/... there and open them with F5. The firmware
keeps its settings in `.config/pico-speccy` and its temp files in `tmp` inside it,
exactly as on a card. Names are CP1251 inside the emulator and UTF-8 on disk, and
lookup is case-insensitive, like FAT. Each open file keeps a 64 KB buffer
(`host_fatfs.cpp`), as FatFs keeps one per FIL on the board: small reads and writes
cost no syscall each (they did: 1-3 MB/s under proot on Android), and what the
emulator wrote reaches the host file at f_sync / f_close, not at every f_write.

F1 opens the menu, F5 the file browser, F12 reboots — the same keys as on the
board. The firmware log goes to stderr.

A firmware reboot (F12, a new SD folder, a settings reboot) runs inside the process:
the window, its size and the sound connection stay, the picture is black for the
moment the emulator starts over (`host_reboot.cpp`: the emulator's threads stop, its
files and sockets are closed, `.data` / `.bss` / the program's own heap go back to
the copy taken before the first start). For that the program allocates from its own
heap (`host_heap.c`, dlmalloc at a fixed address; libstdc++ is linked in), apart
from the libraries'. `PICOSPECCY_REBOOT_EXEC=1` restarts the process instead, as
before. Linux and Windows (under Wine) run 2026-12-29: reboot loops of 9-11 rounds,
memory, threads and descriptors steady (measured on Linux); the SD folder switch run
through `PICOSPECCY_SD_SWITCH=frame:dir` (the pick without its dialog) on both.

The window is kept between runs: position, size, maximised / full screen go to
`window.txt` beside `sd-folder.txt` (delete it for the default 1280x960).
`PICOSPECCY_KEYTRACE=1` logs every SDL key event. The PSRAM is 16 MB.

Settings > Bluetooth is the PC's own Bluetooth on Linux (`host_bt.cpp` over BlueZ on the
system D-Bus; built in when libdbus-1-dev is there, the same library rtkit uses). Audio out
and Input list the devices paired with the PC (headsets / keyboards, mice, pads); Enter
connects or disconnects one, F8 removes it from the PC (its pairing with the desktop goes
too), "Add new..." searches, pairs and connects. Pairing is answered by the emulator's
own agent: it accepts, gives PIN 0000 to a device that asks for one, and shows in the log
the code a keyboard wants typed. The devices stay the desktop's: a
connected headset plays through the audio server, a keyboard / mouse / pad comes in
through SDL, so Audio > Driver shows Bluetooth whenever an audio device is connected to
the PC. Tape in works too: "Pair new..." makes the
PC visible under its own Bluetooth name while the page is open, the phone pairs with it
and plays; the emulator records the phone's PipeWire node (`pw-record --target
bluez_input.<MAC>.<n>` on a pipe; needs pipewire-bin) and loads from it in real time. The audio server plays the
phone in the speakers as well. stderr says which source is recorded (`host: BT tape:`).
A playing phone is a
PipeWire stream node, not a source: SDL's capture list does not have it. Confirmed
2026-12-29 (owner: an Android phone, Ubuntu, PipeWire 1.6.2, a tape loaded). On Windows, and without
libdbus, the pages are empty.

The window has its own File menu: **SD Card Folder...** picks the folder (the choice
is kept in `~/.config/pico-speccy-host/sd-folder.txt`, `%APPDATA%\pico-speccy-host\`
on Windows, and applied by restarting; `--root` still wins), **Settings** = F1,
**Exit**. On Windows it is the native menu bar (mouse only: Alt stays with the
emulator); elsewhere the host draws the bar itself (`host_menu.cpp`), keys Up/Down/
Enter/Esc work while it is open, and the folder dialog is `zenity` or `kdialog`.
There is no bar in full screen.

The window grabs the keyboard while it has the focus, so the desktop's shortcuts
(GNOME: Alt+F1..F10, Super+F1, Alt+Tab, Super) reach the emulator. **Ctrl+Alt+G**
(or File > Grab Keyboard) gives the keyboard back and takes it again; the window
title shows the state; `PICOSPECCY_NOGRAB=1` starts without the grab. Under GNOME
on Wayland the X11 window announces itself to mutter (`host_kbdgrab.cpp`, needs
libx11-dev at build time); if the shortcuts still go to the desktop, allow it by
hand: `gsettings set org.gnome.mutter.wayland xwayland-grab-access-rules
"['pico-speccy']"`. Ctrl+Alt+F1..F12 (VT switch) cannot be grabbed. Confirmed on
Ubuntu (GNOME 50, Wayland session) 2026-11-14, without the gsettings rule.

**Ctrl+Alt+M** (or File > Grab Mouse) gives the PC's mouse to the emulated machine
(Kempston / serial mouse; the Devices > Mouse settings apply): the pointer is hidden and
held in the window, and the same keys give it back. Until then the mouse is the
desktop's and the machine sees none.

### Windows

On Windows itself: `build_all.bat HOST` -> `build-all\host\pico-speccy.exe`, log in
`build-all\logs\HOST.log`, and the release archive
`firmware\pico-speccy-host-win-x86_64-<ver>.zip` (the packing step added 2026-12-30 is
NOT run-tested on Windows). It needs cmake and ninja (the Pico SDK copies in `.pico-sdk` do) and two
archives unpacked under `%USERPROFILE%\.pico-speccy-tools`:

- `mingw\mingw64`: winlibs x86_64 **posix** seh UCRT (built with GCC 16.2.0, mingw-w64 14.0.0 r3);
- `sdl2\SDL2-x.y.z`: `SDL2-devel-x.y.z-mingw.zip` (built with 2.32.10).

`MINGW_BIN` / `SDL2_DIR` point it elsewhere. Built 2026-12-29, NOT run-tested: on that PC a Defender
ASR rule (01443614-CD74-433A-B99E-2ECDC07BFC25, event 1121, "Permission denied" at start) blocks every
freshly built .exe; that takes an exclusion from the administrator.

Cross-built from Linux with mingw-w64 (posix threads) and the SDL2 mingw development
package (`SDL2-devel-2.x-mingw.tar.gz` from libsdl-org/SDL releases):

    cmake -S host -B build-all/host-win -G Ninja \
          -DCMAKE_TOOLCHAIN_FILE=host/mingw-w64-x86_64.cmake \
          -DSDL2_DIR=<SDL2-x.y.z>/x86_64-w64-mingw32/lib/cmake/SDL2
    ninja -C build-all/host-win

`./build_all.sh HOST_WIN` does the same (mingw from PATH, `MINGW_BIN` or
`~/opt/mingw/usr/bin`; SDL2 from `SDL2_DIR` or the newest `~/opt/SDL2-*`), and, like
`./build_all.sh HOST` for Linux, packs the result for a release: the binary without
debug info goes to `firmware/pico-speccy-host-win-x86_64-<ver>.zip` (with `SDL2.dll`)
/ `firmware/pico-speccy-host-linux-<arch>-<ver>.tar.gz`. Both are part of the
pre-release set (`build_all.sh UNI_TFT_TV`), and `draft-release.sh` uploads them.

The result is `pico-speccy.exe` plus `SDL2.dll` (copied next to it); the mingw
runtime is linked in. Windows 10 1903 or later (file names are UTF-8 through the
manifest). The folder is `%USERPROFILE%\pico-speccy`. What differs from Linux:

- The folder card does not write back yet: what the guest writes to the raw card
  stays in memory for the session, and PC-side changes come in at the next start
  (the write-back relies on POSIX semantics of open files; it is next).
- Memory layout, which the emulator relies on (ROM below 0x11000000, RAM above):
  `win/pico-speccy.ld` places code and `.rdata` at 0x10000000 and `.data`/`.bss` at
  0x20000000 with one gap section between them that holds the 16 MB PSRAM window at
  0x11000000; `host_heap.c` puts every `malloc`/`new` into a region at
  0x30000000 (dlmalloc, `external/dlmalloc`), since the Windows heap lives low.
- Sockets go through `host_sock.cpp` (Winsock there), file I/O through
  `host_posix.h` / `host_posix_win.cpp`.

VS Code: F7 -> pick `HOST` builds it, F5 with "Host: pico-speccy (gdb)" builds and
runs it under gdb (local `.vscode`, not in git).

### The folder is also the raw card

Devices that read the card sector by sector — the Next's DivSD (TBBLUE.FW,
NextZXOS), Z-Controller (TS-Conf, ZX-Evo), NeoGS SD, esxDOS in raw-card mode — see
the same folder as a virtual FAT32 card (`host_vfat.cpp`: MBR + one FAT32 partition,
LFN + 8.3 names). Put a Next SD distribution into the folder and the Next boots from it.
The card is built in a background thread started at boot (a big folder on slow
storage takes seconds: every entry is stat'ed); only the first sector access waits
for it, a card reset (CMD0) does not. The devices size their card window at boot, so the card keeps the geometry
of the last run of the same folder (`pico-speccy-host/card-geometry.txt` next to
`sd-folder.txt`) and the size query is answered from it at once; a folder that
outgrew it (less than 256 MB free left) gets a new size, which the devices see at
the next boot. The first run of a new folder still waits for the build. The folder
is listed by a pool of up to 8 threads (`PICOSPECCY_VFAT_THREADS=N` overrides; the
card comes out the same for any N); the log line `host: card build: scan / layout /
self-check` says where a slow build goes.

What the guest writes reaches the folder: after a second without card writes (and
at exit / F12) the card is read back as the guest left it and mirrored into the
folder — new and changed files, renames (as host renames), new and removed
directories. A file only patched in place gets just the written sectors. The guest's
own view never moves under it: a host file that is replaced or removed stays readable
to the card through its old inode. The log says what was done
(`host: card -> folder: ...`).

Files changed on the PC come in when the guest resets the card (CMD0 — a machine
reset, a re-mount): the directories inotify reported since the last reset are
re-listed, and if they differ the card is rebuilt from the kept listings
(`host: folder changed on the PC - card rebuilt ...`), without walking the folder
again. Without inotify (Windows, out of watches, a lost event queue) the whole folder
is walked, as the first build does. Not while the guest has the card mounted:
changing the layout under it would corrupt its FAT caches.

Safety: a guest that reformats the card, or removes more than half of all entries (over 32)
at once, switches the mirroring off for the session (it keeps its view in memory,
the folder is untouched). A card the parser cannot read at that moment (the guest
is mid-update) is retried after the next quiet second.

A rename that changes only the letter case (`kept.txt` -> `KEPT.TXT`) is done as a
host rename on a case-insensitive folder too (vfat/exFAT mounts, ciopfs, later macOS
and Windows), where the target name already resolves to the source itself.

Test: `tools/host/vfat_sync_test.cpp` (recipe in its header) — a real FatFs plays the
guest; re-run it after any change to `host_vfat.cpp`.

A real image still works: `--sd card.img` (`tools/host/mksd.sh card.img 256 files...`
makes a FAT32 one). `--sd2 DIR` is the folder behind the `SD2:` volume (F5 > Local (SD) >
"Partition N", another partition of the card): the partition LIST comes from the image's MBR, the
CONTENT from DIR; without it the mount answers "no FAT file system".

## How it maps onto the RP2350

* Threads: core0 runs `ESPectrum::setup()` + `loop()`, core1 the render pumps and
  `GS::pump()`, a vsync thread calls `ESPectrum_vsync()` at the video mode's
  refresh, the main thread owns SDL.
* Memory map: the emulator tells ROM from RAM by address, so the link puts code and
  `.rodata` at 0x10000000 (flash), `.data`/`.bss` at 0x20000000 (SRAM), and 8 MB of
  "QSPI PSRAM" is mapped at 0x11000000 with its uncached alias at 0x15000000.
* Keyboard: SDL scancodes are USB HID usages; the host builds boot reports and hands
  them to the firmware's own `process_kbd_report` (`src/app/input/`, compiled as is),
  so the PC and the board share one key map. Pads go to `InputPhys::pad` the same way.
* SD card: `host_fatfs.cpp` implements the FatFs API over the folder (no `ff.c`);
  the raw card (`disk_read`) is `host_disk.cpp`: the folder as a virtual FAT32
  volume (`host_vfat.cpp`), or the `--sd` image. Audio: SDL at 31250 Hz. Video: the
  framebuffer rows of `VIDEO::vga`, palette and packed-pair (DS80/GMX) modes.
* `PICOSPECCY_NOSD=1` boots with an empty card slot (`disk_initialize` fails, no
  `SD:` volume), `PICOSPECCY_NOPSRAM=1` without the QSPI PSRAM: together they are the
  bare board (no PSRAM, no SD).
* `PICOSPECCY_SHOT=file.bmp:N` saves the N-th presented frame,
  `PICOSPECCY_SHOTS=prefix:N` every N-th one as `prefix_<frame>.bmp`.
* `PICOSPECCY_KEYS="frame:Key[:N],..."` holds keyboard keys,
  `PICOSPECCY_PAD="frame:Btn[:N],..."` pad 1's buttons (Up Down Left Right A B X Y
  L1 R1 L2 R2 Start Select; X/Y/L1/R1/L2/R2 = VK_JOY_X/Y/Z/C/L2/R2), on the same
  presented-frame clock as the shots: menu and Joystick > Test runs without a pad.
* `PICOSPECCY_PCLOG=from:count` also prints `dt` (wall us since the previous frame) and `c0`/`c1`
  (CPU us of the core0 / core1 threads in that frame). `PICOSPECCY_DISKLOG=1` logs every card
  access with its frame; `PICOSPECCY_SDBUSY_US=N` models a card that programs each written block
  for N us (the next access waits, as the board's `wait_ready`; `PICOSPECCY_SDBUSY_NOPOLL=1` hides
  that busy from DivMMC's post-write poll = the pre-2026-11-21 behaviour).
  On the Next the same line carries the frame's IM2 acks, OUTs and top ports, the T skipped in HALT /
  idle loops, the top interrupted-PC buckets (`PC@page`) and `lpg` (the PC's 8K page at every line
  end, IFF-blind). `PICOSPECCY_HOTLOG=1`: one line per frame with the hot-page pool, mmu[] and the
  hottest pages by its ranking.
* `PICOSPECCY_OPLOG=1` (with a PCLOG window): the Next loop's opcode mix over the window's busy
  frames, printed once at its end - base opcodes, the second byte of CB / DD / ED / FD, the ones
  that left for nx_slow, instructions outside the Next loop and its entries a frame. The pclog
  line also carries `stnew` (line states posted to core1 that frame) and, above 50, `stdiff`
  (which NextLineState words changed - host layout: the pointer is 8 bytes).
  A `pclog ins=` line per frame gives the INs and their top three ports, and `wlo` the Next
  loop's writes below #4000 (nxPoke8Slow) by 4K block.
* `PICOSPECCY_SKIP=N`: Video > Frame skip forced on N frames of every N+1
  (the PC is never late), to check the not-drawn path (`[SKIP]` lines).
* `PICOSPECCY_PAIR_DI=1`: the packed-pair table takes the board's HDMI-audio slot diet
  (210 slots); `PICOSPECCY_PAIR_STATIC=1`: no palette-aware DS80 pair table (A/B).
* Coverage twin: `cmake -S host -B build-all/host-cov -G Ninja -DCMAKE_C_FLAGS="--coverage -DHOST_COVERAGE"
  -DCMAKE_CXX_FLAGS="--coverage -DHOST_COVERAGE"`; the exit path calls `__gcov_dump()` (it leaves through
  `_exit`), so stop it with SIGTERM (`timeout -s TERM`), not SIGKILL, and read the counts with `gcov -j`.
* `PICOSPECCY_MOUSE=1` a mouse counts as connected (presence tests; it never moves).
* `PICOSPECCY_MEMDUMP=file.bin:N` writes the Z80's 64K address space (current paging)
  at the N-th presented frame, on the same clock: for code a ROM unpacks into RAM
  (Karabas ROMain's menu), then `tools/z80disasm.py file.bin --raw --org 0`.

## Checked so far (Linux, Xvfb + `SDL_AUDIODRIVER=disk`)

* 48K, 128K and Pentagon boot to their ROMs (the machine comes from the card's
  `storage.nvs`, as on the board). The folder mode was checked for mount + config
  writes (`SDL_VIDEODRIVER=dummy`); the browser/TAP/TRD results below were taken
  with the image mode.
* F5 browser: a `.tap` loads and runs on 48K and Pentagon; a `.trd` mounts into
  drive A: and boots from the 128 menu's TR-DOS entry (WD1793 over the image).
* Sound: the beeper reaches the SDL device (a `BEEP` loop peaks at ~±6k).
* Help pages show the PC, not a board (`host_hwinfo.cpp`, called from `OSDMain.cpp`
  under `HOST_BUILD`): Alt+F1 and **PC info** (ex Chip info) = OS, CPU (cores, MHz,
  temperature on Linux only), RAM, the process's own memory; **PC devices** (ex Board
  info) = the card, SDL video / audio driver, the SD card folder, no pins; Memory info
  = PC RAM + the emulator heap in place of the SRAM / FLASH rows (those printed negative
  numbers from linker symbols); Emulator info names SDL's audio driver; HID devices =
  PC keyboard / mouse grab state and the two pads; Speed test = CPU (the PC's name and
  clock), RAM R/W, SD card, Network - no Video, PSRAM, USB rows. Linux bench
  2026-12-31 (All tests not shot); the Windows half is built, NOT run-tested.
* No chip-clock rules in the menu's description pane: NeoGS showed a red "CPU now 252 MHz,
  >=504 MHz" and General Sound its CPU <504 / >=504 rows, with no Overclock menu to act
  on (client, Windows 7, 2026-12-31). `UiDesc.cpp` `needCpu` / `describeGs`. Built, not
  looked at on the screen. The big video modes are not offered on the host (owner).
* Letters follow the key caps (SDL keycode a..z), everything else the key's position
  (scancode): QWERTZ had Y and Z swapped (client, 2026-12-31). Cyrillic layouts give no
  a..z and stay positional. Owner: "работает", 2026-12-31.
* Menu click / game beeps: written into the ring with the machine stopped, so the
  cushion never fills. `host_audio.cpp` plays such a piece once nothing has followed
  it for 40 ms (`LOOSE_MS`); before that ~30 clicks piled up silently and came out in
  one burst (owner, Windows, 2026-12-31). Check: `SDL_AUDIODRIVER=disk
  SDL_DISKAUDIOFILE=au.raw` + `PICOSPECCY_KEYS` with F1 and 12 x Down = 12 separate
  bursts (Linux bench 2026-12-31; Windows: owner "работает", 2026-12-31).

Headless key injection: hold each key ~100 ms (`xdotool keydown`, sleep, `keyup`).
An instantaneous tap can press and release inside one emulated frame, and the
ZX keyboard matrix never sees it — the menus (VK events) do, so it looks like
only the guest is deaf. Also make sure no older instance is still running on the
same display: it keeps the keyboard focus.
